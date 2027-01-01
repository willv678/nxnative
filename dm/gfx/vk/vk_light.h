// DM_VK_LIGHT: sun shadows and corner shading for the GameCube games Nintendo's Hagi emulator draws (Pikmin 1), added between the game's world and its end-of-scene copy.
// Included by hle_vk.m, after vk_steps.inc. Nothing of the game's is changed: its world draws are drawn a second time from the sun into a shadow map (Hagi's vertex shaders place a vertex in camera
// space with matrices at 3.0, then project it with the 4x4 at byte 48 of the push constants: the second time that matrix is the sun's), and one full-screen pass multiplies the
// world's colour by what the depth buffer and that map say. World draws are those with a perspective projection that test and write depth and do not blend.
//
// A frame's world comes in several submits (Hagi submits every 256 draws), and a submit's buffers may be reused once it completed: each submit adds its own casters to the
// map (light_cast) before it ends, and the pass runs where the first render pass without a depth attachment begins after the world (light_apply), which is the game's copy of
// the finished scene. The point does not depend on how many draws the frame has.
//
// With added steps (DM_NVN_STEPS): a step at that copy or later finds the shadows in the picture. One placed earlier, inside the world, that reads the picture or draws onto it, or reads the light
// (`watch <name> light ...`), brings the light forward to its place (nst_light): what the game draws after it neither casts nor gets a shadow in that frame. The light only reads the game's depth
// buffer, and its own draws go past the steps' hooks: a watch never sees the sun's matrix or the shadow map's depth in place of the game's.
#define LIGHT_MAP 4096
#define LIGHT_CASC 2   // two maps: the near one covers the play area finely, the far one the rest
static struct { int on; float shadow, ao, radius, split, reach, soft, half, sun, off, blob, dbg; } g_li = {.on = -1};
static struct {
    int open, lit, have_light, mapped; uint64_t frame;   // open: the world is being drawn; mapped: the shadow maps hold this frame's casters so far
    float proj[16], sun[3], rows[LIGHT_CASC][16], size[LIGHT_CASC], span[LIGHT_CASC]; MTLViewport vp;   // size, span: a map's width and depth in the game's units
    __strong id<MTLTexture> color, depth, map, mask;
} g_lf;
static void light_params(void) {   // read again now and then: DM_CTL's `env` line changes them while the game runs
    const char *e = getenv("DM_VK_LIGHT"); if (!e) e = "";
    struct { const char *k; float *v, d; } o[] = {{"shadow=", &g_li.shadow, 0.55f}, {"ao=", &g_li.ao, 1}, {"radius=", &g_li.radius, 40}, {"split=", &g_li.split, 1300}, {"reach=", &g_li.reach, 4500},
                                                  {"soft=", &g_li.soft, 1}, {"half=", &g_li.half, -1}, {"sun=", &g_li.sun, 0.16f}, {"off=", &g_li.off, 0}, {"blob=", &g_li.blob, 0}, {"dbg=", &g_li.dbg, 0}};
    for (size_t i = 0; i < sizeof o / sizeof *o; i++) { const char *p = strstr(e, o[i].k); *o[i].v = p ? strtof(p + strlen(o[i].k), NULL) : o[i].d; }
}
static int light_on(void) {
    if (g_li.on < 0) { const char *e = getenv("DM_VK_LIGHT"); light_params(); g_li.on = e && *e && strcmp(e, "0"); if (g_li.on) LOG("[vk] light: on (%s)", e); }
    return g_li.on;
}
static const char light_msl[] =
"#include <metal_stdlib>\nusing namespace metal;\n"
"struct U { float4 p[4]; float4 s[8]; float4 vp; float4 zr; float4 sun; float4 k; float4 k2; float4 c; };\n"   // p: projection rows; s: the rows of the sun's two maps; zr: viewport depth range, target size; k: shadow, corner shading, its radius, softness; k2: mask scale, sunlight added, -, dbg; c: the maps' widths and depths
"struct VO { float4 pos [[position]]; };\n"
"vertex VO li_vs(uint i [[vertex_id]]) { VO o; o.pos = float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1); return o; }\n"
"static float3 view_at(float2 px, float d, constant U &u) {\n"
"  float2 n = (px - u.vp.xy) / u.vp.zw * 2 - 1; float zn = (d - u.zr.x) / (u.zr.y - u.zr.x);\n"
"  float z = -u.p[2].w / (u.p[2].z + zn); float w = -z;\n"
"  return float3((n.x * w - u.p[0].z * z - u.p[0].w) / u.p[0].x, (n.y * w - u.p[1].z * z - u.p[1].w) / u.p[1].y, z);\n}\n"
"static float3 at(depth2d<float> t, int2 p, constant U &u) { p = clamp(p, int2(u.vp.xy), int2(u.vp.xy + u.vp.zw) - 1); return view_at(float2(p) + 0.5, t.read(uint2(p)), u); }\n"
"static float sun_at(depth2d_array<float> sm, float3 P, float3 N, float nl, float rot, constant U &u) {\n"
"  constexpr sampler cs(filter::linear, compare_func::less_equal, address::clamp_to_edge), ns(filter::nearest, address::clamp_to_edge);\n"
"  for (int m = 0; m < 2; m++) {\n"
"    float tx = u.c[m] / 4096; float4 q = float4(P + N * tx * (1.2 + 2.5 * (1 - nl)), 1);\n"
"    float3 c = float3(dot(u.s[m * 4], q) * 0.5 + 0.5, dot(u.s[m * 4 + 1], q) * 0.5 + 0.5, dot(u.s[m * 4 + 2], q));\n"
"    float2 e = min(c.xy, 1 - c.xy); float in_ = saturate(min(e.x, e.y) * 40 - 0.5); if (in_ <= 0 || c.z >= 1) continue;\n"
// how far the blockers are decides how soft the edge is: crisp where a stem meets the ground, soft at the flower's shadow
"    float bs = 0, bn = 0; float2 sr = float2(14 * u.k.w / u.c[m]);\n"
"    for (int i = 0; i < 6; i++) { float f = sqrt((i + rot) / 6), t = i * 2.399963 + rot * 6.283185; float d = sm.sample(ns, c.xy + float2(cos(t), sin(t)) * f * sr, m); if (d < c.z) { bs += d; bn += 1; } }\n"
"    float gap = bn > 0 ? (c.z - bs / bn) * u.c[m + 2] : 0; float r = max(clamp(gap * 0.07, 0.6, 14.0) * u.k.w, tx * 1.2) / u.c[m];\n"
"    float sum = 0; for (int i = 0; i < 10; i++) { float f = sqrt((i + rot) / 10), t = i * 2.399963 + rot * 6.283185; sum += sm.sample_compare(cs, c.xy + float2(cos(t), sin(t)) * f * r, m, c.z); }\n"
"    return m == 1 ? mix(1.0, sum / 10, in_) : sum / 10;\n  }\n  return 1;\n}\n"
"fragment float4 li_mask(VO in [[stage_in]], depth2d<float> dt [[texture(0)]], depth2d_array<float> sm [[texture(1)]], constant U &u [[buffer(0)]]) {\n"
"  int2 mp = int2(in.pos.xy), ip = int2(in.pos.xy * u.k2.x); float d = dt.read(uint2(ip)); if (abs(d - u.zr.x) < 1e-6) return float4(1, 1, 0, 0);\n"
"  float3 P = view_at(float2(ip) + 0.5, d, u);\n"
"  float3 l = P - at(dt, ip - int2(1, 0), u), r = at(dt, ip + int2(1, 0), u) - P, a = P - at(dt, ip - int2(0, 1), u), b = at(dt, ip + int2(0, 1), u) - P;\n"
"  float3 dx = abs(l.z) < abs(r.z) ? l : r, dy = abs(a.z) < abs(b.z) ? a : b; float3 N = normalize(cross(dy, dx)); if (dot(N, P) > 0) N = -N;\n"
"  const int bayer[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5}; float rot = (bayer[(mp.x & 3) + (mp.y & 3) * 4] + 0.5) / 16;\n"
"  float ao = 0; float rpx = min(u.k.z * abs(u.p[0].x) * 0.5 * u.vp.z / -P.z, 0.12 * u.vp.z); const int NS = 10;\n"
"  if (rpx > 2 && u.k.y > 0) for (int i = 0; i < NS; i++) {\n"
"    float f = (i + rot) / NS, t = (i * 2.399963 + rot * 6.283185); int2 q = ip + int2(float2(cos(t), sin(t)) * rpx * f);\n"
"    float3 v = at(dt, q, u) - P; float vv = dot(v, v), vn = dot(v, N) + P.z * 0.002; float fall = saturate(1 - vv / (u.k.z * u.k.z)); ao += fall * max(0.0, vn) / sqrt(vv + 1e-3);\n"
"  }\n"
"  ao = saturate(1 - u.k.y * 2.2 * ao / NS); float sh = 1, nl = dot(N, u.sun.xyz);\n"
"  if (u.sun.w > 0 && nl > 0.02) sh = mix(1.0, sun_at(sm, P, N, saturate(nl), rot, u), smoothstep(0.02, 0.30, nl));\n"   // a face turned from the sun is dark by the game's own shading
"  return float4(ao, sh, u.sun.w > 0 ? sh * smoothstep(0.05, 0.75, nl) : 0.0, 0);\n}\n"
"fragment float4 li_apply(VO in [[stage_in]], depth2d<float> dt [[texture(0)]], texture2d<float> m [[texture(1)]], constant U &u [[buffer(0)]]) {\n"
"  int2 ip = int2(in.pos.xy); float z0 = view_at(in.pos.xy, dt.read(uint2(ip)), u).z; float3 s = 0; float w = 0;\n"
"  int k = int(u.k2.x); int2 mp = ip / k, lo = int2(u.vp.xy) / k, hi = int2(u.vp.xy + u.vp.zw) / k - 1;\n"
"  for (int y = -2; y < 2; y++) for (int x = -2; x < 2; x++) { int2 q = clamp(mp + int2(x, y), lo, hi); float z = view_at(float2(q * k + k / 2) + 0.5, dt.read(uint2(q * k + k / 2)), u).z;\n"
"    float g = max(1e-4, 1 - abs(z - z0) / (0.02 * abs(z0))); s += m.read(uint2(q)).xyz * g; w += g; }\n"
"  s /= w; if (u.k2.w > 0) return u.k2.w > 1.5 ? float4(s.yyy, 1) : float4(s.xxx, 1); float3 sh = mix(float3(1 - u.k.x) * float3(0.92, 0.98, 1.12), float3(1), s.y); float3 ao = mix(float3(0.30, 0.27, 0.27), float3(1), s.x);\n"
"  return float4(0.5 * sh * ao * (1 + u.k2.y * s.z * float3(1.0, 0.86, 0.55)), 1);\n}\n";
typedef struct { float p[16], s[32], vp[4], zr[4], sun[4], k[4], k2[4], c[4]; } light_u;
static id<MTLLibrary> light_lib(void) {
    static id<MTLLibrary> lib; static int tried; NSError *err = nil;
    if (!lib && !tried) { tried = 1; lib = [g_dev newLibraryWithSource:@(light_msl) options:nil error:&err]; if (!lib) LOG("[vk] [RED] light: the shaders did not build: %s", err.localizedDescription.UTF8String); }
    return lib;
}
static id<MTLRenderPipelineState> light_pso(NSString *fn, MTLPixelFormat f, int mul) {
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new]; NSError *err = nil; id<MTLLibrary> lib = light_lib(); if (!lib) return nil;
    d.vertexFunction = [lib newFunctionWithName:@"li_vs"]; d.fragmentFunction = [lib newFunctionWithName:fn]; MTLRenderPipelineColorAttachmentDescriptor *c = d.colorAttachments[0]; c.pixelFormat = f;
    // mul: colour = 2 x this x colour: the factor is written halved, so it can brighten too
    if (mul) { c.blendingEnabled = YES; c.sourceRGBBlendFactor = MTLBlendFactorDestinationColor; c.destinationRGBBlendFactor = MTLBlendFactorSourceColor; c.sourceAlphaBlendFactor = MTLBlendFactorZero; c.destinationAlphaBlendFactor = MTLBlendFactorOne; }
    id<MTLRenderPipelineState> p = [g_dev newRenderPipelineStateWithDescriptor:d error:&err]; if (!p) LOG("[vk] [RED] light: %s: %s", fn.UTF8String, err.localizedDescription.UTF8String);
    return p;
}
static int light_world_draw(const rs_t *s) {   // a draw of the world: see the top
    VkPipeline p = s->pipe; const float *m = (const float *)(s->pc[ST_VERT] + 48); int fan; if (!p || !p->pso || p->geom || p->input_points || !p->has_depth || p->blend_on || p->pc_size < 112) return 0;
    if (!((p->eds & EDS_DTEST) && s->have_dtest ? s->dtest : p->dtest) || !((p->eds & EDS_DWRITE) && s->have_dwrite ? s->dwrite : p->dwrite)) return 0;
    (void)draw_prim(s, &fan); return !fan && m[12] == 0 && m[13] == 0 && m[14] == -1 && m[15] == 0 && m[0] != 0 && m[5] != 0;
}
static int light_same_view(const float *m) {   // the world's camera: the same field of view. Hagi's games shift the depth rows a little for some objects (Pikmin's characters)
    for (int i = 0; i < 8; i++) if (fabsf(m[i] - g_lf.proj[i]) > 1e-3f * fabsf(g_lf.proj[5])) return 0;
    return 1;
}
// The game's own painted shadow under a character: a flat shape that only darkens (nothing of its own colour, the scene's times one minus it), drawn over the world without writing depth
static int light_blob(rs_t *s) {
    VkPipeline p = s->pipe;
    return g_li.off <= 0 && g_li.blob <= 0 && g_lf.open && !g_lf.lit && g_lf.frame == g_frames && g_lf.have_light && p && p->blend_on && p->blend_src == VK_BLEND_FACTOR_ZERO && p->blend_dst == VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR && p->dtest && !p->dwrite &&
           light_same_view((const float *)(s->pc[ST_VERT] + 48));
}
static void light_seen(rs_t *s) {   // before a draw of the main replay
    if (g_lf.frame != g_frames) { g_lf.frame = g_frames; if (g_frames % 30 == 0) light_params(); g_lf.open = g_lf.lit = g_lf.have_light = g_lf.mapped = 0; }
    if (g_li.off > 0 || g_lf.lit || !s->rpd || !light_world_draw(s)) return;
    id<MTLTexture> c = s->rpd.colorAttachments[0].texture, d = s->rpd.depthAttachment.texture; if (!c || !d) return;
    if (c.sampleCount > 1 || s->rt_layers > 1) { RED1("light: a world of %lu samples in %u layers is not lit", (unsigned long)c.sampleCount, s->rt_layers); return; }
    if (!g_lf.open) {
        g_lf.open = 1; memcpy(g_lf.proj, s->pc[ST_VERT] + 48, 64);
        MTLViewport full = {0, 0, s->rt_w, s->rt_h, 0, 1}; g_lf.vp = s->pipe->vp ? s->pipe->vp[0] : s->have_vp & 1 ? vp_of(&s->vp[0]) : full;
    }
    g_lf.color = c; g_lf.depth = d;
    if (g_li.dbg < 0 && g_frames % 60 == 0) { const float *m = (const float *)(s->pc[ST_VERT] + 48); static float z0, z1; if (memcmp(m, g_lf.proj, 64) && (m[10] != z0 || m[11] != z1)) { z0 = m[10]; z1 = m[11]; LOG("[vk] light: another projection: x %.4f y %.4f depth %.6f %.4f (the world's: %.4f %.4f %.6f %.4f)", m[0], m[5], m[10], m[11], g_lf.proj[0], g_lf.proj[5], g_lf.proj[10], g_lf.proj[11]); } }
    if (!g_lf.have_light) {
        VkDeviceSize o; const desc_t *e = vst_desc(s, s->pipe, 3, 3, 0, &o); if (!e || vst_len(e, o) < 60) return;
        const float *l = (const float *)((const uint8_t *)e->buf.contents + o); float n = sqrtf(l[12] * l[12] + l[13] * l[13] + l[14] * l[14]); if (!(n > 1)) return;
        // The camera: Hagi's first draw of a frame is the map itself, whose matrix is the view. When it is a rotation the maps are laid out in world space and moved by whole texels, so shadows
        // hold still while the camera moves; the sun's direction is that to the world's centre (a light far away: the game moves it as the day passes). Otherwise all is in camera space
        VkDeviceSize mo; const desc_t *me = vst_desc(s, s->pipe, 3, 0, 0, &mo); const float *q = me && vst_len(me, mo) >= 48 ? (const float *)((const uint8_t *)me->buf.contents + mo) : NULL; int rot = q != NULL;
        for (int i = 0; rot && i < 3; i++) for (int j = 0; j < 3; j++) { float d = q[4 * i] * q[4 * j] + q[4 * i + 1] * q[4 * j + 1] + q[4 * i + 2] * q[4 * j + 2]; if (fabsf(d - (i == j)) > 0.01f) { rot = 0; break; } }
        static const float ident[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}; if (!rot) q = ident;
        float t[3] = {q[3], q[7], q[11]}, L[3], Lw[3];
        for (int i = 0; i < 3; i++) L[i] = rot ? l[12 + i] - t[i] : l[12 + i] + (i == 2 ? 1000 : 0);
        n = sqrtf(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]); for (int i = 0; i < 3; i++) { L[i] /= n; g_lf.sun[i] = L[i]; }
        for (int i = 0; i < 3; i++) Lw[i] = q[i] * L[0] + q[4 + i] * L[1] + q[8 + i] * L[2];
        float Uw[3] = {0, 0, 1}; if (fabsf(Lw[2]) > 0.9f) { Uw[1] = 1; Uw[2] = 0; }
        float Xw[3] = {Uw[1] * Lw[2] - Uw[2] * Lw[1], Uw[2] * Lw[0] - Uw[0] * Lw[2], Uw[0] * Lw[1] - Uw[1] * Lw[0]}; n = sqrtf(Xw[0] * Xw[0] + Xw[1] * Xw[1] + Xw[2] * Xw[2]); for (int i = 0; i < 3; i++) Xw[i] /= n;
        float Yw[3] = {Lw[1] * Xw[2] - Lw[2] * Xw[1], Lw[2] * Xw[0] - Lw[0] * Xw[2], Lw[0] * Xw[1] - Lw[1] * Xw[0]}, X[3], Y[3];
        for (int i = 0; i < 3; i++) { X[i] = q[4 * i] * Xw[0] + q[4 * i + 1] * Xw[1] + q[4 * i + 2] * Xw[2]; Y[i] = q[4 * i] * Yw[0] + q[4 * i + 1] * Yw[1] + q[4 * i + 2] * Yw[2]; }
        float *P = g_lf.proj, tan2 = 1 / (P[0] * P[0]) + 1 / (P[5] * P[5]);
        for (int c = 0; c < LIGHT_CASC; c++) {   // each map covers the sphere around its part of the view
            float a = c ? g_li.split * 0.8f : 100, b = c ? g_li.reach : g_li.split, z = fminf(b, (a + b) / 2 * (1 + tan2)), r = ceilf(sqrtf((b - z) * (b - z) + b * b * tan2)), texel = 2 * r / LIGHT_MAP, back = r + 1500;
            float C[3] = {-t[0], -t[1], -z - t[2]};   // the sphere's centre, from the world's origin, along the camera's axes
            float cx = X[0] * C[0] + X[1] * C[1] + X[2] * C[2], cy = Y[0] * C[0] + Y[1] * C[1] + Y[2] * C[2], cz = L[0] * C[0] + L[1] * C[1] + L[2] * C[2];
            cx = floorf(cx / texel) * texel; cy = floorf(cy / texel) * texel;
            float *R = g_lf.rows[c]; memset(R, 0, 64); g_lf.size[c] = 2 * r; g_lf.span[c] = r + back;
            for (int i = 0; i < 3; i++) { R[i] = X[i] / r; R[4 + i] = Y[i] / r; R[8 + i] = -L[i] / g_lf.span[c]; }
            R[3] = -(X[0] * t[0] + X[1] * t[1] + X[2] * t[2] + cx) / r; R[7] = -(Y[0] * t[0] + Y[1] * t[1] + Y[2] * t[2] + cy) / r;
            R[11] = (L[0] * t[0] + L[1] * t[1] + L[2] * t[2] + cz + back) / g_lf.span[c]; R[15] = 1;
        }
        g_lf.have_light = 1;
        static int said; if (said++ < 2 || (g_li.dbg < 0 && g_frames % 60 == 0)) LOG("[vk] light: frame %llu, sun %.2f %.2f %.2f in the %s, maps %.0f and %.0f wide, viewport %.0f,%.0f %.0fx%.0f depth %.2f..%.2f, target %lux%lu", (unsigned long long)g_frames, Lw[0], Lw[1], Lw[2],
            rot ? "world" : "camera's space", g_lf.size[0], g_lf.size[1], g_lf.vp.originX, g_lf.vp.originY, g_lf.vp.width, g_lf.vp.height, g_lf.vp.znear, g_lf.vp.zfar, (unsigned long)c.width, (unsigned long)c.height);
    }
}
// Draws that cast no shadow: DM_VK_LIGHT_NOCAST=<index count>/<vertex shader key>[,…], from a game's recipe, for markers the game draws like solid objects (Pikmin's cursor ring and arrow over Olimar)
static int light_nocast(VkPipeline p, uint32_t count) {
    static struct { uint32_t n; char key[17]; } l[32]; static int nl = -1;
    if (nl < 0) { nl = 0; const char *e = getenv("DM_VK_LIGHT_NOCAST"); while (e && *e && nl < 32) { if (sscanf(e, "%u/%16[0-9a-f]", &l[nl].n, l[nl].key) == 2) nl++; e = strchr(e, ','); if (e) e++; } }
    for (int i = 0; i < nl; i++) if (l[i].n == count && !strncmp(p->vkey, l[i].key, strlen(l[i].key))) return 1;
    return 0;
}
static void light_cast_ops(rs_t *q, VkCommandBuffer cb, const chdr *stop, int *done, int casc) {   // the commands again, only what a world draw needs; up to `stop`
    for (size_t o = 0; o < cb->n && !*done;) {
        const chdr *h = (const chdr *)(cb->buf + o); const void *c = h + 1; o += h->size; if (h == stop) { *done = 1; return; }
        switch (h->op) {
            case C_PIPE: { const c_pipe *x = c; if (!x->compute) q->pipe = x->p; break; }
            case C_SETS: { const c_sets *x = c; if (!x->compute) bind_sets(q->set, x); break; }
            case C_PUSH: { const c_push *x = c; if (x->off + x->size <= 256) for (int st = 0; st < 2; st++) if (x->stages & (st == ST_VERT ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT)) memcpy(q->pc[st] + x->off, x->data, x->size); break; }
            case C_VB: { const c_vb *x = c; for (uint32_t i = 0; i < x->n; i++) { uint32_t k = x->first + i; q->vb[k] = x->b[i]; q->vbo[k] = x->o[i]; if (x->smask >> i & 1) { q->vbs[k] = x->s[i]; q->vb_smask |= 1u << k; } } break; }
            case C_EDS: {
                const c_eds *x = c;
                if (x->what == EDS_DTEST) { q->dtest = x->a != 0; q->have_dtest = 1; }
                else if (x->what == EDS_DWRITE) { q->dwrite = x->a != 0; q->have_dwrite = 1; }
                else if (x->what == EDS_PRIM) { q->dyn_prim = prim_of((VkPrimitiveTopology)x->a, &q->dyn_fan); q->have_prim = 1; }
                break;
            }
            case C_IB: { const c_ib *x = c; q->ib = x->b; q->ibo = x->o; q->it = x->t == VK_INDEX_TYPE_UINT32 ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16; q->isz = x->t == VK_INDEX_TYPE_UINT32 ? 4 : 2; break; }
            case C_EXEC: { const c_exec *x = c; clear_replayed_pushes(q->set); for (uint32_t i = 0; i < x->n && !*done; i++) if (x->cb[i]) { light_cast_ops(q, x->cb[i], stop, done, casc); clear_replayed_pushes(q->set); } break; }
            case C_DRAWI: case C_DRAW: {
                if (!light_world_draw(q)) break;
                VkPipeline p = q->pipe; if (light_nocast(p, h->op == C_DRAWI ? ((const c_drawi *)c)->count : ((const c_draw *)c)->count)) break;
                if (!p->pso_sh) {
                    if (!p->pd || p->sh_bad) break;
                    MTLRenderPipelineDescriptor *d = [p->pd copy]; NSError *err = nil; for (int i = 0; i < 8; i++) d.colorAttachments[i] = nil;
                    d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float; d.stencilAttachmentPixelFormat = MTLPixelFormatInvalid; d.rasterSampleCount = 1; d.alphaToCoverageEnabled = NO;
                    if (!p->cuts) d.fragmentFunction = nil;   // a solid shape: its colour shader would run for every texel of the map for nothing
                    p->pso_sh = [g_dev newRenderPipelineStateWithDescriptor:d error:&err];
                    if (!p->pso_sh) { p->sh_bad = 1; LOG("[vk] [RED] light: no shadow pipeline for %s: %s", p->keys, err.localizedDescription.UTF8String); break; }
                }
                int fan; MTLPrimitiveType prim = draw_prim(q, &fan); float keep_m[16]; memcpy(keep_m, q->pc[ST_VERT] + 48, 64);
                if (!light_same_view(keep_m)) break;
                [q->re setRenderPipelineState:p->pso_sh]; memcpy(q->pc[ST_VERT] + 48, g_lf.rows[casc], 64);
                bind_res(q, p, p->vs, ST_VERT); bind_push(q, p, p->vs, ST_VERT); int ok = bind_args(q, p, p->vs, ST_VERT);
                memcpy(q->pc[ST_VERT] + 48, keep_m, 64); if (ok && p->cuts) { bind_res(q, p, p->fs, ST_FRAG); bind_push(q, p, p->fs, ST_FRAG); ok = bind_args(q, p, p->fs, ST_FRAG); }
                for (uint32_t i = 0; ok && i < 14; i++) if (p->vb_mask >> i & 1) {
                    VkBuffer b = q->vb[i]; if (!b || !b->mem) { ok = 0; break; }
                    if (p->eds & EDS_STRIDE) [q->re setVertexBuffer:mem_buf(b->mem) offset:b->off + q->vbo[i] attributeStride:(q->vb_smask >> i & 1) ? (NSUInteger)q->vbs[i] : p->vb_stride[i] atIndex:p->vb_slot[i]];
                    else [q->re setVertexBuffer:mem_buf(b->mem) offset:b->off + q->vbo[i] atIndex:p->vb_slot[i]];
                }
                if (!ok) break;
                if (h->op == C_DRAW) { const c_draw *x = c; if (x->count && x->inst) [q->re drawPrimitives:prim vertexStart:x->first vertexCount:x->count instanceCount:x->inst baseInstance:x->first_inst]; }
                else { const c_drawi *x = c; if (x->count && x->inst && q->ib && q->ib->mem) [q->re drawIndexedPrimitives:prim indexCount:x->count indexType:q->it indexBuffer:mem_buf(q->ib->mem) indexBufferOffset:q->ib->off + q->ibo + (VkDeviceSize)x->first * q->isz instanceCount:x->inst baseVertex:x->voff baseInstance:x->first_inst]; }
                break;
            }
        }
    }
}
static int light_waiting(void) { return g_lf.open && !g_lf.lit && g_lf.frame == g_frames; }   // the world is being drawn, and has no shadows yet
static int light_map(void) {
    if (g_lf.map) return 1;
    MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:LIGHT_MAP height:LIGHT_MAP mipmapped:NO];
    t.textureType = MTLTextureType2DArray; t.arrayLength = LIGHT_CASC; t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; t.storageMode = MTLStorageModePrivate; g_lf.map = [g_dev newTextureWithDescriptor:t];
    return g_lf.map != nil;
}
// Adds a command buffer's casters to the frame's shadow map; no encoder is open. stop: the command the replay is at (NULL: all of it)
static void light_cast(rs_t *s, VkCommandBuffer cb, const chdr *stop) {
    if (!light_waiting() || !g_lf.have_light || (g_li.shadow <= 0 && g_li.sun <= 0)) return;
    if (!light_map()) return;
    static id<MTLDepthStencilState> dss; if (!dss) { MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new]; dd.depthCompareFunction = MTLCompareFunctionLessEqual; dd.depthWriteEnabled = YES; dss = [g_dev newDepthStencilStateWithDescriptor:dd]; }
    for (int c = 0; c < LIGHT_CASC; c++) {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor]; d.depthAttachment.texture = g_lf.map; d.depthAttachment.slice = c; d.depthAttachment.clearDepth = 1;
        d.depthAttachment.loadAction = g_lf.mapped ? MTLLoadActionLoad : MTLLoadActionClear; d.depthAttachment.storeAction = MTLStoreActionStore;
        rs_t *q = calloc(1, sizeof *q); if (!q) return;
        q->cb = s->cb; q->sq = s->sq; q->enc_id = ++g_enc_id; q->re = [s->cb renderCommandEncoderWithDescriptor:d]; q->re.label = @"light: shadow map";
        [q->re setDepthStencilState:dss]; [q->re setCullMode:MTLCullModeNone]; [q->re setDepthClipMode:MTLDepthClipModeClamp]; [q->re setDepthBias:1 slopeScale:1.0 clamp:3 / g_lf.span[c]];   // at most 3 units: more detaches a small caster's shadow
        int done = 0; light_cast_ops(q, cb, stop, &done, c);
        [q->re endEncoding]; q->re = nil; q->cb = nil; free(q);
    }
    g_lf.mapped = 1;
}
// The light's block for added steps: `watch <name> light block`. Everything is in the camera's space: x right, y up, the view along -z
typedef struct {
    float map[LIGHT_CASC][16];   // rows: a position's place in each layer of `light map`: x and y from 0 to 1, z the depth to compare with (lit where it is not beyond what the map holds)
    float sun[4];                // the way sunlight travels, and DM_VK_LIGHT's shadow=
    float size[4];               // both layers' widths, then their depths, in the game's units
    float proj[16];              // the world's projection, rows: with a depth watch cropped to its draw, d = z of proj * position / w
    float view[4];               // the world's part of its target in pixels: x, y, width, height
    float depth[4];              // its depth range in the game's own depth buffer: near end, far end (a depth watch with `crop` has that taken out already), 0, 0
} light_block;
_Static_assert(sizeof(light_block) == NST_LIGHT, "the size a watch of the light copies");
static void light_tell(void) {
    if (!g_lf.mapped || !vst_on()) return;
    light_block b = {.sun = {-g_lf.sun[0], -g_lf.sun[1], -g_lf.sun[2], g_li.shadow}, .size = {g_lf.size[0], g_lf.size[1], g_lf.span[0], g_lf.span[1]}, .view = {(float)g_lf.vp.originX, (float)g_lf.vp.originY, (float)g_lf.vp.width, (float)g_lf.vp.height}, .depth = {(float)g_lf.vp.znear, (float)g_lf.vp.zfar}};
    memcpy(b.map, g_lf.rows, sizeof b.map); memcpy(b.proj, g_lf.proj, sizeof b.proj); for (int c = 0; c < LIGHT_CASC; c++) for (int i = 0; i < 8; i++) b.map[c][i] = b.map[c][i] * 0.5f + (i % 4 == 3 ? 0.5f : 0);
    for (int i = 0; i < g_nst_nw; i++) {
        nst_watch *w = &g_nst_w[i]; if (!w->t.light) continue;
        if (w->cb) memcpy(w->bytes, &b, sizeof b); else { w->tex = g_lf.map; w->t.view = (VkRect2D){{0, 0}, {LIGHT_MAP, LIGHT_MAP}}; w->t.zf = 1; }
        w->frame = nst_frame(); w->seq = ++g_nst_seq;
    }
}
static void light_apply(rs_t *s) {   // no encoder is open
    g_lf.lit = 1; id<MTLTexture> depth = nst_flat(g_lf.depth, nst_frame()); if (!light_map()) return;
    static id<MTLRenderPipelineState> pm, pa, pd; static MTLPixelFormat pf;
    if (!pm || pf != g_lf.color.pixelFormat) { pf = g_lf.color.pixelFormat; pd = light_pso(@"li_apply", pf, 0); pm = light_pso(@"li_mask", MTLPixelFormatRGBA8Unorm, 0); pa = light_pso(@"li_apply", pf, 1); }
    if (!pm || !pa) return;
    NSUInteger w = g_lf.color.width, h = g_lf.color.height, k1 = g_li.half > 0 || (g_li.half < 0 && g_lf.vp.height > 1500) ? 2 : 1, mw = w / k1, mh = h / k1;   // above 1440p the mask is worked out at half size
    if (!g_lf.mask || g_lf.mask.width != mw || g_lf.mask.height != mh) {
        MTLTextureDescriptor *t = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:mw height:mh mipmapped:NO];
        t.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; t.storageMode = MTLStorageModePrivate; g_lf.mask = [g_dev newTextureWithDescriptor:t]; if (!g_lf.mask) return;
    }
    light_u u; memcpy(u.p, g_lf.proj, 64); memcpy(u.s, g_lf.rows, sizeof u.s);
    float vp[4] = {g_lf.vp.originX, g_lf.vp.originY, g_lf.vp.width, g_lf.vp.height}, zr[4] = {g_lf.vp.znear, g_lf.vp.zfar, w, h}, sun[4] = {g_lf.sun[0], g_lf.sun[1], g_lf.sun[2], g_lf.mapped && g_li.shadow > 0},
          k[4] = {g_li.shadow, g_li.ao, g_li.radius, g_li.soft}, k2[4] = {k1, g_li.sun, 0, g_li.dbg}, cw[4] = {g_lf.size[0], g_lf.size[1], g_lf.span[0], g_lf.span[1]};
    memcpy(u.vp, vp, 16); memcpy(u.zr, zr, 16); memcpy(u.sun, sun, 16); memcpy(u.k, k, 16); memcpy(u.k2, k2, 16); memcpy(u.c, cw, 16);
    for (int i = 0; i < 2; i++) {
        MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor]; d.colorAttachments[0].texture = i ? g_lf.color : g_lf.mask;
        d.colorAttachments[0].loadAction = i ? MTLLoadActionLoad : MTLLoadActionDontCare; d.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> e = [s->cb renderCommandEncoderWithDescriptor:d]; e.label = i ? @"light: apply" : @"light: mask";
        [e setRenderPipelineState:i ? (g_li.dbg > 0 ? pd : pa) : pm]; [e setFragmentTexture:depth atIndex:0]; [e setFragmentTexture:i ? g_lf.mask : g_lf.map atIndex:1]; [e setFragmentBytes:&u length:sizeof u atIndex:0];
        [e setScissorRect:metal_scissor((VkRect2D){{(int32_t)(vp[0] / (i ? 1 : k1)), (int32_t)(vp[1] / (i ? 1 : k1))}, {(uint32_t)(vp[2] / (i ? 1 : k1)), (uint32_t)(vp[3] / (i ? 1 : k1))}}, (uint32_t)(i ? w : mw), (uint32_t)(i ? h : mh))];   // the rest of the target is not the picture
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [e endEncoding];
    }
    VPD("N %llu sun shadows (DM_VK_LIGHT)", (unsigned long long)g_n_pass); light_tell();
}
// ---------- The replay's hooks ----------
static void light_now(rs_t *s) {   // the world's shadows go into the picture here: with the casters of the submits before, and this one's up to the command the replay is at
    end_blit(s); end_comp(s); light_cast(s, s->top, s->cmd); light_apply(s);
}
static void light_pass(rs_t *s, int depth) {   // before a render pass begins
    if (!light_on() || depth || !light_waiting()) return;
    if (s->held) finish_rp(s);   // a pass without depth does not go on in the world's encoder
    if (!s->re && !s->cut) light_now(s);
}
static int light_draw(rs_t *s) { if (!light_on()) return 0; light_seen(s); return light_blob(s); }                              // before a draw. 1: it is left out
static void light_pass_end(rs_t *s) { if (light_on() && light_waiting() && s->rpd && s->rpd.depthAttachment.texture == g_lf.depth) s->st_d = keep(s->st_d); }   // the game may let its depth go here: the light still reads it
static void light_submit_end(rs_t *s, VkCommandBuffer cb) { if (light_on() && light_waiting()) light_cast(s, cb, NULL); }        // this submit's casters, while its buffers are the game's
static int light_same(id<MTLTexture> a, id<MTLTexture> b) { while (a.parentTexture) a = a.parentTexture; while (b.parentTexture) b = b.parentTexture; return a && a == b; }
// Before a step runs; the game's pass has ended for it. at: the target of the draw it runs behind, or NULL
static void nst_light(const nst_step *st, uint64_t f, const nst_watch *at) {
    if (!light_on() || !light_waiting()) return;
    id<MTLTexture> target = at ? at->tex : g_vst->rpd.colorAttachments[0].texture; int need = 0;
    for (int i = -1; !need && i < st->nin; i++) {   // -1: what it draws onto
        if (i < 0 ? !st->draw : st->in[i].kind == 1 || st->in[i].kind == 2) continue;
        const char *n = i < 0 ? st->onto : st->in[i].name; if (i < 0 ? !strcmp(n, "target") : st->in[i].kind == 3) { need = light_same(target, g_lf.color); continue; }
        const nst_watch *w = nst_seen(n, f); need = w && !w->cb && light_same(w->tex, g_lf.color);
        for (int k = 0; !need && k < g_nst_nw; k++) need = g_nst_w[k].t.light && !strcmp(g_nst_w[k].name, n);
    }
    if (need) { nst_close(); light_now(g_vst); g_vst_epoch++; }
}
