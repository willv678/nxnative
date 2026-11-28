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

int main(void) { @autoreleasepool {
    crash_install();
    setenv("DM_EXPOSE_SCENE_DEPTH", "1", 1); setenv("DM_HALF_RES_AO", "1", 1); unsetenv("DM_HALF_RES_AO_FS"); unsetenv("DM_HALF_RES_AO_TUNE");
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
