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
    for (int i = 0; i < n; i++) { p_clear_color *k = emit(c, OP_CLEAR_COLOR, sizeof *k); *k = (p_clear_color){i, 0xf, {0.25f, 0.5f, 0.75f, 1}}; }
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
    unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_CAMERA_BLOCK_CUT"); setenv("DM_HALF_RES_AO_TUNE", "forget=0", 1);   // no share of the history dropped for a clip: the count is the frames a point was seen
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

int main(int argc, char **argv) { @autoreleasepool {
    if (argc > 1 && !strcmp(argv[1], "temporal")) return temporal_main();
    crash_install();
    setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_HALF_RES_AO", "1", 1); unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_HALF_RES_AO_TUNE"); unsetenv("DM_CAMERA_BLOCK"); unsetenv("DM_HALF_RES_TEMPORAL");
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
    // frame 3: the scene depth's pass twice with a reading pass between and no draw anywhere: the host lands waiting clears of the same targets as one pass, so
    // this is two passes and one run, of the depth as last written (a depth write between two reading passes needs a draw, which needs a game's shaders)
    mtl_set_frame(3);
    chain f3 = {{0}, 0}; pass(&f3, 2, &ga, &gb, &dep, 0.5f); pass(&f3, 1, &out, NULL, NULL, -1); pass(&f3, 2, &ga, &gb, &dep, 0.75f); pass(&f3, 1, &out, NULL, NULL, -1); emit(&f3, OP_END, 0);
    submit(f3.p);
    CHECK(g_nxr_ao_runs == 3, "one run for the frame (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    if (g_nxr_ao_t[1]) CHECK(!bad_texels(0.75f, &w, &h), "the last one is of the depth as last written (key 0.75)");
    // frame 4: a scene depth of another, odd size: the targets are made again
    mtl_set_frame(4);
    chain f4 = {{0}, 0}; pass(&f4, 2, &ga2, &gb2, &dep2, 0.5f); pass(&f4, 1, &out2, NULL, NULL, -1); emit(&f4, OP_END, 0);
    submit(f4.p);
    CHECK(g_nxr_ao_runs == 4, "another scene depth: computed (%llu runs)", (unsigned long long)g_nxr_ao_runs);
    if (g_nxr_ao_t[1]) { int bad = bad_texels(0.5f, &w, &h); CHECK(w == 161 && h == 91 && !bad, "the targets follow the scene depth's size, 322x182 -> %ux%u, and every texel is written (%d are not)", w, h, bad); }
    // frame 5: no scene depth yet when the only pass opens: the stand-in
    mtl_set_frame(5);
    chain f5 = {{0}, 0}; pass(&f5, 1, &out, NULL, NULL, -1); emit(&f5, OP_END, 0);
    submit(f5.p);
    CHECK(g_nxr_ao_runs == 4 && !g_nxr_depth && g_nxr_cur[NXR_SLOT_HALF_AO - 1] == g_nxr_fb_rid[4], "a frame with no scene depth: nothing computed, the slot holds the 1x1 stand-in");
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
