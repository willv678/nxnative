// Added steps (DM_NVN_STEPS) in a Vulkan game's frame, and the pass dump that finds their places (DM_NVN_PASSDUMP). Included by hle_vk.m.
// What added steps are, the file's format and what runs when: ../nvn/nvn_steps_core.inc. The same switches and the same file as for an NVN game, with these differences:
//
//   <fs key>   the fragment shader's module: the first 16 hex digits of the SHA-256 of its SPIR-V, as in vk_shaders.tsv and DM_VK_CAPTURE's file names. It is the same in every run and on every
//              machine as long as the game ships (or makes) the same SPIR-V. The pass dump names it at every draw (`fs`).
//   <reg>      <set>.<binding> as the shader declares it, or <set>.<binding>.<element> of an array; for a block also `push`, the push constants (each stage has its own: `cbv` for the vertex shader's).
//   crop       at the end of a `watch ... tex` or `watch ... depth` line, and as a line of its own for `target`:   crop draw|<watch>
//              only the part inside the viewport of the watched draw, or of the draw another watch saw: a game that draws its world into a corner of a larger buffer (Hagi's GameCube games) looks to the
//              steps like one whose picture fills its buffer. Depth is then also counted from the viewport's own depth range (minDepth 1, maxDepth 0 turns it round), so 0 to 1 is what the projection
//              matrix gave. A step reads a copy; a draw goes onto the game's texture, only inside that part, which has to start at the top left corner.
//
//   light      watch <name> light map     the shadow map DM_VK_LIGHT (vk_light.h) draws from the sun: a depth2d_array of two layers, the near one finer
//              watch <name> light block   256 bytes: a position's place in each layer, the sun's direction, the camera (vk_light.h, light_block)
//              Both are there from where the light goes into the picture, in a frame that has one. Without DM_VK_LIGHT, or in a menu, they are not seen, and a step that reads them is left out.
//
// `after` runs before the next draw or where the render pass of its draw ends, whichever comes first: what a copy or a resolve takes from the target then has the step in it.
// The game's render pass is ended for a place's steps and goes on with its attachments loaded (end_rp, resume_rp), dynamic rendering alike. A target of several samples is drawn to in all of them;
// a step reads it, and a depth buffer of several samples, resolved (depth: sample 0). Images have no layouts here and Metal orders the passes by the textures they use, so no barrier is needed.
// Blocks are read by the CPU at submit: a block the GPU writes in the same submission (vkCmdUpdateBuffer, vkCmdCopyBuffer) is seen as it was before.
typedef struct { char crop[24]; VkRect2D view; float zn, zf; int light; } nst_more;   // the watched draw's viewport, in its target's pixels, and its depth range; light: 1 the light's map, 2 its block
#define NST_TABLE id
#define NST_DRAWN VkPipeline
#define NST_LOG(...) LOG("[vk] " __VA_ARGS__)
#define NST_RED(k, ...) RED1(__VA_ARGS__)
#define NST_NOTE(fmt, ...) VPD("N %llu " fmt, (unsigned long long)g_n_pass, __VA_ARGS__)
#define NST_CROP g_vst_crop
#define NST_LIGHT 256               // bytes of vk_light.h's light_block
static char g_vst_crop[24];        // the part of `target`
static rs_t *g_vst;                // the replay whose draw is looked at (under g_qmu)
static uint64_t g_frames;
static uint64_t nst_frame(void) { return g_frames + 1; }

// ---------- The pass dump ----------
// DM_NVN_PASSDUMP=<f>, <f1>-<f2> or every:<n>, and DM_CTL's `passdump <n>`: per render pass a P line with its attachments; in it a D line for the first draw of each pipeline, with its shaders, state
// and viewport; below it what each of its shaders reads, by the slot a watch names. Push constants are printed as rows of four numbers, and a block that holds a perspective projection matrix is said
// to, with the byte it starts at. DM_NVN_CBDUMP=<dir> also saves every block shown.
static _Atomic long g_vpd_a = -2, g_vpd_b; static long g_vpd_every;
static int vpd_on(void) {
    if (__builtin_expect(g_vpd_a == -1, 1)) return 0;
    if (g_vpd_a == -2) {
        const char *e = getenv("DM_NVN_PASSDUMP"), *d = e ? strchr(e, '-') : NULL;
        if (e && !strncmp(e, "every:", 6)) { g_vpd_every = atol(e + 6); g_vpd_a = g_vpd_every > 0 ? -3 : -1; }
        else { g_vpd_b = d ? atol(d + 1) : e ? atol(e) : -1; g_vpd_a = e ? atol(e) : -1; }
    }
    long f = (long)nst_frame(), a = g_vpd_a;
    return a == -3 ? f % g_vpd_every == 0 : a >= 0 && f >= a && f <= g_vpd_b;
}
#define VPD(...) do { if (vpd_on()) { flockfile(stderr); fprintf(stderr, "[pass] F%llu ", (unsigned long long)nst_frame()); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); funlockfile(stderr); } } while (0)
static void vpd_frame(void) {   // a frame ends: whether DM_CTL has asked for the next ones
    long n = atomic_exchange(&g_passdump_ask, 0); if (n > 0) { g_vpd_b = (long)nst_frame() + n - 1; g_vpd_a = (long)nst_frame(); }
}
static const fmt_t *vst_fmt(MTLPixelFormat pf) {
    for (size_t i = 0; i < sizeof g_fmts / sizeof *g_fmts; i++) if (g_fmts[i].pf == pf) return &g_fmts[i];
    for (size_t i = 0; i < sizeof g_fmts_ext / sizeof *g_fmts_ext; i++) if (g_fmts_ext[i].pf == pf) return &g_fmts_ext[i];
    return NULL;
}
static const char *vpd_tex(char *b, size_t n, id<MTLTexture> t) {
    id<MTLTexture> r = t; while (r.parentTexture) r = r.parentTexture; const fmt_t *f = vst_fmt(t.pixelFormat);
    static const char *const kind[] = {"colour", "integer", "depth", "depth+stencil", "stencil", "compressed"};
    snprintf(b, n, "%p %lux%lu%s%s VkFormat %d (%s), %lu samples", (__bridge void *)r, (unsigned long)t.width, (unsigned long)t.height, t.arrayLength > 1 ? " array" : "", t.textureType == MTLTextureTypeCube ? " cube" : "",
             f ? (int)f->vk : -1, f ? kind[f->kind] : "?", (unsigned long)t.sampleCount);
    return b;
}
static void vpd_pass(rs_t *s) {
    if (!vpd_on() || !s->rpd) return;
    char l[1600]; int k = snprintf(l, sizeof l, "P %llu %ux%u", (unsigned long long)g_n_pass, s->rt_w, s->rt_h); char b[200];
    for (int i = 0; i < 9; i++) {
        MTLRenderPassAttachmentDescriptor *a = i < 8 ? (MTLRenderPassAttachmentDescriptor *)s->rpd.colorAttachments[i] : s->rpd.depthAttachment; if (!a.texture || k > 1300) continue;
        MTLStoreAction st = i < 8 ? s->st_col[i] : s->st_d; char n[16]; if (i < 8) snprintf(n, sizeof n, "colour%d", i); else strlcpy(n, "depth", sizeof n);
        k += snprintf(l + k, sizeof l - (size_t)k, " | %s %s%s%s%s", n, vpd_tex(b, sizeof b, a.texture), a.loadAction == MTLLoadActionClear ? ", cleared" : "", st == MTLStoreActionDontCare || st == MTLStoreActionMultisampleResolve ? ", not kept" : "",
                      a.resolveTexture ? ", resolved" : "");
    }
    VPD("%s", l);
}
// Four rows from m on that are a perspective projection: 1 as rows, 2 lying the other way round (its columns are the rows), else 0
static int proj_like(const float *m) {
    for (int across = 0; across < 2; across++) {
#define E(r, c) (across ? m[4 * (c) + (r)] : m[4 * (r) + (c)])
        int ok = fabsf(fabsf(E(3, 2)) - 1) < 1e-4f; for (int i = 0; ok && i < 16; i++) ok = isfinite(m[i]);
        ok = ok && E(3, 0) == 0 && E(3, 1) == 0 && E(3, 3) == 0 && E(0, 1) == 0 && E(0, 3) == 0 && E(1, 0) == 0 && E(1, 3) == 0 && E(2, 0) == 0 && E(2, 1) == 0;
        ok = ok && fabsf(E(0, 0)) > 0.05f && fabsf(E(1, 1)) > 0.05f && fabsf(E(0, 0)) < 100 && fabsf(E(1, 1)) < 100 && E(2, 3) != 0;
#undef E
        if (ok) return across + 1;
    }
    return 0;
}
static void vpd_block(const char *stage, const char *slot, const char *key, const uint8_t *p, size_t n, int rows) {
    VPD("  %s cb %s, %zu bytes", stage, slot, n);
    for (size_t o = 0; o + 64 <= n && o < 4096; o += 16) {
        float m[16]; memcpy(m, p + o, sizeof m); int k = proj_like(m); if (!k) continue;
        VPD("  %s cb %s: a perspective projection from byte %zu%s", stage, slot, o, k == 2 ? ", lying the other way round (its columns are the block's rows)" : "");
    }
    for (size_t o = 0; rows && o + 16 <= n; o += 16) { float m[4]; memcpy(m, p + o, sizeof m); VPD("  %s cb %s +%zu: %g %g %g %g", stage, slot, o, m[0], m[1], m[2], m[3]); }
    const char *d = getenv("DM_NVN_CBDUMP"); if (!d || !*d) return;
    char f[1200]; snprintf(f, sizeof f, "%s/F%llu_p%llu_%s_%s_cb%s.bin", d, (unsigned long long)nst_frame(), (unsigned long long)g_n_pass, stage, key, slot); FILE *o = fopen(f, "wb"); if (o) { fwrite(p, 1, n, o); fclose(o); }
}

// ---------- What a draw has bound ----------
enum { VST_PUSH = 1 << 24 };
static int nst_slot(const char *s, int cb) {   // <set>.<binding>[.<element>] or push → set << 16 | binding << 8 | element
    if (cb && !strcmp(s, "push")) return VST_PUSH;
    unsigned v[3] = {0}; int n = 0; for (const char *c = s; n < 3; c++) { char *e; if (*c < '0' || *c > '9') return -1; unsigned long x = strtoul(c, &e, 10); if (x > (n == 0 ? 7u : n == 1 ? 127u : 255u)) return -1; v[n++] = (unsigned)x; if (!*e) break; if (*e != '.' || n == 3) return -1; c = e; }
    return n < 2 ? -1 : (int)(v[0] << 16 | v[1] << 8 | v[2]);
}
static const desc_t *vst_desc(rs_t *s, VkPipeline p, uint32_t set, uint32_t binding, uint32_t elem, VkDeviceSize *off) {
    VkDescriptorSet ds = shader_set(s->set, p, set); if (!ds) return NULL;
    const VkDescriptorSetLayout L = ds->L; int bi = binding < 128 ? L->idx[binding] : -1; if (bi < 0 || elem >= L->b[bi].count) return NULL;
    const lbind *lb = &L->b[bi]; const desc_t *e = &ds->d[lb->base + elem];
    *off = e->off + (lb->dyn >= 0 && (uint32_t)lb->dyn + elem < 16 ? s->set[set].dyn[(uint32_t)lb->dyn + elem] : 0); return e;
}
static size_t vst_len(const desc_t *e, VkDeviceSize off) {   // the bytes a shader may read there
    if (!e->buf || off >= e->buf.length) return 0;
    VkDeviceSize n = e->buf.length - off; return (size_t)(e->len && e->len < n ? e->len : n);
}
static MTLViewport vst_viewport(rs_t *s, VkPipeline p) {
    MTLViewport v = p->vp ? p->vp[0] : s->have_vp & 1 ? vp_of(&s->vp[0]) : (MTLViewport){0, 0, s->rt_w, s->rt_h, 0, 1};
    if (v.height < 0) { v.originY += v.height; v.height = -v.height; }
    return v;
}
static void vst_view(nst_more *m) {
    MTLViewport v = vst_viewport(g_vst, g_vst->pipe); double x0 = MAX(round(v.originX), 0), y0 = MAX(round(v.originY), 0), x1 = MIN(round(v.originX + v.width), g_vst->rt_w), y1 = MIN(round(v.originY + v.height), g_vst->rt_h);
    m->view = (VkRect2D){{(int32_t)x0, (int32_t)y0}, {x1 > x0 ? (uint32_t)(x1 - x0) : 0, y1 > y0 ? (uint32_t)(y1 - y0) : 0}}; m->zn = (float)v.znear; m->zf = (float)v.zfar;
}
static void vpd_draw(rs_t *s, uint32_t count, uint32_t inst) {
    static uint64_t pass, frame; static VkPipeline seen[256]; static int n; VkPipeline p = s->pipe; if (!p || !vpd_on() || (!s->re && !s->cut)) return;
    if (pass != g_n_pass || frame != g_frames) { pass = g_n_pass; frame = g_frames; n = 0; }
    for (int i = 0; i < n; i++) if (seen[i] == p) return;
    if (n < 256) seen[n++] = p;
    MTLViewport v = vst_viewport(s, p);
    VPD("D %llu fs %s vs %s, %u vertices x%u, depth test %d write %d, %s, viewport %g,%g %gx%g depth %g..%g%s", (unsigned long long)g_n_pass, p->fkey[0] ? p->fkey : "none", p->vkey[0] ? p->vkey : "none", count, inst, p->dtest, p->dwrite,
        p->blend_on ? "blended" : "opaque", v.originX, v.originY, v.width, v.height, v.znear, v.zfar, p->pso ? "" : ", NOT DRAWN: its pipeline was not built");
    for (int st = 0; st < 2; st++) {
        const shinfo *si = st ? p->fs : p->vs; const char *stage = st ? "fs" : "vs", *key = st ? p->fkey : p->vkey; if (!si) continue;
        for (int i = 0; i < si->nres; i++) {
            const shres *r = &si->res[i]; char slot[32], b[200]; VkDeviceSize off;
            if (r->kind == 'p') { vpd_block(stage, "push", key, s->pc[st ? ST_FRAG : ST_VERT], umin(p->pc_size, 256), 1); continue; }
            if (!r->kind || !strchr("ubtcUBT", r->kind)) continue;
            for (uint32_t k = 0; k < r->count; k++) {
                const desc_t *e = vst_desc(s, p, r->set, r->binding, k, &off); if (!e) break;
                if (k) snprintf(slot, sizeof slot, "%u.%u.%u", r->set, r->binding, k); else snprintf(slot, sizeof slot, "%u.%u", r->set, r->binding);
                if (strchr("ubUB", r->kind)) { size_t len = vst_len(e, off); if (len) vpd_block(stage, slot, key, (const uint8_t *)e->buf.contents + off, len, 0); }
                else if (e->tex) VPD("  %s tex %s %s", stage, slot, vpd_tex(b, sizeof b, e->tex));
            }
        }
    }
}

// ---------- The backend of nvn_steps_core.inc ----------
static int nst_home(char *d, size_t n) { const char *m = getenv("DM_MSL_DIR"); if (m) strlcpy(d, m, n); return m != NULL; }
static id<MTLLibrary> nst_lib(NSString *src, NSError **e) { return [g_dev newLibraryWithSource:src options:nil error:e]; }
static id<MTLComputePipelineState> nst_cps(id<MTLFunction> fn, NSError **e) { return [g_dev newComputePipelineStateWithFunction:fn error:e]; }
static id<MTLRenderPipelineState> nst_pso(MTLRenderPipelineDescriptor *d, NSError **e) { return [g_dev newRenderPipelineStateWithDescriptor:d error:e]; }
static int nst_table(__strong id *t, NSError **e) { (void)t; (void)e; return 1; }   // bindings go straight to the encoder
static void nst_table_drop(id t) { (void)t; }
static void nst_drop(id o) { (void)o; }   // command buffers keep what they use alive
static void nst_drop_tex(id<MTLTexture> t) { (void)t; }
static void nst_made(id<MTLTexture> t) { t.label = @"added step"; }
static const char *nst_key_of(VkPipeline p) { return p->fkey; }
static int nst_reads(VkPipeline p, const void *watch);
static int nst_width(void) { return (int)g_vst->rpd.colorAttachments[0].texture.width; }
#include "../nvn/nvn_steps_core.inc"

// Whether the draw's shaders read what a watch names. A variant of the shader may not: what is bound there is then another pass's
static int nst_reads(VkPipeline p, const void *watch) {
    const nst_watch *w = watch; const shinfo *si = w->vs ? p->vs : p->fs; if (w->ds) return 1;
    for (int i = 0; si && i < si->nres; i++) {
        const shres *r = &si->res[i]; if (r->kind == 'p' && w->cb && w->reg == VST_PUSH) return w->off + w->len <= p->pc_size;
        if (r->kind && strchr(w->cb ? "ubUB" : "tcT", r->kind) && w->reg != VST_PUSH && r->set == w->reg >> 16 && r->binding == (w->reg >> 8 & 255) && r->count > (w->reg & 255)) return 1;
    }
    return 0;
}
static int vst_plain(id<MTLTexture> t) { return t && (t.textureType == MTLTextureType2D || t.textureType == MTLTextureType2DArray || t.textureType == MTLTextureType2DMultisample); }
static void nst_forget(nst_watch *w) { (void)w; }
static int nst_take(nst_watch *w) {
    rs_t *s = g_vst; VkPipeline p = s->pipe; VkDeviceSize off;
    if (w->cb) {
        if (w->reg == VST_PUSH) { memcpy(w->bytes, s->pc[w->vs ? ST_VERT : ST_FRAG] + w->off, w->len); return 1; }
        const desc_t *e = vst_desc(s, p, (uint32_t)w->reg >> 16, w->reg >> 8 & 255, w->reg & 255, &off); if (!e || vst_len(e, off) < (size_t)w->off + w->len) return 0;
        memcpy(w->bytes, (const uint8_t *)e->buf.contents + off + w->off, w->len); return 1;
    }
    id<MTLTexture> t;
    if (w->ds) t = s->rpd.depthAttachment.texture;
    else { const desc_t *e = vst_desc(s, p, (uint32_t)w->reg >> 16, w->reg >> 8 & 255, w->reg & 255, &off); t = e ? e->tex : nil; }
    if (!vst_plain(t) || !(t.usage & MTLTextureUsageShaderRead)) return 0;
    vst_view(&w->t); w->tex = t; return 1;
}
static void nst_target(nst_watch *w) {
    id<MTLTexture> t = g_vst->rpd.colorAttachments[0].texture; if (!t) return;
    if (vst_plain(t) && g_vst->rt_layers <= 1) { vst_view(&w->t); w->tex = t; }
    else { static int told; if (!told++) NST_LOG("added steps: the draw's target is of type %lu with %u layers drawn to: not used", (unsigned long)t.textureType, g_vst->rt_layers); }
}
// The part of a watch's texture the file asks for. 0: it is not known in this frame. *r covers all of the texture when nothing is asked
static int vst_part(nst_watch *w, uint64_t f, int target, VkRect2D *r, float z[2]) {
    const char *c = target ? g_vst_crop : w->t.crop; const nst_watch *o = w; id<MTLTexture> t = w->tex; z[0] = 0; z[1] = 1;
    *r = (VkRect2D){{0, 0}, {(uint32_t)t.width, (uint32_t)t.height}}; if (!*c) return 1;
    if (strcmp(c, "draw") && !(o = nst_seen(c, f))) return 0;
    VkRect2D v = o->t.view; uint32_t x = (uint32_t)v.offset.x, y = (uint32_t)v.offset.y; if (x >= t.width || y >= t.height) return 0;
    *r = (VkRect2D){v.offset, {umin(v.extent.width, (uint32_t)t.width - x), umin(v.extent.height, (uint32_t)t.height - y)}}; z[0] = o->t.zn; z[1] = o->t.zf;
    return r->extent.width && r->extent.height;
}
static struct { __strong id<MTLRenderCommandEncoder> re; __strong id<MTLComputeCommandEncoder> ce; __strong id<MTLTexture> d; } g_vst_open;
static uint64_t g_vst_epoch;   // goes up when a texture may have changed since the last step: a new place, a draw of a step
static void nst_close(void) { if (g_vst_open.re) [g_vst_open.re endEncoding]; if (g_vst_open.ce) [g_vst_open.ce endEncoding]; g_vst_open.re = nil; g_vst_open.ce = nil; g_vst_open.d = nil; }
static void nst_cut(void) {
    rs_t *s = g_vst; if (s->re) { end_rp(s, 0); s->cut = 1; }
    end_blit(s); end_comp(s); g_vst_epoch++;
}
// Copies the steps read in place of the game's textures: one sample of several, the part inside a viewport. Made again when the texture may have changed; the texture of the copy is kept while it is used
typedef struct { __strong id<MTLTexture> src, copy; VkRect2D r; float z[2]; int kind; uint64_t epoch, frame; } vst_copy;
static vst_copy g_vst_c[16];
static vst_copy *vst_copy_of(id<MTLTexture> src, VkRect2D r, const float z[2], int kind, MTLPixelFormat pf, MTLTextureUsage use, uint64_t f, int *fresh) {   // *fresh: it holds what the source does now
    vst_copy *c = NULL, *old = &g_vst_c[0]; *fresh = 0;
    for (int i = 0; i < 16; i++) {
        vst_copy *q = &g_vst_c[i]; if (q->copy && q->frame + 60 < f) { *q = (vst_copy){0}; }
        if (q->frame < old->frame) old = q; if (q->src == src && q->kind == kind && !memcmp(&q->r, &r, sizeof r) && !memcmp(q->z, z, sizeof q->z)) c = q;
    }
    if (c) { *fresh = c->epoch == g_vst_epoch; c->epoch = g_vst_epoch; c->frame = f; return c; }
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:r.extent.width height:r.extent.height mipmapped:NO]; d.usage = MTLTextureUsageShaderRead | use; d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [g_dev newTextureWithDescriptor:d]; if (!t) { RED1("added steps: no %ux%u copy of format %lu", r.extent.width, r.extent.height, (unsigned long)pf); return NULL; }
    t.label = @"added step: copy"; *old = (vst_copy){.src = src, .copy = t, .r = r, .z = {z[0], z[1]}, .kind = kind, .epoch = g_vst_epoch, .frame = f}; return old;
}
static id<MTLTexture> vst_resolved(id<MTLTexture> t, uint64_t f) {
    const fmt_t *k = vst_fmt(t.pixelFormat); int depth = k && fmt_has_depth(k), fresh; static const float one[2] = {0, 1};
    if (!k || (!depth && k->kind != K_COLOR)) { RED1("added steps: a texture of %lu samples and format %lu cannot be resolved", (unsigned long)t.sampleCount, (unsigned long)t.pixelFormat); return nil; }
    vst_copy *c = vst_copy_of(t, (VkRect2D){{0, 0}, {(uint32_t)t.width, (uint32_t)t.height}}, one, 1, t.pixelFormat, MTLTextureUsageRenderTarget, f, &fresh); if (!c) return nil; if (fresh) return c->copy;
    nst_close(); MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor]; MTLRenderPassAttachmentDescriptor *a = depth ? (MTLRenderPassAttachmentDescriptor *)d.depthAttachment : d.colorAttachments[0];
    a.texture = t; a.loadAction = MTLLoadActionLoad; a.storeAction = MTLStoreActionStoreAndMultisampleResolve; a.resolveTexture = c->copy; if (depth) d.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
    id<MTLRenderCommandEncoder> e = [g_vst->cb renderCommandEncoderWithDescriptor:d]; e.label = @"added step: resolve"; [e endEncoding]; return c->copy;
}
static id<MTLTexture> nst_input_tex(nst_watch *w, uint64_t f, int target) {
    VkRect2D r; float z[2]; id<MTLTexture> t = w->tex; int fresh; const char *crop = target ? g_vst_crop : w->t.crop;
    if (!vst_part(w, f, target, &r, z)) { static int told; if (!told++) NST_LOG("added steps: %s is not read in frame %llu: the part `crop %s` was not seen, or lies outside it", target ? "target" : w->name, (unsigned long long)f, crop); return nil; }
    if (t.sampleCount > 1 && !(t = vst_resolved(t, f))) return nil;
    if (target || t.arrayLength == 1) t = nst_flat(t, f);
    if (!*crop || t.textureType != MTLTextureType2D) return t;
    int depth = w->ds; if (!depth && !r.offset.x && !r.offset.y && r.extent.width == t.width && r.extent.height == t.height) return t;
    static const float same[2] = {0, 1}; const fmt_t *k = vst_fmt(t.pixelFormat);
    if (!depth && k && k->kind == K_BLOCK) { RED1("added steps: a part of a compressed texture is not read"); return nil; }
    vst_copy *c = vst_copy_of(t, r, depth ? z : same, 2, depth ? MTLPixelFormatR32Float : t.pixelFormat, depth ? MTLTextureUsageShaderWrite : 0, f, &fresh); if (!c) return nil; if (fresh) return c->copy;
    nst_close();
    if (!depth) {
        id<MTLBlitCommandEncoder> b = [g_vst->cb blitCommandEncoder]; b.label = @"added step: part of a texture";
        [b copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake((NSUInteger)r.offset.x, (NSUInteger)r.offset.y, 0) sourceSize:MTLSizeMake(r.extent.width, r.extent.height, 1) toTexture:c->copy destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        [b endEncoding]; return c->copy;
    }
    static id<MTLComputePipelineState> ps; if (!ps) {
        NSError *e = nil; id<MTLLibrary> l = nst_lib(@"#include <metal_stdlib>\nusing namespace metal;\nstruct P { uint2 at; float2 z; };\n"
            "kernel void part(texture2d<float, access::write> o [[texture(0)]], texture2d<float, access::read> d [[texture(1)]], constant P& p [[buffer(0)]], uint2 q [[thread_position_in_grid]])\n"
            "{ if (any(q >= uint2(o.get_width(), o.get_height()))) return; float v = d.read(q + p.at).x, w = p.z.y - p.z.x; o.write(w == 0 ? v : (v - p.z.x) / w, q); }\n", &e);
        ps = l ? nst_cps([l newFunctionWithName:@"part"], &e) : nil; if (!ps) { RED1("added steps: no kernel for a part of a depth buffer: %s", e.localizedDescription.UTF8String); c->epoch = 0; return nil; }
    }
    struct { uint32_t at[2]; float z[2]; } p = {{(uint32_t)r.offset.x, (uint32_t)r.offset.y}, {z[0], z[1]}}; NSUInteger tw = ps.threadExecutionWidth, th = 8;
    id<MTLComputeCommandEncoder> e = [g_vst->cb computeCommandEncoder]; e.label = @"added step: part of the depth"; [e setComputePipelineState:ps]; [e setTexture:c->copy atIndex:0]; [e setTexture:t atIndex:1]; [e setBytes:&p length:sizeof p atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake((r.extent.width + tw - 1) / tw, (r.extent.height + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)]; [e endEncoding]; return c->copy;
}
static id<MTLTexture> nst_onto(nst_step *s, nst_watch *w, uint64_t f, MTLSize *size) {
    int target = !strcmp(s->onto, "target"); VkRect2D r; float z[2]; if (!vst_part(w, f, target, &r, z)) { nst_out(s, "the part to draw onto was not seen:", s->onto); return nil; }
    if (r.offset.x || r.offset.y) { nst_out(s, "the part to draw onto does not start at the corner:", s->onto); return nil; }
    id<MTLTexture> d = nst_flat(w->tex, f); const fmt_t *k = vst_fmt(d.pixelFormat); MTLTextureSwizzleChannels c = d.swizzle, plain = MTLTextureSwizzleChannelsDefault;
    if (d && memcmp(&c, &plain, sizeof c)) {   // a view that turns its channels round is for reading, and Metal draws to none: the same place without that
        id<MTLTexture> q = d; NSUInteger l = 0, a = 0; while (q.parentTexture) { l += q.parentRelativeLevel; a += q.parentRelativeSlice; q = q.parentTexture; }
        d = [q newTextureViewWithPixelFormat:d.pixelFormat textureType:d.textureType levels:NSMakeRange(l, 1) slices:NSMakeRange(a, 1)];
    }
    if (!d || !k || k->kind != K_COLOR || !(d.usage & MTLTextureUsageRenderTarget)) { RED1("added step %s: its target (format %lu, usage %#lx) cannot be drawn to", s->name, (unsigned long)w->tex.pixelFormat, (unsigned long)d.usage); s->bad = 1; return nil; }
    *size = MTLSizeMake(r.extent.width, r.extent.height, 1); return d;
}
static int nst_encode(nst_step *s, nst_job *j, id<MTLTexture> d, const nst_watch *onto, id<MTLRenderPipelineState> rps) {
    (void)onto; size_t len = 256; for (int i = 0; i < j->nb; i++) len += (j->cb[i]->len + 255) & ~255u;
    NSUInteger po; id<MTLBuffer> pb = vk_arena_alloc(g_vst->sq->v, len, &po); if (!pb) return 0;
    uint8_t *p = (uint8_t *)pb.contents + po; memcpy(p, &j->q, sizeof j->q); size_t at[NST_IN + 1] = {0}, o = 256; for (int i = 0; i < j->nb; i++) { memcpy(p + o, j->cb[i]->bytes, j->cb[i]->len); at[i + 1] = o; o += (j->cb[i]->len + 255) & ~255u; }
    if (s->draw) {
        if (g_vst_open.d != d || !g_vst_open.re) {
            nst_close(); MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor]; MTLRenderPassColorAttachmentDescriptor *a = rp.colorAttachments[0]; a.texture = d; a.loadAction = MTLLoadActionLoad; a.storeAction = MTLStoreActionStore;
            g_vst_open.re = [g_vst->cb renderCommandEncoderWithDescriptor:rp]; if (!g_vst_open.re) return 0; g_vst_open.re.label = @"added step"; g_vst_open.d = d;
        }
        id<MTLRenderCommandEncoder> e = g_vst_open.re; NSUInteger w = (NSUInteger)j->q.out_size[0], h = (NSUInteger)j->q.out_size[1]; [e setViewport:(MTLViewport){0, 0, w, h, 0, 1}]; [e setScissorRect:(MTLScissorRect){0, 0, w, h}];
        for (int i = 0; i <= j->nb; i++) [e setFragmentBuffer:pb offset:po + at[i] atIndex:(NSUInteger)i];
        for (int i = 0; i < j->nt; i++) [e setFragmentTexture:j->tx[i] atIndex:(NSUInteger)i];
        [e setRenderPipelineState:rps]; [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; g_vst_epoch++;
    } else {
        if (!g_vst_open.ce) { nst_close(); g_vst_open.ce = [g_vst->cb computeCommandEncoder]; if (!g_vst_open.ce) return 0; g_vst_open.ce.label = @"added step"; }   // steps in a row share an encoder, which runs them in order
        id<MTLComputeCommandEncoder> e = g_vst_open.ce; NSUInteger tw = s->cps.threadExecutionWidth ?: 1, th = s->cps.maxTotalThreadsPerThreadgroup / tw ?: 1; if (th > 32) th = 32;
        for (int i = 0; i <= j->nb; i++) [e setBuffer:pb offset:po + at[i] atIndex:(NSUInteger)i];
        for (int i = 0; i < j->nt; i++) [e setTexture:j->tx[i] atIndex:(NSUInteger)i + 1];
        [e setComputePipelineState:s->cps]; [e setTexture:d atIndex:0]; [e dispatchThreadgroups:MTLSizeMake((d.width + tw - 1) / tw, (d.height + th - 1) / th, 1) threadsPerThreadgroup:MTLSizeMake(tw, th, 1)];
    }
    return 1;
}
// ---------- The replay's hooks ----------
static inline int vst_on(void) { return __builtin_expect(g_nst_on, 0) && (g_nst_on > 0 || nst_init()); }
static void vst_draw(rs_t *s, uint32_t count, uint32_t inst) {   // before a draw is replayed
    vpd_draw(s, count, inst);
    if (!vst_on() || !count || !inst || !s->rpd || (!s->re && !s->cut) || !s->pipe || !s->pipe->pso) return;
    g_vst = s; nst_draw(s->pipe); g_vst = NULL;   // the pass goes on at the draw (pre_draw)
}
static void vst_pass_end(rs_t *s) {   // before a render pass ends
    if (!vst_on() || !s->rpd) return;
    g_vst = s; int ran = nst_late(nst_frame()); g_vst = NULL;
    for (int i = 0; s->rpd.depthAttachment.texture && i < g_nst_nw; i++)   // a depth buffer a step may still read: the game would let it go here
        if (g_nst_w[i].ds && g_nst_w[i].frame == nst_frame() && g_nst_w[i].tex == s->rpd.depthAttachment.texture) s->st_d = keep(s->st_d);
    if (!ran || !s->cut) return;
    for (int i = 0; i < 8; i++) if (s->rpd.colorAttachments[i].resolveTexture) { resume_rp(s); return; }   // the pass's own resolve, now of what the steps have made
    if (s->rpd.depthAttachment.resolveTexture) resume_rp(s);
}
static uint32_t vst_splits(void) { return vst_on() ? 2 * NST_STEP : 0; }   // encoders the steps may add to a submit's passes, for its occlusion queries
