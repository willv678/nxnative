// DM_HALF_RES_AO through the host's own code (nvn_mtl.m with nvn_remix.inc, Metal 4 encoders, the argument tables), without a game: synthetic records as a game's command
// buffers give them, submitted as nvnQueueSubmitCommands does. A two-target pass that clears colour and depth (the scene depth's pass), then a one-target pass, which may read
// the occlusion: nxr_pass_open must compute it there (nxr_ao_run: four dispatches in the copy encoder), bind it in fragment texture slot 5, and not compute it again for a
// further pass while no depth was written; a new frame computes it again; another depth size makes the targets again; a frame with no scene depth gets the stand-in. The result is read back: a visibility with its key in
// every texel. DM_HALF_RES_AO_FS's rule (nxr_ao_draw) is checked on a program made here. Run with MTL_DEBUG_LAYER=1 (make check_t_remix_ao_host).
#import <Foundation/Foundation.h>
#define nvn_game_fps nvn_game_fps_mtl_default
#include "../nvn/nvn_mtl.m"
#undef nvn_game_fps
#define g_ft g_ft_hle
#include "../nvn/hle_nvn.c"
#undef g_ft
uint64_t g_t0_ns;
void *front_metal_layer(void) { return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
module_t *g_mod; int g_nmod;
void svc_thread_dump(void) {}
uint64_t now_ns(void) { return bp_now(); }
void crash_install(void);   // host crash.c: the fault handler the dirty tracker's write faults go through

static int g_checks, g_fail;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
typedef struct { uint8_t p[4096]; size_t n; } chain;
static void *emit(chain *c, unsigned op, size_t n) {
    size_t sz = (8 + n + 7) & ~7ull; op_hdr h = {op, (uint32_t)sz}; memcpy(c->p + c->n, &h, 8); memset(c->p + c->n + 8, 0, sz - 8);
    void *r = c->p + c->n + 8; c->n += sz; return r;
}
static void submit(const uint8_t *h0) { mtl_sub_begin(); mtl_exec_rest(NULL, 0); mtl_exec(h0); mtl_exec_rest(NULL, 0); mtl_sub_commit(); mtl_finish(); }
static tex_t mk(uint32_t fmt, uint32_t w, uint32_t h) {
    tex_t t = {.magic = MAGIC('T', 'E', 'X', 0), .serial = nvn_new_serial()};
    t.d = (nvn_texdesc){.target = NVN_TEXTURE_TARGET_2D, .format = fmt, .width = w, .height = h, .depth = 1, .levels = 1, .samples = 1, .flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE};
    nvn_tex_layout(&t.d, &t.L);
    static pool_t pools[16]; static int np;   // storage of its own for each: two textures on one storage are one host texture
    size_t sz = (t.L.size + 0xffff) & ~(size_t)0xffff; uint8_t *mem = NULL; if (posix_memalign((void **)&mem, (size_t)getpagesize(), sz)) exit(2);
    memset(mem, 0, sz); mtl_pool_add(mem, sz); pools[np] = (pool_t){MAGIC('P', 'O', 'O', 'L'), 0, mem, sz, NULL, 0}; t.pool = &pools[np++]; t.mem = mem;
    return t;
}
static void pass(chain *c, int n, const tex_t *c0, const tex_t *c1, const tex_t *d, float depth) {
    p_set_rt *r = emit(c, OP_SET_RT, sizeof *r); r->n = n; r->color[0] = c0; r->color[1] = c1; r->depth = d;
    static int turn; float red = (float)(++turn % 200) / 255;   // a new colour each time: a clear to the value a target already holds is left out
    for (int i = 0; i < n; i++) { p_clear_color *k = emit(c, OP_CLEAR_COLOR, sizeof *k); *k = (p_clear_color){i, 0xf, {red, 0.5f, 0.75f, 1}}; }
    if (d && depth >= 0) { p_clear_ds *k = emit(c, OP_CLEAR_DS, sizeof *k); *k = (p_clear_ds){depth, 1, 0, 0}; }
}
// The result's texels: how many are not (a visibility in 0..1, the key `key`)
static int bad_texels(float key, uint32_t *w, uint32_t *h) {
    id<MTLTexture> t = g_nxr_ao_t[1]; *w = (uint32_t)t.width; *h = (uint32_t)t.height;
    id<MTLBuffer> b = [g_dev newBufferWithLength:t.width * t.height * 4 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = cl_cb(); id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(t.width, t.height, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:t.width * 4 destinationBytesPerImage:t.width * t.height * 4];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
    const _Float16 *px = b.contents; int bad = 0;
    for (NSUInteger i = 0; i < t.width * t.height; i++) { float v = (float)px[2 * i], k = (float)px[2 * i + 1]; bad += !(v > 0.9f && v <= 1.0f) || fabsf(k - key) > 0.001f; }
    return bad;
}

// ---------- DM_CAMERA_BLOCK and DM_HALF_RES_TEMPORAL (./t_remix_ao_host temporal) ----------
// Programs as shader_load would hand them over, from source. The scene's: a triangle into two colour targets, its vertex shader's key in the camera table, with a uniform
// block bound that holds the camera's matrix where the table says. The reader's: a full-screen triangle whose fragment function reads the camera block in fragment buffer 26
// and the two half-size textures, as a shader edited outside the chain does
static prog_t *program(id<MTLLibrary> lib, const char *vf, const char *ff, const char *vkey, const char *fkey, uint64_t serial) {
    NvProg *pr = [NvProg new];
    pr->sh[0] = [NvShader new]; pr->sh[0]->fn = [lib newFunctionWithName:@(vf)]; pr->sh[0]->stage = 0; snprintf(pr->sh[0]->key, sizeof pr->sh[0]->key, "%s", vkey);
    pr->sh[1] = [NvShader new]; pr->sh[1]->fn = [lib newFunctionWithName:@(ff)]; pr->sh[1]->stage = 1; snprintf(pr->sh[1]->key, sizeof pr->sh[1]->key, "%s", fkey);
    if (!pr->sh[0]->fn || !pr->sh[1]->fn) return NULL;
    prog_t *p = calloc(1, sizeof *p); p->magic = MAGIC('P', 'R', 'O', 'G'); p->serial = serial; serial_put(serial, pr); return p;
}
static void draw3(chain *c, const prog_t *p, int w, int h) {
    p_viewports vp = {.n = 1}; vp.v[0][2] = (float)w; vp.v[0][3] = (float)h; memcpy(emit(c, OP_VIEWPORTS, sizeof vp), &vp, sizeof vp);
    p_scissor sc = {0, 0, w, h}; memcpy(emit(c, OP_SCISSOR, sizeof sc), &sc, sizeof sc);
    p_bind_program bp = {p, 3}; memcpy(emit(c, OP_BIND_PROGRAM, sizeof bp), &bp, sizeof bp);
    p_draw dr = {.prim = 4, .count = 3, .instances = 1}; memcpy(emit(c, OP_DRAW, sizeof dr), &dr, sizeof dr);
}
static void pixel(const tex_t *t, int x, int y, uint8_t px[4]) {
    id<MTLTexture> mt = tex_mtl((tex_t *)t); id<MTLBuffer> b = [g_dev newBufferWithLength:4 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = cl_cb(); id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:mt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake((NSUInteger)x, (NSUInteger)y, 0) sourceSize:MTLSizeMake(1, 1, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:4 destinationBytesPerImage:4];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted]; memcpy(px, b.contents, 4);
}
// The frames accumulated (the history's third channel) at the middle of the target this frame wrote, and how many texels of its middle half differ from that
static float history_count(int *differ) {
    id<MTLTexture> t = g_nxr_ao_h[g_nxr_ao_hi]; NSUInteger w = t.width, h = t.height;
    id<MTLBuffer> b = [g_dev newBufferWithLength:w * h * 8 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = cl_cb(); id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * 8 destinationBytesPerImage:w * h * 8];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
    const _Float16 *px = b.contents; float mid = (float)px[(h / 2 * w + w / 2) * 4 + 2]; *differ = 0;
    for (NSUInteger y = h / 4; y < h * 3 / 4; y++) for (NSUInteger x = w / 4; x < w * 3 / 4; x++) *differ += fabsf((float)px[(y * w + x) * 4 + 2] - mid) > 0.02f;   // a weighted mean of equal counts, kept as a 16-bit float
    mid = roundf(mid * 64) / 64;
    return mid;
}
static void cam_matrix(double ex, double yaw, float out[16]) {   // a camera as the game's (the remix track's spec), column-major floats: at (30000 + ex, 150, -27000), turned yaw
    const double tanf = 0.36397, aspect = 16.0 / 9, zn = 25, zf = 150000, a = -(zf + zn) / (zf - zn), b = 2 * zf * zn / (zf - zn), eye[3] = {30000 + ex, 150, -27000};
    double cy = cos(yaw), sy = sin(yaw), r[3][4] = {{cy, 0, -sy, 0}, {0, 1, 0, 0}, {sy, 0, cy, 0}};
    for (int k = 0; k < 3; k++) r[k][3] = -(r[k][0] * eye[0] + r[k][1] * eye[1] + r[k][2] * eye[2]);
    double P[4][4] = {{1 / (tanf * aspect), 0, 0, 0}, {0, 1 / tanf, 0, 0}, {0, 0, -a, b}, {0, 0, -1, 0}};
    for (int row = 0; row < 4; row++) for (int col = 0; col < 4; col++) { double v = 0; for (int k = 0; k < 3; k++) v += P[row][k] * r[k][col]; if (col == 3) v += P[row][3]; out[4 * col + row] = (float)v; }
}
static int temporal_main(void) {
    crash_install();
    char shmap[] = "/tmp/t_remix_ao_host.shmap.XXXXXX", table[] = "/tmp/t_remix_ao_host.camera.XXXXXX"; int fd = mkstemp(shmap); if (fd < 0) return 2; close(fd);
    fd = mkstemp(table); if (fd < 0) return 2;
    static const char rows[] = "# shader key\tstage\tuniform block\tbyte offset\tuniform\n00a49b8c9ac64535\tvs\t0\t16\tmW2P\nf54830a75e07e14a\tps\t0\t96\tvEye\nf54830a75e07e14a\tps\t0\t944\tmP2W\n";
    if (write(fd, rows, sizeof rows - 1) < 0) return 2; close(fd);
    setenv("DM_NVN_SHMAP", shmap, 1); setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_HALF_RES_AO", "1", 1); setenv("DM_CAMERA_BLOCK", "1", 1); setenv("DM_CAMERA_BLOCK_TABLE", table, 1); setenv("DM_HALF_RES_TEMPORAL", "1", 1);
    unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_HALF_RES_SSGI"); unsetenv("DM_EXPOSE_SCENE_GBUF"); unsetenv("DM_CAMERA_BLOCK_CUT"); setenv("DM_HALF_RES_AO_TUNE", "forget=0", 1);   // no share of the history dropped for a clip: the count is the frames a point was seen
    mtl_init();
    CHECK(g_nxr_cam_on && g_nxr_temporal && g_nxr_ao_on && g_nxr_camt.n == 3, "the switches are on and the table has its three rows");
    NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct nxr_camera { float4x4 reproj; float4 wv[3]; float4 eye; float4 jitter; float4 flags; };\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
        "struct G { float4 a [[color(0)]]; float4 b [[color(1)]]; };\n"
        "fragment G gfs(V in [[stage_in]]) { G o; o.a = float4(0.25); o.b = float4(0.5); return o; }\n"
        "fragment float4 rfs(V in [[stage_in]], constant nxr_camera &cam [[buffer(26)]], texture2d<float> ao [[texture(5)]], texture2d<float> prev [[texture(6)]]) {\n"
        "    float n = ao.read(uint2(in.p.xy) / 2, 0).z;\n"   // frames accumulated at this pixel's half-size texel
        "    return float4(cam.flags.x * 0.5 + cam.flags.y * 0.25 + cam.flags.z * 0.125, n / 16.0, (ao.get_width() > 1 ? 0.5 : 0.0) + (prev.get_width() > 1 ? 0.25 : 0.0), cam.eye.w); }\n" options:nil error:&e];
    CHECK(lib != nil, "the test's shaders compile (%s)", e.localizedDescription.UTF8String ?: ""); if (!lib) return 1;
    prog_t *scene = program(lib, "vs", "gfs", "00a49b8c9ac64535", "aaaaaaaaaaaaaaaa", 98401), *reader = program(lib, "vs", "rfs", "bbbbbbbbbbbbbbbb", "f54830a75e07e14a", 98402);   // the reader has the key of the table's vEye and mP2W rows
    CHECK(scene && reader, "the two programs are made"); if (!scene || !reader) return 1;
    tex_t ga = mk(NVN_FORMAT_RGBA8, 256, 144), gb = mk(NVN_FORMAT_RGBA8, 256, 144), out = mk(NVN_FORMAT_RGBA8, 256, 144), dep = mk(NVN_FORMAT_DEPTH32F, 256, 144);
    tex_t ga2 = mk(NVN_FORMAT_RGBA8, 322, 182), gb2 = mk(NVN_FORMAT_RGBA8, 322, 182), out2 = mk(NVN_FORMAT_RGBA8, 322, 182), dep2 = mk(NVN_FORMAT_DEPTH32F, 322, 182);
    tex_t *all[] = {&ga, &gb, &out, &dep, &ga2, &gb2, &out2, &dep2}; for (int i = 0; i < 8; i++) mtl_tex_init(all[i]);
    size_t usz = 64 << 10; uint8_t *ub = NULL; if (posix_memalign((void **)&ub, (size_t)getpagesize(), usz)) return 2; memset(ub, 0, usz); mtl_pool_add(ub, usz);
    // One frame: the scene's pass (a wall 25 m away: depth 0.01) with the camera's matrix at byte 16 of uniform block 0 (cam 0: no scene draw, so no camera), then the reader's pass. big: the other size
    #define FRAME(n, cam, ex, yaw, big) do { mtl_set_frame(n); chain c = {{0}, 0}; \
        pass(&c, 2, (big) ? &ga2 : &ga, (big) ? &gb2 : &gb, (big) ? &dep2 : &dep, 0.01f); \
        if (cam) { cam_matrix(ex, yaw, (float *)(ub + 16)); p_bind_buf bb = {0, 0, (uint64_t)(uintptr_t)ub, 256}; memcpy(emit(&c, OP_BIND_UBO, sizeof bb), &bb, sizeof bb); draw3(&c, scene, (big) ? 322 : 256, (big) ? 182 : 144); } \
        if (cam) { float *fu = (float *)(ub + 4096); double m64[16], i64[16]; for (int i = 0; i < 16; i++) m64[i] = (double)((float *)(ub + 16))[i]; nxr_cam_inverse(m64, i64); for (int i = 0; i < 16; i++) fu[944 / 4 + i] = (float)i64[i]; \
            fu[96 / 4] = (float)(30000 + (ex)); fu[96 / 4 + 1] = 150; fu[96 / 4 + 2] = -27000; p_bind_buf fb = {1, 0, (uint64_t)(uintptr_t)(ub + 4096), 1024}; memcpy(emit(&c, OP_BIND_UBO, sizeof fb), &fb, sizeof fb); } \
        pass(&c, 1, (big) ? &out2 : &out, NULL, NULL, -1); draw3(&c, reader, (big) ? 322 : 256, (big) ? 182 : 144); emit(&c, OP_END, 0); state_reset(); submit(c.p); } while (0)
    nxr_cam_state want = {0}; nxr_cam_rule rule = nxr_cam_rule_default(); nxr_camera wb; float m[16]; uint8_t px[4]; int differ; float cnt;
    #define BOUND() ((g_ft_valid >> NXR_BUF_CAMERA & 1) ? g_ft_addr[NXR_BUF_CAMERA] : 0)
    #define SAME_BLOCK() (BOUND() > g_nxr_cam_buf.gpuAddress && BOUND() < g_nxr_cam_buf.gpuAddress + g_nxr_cam_buf.length && !memcmp((uint8_t *)g_nxr_cam_buf.contents + (BOUND() - g_nxr_cam_buf.gpuAddress), &wb, sizeof wb) && !memcmp(&g_nxr_cam_cur, &wb, sizeof wb))
    // frame 1: the first camera
    FRAME(1, 1, 0.0, 0.3, 0); cam_matrix(0.0, 0.3, m); nxr_cam_block(&want, m, 1, &rule, &wb); pixel(&out, 128, 72, px); cnt = history_count(&differ);
    CHECK(g_nxr_cam_at == 1 && SAME_BLOCK() && wb.flags[0] == 1 && wb.flags[1] == 0, "frame 1: the host read the matrix at byte 16 of the scene draw's uniform block, and fragment buffer 26 holds the block made of it (history not usable yet)");
    CHECK(px[0] == 128 && px[3] == 255, "a draw's fragment shader reads that block in buffer 26 (flags %u, eye.w %u)", px[0], px[3]);
    CHECK(cnt == 1 && !differ && px[1] == 16 && px[2] == 128, "the history holds one frame; slot 5 is the accumulated result and slot 6 the stand-in, there being no frame before (count %g, %d texels differ, pixel %u %u)", cnt, differ, px[1], px[2]);
    CHECK(g_nxr_cam_chk_n == 2 && g_nxr_cam_chk == 3, "the table's vEye and mP2W rows, of the reader's fragment shader, are read from its uniform block and checked against the block (two log lines)");
    int hi1 = g_nxr_ao_hi; uint64_t slot1 = BOUND();
    // frames 2 to 5: the camera drifts sideways and turns a little
    int ok_block = 1, ok_swap = 1, ok_count = 1, ok_pix = 1, hi = hi1; double maxd = 0;
    for (int f = 2; f <= 5; f++) {
        FRAME(f, 1, 3.0 * (f - 1), 0.3 + 0.0005 * (f - 1), 0); cam_matrix(3.0 * (f - 1), 0.3 + 0.0005 * (f - 1), m); nxr_cam_block(&want, m, (uint64_t)f, &rule, &wb); pixel(&out, 128, 72, px); cnt = history_count(&differ);
        ok_block = ok_block && g_nxr_cam_at == (uint64_t)f && SAME_BLOCK() && wb.flags[1] == 1 && wb.flags[2] == 0 && BOUND() != slot1;
        ok_swap = ok_swap && g_nxr_ao_hi == (hi ^ 1) && g_nxr_ao_prev_ok; hi = g_nxr_ao_hi;
        ok_count = ok_count && cnt == (float)f && !differ; ok_pix = ok_pix && px[0] == 191 && abs((int)px[1] - 16 * f) <= 1 && px[2] == 191;
        for (int i = 0; i < 16; i++) maxd = fmax(maxd, fabs((double)g_nxr_cam_cur.reproj[i] - (i % 5 == 0)));
        if (!ok_count || !ok_pix) printf("  frame %d: count %g, %d differ, pixel %u %u %u\n", f, cnt, differ, px[0], px[1], px[2]);
    }
    CHECK(ok_block, "frames 2 to 5, a drifting camera: each frame's block is bound, in another slot of the ring, byte for byte what nxr_cam_block makes of the two matrices, history usable");
    CHECK(maxd > 1e-5 && maxd < 0.5, "reproj is near the identity and not it (largest difference %.2g)", maxd);
    CHECK(ok_swap, "the two history targets are written in turn, each frame reading the other");
    CHECK(ok_count, "the frames accumulated go 2, 3, 4, 5 over the middle of the picture: last frame's result is found where the camera block says the point was");
    CHECK(ok_pix, "the reader's draw sees it all: a usable block in buffer 26, the count in slot 5, last frame's result in slot 6");
    CHECK(g_nxr_ao_runs == 5, "one run a frame (%llu)", (unsigned long long)g_nxr_ao_runs);
    // frame 6: the same matrix again: the camera did not move
    FRAME(6, 1, 12.0, 0.302, 0); cam_matrix(12.0, 0.302, m); nxr_cam_block(&want, m, 6, &rule, &wb); pixel(&out, 128, 72, px); cnt = history_count(&differ);
    CHECK(SAME_BLOCK() && wb.flags[2] == 1 && px[0] == 223 && cnt == 6 && !differ, "frame 6, the same matrix: the block says the camera did not move, and the history goes on (count %g)", cnt);
    // frame 7: a cut (the eye 5 m further): history is not usable, the count starts again
    FRAME(7, 1, 512.0, 0.302, 0); cam_matrix(512.0, 0.302, m); nxr_cam_block(&want, m, 7, &rule, &wb); pixel(&out, 128, 72, px); cnt = history_count(&differ);
    CHECK(SAME_BLOCK() && wb.flags[1] == 0 && px[0] == 128 && cnt == 1 && !differ, "frame 7, the eye 5 m further: a cut, and the history starts again at one frame (count %g)", cnt);
    // frame 8: another scene depth size: new history targets, no history
    FRAME(8, 1, 515.0, 0.302, 1); cam_matrix(515.0, 0.302, m); nxr_cam_block(&want, m, 8, &rule, &wb); pixel(&out2, 160, 90, px); cnt = history_count(&differ);
    CHECK(SAME_BLOCK() && wb.flags[1] == 1 && g_nxr_ao_h[0].width == 161 && g_nxr_ao_h[0].height == 91 && g_nxr_ao_h[1].width == 161 && cnt == 1 && !differ && px[2] == 128, "frame 8, a 322x182 scene depth: the history targets are made again at 161x91 and hold one frame, slot 6 the stand-in (count %g, pixel %u)", cnt, px[2]);
    FRAME(9, 1, 518.0, 0.302, 1); cnt = history_count(&differ); pixel(&out2, 160, 90, px); cam_matrix(518.0, 0.302, m); nxr_cam_block(&want, m, 9, &rule, &wb);
    CHECK(cnt == 2 && !differ && px[2] == 191, "frame 9: and accumulate from there (count %g)", cnt);
    // frame 10: no scene draw, so no camera: fragment buffer 26 holds zeros and the history is that frame alone
    FRAME(10, 0, 0.0, 0.0, 1); pixel(&out2, 160, 90, px); cnt = history_count(&differ);
    CHECK(g_nxr_cam_at != 10 && BOUND() == g_nxr_cam_buf.gpuAddress && px[0] == 0 && px[3] == 0, "frame 10, no draw of a named vertex shader: buffer 26 is the block of zeros (pixel %u %u)", px[0], px[3]);
    CHECK(cnt == 1 && !differ, "and with no camera the history is that frame alone (count %g)", cnt);
    // frame 11: a camera again after a frame without one: a block, history not usable
    FRAME(11, 1, 521.0, 0.302, 1); pixel(&out2, 160, 90, px);
    CHECK(g_nxr_cam_at == 11 && g_nxr_cam_cur.flags[0] == 1 && g_nxr_cam_cur.flags[1] == 0 && px[0] == 128, "frame 11, a camera after a frame without: a block, its history not usable");
    unlink(shmap); unlink(table);
    printf("t_remix_ao_host temporal: %d checks, %d failed (Metal validation %s, %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off", g_dev.name.UTF8String);
    return g_fail != 0;
}

// ---------- DM_HALF_RES_SSGI (./t_remix_ao_host ssgi) ----------
// The frames of temporal_main with a lit pass between the scene's and the reader's: one RGBA16Float target as large as the scene depth, cleared to a colour. The host must
// take that target as the lit scene when the reader's pass opens, gather the bounce there (nxr_gi_run: two dispatches after the occlusion's), and bind the result in
// fragment texture slot 7, which the reader's fragment function reads. The scene is a flat wall facing the camera, which no ray comes back to: the bounce is 0 everywhere,
// and what is checked is the host's side: which texture is taken, when it runs and when not, the targets and their turns, the history's count, the slots, the stand-ins
static float gi_count(int *differ, int *lit) {   // the frames accumulated at the middle of the result this frame wrote, how many texels of its middle half differ, and how many texels hold a bounce
    id<MTLTexture> t = g_nxr_gi_t[1 + g_nxr_gi_cur]; NSUInteger w = t.width, h = t.height;
    id<MTLBuffer> b = [g_dev newBufferWithLength:w * h * 8 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = cl_cb(); id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * 8 destinationBytesPerImage:w * h * 8];
    [e endEncoding]; [cb commit]; [cb waitUntilCompleted];
    const _Float16 *px = b.contents; float mid = (float)px[(h / 2 * w + w / 2) * 4 + 3]; *differ = 0; *lit = 0;
    for (NSUInteger y = h / 4; y < h * 3 / 4; y++) for (NSUInteger x = w / 4; x < w * 3 / 4; x++) *differ += fabsf((float)px[(y * w + x) * 4 + 3] - mid) > 0.02f;
    for (NSUInteger i = 0; i < w * h; i++) *lit += px[i * 4] != 0 || px[i * 4 + 1] != 0 || px[i * 4 + 2] != 0 || !isfinite((float)px[i * 4 + 3]);
    return roundf(mid * 64) / 64;
}
static int ssgi_main(void) {
    crash_install();
    char shmap[] = "/tmp/t_remix_ao_host.shmap.XXXXXX", table[] = "/tmp/t_remix_ao_host.camera.XXXXXX"; int fd = mkstemp(shmap); if (fd < 0) return 2; close(fd);
    fd = mkstemp(table); if (fd < 0) return 2;
    static const char rows[] = "00a49b8c9ac64535\tvs\t0\t16\tmW2P\n";
    if (write(fd, rows, sizeof rows - 1) < 0) return 2; close(fd);
    setenv("DM_NVN_SHMAP", shmap, 1); setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_EXPOSE_SCENE_GBUF", "1", 1); setenv("DM_HALF_RES_AO", "1", 1); setenv("DM_CAMERA_BLOCK", "1", 1); setenv("DM_CAMERA_BLOCK_TABLE", table, 1);
    setenv("DM_HALF_RES_SSGI", "1", 1); setenv("DM_HALF_RES_SSGI_TUNE", "forget=0", 1); unsetenv("DM_HALF_RES_TEMPORAL"); unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_HALF_RES_AO_TUNE"); unsetenv("DM_CAMERA_BLOCK_CUT");
    mtl_init();
    CHECK(g_nxr_gi_on && g_nxr_ao_on && g_nxr_cam_on && !g_nxr_temporal && g_nxr_gic.rays == 2 && g_nxr_gic.forget == 0, "the switches are on, DM_HALF_RES_TEMPORAL is not, and the settings are taken");
    NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
        "struct G { float4 a [[color(0)]]; float4 b [[color(1)]]; };\n"
        "fragment G gfs(V in [[stage_in]]) { G o; o.a = float4(0.25); o.b = float4(0.5, 0.5, 0, 0); return o; }\n"   // b: the wall's normal, octahedral
        "constexpr sampler ls(coord::normalized, address::clamp_to_edge, filter::linear);\n"
        "fragment float4 rfs(V in [[stage_in]], texture2d<float> ao [[texture(5)]], texture2d<float> prev [[texture(6)]], texture2d<float> gi [[texture(7)]]) {\n"
        "    float4 g = gi.sample(ls, (in.p.xy * 0.5 + 0.25) / float2(gi.get_width(), gi.get_height()), level(0));\n"   // nvn_remix_gi.metal's tap
        "    return float4(gi.get_width() > 1 ? 0.5 : 0.25, g.w / 16.0, (ao.get_width() > 1 ? 0.5 : 0.0) + (prev.get_width() > 1 ? 0.25 : 0.0), 0.5 + g.x); }\n" options:nil error:&e];
    CHECK(lib != nil, "the test's shaders compile (%s)", e.localizedDescription.UTF8String ?: ""); if (!lib) return 1;
    prog_t *scene = program(lib, "vs", "gfs", "00a49b8c9ac64535", "aaaaaaaaaaaaaaaa", 98411), *reader = program(lib, "vs", "rfs", "bbbbbbbbbbbbbbbb", "cccccccccccccccc", 98412);
    CHECK(scene && reader, "the two programs are made"); if (!scene || !reader) return 1;
    tex_t ga = mk(NVN_FORMAT_RGBA8, 256, 144), gb = mk(NVN_FORMAT_RGBA8, 256, 144), lit = mk(NVN_FORMAT_RGBA16F, 256, 144), small = mk(NVN_FORMAT_RGBA16F, 64, 36), ldr = mk(NVN_FORMAT_RGBA8, 256, 144), out = mk(NVN_FORMAT_RGBA8, 256, 144), dep = mk(NVN_FORMAT_DEPTH32F, 256, 144);
    tex_t ga2 = mk(NVN_FORMAT_RGBA8, 322, 182), gb2 = mk(NVN_FORMAT_RGBA8, 322, 182), lit2 = mk(NVN_FORMAT_RGBA16F, 322, 182), out2 = mk(NVN_FORMAT_RGBA8, 322, 182), dep2 = mk(NVN_FORMAT_DEPTH32F, 322, 182);
    tex_t *all[] = {&ga, &gb, &lit, &small, &ldr, &out, &dep, &ga2, &gb2, &lit2, &out2, &dep2}; for (int i = 0; i < 12; i++) mtl_tex_init(all[i]);
    size_t usz = 64 << 10; uint8_t *ub = NULL; if (posix_memalign((void **)&ub, (size_t)getpagesize(), usz)) return 2; memset(ub, 0, usz); mtl_pool_add(ub, usz);
    // One frame: the scene's pass (a wall 25 m away) with the camera's matrix in its draw's uniform block (cam 0: no scene draw, so no camera); the lit pass (what 0: none,
    // 1: the RGBA16Float target of the depth's size, 2: that and then a quarter-size RGBA16Float pass and an RGBA8 one of the depth's size, neither of which is a lit
    // scene); the reader's pass. big: the other size
    #define GFRAME(n, cam, ex, what, big) do { mtl_set_frame(n); chain c = {{0}, 0}; \
        pass(&c, 2, (big) ? &ga2 : &ga, (big) ? &gb2 : &gb, (big) ? &dep2 : &dep, 0.01f); \
        if (cam) { cam_matrix(ex, 0.3, (float *)(ub + 16)); p_bind_buf bb = {0, 0, (uint64_t)(uintptr_t)ub, 256}; memcpy(emit(&c, OP_BIND_UBO, sizeof bb), &bb, sizeof bb); draw3(&c, scene, (big) ? 322 : 256, (big) ? 182 : 144); } \
        if (what) pass(&c, 1, (big) ? &lit2 : &lit, NULL, NULL, -1); \
        if ((what) == 2) { pass(&c, 1, &small, NULL, NULL, -1); pass(&c, 1, &ldr, NULL, NULL, -1); } \
        pass(&c, 1, (big) ? &out2 : &out, NULL, NULL, -1); draw3(&c, reader, (big) ? 322 : 256, (big) ? 182 : 144); emit(&c, OP_END, 0); state_reset(); submit(c.p); } while (0)
    uint8_t px[4]; int differ, litn; float cnt;
    // frame 1
    GFRAME(1, 1, 0.0, 1, 0); pixel(&out, 128, 72, px); cnt = gi_count(&differ, &litn);
    id<MTLTexture> lit_mt = tex_mtl(&lit);
    CHECK(g_nxr_lit == lit_mt || g_nxr_lit.parentTexture == lit_mt || lit_mt.parentTexture == g_nxr_lit, "frame 1: the lit scene the host took is the RGBA16Float target of the pass between the scene's and the reader's (%lux%lu, Metal format %lu)", (unsigned long)g_nxr_lit.width, (unsigned long)g_nxr_lit.height, (unsigned long)g_nxr_lit.pixelFormat);
    CHECK(g_nxr_gi_runs == 1 && g_nxr_ao_runs == 1 && g_nxr_gi_valid && !g_nxr_gi_stale, "one run in the frame, after the occlusion's one, when the reader's pass opened: not when the lit pass opened, there being no lit scene yet (%llu runs, %llu of the occlusion)", (unsigned long long)g_nxr_gi_runs, (unsigned long long)g_nxr_ao_runs);
    int fmt_ok = 1; for (int i = 0; i < NXR_GI_TARGETS; i++) fmt_ok = fmt_ok && g_nxr_gi_t[i] && g_nxr_gi_t[i].width == 128 && g_nxr_gi_t[i].height == 72 && g_nxr_gi_t[i].pixelFormat == (i < 3 ? MTLPixelFormatRGBA16Float : MTLPixelFormatR16Float);
    CHECK(fmt_ok, "five targets of half the scene depth's size, three RGBA16Float and two R16Float");
    CHECK(g_nxr_cur[NXR_SLOT_HALF_GI - 1] == g_nxr_gi_rid && g_nxr_gi_rid && g_nxr_cur[NXR_SLOT_HALF_GI - 1] != g_nxr_fb_rid[6] && g_nxr_cur[NXR_SLOT_HALF_PREV - 1] == g_nxr_fb_rid[5] && g_nxr_fb_rid[5], "fragment texture slot 7 holds the result; slot 6, whose switch is off, its stand-in");
    CHECK(px[0] == 128 && px[2] == 128, "the reader's draw sees a texture in slot 7 and the occlusion in slot 5, slot 6 a stand-in (pixel %u %u %u)", px[0], px[1], px[2]);
    CHECK(cnt == 1 && !differ && !litn && px[1] == 16 && px[3] == 128, "the result holds one frame everywhere and no bounce: a wall facing the camera sends none back (count %g, %d texels differ, %d lit; pixel %u %u)", cnt, differ, litn, px[1], px[3]);
    // frames 2 to 5: the camera drifts; the pairs are written in turn and the count goes up
    int ok_swap = 1, ok_count = 1, ok_pix = 1, cur = g_nxr_gi_cur;
    for (int f = 2; f <= 5; f++) {
        GFRAME(f, 1, 3.0 * (f - 1), 1, 0); pixel(&out, 128, 72, px); cnt = gi_count(&differ, &litn);
        ok_swap = ok_swap && g_nxr_gi_cur == (cur ^ 1) && g_nxr_gi_prev_ok; cur = g_nxr_gi_cur;
        ok_count = ok_count && cnt == (float)f && !differ && !litn; ok_pix = ok_pix && px[0] == 128 && abs((int)px[1] - 16 * f) <= 1;
        if (!ok_count || !ok_pix) printf("  frame %d: count %g, %d differ, %d lit, pixel %u %u\n", f, cnt, differ, litn, px[0], px[1]);
    }
    CHECK(ok_swap, "frames 2 to 5: the result and the kept key are written in turn, each frame reading the other");
    CHECK(ok_count && ok_pix, "the frames accumulated go 2, 3, 4, 5 over the middle of the picture, and the reader's tap sees them: last frame's result is found where the camera block says the point was");
    CHECK(g_nxr_gi_runs == 5 && g_nxr_ao_runs == 5, "one run a frame (%llu, %llu of the occlusion)", (unsigned long long)g_nxr_gi_runs, (unsigned long long)g_nxr_ao_runs);
    // frame 6: a quarter-size float pass and an 8-bit one after the lit pass: neither is taken
    GFRAME(6, 1, 15.0, 2, 0); cnt = gi_count(&differ, &litn);
    CHECK((g_nxr_lit == lit_mt || g_nxr_lit.parentTexture == lit_mt || lit_mt.parentTexture == g_nxr_lit) && cnt == 6, "frame 6: a quarter-size float target and an 8-bit one drawn after the lit pass are not the lit scene (count %g)", cnt);
    uint64_t runs6 = g_nxr_gi_runs;
    CHECK(runs6 >= 6 && runs6 <= 8, "with DM_HALF_RES_AO_FS not set it is gathered before each pass that may read it, while the lit scene is unchanged only the first (%llu runs so far)", (unsigned long long)runs6);
    // frame 7: no lit pass: nothing to gather from, the slot holds the stand-in
    GFRAME(7, 1, 18.0, 0, 0); pixel(&out, 128, 72, px);
    CHECK(g_nxr_gi_runs == runs6 && !g_nxr_lit && !g_nxr_gi_valid && g_nxr_cur[NXR_SLOT_HALF_GI - 1] == g_nxr_fb_rid[6] && px[0] == 64 && px[3] == 128, "frame 7, no lit pass: no run, and slot 7 holds the 1x1 stand-in of no bounce (pixel %u %u)", px[0], px[3]);
    // frame 8: a frame was missed, so there is no history; frame 9 accumulates again
    GFRAME(8, 1, 21.0, 1, 0); cnt = gi_count(&differ, &litn);
    CHECK(g_nxr_gi_runs == runs6 + 1 && cnt == 1 && !differ, "frame 8, after a frame with no run: the history starts again at one frame (count %g)", cnt);
    GFRAME(9, 1, 24.0, 1, 0); cnt = gi_count(&differ, &litn);
    CHECK(cnt == 2 && !differ, "frame 9: and accumulates from there (count %g)", cnt);
    // frame 10: another scene depth size: the targets are made again, no history
    GFRAME(10, 1, 27.0, 1, 1); cnt = gi_count(&differ, &litn); pixel(&out2, 160, 90, px);
    CHECK(g_nxr_gi_t[0].width == 161 && g_nxr_gi_t[0].height == 91 && g_nxr_gi_t[4].width == 161 && cnt == 1 && !differ && !litn && px[0] == 128, "frame 10, a 322x182 scene depth: the targets are made again at 161x91 and hold one frame (count %g)", cnt);
    GFRAME(11, 1, 30.0, 1, 1); cnt = gi_count(&differ, &litn);
    CHECK(cnt == 2 && !differ, "frame 11: and accumulate from there (count %g)", cnt);
    // frame 12: no camera this frame: the bounce is still gathered (normals from the depth), with no history
    GFRAME(12, 0, 0.0, 1, 1); cnt = gi_count(&differ, &litn);
    CHECK(g_nxr_gi_valid && cnt == 1 && !differ && !litn, "frame 12, no camera: gathered with the depth's normals, the history that frame alone (count %g)", cnt);
    // DM_HALF_RES_AO_FS: a named shader's draw asks for a run while the lit scene changed since the last one, and not otherwise
    { NvShader *fs = [NvShader new]; strlcpy(fs->key, "765f636b8206e97c", sizeof fs->key); NvProg *pr = [NvProg new]; pr->sh[1] = fs;
      g_nxr_aoc.nfs = 1; strlcpy(g_nxr_aoc.fs[0], "765f636b", sizeof g_nxr_aoc.fs[0]);
      g_nxr_ao_valid = 1; g_nxr_ao_stale = 0; g_nxr_gi_valid = 1; g_nxr_gi_stale = 0; g_nxr_lit_open = nil; g_nxr_ao_want = 0;
      CHECK(g_nxr_depth && g_nxr_lit && !nxr_ao_draw(pr) && !g_nxr_ao_want, "DM_HALF_RES_AO_FS: with a current occlusion and a current bounce a named shader's draw asks for nothing");
      g_nxr_gi_stale = 1; CHECK(!nxr_ao_draw(pr) && g_nxr_ao_want, "with the lit scene drawn into since, it asks for a run"); g_nxr_ao_want = 0; g_nxr_gi_stale = 0;
      g_nxr_lit_open = g_nxr_lit; CHECK(!nxr_ao_draw(pr) && g_nxr_ao_want, "and with a pass that drew a lit scene just ended"); g_nxr_ao_want = 0; g_nxr_lit_open = nil;
      id<MTLTexture> keep = g_nxr_lit; g_nxr_lit = nil; g_nxr_gi_valid = 0; CHECK(!nxr_ao_draw(pr) && !g_nxr_ao_want, "with no lit scene in the frame it asks for nothing: no pass is ended for a bounce that cannot be gathered"); g_nxr_lit = keep;
      g_nxr_aoc.nfs = 0; }
    unlink(shmap); unlink(table);
    printf("t_remix_ao_host ssgi: %d checks, %d failed (Metal validation %s, %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off", g_dev.name.UTF8String);
    return g_fail != 0;
}

// ---------- DM_SHELL_GRASS_CULL (./t_remix_ao_host grass) ----------
// The host's own shell loop (draw -> nxr_grass_draw -> draw_) counted: a draw whose fragment shader is tagged as grass, in a pass with two colour targets and depth, with
// a position stream and the matrices the camera table names bound as a game binds them, at three distances from the camera. The shells drawn are g_nxr_gshells; what is
// expected is nvn_remix_grass.h's rule applied to the least clip w of the triangle's box, worked out here from the same bytes. Then the cases that must keep every shell:
// the switch off, an instanced draw, a vertex shader with no row, a position format the host does not read
static NxrGrass *g_tag;
static void gdraw(chain *c, const prog_t *p, int w, int h, const void *vb, uint32_t vsz, uint32_t stride, uint32_t fmt, const void *ub, int instances, const void *ib) {
    ds_st ds = {.dt = 1, .dw = 1, .df = NVN_DEPTH_FUNC_LESS}; p_bind_state bs = {.kind = 5}; memcpy(bs.bytes, &ds, sizeof ds); memcpy(emit(c, OP_BIND_STATE, sizeof bs), &bs, sizeof bs);
    va_st va = {.fmt = fmt, .offset = 0, .stream = 0}; p_bind_vattr ba = {.first = 0, .n = 2}; memcpy(&ba.st[1], &va, 4); memcpy(emit(c, OP_BIND_VATTR, sizeof ba), &ba, sizeof ba);   // location 1: the position
    p_bind_vstream bv = {.first = 0, .n = 1}; bv.st[0] = (vs_st){stride, 0}; memcpy(emit(c, OP_BIND_VSTREAM, sizeof bv), &bv, sizeof bv);
    p_bind_vbuf bb = {.first = 0, .n = 1}; bb.r[0] = (NVNbufferRange){(uint64_t)(uintptr_t)vb, vsz}; memcpy(emit(c, OP_BIND_VBUF, sizeof bb), &bb, sizeof bb);
    p_bind_buf bu = {0, 0, (uint64_t)(uintptr_t)ub, 256}; memcpy(emit(c, OP_BIND_UBO, sizeof bu), &bu, sizeof bu);
    p_viewports vp = {.n = 1}; vp.v[0][2] = (float)w; vp.v[0][3] = (float)h; memcpy(emit(c, OP_VIEWPORTS, sizeof vp), &vp, sizeof vp);
    p_scissor sc = {0, 0, w, h}; memcpy(emit(c, OP_SCISSOR, sizeof sc), &sc, sizeof sc);
    p_bind_program bp = {p, 3}; memcpy(emit(c, OP_BIND_PROGRAM, sizeof bp), &bp, sizeof bp);
    if (ib) { p_draw_idx di = {.prim = 4, .itype = 1, .count = 3, .instances = instances, .ibuf = (uint64_t)(uintptr_t)ib}; memcpy(emit(c, OP_DRAW_IDX, sizeof di), &di, sizeof di); }
    else { p_draw dr = {.prim = 4, .count = 3, .instances = instances}; memcpy(emit(c, OP_DRAW, sizeof dr), &dr, sizeof dr); }
}
static int grass_main(void) {
    crash_install();
    char shmap[] = "/tmp/t_remix_ao_host.shmap.XXXXXX", table[] = "/tmp/t_remix_ao_host.camera.XXXXXX", dir[] = "/tmp/t_remix_ao_host.ovr.XXXXXX", gpath[1100]; int fd = mkstemp(shmap); if (fd < 0) return 2; close(fd);
    fd = mkstemp(table); if (fd < 0 || !mkdtemp(dir)) return 2;
    static const char rows[] = "00a49b8c9ac64535\tvs\t0\t16\tmW2P\n00a49b8c9ac64535\tvs\t0\t80\tmL2W\n00a49b8c9ac64535\tvs\t1\t0\taPos\n"     // A: local positions and a local-to-world matrix
                               "00b0000000000000\tvs\t0\t16\tmW2P\n00b0000000000000\tvs\t1\t0\taPosW\n"                                              // B: world positions
                               "00c0000000000000\tvs\t0\t16\tmW2P\n";                                                                                    // C: no position row
    if (write(fd, rows, sizeof rows - 1) < 0) return 2; close(fd);
    snprintf(gpath, sizeof gpath, "%s/grass.tsv", dir); FILE *gf = fopen(gpath, "w"); if (!gf) return 2;
    fputs("0123456789abcdef\ntargets 2\nreach 0.2\nlod 1200 2500 0.55 0.6   # as nx-remix's foliage_v2.metal, in centimetres\n", gf); fclose(gf);
    setenv("DM_NVN_SHMAP", shmap, 1); setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_CAMERA_BLOCK", "1", 1); setenv("DM_CAMERA_BLOCK_TABLE", table, 1); setenv("DM_TEX_OVERRIDE_DIR", dir, 1);
    setenv("DM_SHELL_GRASS", "1", 1); setenv("DM_SHELL_GRASS_CULL", "1", 1); unsetenv("DM_SHELL_GRASS_LAYERS"); unsetenv("DM_HALF_RES_AO"); unsetenv("DM_HALF_RES_SSGI"); unsetenv("DM_HALF_RES_TEMPORAL"); unsetenv("DM_EXPOSE_SCENE_GBUF"); unsetenv("DM_CAMERA_BLOCK_CUT");
    mtl_init();
    CHECK(g_nxr_grass_on && g_nxr_cam_on && g_nxr_gcull && g_nxr_glod.near == 1200 && g_nxr_glod.far == 2500 && g_nxr_glod.keep == 0.55f && g_nxr_glod.slope == 0.6f && g_nxr_camt.n == 6, "the switches are on, grass.tsv's lod row and the table's six rows are taken");
    NSError *e = nil; id<MTLLibrary> lib = [g_dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1); return o; }\n"
        "struct G { float4 a [[color(0)]]; float4 b [[color(1)]]; };\n"
        "fragment G gfs(V in [[stage_in]]) { G o; o.a = float4(0.25); o.b = float4(0.5); return o; }\n" options:nil error:&e];
    CHECK(lib != nil, "the test's shaders compile (%s)", e.localizedDescription.UTF8String ?: ""); if (!lib) return 1;
    prog_t *pa = program(lib, "vs", "gfs", "00a49b8c9ac64535", "a1a1a1a1a1a1a1a1", 98421), *pb = program(lib, "vs", "gfs", "00b0000000000000", "b1b1b1b1b1b1b1b1", 98422), *pc = program(lib, "vs", "gfs", "00c0000000000000", "c1c1c1c1c1c1c1c1", 98423);
    CHECK(pa && pb && pc, "the three programs are made"); if (!pa || !pb || !pc) return 1;
    g_tag = [NxrGrass new]; prog_t *all_p[3] = {pa, pb, pc};
    for (int i = 0; i < 3; i++) { NvShader *fs = prog_get(all_p[i])->sh[1]; fs->nxr_pbr[2] = (uint64_t)(uintptr_t)(__bridge void *)g_tag; fs->nxr_pbr[3] = 1; }   // as nxr_bind leaves a fragment shader that binds a texture grass.tsv names
    tex_t ga = mk(NVN_FORMAT_RGBA8, 256, 144), gb = mk(NVN_FORMAT_RGBA8, 256, 144), dep = mk(NVN_FORMAT_DEPTH32F, 256, 144); tex_t *all[] = {&ga, &gb, &dep}; for (int i = 0; i < 3; i++) mtl_tex_init(all[i]);
    size_t usz = 64 << 10; uint8_t *ub = NULL; if (posix_memalign((void **)&ub, (size_t)getpagesize(), usz)) return 2; memset(ub, 0, usz); mtl_pool_add(ub, usz);
    float *vb = (float *)(ub + 8192); _Float16 *vh = (_Float16 *)(ub + 12288); uint16_t *ib = (uint16_t *)(ub + 16384); ib[0] = 0; ib[1] = 1; ib[2] = 2;
    int shift[NXR_GRASS_MAX_LAYERS + 1]; float reach = 0.2f * 144; int n = nxr_grass_shifts(10, reach, shift);
    const double yaw = 0.3, fx = -sin(yaw), fz = -cos(yaw), eye[3] = {30000, 150, -27000};   // cam_matrix's camera and the way it looks
    static const float tri[3][3] = {{-50, 0, 0}, {50, 0, 0}, {0, 0, -100}};
    // One frame: the G-buffer pass and one draw of program p whose triangle is d units in front of the camera. world: its vertices are in world space, else local with
    // the place in mL2W. *want: the shells the rule gives it
    #define GRASS(fno, prg, d, world, h16, inst, idx, want) do { mtl_set_frame(fno); chain c = {{0}, 0}; float *m = (float *)(ub + 16), *l = (float *)(ub + 80), lo[3], hi[3]; int64_t v0, v1; \
        double tx = eye[0] + fx * (d), ty = eye[1], tz = eye[2] + fz * (d); cam_matrix(0.0, yaw, m); \
        float l0[12] = {1, 0, 0, (float)((world) ? 0 : tx), 0, 1, 0, (float)((world) ? 0 : ty), 0, 0, 1, (float)((world) ? 0 : tz)}; memcpy(l, l0, sizeof l0); \
        for (int i = 0; i < 3; i++) { float px[3] = {tri[i][0] + (float)((world) ? tx : 0), tri[i][1] + (float)((world) ? ty : 0), tri[i][2] + (float)((world) ? tz : 0)}; \
            for (int k = 0; k < 3; k++) { vb[i * 4 + k] = px[k]; vh[i * 4 + k] = (_Float16)px[k]; } } \
        nxr_grass_vsrc vs_ = {(const uint8_t *)((h16) ? (void *)vh : (void *)vb), 4096, (h16) ? 8 : 16, (h16) != 0}; nxr_grass_bounds(&vs_, NULL, 0, 3, 0, lo, hi, &v0, &v1); \
        zmin = nxr_grass_box_w(m, (world) ? NULL : l, lo, hi); *(want) = nxr_grass_keep(n, shift, reach, zmin, &g_nxr_glod); \
        pass(&c, 2, &ga, &gb, &dep, 1.0f); gdraw(&c, prg, 256, 144, (h16) ? (void *)vh : (void *)vb, 4096, (h16) ? 8 : 16, (h16) ? 0x1d : 0x22, ub, inst, (idx) ? ib : NULL); \
        emit(&c, OP_END, 0); state_reset(); before = g_nxr_gshells; cut0 = g_nxr_gcut; submit(c.p); got = (int)(g_nxr_gshells - before); } while (0)
    uint64_t before, cut0; int got, want; double zmin;
    GRASS(1, pa, 600.0, 0, 0, 1, 0, &want);
    CHECK(n == 10 && g_nxr_gdraws == 1 && got == n && want == n && zmin > 500 && zmin < 600 && g_nxr_gmeasured == 1, "6 m away (nearest view depth %.0f, under the near distance): the draw is measured and all %d shells are drawn (%d)", zmin, n, got);
    GRASS(2, pa, 2000.0, 0, 0, 1, 0, &want); int mid = got;
    CHECK(got == want && got > 0 && got < n && g_nxr_gkeep == got && g_nxr_gn == n && g_nxr_gcut - cut0 == (uint64_t)(n - got), "20 m away (%.0f): %d of %d shells, the first ones, as the rule has it (%d)", zmin, got, n, want);
    GRASS(3, pa, 2300.0, 0, 0, 1, 0, &want);
    CHECK(got == want && got > 0 && got <= mid, "23 m away (%.0f): %d, no more than at 20 m", zmin, got);
    GRASS(4, pa, 2600.0, 0, 0, 1, 0, &want);
    CHECK(got == 0 && want == 0 && zmin > 2500 && g_nxr_gdraws == 4, "26 m away (%.0f, past the far distance): no shell at all; the draw itself is still drawn (%d shells)", zmin, got);
    GRASS(5, pa, 600.0, 0, 0, 1, 0, &want);
    CHECK(got == n, "and back at 6 m all %d again: the box kept for the mesh is the mesh's, the distance each draw's own (%d)", n, got);
    GRASS(6, pb, 2600.0, 1, 0, 1, 0, &want);
    CHECK(got == 0 && want == 0, "a vertex shader whose positions are in world space (aPosW), 26 m away: none (%d; nearest view depth %.0f)", got, zmin);
    GRASS(7, pb, 2000.0, 1, 0, 1, 1, &want);
    CHECK(got == want && got == mid, "the same 20 m away with 16-bit indices: %d, as the draw without them", got);
    GRASS(8, pa, 2000.0, 0, 1, 1, 0, &want);
    CHECK(got == want && got == mid, "local positions as 16-bit floats, 20 m away: %d", got);
    // what must keep every shell
    uint64_t meas = g_nxr_gmeasured;
    GRASS(9, pa, 2600.0, 0, 0, 2, 0, &want);
    CHECK(got == n && g_nxr_gmeasured == meas, "an instanced draw 26 m away is not measured and keeps all %d shells (%d)", n, got);
    GRASS(10, pc, 2600.0, 0, 0, 1, 0, &want);
    CHECK(got == n && g_nxr_gmeasured == meas, "a draw whose vertex shader has no position row keeps all %d (%d)", n, got);
    { mtl_set_frame(11); chain c = {{0}, 0}; cam_matrix(0.0, yaw, (float *)(ub + 16)); pass(&c, 2, &ga, &gb, &dep, 1.0f); gdraw(&c, pa, 256, 144, vb, 4096, 16, 0x16, ub, 1, NULL);   // 0x16: two 32-bit floats
      emit(&c, OP_END, 0); state_reset(); before = g_nxr_gshells; submit(c.p); got = (int)(g_nxr_gshells - before); }
    CHECK(got == n && g_nxr_gmeasured == meas, "a position that is not three floats is not read: all %d (%d)", n, got);
    g_nxr_gcull = 0; uint64_t cut1 = g_nxr_gcut;
    GRASS(12, pa, 2600.0, 0, 0, 1, 0, &want);
    CHECK(got == n && g_nxr_gmeasured == meas && g_nxr_gcut == cut1, "with the switch off the draw 26 m away gets all %d shells and nothing is measured (%d)", n, got);
    g_nxr_gcull = 1;
    unlink(shmap); unlink(table); unlink(gpath); rmdir(dir);
    printf("t_remix_ao_host grass: %d checks, %d failed (Metal validation %s, %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off", g_dev.name.UTF8String);
    return g_fail != 0;
}

int main(int argc, char **argv) { @autoreleasepool {
    setenv("DM_NVN_LAZY_CLEAR", "0", 1);   // the frames here are clears without draws, which would otherwise wait for a pass that needs them
    if (argc > 1 && !strcmp(argv[1], "grass")) return grass_main();
    if (argc > 1 && !strcmp(argv[1], "temporal")) return temporal_main();
    if (argc > 1 && !strcmp(argv[1], "ssgi")) return ssgi_main();
    crash_install();
    setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_HALF_RES_AO", "1", 1); unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_HALF_RES_AO_TUNE"); unsetenv("DM_CAMERA_BLOCK"); unsetenv("DM_HALF_RES_TEMPORAL"); unsetenv("DM_HALF_RES_SSGI"); unsetenv("DM_SHELL_GRASS"); unsetenv("DM_SHELL_GRASS_CULL"); unsetenv("DM_TEX_OVERRIDE_DIR");
    char shmap[] = "/tmp/t_remix_ao_host.shmap.XXXXXX"; int fd = mkstemp(shmap); if (fd < 0) return 2; close(fd); setenv("DM_NVN_SHMAP", shmap, 1);
    mtl_init();
    CHECK(g_nxr_ao_on && g_nxr_depth_on && g_nxr_any, "the switches are on");
    tex_t ga = mk(NVN_FORMAT_RGBA8, 256, 144), gb = mk(NVN_FORMAT_RGBA8, 256, 144), out = mk(NVN_FORMAT_RGBA8, 256, 144), dep = mk(NVN_FORMAT_DEPTH32F, 256, 144);
    tex_t ga2 = mk(NVN_FORMAT_RGBA8, 322, 182), gb2 = mk(NVN_FORMAT_RGBA8, 322, 182), out2 = mk(NVN_FORMAT_RGBA8, 322, 182), dep2 = mk(NVN_FORMAT_DEPTH32F, 322, 182);
    tex_t *all[] = {&ga, &gb, &out, &dep, &ga2, &gb2, &out2, &dep2}; for (int i = 0; i < 8; i++) mtl_tex_init(all[i]);
    uint32_t w, h;
    // frame 1: the scene depth's pass (two colour targets, depth cleared to 0.5), then a pass that may read the occlusion, then another
    mtl_set_frame(1);
    chain f = {{0}, 0}; pass(&f, 2, &ga, &gb, &dep, 0.5f); pass(&f, 1, &out, NULL, NULL, -1); pass(&f, 1, &ga, NULL, NULL, -1); emit(&f, OP_END, 0);
    submit(f.p);
    CHECK(g_nxr_depth != nil && g_nxr_depth.width == 256, "the scene depth is the two-target pass's (%lux%lu)", (unsigned long)g_nxr_depth.width, (unsigned long)g_nxr_depth.height);
    CHECK(g_nxr_ao_runs == 1, "the occlusion was computed once in the frame: for the first pass after the scene depth's, not again for the next (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    CHECK(g_nxr_ao_t[1] && g_nxr_ao_valid && g_nxr_cur[NXR_SLOT_HALF_AO - 1] == g_nxr_ao_t[1].gpuResourceID._impl && g_nxr_cur[NXR_SLOT_HALF_AO - 1] != g_nxr_fb_rid[4], "fragment texture slot 5 holds the result, not the stand-in");
    if (g_nxr_ao_t[1]) { int bad = bad_texels(0.5f, &w, &h); CHECK(w == 128 && h == 72 && g_nxr_ao_t[0].pixelFormat == MTLPixelFormatR32Float && g_nxr_ao_t[1].pixelFormat == MTLPixelFormatRG16Float, "the targets are half the scene depth's size (%ux%u)", w, h); CHECK(!bad, "every texel the host's dispatches wrote is an open visibility with the depth's key 0.5 (%d are not)", bad); }
    // frame 2: the same; the frame's own occlusion, of this frame's depth (0.25)
    mtl_set_frame(2);
    chain f2 = {{0}, 0}; pass(&f2, 2, &ga, &gb, &dep, 0.25f); pass(&f2, 1, &out, NULL, NULL, -1); emit(&f2, OP_END, 0);
    submit(f2.p);
    CHECK(g_nxr_ao_runs == 2, "a new frame computes it again (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    if (g_nxr_ao_t[1]) CHECK(!bad_texels(0.25f, &w, &h), "and it is of the new frame's depth (key 0.25)");
    // frame 3: the scene depth's pass twice with a reading pass after each: the depth changed between them, so each reading pass gets a run of its own
    mtl_set_frame(3);
    chain f3 = {{0}, 0}; pass(&f3, 2, &ga, &gb, &dep, 0.5f); pass(&f3, 1, &out, NULL, NULL, -1); pass(&f3, 2, &ga, &gb, &dep, 0.75f); pass(&f3, 1, &out, NULL, NULL, -1); emit(&f3, OP_END, 0);
    submit(f3.p);
    CHECK(g_nxr_ao_runs == 4, "a run for each depth of the frame (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    if (g_nxr_ao_t[1]) CHECK(!bad_texels(0.75f, &w, &h), "the last one is of the depth as last written (key 0.75)");
    // frame 4: a scene depth of another, odd size: the targets are made again
    mtl_set_frame(4);
    chain f4 = {{0}, 0}; pass(&f4, 2, &ga2, &gb2, &dep2, 0.5f); pass(&f4, 1, &out2, NULL, NULL, -1); emit(&f4, OP_END, 0);
    submit(f4.p);
    CHECK(g_nxr_ao_runs == 5, "another scene depth: computed (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    if (g_nxr_ao_t[1]) { int bad = bad_texels(0.5f, &w, &h); CHECK(w == 161 && h == 91 && !bad, "the targets follow the scene depth's size, 322x182 -> %ux%u, and every texel is written (%d are not)", w, h, bad); }
    // frame 5: no scene depth yet when the only pass opens: the stand-in
    mtl_set_frame(5);
    chain f5 = {{0}, 0}; pass(&f5, 1, &out, NULL, NULL, -1); emit(&f5, OP_END, 0);
    submit(f5.p);
    CHECK(g_nxr_ao_runs == 5 && !g_nxr_depth && g_nxr_cur[NXR_SLOT_HALF_AO - 1] == g_nxr_fb_rid[4], "a frame with no scene depth: nothing computed, the slot holds the 1x1 stand-in");
    // DM_HALF_RES_AO_FS: only a named fragment shader's draw asks for it, and only while there is no current result
    { NvShader *fs = [NvShader new]; strlcpy(fs->key, "765f636b8206e97c", sizeof fs->key); NvShader *other = [NvShader new]; strlcpy(other->key, "00d7aca292898f19", sizeof other->key);
      NvProg *pr = [NvProg new]; pr->sh[1] = fs; NvProg *po = [NvProg new]; po->sh[1] = other;
      CHECK(!nxr_ao_draw(pr) && !g_nxr_ao_want, "with no fragment shader named, a draw asks for nothing");
      g_nxr_aoc.nfs = 1; strlcpy(g_nxr_aoc.fs[0], "765f636b", sizeof g_nxr_aoc.fs[0]);
      g_nxr_depth = g_nxr_ao_t[1]; g_nxr_ao_valid = 0; g_nxr_ao_stale = 1;   // a scene depth and no result (no pass is open: the draw's own pass will compute it)
      CHECK(!nxr_ao_draw(po) && !g_nxr_ao_want, "a draw of a shader that is not named asks for nothing");
      CHECK(!nxr_ao_draw(pr) && g_nxr_ao_want, "a draw of a named shader asks for it; with no pass open none has to end");
      g_nxr_ao_want = 0; g_nxr_ao_valid = 1; g_nxr_ao_stale = 0;
      CHECK(!nxr_ao_draw(pr) && !g_nxr_ao_want, "with a current result it asks for nothing");
      g_nxr_depth = nil; g_nxr_aoc.nfs = 0; }
    unlink(shmap);
    printf("t_remix_ao_host: %d checks, %d failed (Metal validation %s, %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off", g_dev.name.UTF8String);
    return g_fail != 0;
} }
