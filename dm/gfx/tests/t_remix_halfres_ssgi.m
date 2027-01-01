// DM_HALF_RES_SSGI, checked without a game: the host's own kernels (../msl/nxr_gi.metal, compiled here from source, and nxr_ao.metal's key) run with the constants and
// targets the host gives them (../nvn/nvn_remix_gi.h: nxr_gi_plan, nxr_gi_targets), and the fragment side of the contract (../nvn/nvn_remix_gi.metal) drawn at full size.
// The host encodes the dispatches through Metal 4's compute encoder and its argument table; here they go through the plain Metal API, the same two in the same order.
//   - the switch: unset is off, reads nothing else, and leaves the fragment argument table's slot count as it was; on, the result is slot 7;
//   - the targets are exactly half the scene depth's size, rounded up, at five sizes made one after the other (a resolution change), each run for two frames;
//   - energy: no channel of any texel is ever more than the brightest radiance in the scene, the mean gathered is no more than the mean radiance, half the light gives
//     half the bounce, a scene with no source gives exactly none, and the wall beside a sunlit floor takes the floor's colour at its foot while the floor takes none;
//   - no NaN and no infinity anywhere, from a scene and a depth that hold them;
//   - the G-buffer normal with the camera block's view rows agrees with the normal rebuilt from the depth;
//   - under a drifting camera the accumulated result is less noisy than one frame's rays, against a many-ray reference, and worse without the block's reprojection;
//   - the read: one bilinear tap gives texel (i, j) at pixel (2i, 2j), and the 1x1 stand-in reads as no bounce;
//   - GPU time of the two dispatches and the full-size read, beside DM_HALF_RES_AO's four in the same runs, at 2560x1440, 3200x1800 and 3840x2160.
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#include <math.h>
#include "../nvn/nvn_remix_gi.h"
#include "../nvn/nvn_remix_cam.h"

static int g_checks, g_fail;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static id<MTLDevice> dev; static id<MTLCommandQueue> q;
static id<MTLComputePipelineState> g_key, g_sm, g_ps[NXR_GI_PASSES]; static id<MTLRenderPipelineState> g_read;

static id<MTLTexture> tex(MTLPixelFormat pf, uint32_t w, uint32_t h, MTLTextureUsage usage, MTLStorageMode sm) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
    d.usage = usage; d.storageMode = sm; return [dev newTextureWithDescriptor:d];
}
static double run(id<MTLCommandBuffer> cb) { [cb commit]; [cb waitUntilCompleted]; if (cb.status != MTLCommandBufferStatusCompleted) { printf("FAIL: a command buffer did not complete: %s\n", cb.error.localizedDescription.UTF8String); g_fail++; } return (cb.GPUEndTime - cb.GPUStartTime) * 1e3; }
// A private texture filled from a buffer of its own texels
static id<MTLTexture> upload(MTLPixelFormat pf, const void *px, uint32_t w, uint32_t h, size_t bpp, MTLTextureUsage usage) {
    id<MTLBuffer> b = [dev newBufferWithBytes:px length:(NSUInteger)w * h * bpp options:MTLResourceStorageModeShared];
    id<MTLTexture> t = tex(pf, w, h, usage, MTLStorageModePrivate);
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:(NSUInteger)w * bpp sourceBytesPerImage:(NSUInteger)w * h * bpp sourceSize:MTLSizeMake(w, h, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    [e endEncoding]; run(cb); return t;
}
static id<MTLTexture> depth_tex(const float *raw, uint32_t w, uint32_t h) { return upload(MTLPixelFormatDepth32Float, raw, w, h, 4, MTLTextureUsageShaderRead); }
static id<MTLTexture> rgba_tex(const float *rgba, uint32_t w, uint32_t h) {   // RGBA16Float from floats
    _Float16 *px = malloc((size_t)w * h * 4 * sizeof *px); for (size_t i = 0; i < (size_t)w * h * 4; i++) px[i] = (_Float16)rgba[i];
    id<MTLTexture> t = upload(MTLPixelFormatRGBA16Float, px, w, h, 8, MTLTextureUsageShaderRead); free(px); return t;
}
static float *read_rgba(id<MTLTexture> t) {   // an RGBA16Float texture as floats (the caller frees); an R16Float one with its value in every channel
    NSUInteger w = t.width, h = t.height;
    if (t.pixelFormat == MTLPixelFormatR16Float) { id<MTLBuffer> b = [dev newBufferWithLength:w * h * 2 options:MTLResourceStorageModeShared]; id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
        [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * 2 destinationBytesPerImage:w * h * 2]; [e endEncoding]; run(cb);
        float *o = malloc(w * h * 4 * sizeof *o); const _Float16 *s = b.contents; for (NSUInteger i = 0; i < w * h * 4; i++) o[i] = (float)s[i / 4]; return o; }
    id<MTLBuffer> b = [dev newBufferWithLength:w * h * 8 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * 8 destinationBytesPerImage:w * h * 8];
    [e endEncoding]; run(cb);
    float *o = malloc(w * h * 4 * sizeof *o); const _Float16 *s = b.contents; for (NSUInteger i = 0; i < w * h * 4; i++) o[i] = (float)s[i];
    return o;
}
static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

// One scene's inputs and targets
typedef struct { uint32_t fw, fh, w, h; __strong id<MTLTexture> depth, scene, gbuf, key, T[NXR_GI_TARGETS], dummy[2]; } rig;
static void rig_make(rig *r, id<MTLTexture> depth, id<MTLTexture> scene, id<MTLTexture> gbuf, int full) {   // full: the grid as large as the depth (the cost a composite pays)
    r->fw = (uint32_t)depth.width; r->fh = (uint32_t)depth.height; r->depth = depth; r->scene = scene; r->gbuf = gbuf;
    if (full) { r->w = r->fw; r->h = r->fh; } else nxr_ao_half(r->fw, r->fh, &r->w, &r->h);
    r->key = tex(MTLPixelFormatR32Float, r->w, r->h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate);
    for (int i = 0; i < 2; i++) r->dummy[i] = tex(MTLPixelFormatRG16Float, 1, 1, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate);
    if (full) for (int i = 0; i < NXR_GI_TARGETS; i++) r->T[i] = tex(i < 3 ? MTLPixelFormatRGBA16Float : MTLPixelFormatR16Float, r->w, r->h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate);
    else if (nxr_gi_targets(dev, r->fw, r->fh, r->T)) { printf("FAIL: no targets\n"); g_fail++; }
    nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0); nxr_ao_args plan[NXR_AO_PASSES];   // DM_HALF_RES_AO's key dispatch
    nxr_ao_plan(&ao, r->fw, r->fh, r->w, r->h, depth.gpuResourceID._impl, r->key.gpuResourceID._impl, r->dummy[0].gpuResourceID._impl, r->dummy[1].gpuResourceID._impl, plan);
    id<MTLBuffer> ab = [dev newBufferWithBytes:&plan[NXR_AO_KEY] length:sizeof plan[0] options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
    [e useResource:depth usage:MTLResourceUsageRead]; [e useResource:r->key usage:MTLResourceUsageWrite]; [e useResource:r->dummy[0] usage:MTLResourceUsageRead]; [e useResource:r->dummy[1] usage:MTLResourceUsageRead];
    [e setComputePipelineState:g_key]; [e setBuffer:ab offset:0 atIndex:0];
    [e dispatchThreadgroups:MTLSizeMake((r->w + 7) / 8, (r->h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding]; run(cb);
}
// Dispatches [from, to) of one frame, as the host encodes them. cur: which of each pair is written. The GPU time in ms
static int g_reps = 1;
static double frame(rig *r, const nxr_gi_cfg *c, const nxr_ao_cfg *ao, int cur, const nxr_camera *cam, int usable, uint64_t fno, int from, int to) {
    uint64_t t[NXR_GI_TARGETS]; for (int i = 0; i < NXR_GI_TARGETS; i++) t[i] = r->T[i].gpuResourceID._impl;
    nxr_gi_plan_t p; nxr_gi_plan(c, ao, r->fw, r->fh, r->w, r->h, r->key.gpuResourceID._impl, r->scene.gpuResourceID._impl, r->gbuf ? r->gbuf.gpuResourceID._impl : 0, t, cur,
                                 cam && cam->flags[0] != 0 ? cam->wv : NULL, cam ? cam->reproj : NULL, usable, cam && cam->flags[2] != 0, fno, &p);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int rep = 0; rep < g_reps; rep++) for (int i = from; i < to; i++) {
        size_t n; const void *args = nxr_gi_plan_at(&p, i, &n);
        id<MTLBuffer> ab = [dev newBufferWithBytes:args length:n options:MTLResourceStorageModeShared];
        id<MTLTexture> dst = i == NXR_GI_TRACE ? r->T[0] : r->T[1 + cur], dst2 = i == NXR_GI_TRACE ? r->T[3 + cur] : nil;
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e useResource:r->key usage:MTLResourceUsageRead]; [e useResource:r->scene usage:MTLResourceUsageRead]; if (r->gbuf) [e useResource:r->gbuf usage:MTLResourceUsageRead];
        for (int k = 0; k < NXR_GI_TARGETS; k++) [e useResource:r->T[k] usage:r->T[k] == dst || r->T[k] == dst2 ? MTLResourceUsageWrite : MTLResourceUsageRead];
        [e setComputePipelineState:g_ps[i]]; [e setBuffer:ab offset:0 atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((nxr_gi_grid_w(c, i, r->w) + 7) / 8, (r->h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding];
    }
    return run(cb) / g_reps;
}
// nxr_half_gi_read drawn over a fw x fh target. *ms: the pass's GPU time
static id<MTLTexture> read_full(id<MTLTexture> gi, uint32_t fw, uint32_t fh, double *ms) {
    id<MTLTexture> o = tex(MTLPixelFormatRGBA16Float, fw, fh, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, MTLStorageModePrivate);
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = o; rp.colorAttachments[0].loadAction = MTLLoadActionDontCare; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int r = 0; r < g_reps; r++) {
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        [e setRenderPipelineState:g_read]; [e setFragmentTexture:gi atIndex:NXR_SLOT_HALF_GI];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [e endEncoding];
    }
    double m = run(cb) / g_reps; if (ms) *ms = m;
    return o;
}

// A floor one unit under the eye that meets a wall `wall` units away, seen with a vertical field of view of 2 * atan(0.4142): reversed depth 0.1 / distance, and a lit
// scene: the floor sunlit (2, 1.6, 1) times `sun`, the wall dim. Returns the row the two meet in
#define SUN_R 2.0f
static int corner(uint32_t w, uint32_t h, float wall, int bumps, float sun, float dim, float **raw, float **rgba) {
    float *z = malloc((size_t)w * h * sizeof *z), *c = malloc((size_t)w * h * 4 * sizeof *c); int meet = 0;
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        float ny = ((float)y + 0.5f) / (float)h * 2 - 1, d = wall; int fl = 0;
        if (ny > 0) { float f = 1.0f / (ny * 0.4142f); if (f < d) { d = f; fl = 1; } }
        if (!fl) meet = (int)y + 1;
        if (bumps) d *= 1.0f + 0.02f * sinf((float)x * 0.11f) * sinf((float)y * 0.13f);
        size_t i = (size_t)y * w + x; z[i] = 0.1f / d;
        c[i * 4] = fl ? SUN_R * sun : dim; c[i * 4 + 1] = fl ? 1.6f * sun : dim; c[i * 4 + 2] = fl ? 1.0f * sun : dim; c[i * 4 + 3] = 1;
    }
    *raw = z; *rgba = c; return meet;
}

static void t_switch(void) {
    nxr_gi_cfg c; char err[64];
    CHECK(nxr_gi_cfg_parse(NULL, "rays=4", &c, err, sizeof err) == 0 && !c.on && !c.rays, "unset: off, and the settings are not read");
    CHECK(nxr_gi_cfg_parse("0", NULL, &c, err, sizeof err) == 0 && !c.on, "0: off");
    CHECK(nxr_ft_slots_gi(0, 0, 0, 0, 0) == 1 && nxr_ft_slots_gi(1, 0, 0, 0, 0) == 4 && nxr_ft_slots_gi(1, 1, 0, 0, 0) == 5 && nxr_ft_slots_gi(1, 0, 1, 0, 0) == 6 && nxr_ft_slots_gi(1, 0, 1, 1, 0) == 7, "off: the fragment argument table has the slots it had");
    CHECK(nxr_ft_slots_gi(1, 0, 0, 0, 1) == 4 && nxr_ft_slots_gi(0, 0, 1, 0, 1) == 1, "without DM_HALF_RES_AO the switch adds no slot");
    CHECK(nxr_ft_slots_gi(1, 0, 1, 0, 1) == 8 && nxr_ft_slots_gi(1, 1, 1, 1, 1) == 8 && NXR_SLOT_HALF_GI == 7 && NXR_SLOT_HALF_GI == NXR_SLOT_HALF_PREV + 1, "on: eight slots, the result in slot 7, the next after the history's");
    CHECK(nxr_gi_cfg_parse("1", NULL, &c, err, sizeof err) == 0 && c.on && c.rays == 2 && c.steps == 4 && c.reach == 0.6f && c.cone == 0.9f && c.normal == 1 && c.checker == 1 && c.sharp == 33 && c.frames == 16 && c.exposure == 1 && c.zoff == 0, "1: on, with the defaults");
    CHECK(nxr_gi_cfg_parse("1", "rays=4,steps=6 reach=0.4,cone=0.8,bias=0.01,src=0.2,srcfull=0.5,clamp=2,exposure=1.5,edge=0.1,zoff=0.0001667,kmin=0.002,normal=2,checker=0,sharp=50,frames=8,gamma=2,depthtol=0.05,forget=0.25,floor=0.5", &c, err, sizeof err) == 0
          && c.rays == 4 && c.steps == 6 && c.reach == 0.4f && c.cone == 0.8f && c.bias == 0.01f && c.src_lo == 0.2f && c.src_hi == 0.5f && c.lclamp == 2 && c.exposure == 1.5f && c.edge == 0.1f && c.zoff == 0.0001667f && c.kmin == 0.002f
          && c.normal == 2 && c.checker == 0 && c.sharp == 50 && c.frames == 8 && c.gamma == 2 && c.depthtol == 0.05f && c.forget == 0.25f && c.floor_k == 0.5f, "every setting is taken");
    CHECK(nxr_gi_cfg_parse("1", "rays=9,steps=5", &c, err, sizeof err) == -1 && !strcmp(err, "rays=9") && c.rays == 2 && c.steps == 5, "a value out of range is refused by name and the rest is kept");
    CHECK(nxr_gi_cfg_parse("1", "blur=2", &c, err, sizeof err) == -1 && !strcmp(err, "blur=2"), "an unknown setting is refused");
    CHECK(nxr_gi_cfg_parse("1", "src=2", &c, err, sizeof err) == 0 && c.src_hi > c.src_lo, "a source threshold over the default full one moves that up with it");
}

// Every texel of every target after a frame: finite and not negative; on the far plane everything is 0; elsewhere the rays' A and the kept key are the depth's key
// and the result's A a frame count
static int targets_bad(rig *r, int cur, const float *raw, int *sky_bad, int *key_bad) {
    int bad = 0; *sky_bad = *key_bad = 0;
    for (int k = 0; k < NXR_GI_TARGETS; k++) { float *v = read_rgba(r->T[k]);
        for (size_t i = 0; i < (size_t)r->w * r->h * 4; i++) bad += !isfinite(v[i]) || v[i] < 0;
        if (k == 0 || k == 1 + cur || k == 3 + cur) for (uint32_t y = 0; y < r->h; y++) for (uint32_t x = 0; x < r->w; x++) { size_t i = (size_t)y * r->w + x; float kk = raw[(size_t)(2 * y) * r->fw + 2 * x];
            if (kk <= 0) *sky_bad += v[i * 4] != 0 || v[i * 4 + 1] != 0 || v[i * 4 + 2] != 0 || v[i * 4 + 3] != 0;
            else if (k != 1 + cur) *key_bad += fabsf(v[i * 4 + 3] - kk) > kk * 0.002f;
            else *key_bad += !(v[i * 4 + 3] >= 1 && v[i * 4 + 3] <= 16); }
        free(v); }
    return bad;
}

static void t_targets(void) {
    static const uint32_t sizes[][2] = {{1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}, {1281, 721}, {1920, 1080}};
    nxr_gi_cfg c; nxr_gi_cfg_parse("1", NULL, &c, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    NSUInteger before = dev.currentAllocatedSize;
    { nxr_gi_cfg off; nxr_gi_cfg_parse(NULL, NULL, &off, NULL, 0); CHECK(!off.on && dev.currentAllocatedSize == before, "unset: nothing is allocated on the device"); }
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) @autoreleasepool {   // one set after the other, as a resolution change makes them
        uint32_t fw = sizes[i][0], fh = sizes[i][1], w, h; nxr_ao_half(fw, fh, &w, &h);
        float *raw, *rgba; corner(fw, fh, 6, 0, 1, 0.02f, &raw, &rgba);
        for (uint32_t y = 0; y < fh / 5; y++) for (uint32_t x = 0; x < fw; x++) raw[(size_t)y * fw + x] = 0;   // a band of sky
        rig r = {0}; rig_make(&r, depth_tex(raw, fw, fh), rgba_tex(rgba, fw, fh), nil, 0);
        int ok = 1; for (int k = 0; k < NXR_GI_TARGETS; k++) ok = ok && r.T[k] && r.T[k].width == w && r.T[k].height == h && r.T[k].pixelFormat == (k < 3 ? MTLPixelFormatRGBA16Float : MTLPixelFormatR16Float) && r.T[k].mipmapLevelCount == 1 && r.T[k].storageMode == MTLStorageModePrivate;
        CHECK(ok, "%ux%u: three RGBA16Float and two R16Float targets of exactly %ux%u, private", fw, fh, w, h);
        frame(&r, &c, &ao, 0, NULL, 0, 0, 0, NXR_GI_PASSES);                    // the first frame at this size: no history
        nxr_camera still = {.flags = {1, 1, 1, 0}}; still.reproj[0] = still.reproj[5] = still.reproj[10] = still.reproj[15] = 1;
        frame(&r, &c, &ao, 1, &still, 1, 1, 0, NXR_GI_PASSES);    // the second: it reads the first's
        int sky, key, bad = targets_bad(&r, 1, raw, &sky, &key); float *v = read_rgba(r.T[2]); double cnt = 0, lit = 0; int n = 0;
        for (uint32_t y = h / 4; y < h; y++) for (uint32_t x = 0; x < w; x++, n++) { cnt += v[((size_t)y * w + x) * 4 + 3]; lit += v[((size_t)y * w + x) * 4]; }
        CHECK(!bad && !sky && !key, "%ux%u: after two frames every texel of the five targets is finite, the sky's are 0, the rays' A and the kept key are the depth's key and the result's A a frame count, the last row and column included (%d, %d, %d are not)", fw, fh, bad, sky, key);
        CHECK(cnt / n > 1.5 && lit > 0, "%ux%u: the second frame took the first's history (%.2f frames accumulated on average) and found a bounce", fw, fh, cnt / n);
        free(v); free(raw); free(rgba);
    }
}

static void stats(const float *v, uint32_t w, uint32_t y0, uint32_t y1, uint32_t x0, uint32_t x1, double mean[3]) {
    mean[0] = mean[1] = mean[2] = 0; int n = 0;
    for (uint32_t y = y0; y < y1; y++) for (uint32_t x = x0; x < x1; x++, n++) for (int k = 0; k < 3; k++) mean[k] += v[((size_t)y * w + x) * 4 + k];
    for (int k = 0; k < 3; k++) mean[k] /= n ? n : 1;
}
static void t_energy(void) {
    enum { FW = 1280, FH = 720 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_gi_cfg c; nxr_gi_cfg_parse("1", "rays=4,checker=0", &c, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    float *raw, *rgba; int meet = corner(FW, FH, 6, 0, 1, 0.02f, &raw, &rgba) / 2;
    id<MTLTexture> d = depth_tex(raw, FW, FH); rig r = {0}; rig_make(&r, d, rgba_tex(rgba, FW, FH), nil, 0);
    frame(&r, &c, &ao, 0, NULL, 0, 0, 0, NXR_GI_PASSES);
    float *one = read_rgba(r.T[1]), *v = read_rgba(r.T[0]);   // the result, and the rays alone
    float top[3] = {0, 0, 0}; double sum[3] = {0, 0, 0}, src[3] = {0, 0, 0}; int bad = 0;
    for (size_t i = 0; i < (size_t)w * h; i++) for (int k = 0; k < 3; k++) { float x = v[i * 4 + k]; bad += !isfinite(x) || x < 0; if (x > top[k]) top[k] = x; sum[k] += x; }
    for (size_t i = 0; i < (size_t)FW * FH; i++) for (int k = 0; k < 3; k++) src[k] += rgba[i * 4 + k];
    for (int k = 0; k < 3; k++) { sum[k] /= (double)w * h; src[k] /= (double)FW * FH; }
    CHECK(!bad && top[0] <= SUN_R * 1.001f && top[1] <= 1.6f * 1.001f && top[2] <= 1.0f * 1.001f, "no texel gathers more than the brightest radiance in the scene, a channel at a time (largest %.3f %.3f %.3f of %.1f 1.6 1.0)", top[0], top[1], top[2], SUN_R);
    CHECK(sum[0] <= src[0] && sum[1] <= src[1] && sum[2] <= src[2] && sum[0] > 0, "the mean gathered (%.4f %.4f %.4f) is no more than the scene's mean radiance (%.3f %.3f %.3f)", sum[0], sum[1], sum[2], src[0], src[1], src[2]);
    double foot[3], high[3], floor_[3];
    stats(v, w, (uint32_t)meet - 12, (uint32_t)meet - 2, w / 4, w * 3 / 4, foot); stats(v, w, 4, 40, w / 4, w * 3 / 4, high); stats(v, w, (uint32_t)meet + 30, h - 4, w / 4, w * 3 / 4, floor_);
    CHECK(foot[0] > 0.05 && foot[0] > high[0] * 2 && floor_[0] < foot[0] * 0.05, "the wall's foot beside the sunlit floor takes a bounce (%.3f), more than the wall high up (%.3f); the floor itself, which sees only the dim wall, takes none (%.4f)", foot[0], high[0], floor_[0]);
    CHECK(fabs(foot[1] / foot[0] - 1.6 / SUN_R) < 0.02 && fabs(foot[2] / foot[0] - 1.0 / SUN_R) < 0.02, "and it has the floor's colour (green / red %.3f, blue / red %.3f; the floor's are 0.800 and 0.500)", foot[1] / foot[0], foot[2] / foot[0]);
    // through the history and the blur the bound holds as well: both only average
    float tb[3] = {0, 0, 0}; for (int f = 0; f < 4; f++) { nxr_camera still = {.flags = {1, 1, 1, 0}}; still.reproj[0] = still.reproj[5] = still.reproj[10] = still.reproj[15] = 1; frame(&r, &c, &ao, f & 1, &still, f > 0, (uint64_t)f, 0, NXR_GI_PASSES); }
    float *b = read_rgba(r.T[1 + 1]); for (size_t i = 0; i < (size_t)w * h; i++) for (int k = 0; k < 3; k++) if (b[i * 4 + k] > tb[k]) tb[k] = b[i * 4 + k];
    id<MTLTexture> fullt = read_full(r.T[1 + 1], FW, FH, NULL); float *fr = read_rgba(fullt); float tf[3] = {0, 0, 0}; for (size_t i = 0; i < (size_t)FW * FH; i++) for (int k = 0; k < 3; k++) if (fr[i * 4 + k] > tf[k]) tf[k] = fr[i * 4 + k];
    CHECK(tb[0] <= top[0] * 1.2f + 0.01f && tb[0] <= SUN_R && tf[0] <= tb[0] * 1.001f && tf[1] <= tb[1] * 1.001f && tf[2] <= tb[2] * 1.001f, "accumulated, blurred and read at full size it stays under the same bound (largest red %.3f in the result, %.3f as read; %.3f in one frame's rays)", tb[0], tf[0], top[0]);
    free(b); free(fr);
    {   // the checkerboard: rays for half the texels, and every texel's result the same on average as with rays for all
        nxr_gi_cfg cc; nxr_gi_cfg_parse("1", "rays=4", &cc, NULL, 0); rig rc = {0}; rig_make(&rc, d, r.scene, nil, 0); double mc[3], mf[3], rays_c[3], rays_f[3]; int holes = 0, wrong = 0;
        frame(&rc, &cc, &ao, 0, NULL, 0, 6, 0, NXR_GI_PASSES); float *ry = read_rgba(rc.T[0]), *rs = read_rgba(rc.T[1]);
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) { size_t i = (size_t)y * w + x; if (((x + y) & 1) && (ry[i * 4] != 0 || ry[i * 4 + 1] != 0)) wrong++; if (ry[i * 4 + 3] > 0 && rs[i * 4 + 3] != 1) holes++; }
        stats(rs, w, (uint32_t)meet - 12, (uint32_t)meet - 2, w / 4, w * 3 / 4, mc); stats(one, w, (uint32_t)meet - 12, (uint32_t)meet - 2, w / 4, w * 3 / 4, mf);
        stats(ry, w, 0, h, 0, w, rays_c); stats(v, w, 0, h, 0, w, rays_f);
        CHECK(!wrong && !holes && cc.checker == 1, "the checkerboard (the default): only the texels of the frame's half have rays (%d others do), and every texel of a surface has a result (%d have none)", wrong, holes);
        CHECK(fabs(rays_c[0] / rays_f[0] - 0.5) < 0.03 && fabs(mc[0] / mf[0] - 1) < 0.08, "half the rays' sum (%.3f of it), and at the wall's foot the same result as with rays for every texel (%.4f against %.4f)", rays_c[0] / rays_f[0], mc[0], mf[0]);
        frame(&rc, &cc, &ao, 1, NULL, 0, 7, 0, NXR_GI_PASSES); float *ry2 = read_rgba(rc.T[0]); wrong = 0;
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) { size_t i = (size_t)y * w + x; if (!((x + y) & 1) && (ry2[i * 4] != 0 || ry2[i * 4 + 1] != 0)) wrong++; }
        CHECK(!wrong, "the next frame has the other half (%d texels of the first half have rays)", wrong);
        free(ry); free(rs); free(ry2); }
    // half the light: half the bounce (the floor is a full source at both)
    float *raw2, *rgba2; corner(FW, FH, 6, 0, 0.5f, 0.02f, &raw2, &rgba2); rig r2 = {0}; rig_make(&r2, d, rgba_tex(rgba2, FW, FH), nil, 0);
    frame(&r2, &c, &ao, 0, NULL, 0, 0, 0, NXR_GI_TRACE + 1); float *v2 = read_rgba(r2.T[0]); double worst = 0;
    for (size_t i = 0; i < (size_t)w * h * 4; i++) if (i % 4 != 3) worst = fmax(worst, fabs((double)v2[i] - 0.5 * (double)v[i]));
    CHECK(worst < 0.004, "half the light gives half the bounce in every texel (largest difference %.4f)", worst);
    // a scene with no source (everything under the threshold): exactly nothing
    float *raw3, *rgba3; corner(FW, FH, 6, 0, 0.1f, 0.02f, &raw3, &rgba3); rig r3 = {0}; rig_make(&r3, d, rgba_tex(rgba3, FW, FH), nil, 0);
    frame(&r3, &c, &ao, 0, NULL, 0, 0, 0, NXR_GI_PASSES); float *v3 = read_rgba(r3.T[1]); int lit = 0; for (size_t i = 0; i < (size_t)w * h * 4; i++) if (i % 4 != 3) lit += v3[i] != 0;
    CHECK(!lit, "a scene whose brightest surface is under the source threshold bounces exactly nothing (%d values are not 0)", lit);
    free(one); free(v); free(v2); free(v3); free(raw); free(rgba); free(raw2); free(rgba2); free(raw3); free(rgba3);
}

static void t_nan(void) {
    enum { FW = 640, FH = 362 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_gi_cfg c; nxr_gi_cfg_parse("1", "rays=4,normal=1", &c, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    float *raw, *rgba; corner(FW, FH, 6, 1, 1, 0.02f, &raw, &rgba); float *gb = calloc((size_t)FW * FH * 4, sizeof *gb); uint64_t s = 5;
    for (size_t i = 0; i < (size_t)FW * FH; i++) {   // patches of what a real frame can hold, and of what it should not
        s = s * 6364136223846793005ull + 1442695040888963407ull; unsigned rnd = (unsigned)(s >> 40) & 1023, blk = (unsigned)((i % FW) / 32 + (i / FW) / 32 * 7) % 9;
        if (blk == 1) rgba[i * 4] = NAN; else if (blk == 2) rgba[i * 4 + 1] = INFINITY; else if (blk == 3) rgba[i * 4 + 2] = -5; else if (blk == 4) { rgba[i * 4] = 60000; rgba[i * 4 + 1] = 60000; }
        if (rnd < 8) raw[i] = 0; else if (rnd < 16) raw[i] = 1; else if (rnd < 24) raw[i] = 1e-30f; else if (rnd < 28) raw[i] = NAN;
        gb[i * 4] = blk == 5 ? NAN : blk == 6 ? 0 : 0.5f; gb[i * 4 + 1] = blk == 6 ? 0 : 1.0f;   // the floor's normal, zeros, NaN
    }
    rig r = {0}; rig_make(&r, depth_tex(raw, FW, FH), rgba_tex(rgba, FW, FH), rgba_tex(gb, FW, FH), 0);
    nxr_camera cam = {.wv = {{1, 0, 0, 0}, {0, 0.9f, 0.436f, 0}, {0, -0.436f, 0.9f, 0}}, .flags = {1, 1, 0, 0}}; cam.reproj[0] = cam.reproj[5] = cam.reproj[10] = cam.reproj[15] = 1; cam.reproj[12] = 0.01f;
    int bad = 0, found = 0;
    for (int f = 0; f < 3; f++) frame(&r, &c, &ao, f & 1, &cam, f > 0, (uint64_t)f, 0, NXR_GI_PASSES);
    for (int k = 0; k < NXR_GI_TARGETS; k++) { float *v = read_rgba(r.T[k]); for (size_t i = 0; i < (size_t)w * h * 4; i++) { bad += !isfinite(v[i]) || v[i] < 0; found += v[i] > 0 && i % 4 == 0; } free(v); }
    float *fr = read_rgba(read_full(r.T[1], FW, FH, NULL)); int badf = 0; for (size_t i = 0; i < (size_t)FW * FH * 4; i++) badf += !isfinite(fr[i]) || fr[i] < 0; free(fr);
    CHECK(!bad && !badf && found > 100, "a scene with NaN, infinity, negative and 60000 patches, a depth with 0, 1, 1e-30 and NaN texels, a G-buffer with zeros and NaN: after three frames no texel of the five targets, nor of the full-size read, is NaN, infinite or negative (%d and %d are; %d found a bounce)", bad, badf, found);
    cam.reproj[15] = NAN; cam.reproj[3] = INFINITY; frame(&r, &c, &ao, 1, &cam, 1, 0, 0, NXR_GI_PASSES);
    bad = 0; for (int k = 0; k < NXR_GI_TARGETS; k++) { float *v = read_rgba(r.T[k]); for (size_t i = 0; i < (size_t)w * h * 4; i++) bad += !isfinite(v[i]) || v[i] < 0; free(v); }
    CHECK(!bad, "nor with a reprojection matrix that holds NaN and infinity (%d are)", bad);
    free(raw); free(rgba); free(gb);
}

// ---------- A camera as Fire Emblem: Three Houses' (t_remix_halfres_ao.m), over a sunlit ground that meets a dim wall ----------
static void cam_w2p(const double eye[3], double yaw, double pitch, double out[16]) {
    const double tanf = 0.36397, aspect = 16.0 / 9, zn = 25, zf = 150000, a = -(zf + zn) / (zf - zn), b = 2 * zf * zn / (zf - zn);
    double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    double r[3][4] = {{cy, 0, -sy, 0}, {-sp * sy, cp, -sp * cy, 0}, {cp * sy, sp, cp * cy, 0}};
    for (int k = 0; k < 3; k++) r[k][3] = -(r[k][0] * eye[0] + r[k][1] * eye[1] + r[k][2] * eye[2]);
    double P[4][4] = {{1 / (tanf * aspect), 0, 0, 0}, {0, 1 / tanf, 0, 0}, {0, 0, -a, b}, {0, 0, -1, 0}};
    for (int row = 0; row < 4; row++) for (int col = 0; col < 4; col++) { double v = 0; for (int k = 0; k < 3; k++) v += P[row][k] * r[k][col]; if (col == 3) v += P[row][3]; out[4 * col + row] = v; }
}
#define WALL_Z (-27700.0)   // the wall's plane, 7 m in front of the camera's first place; it stands 3 m high
// The world point a pixel sees, its raw depth and what it is (0 sky, 1 ground, 2 wall)
static int see(const double inv[16], const double m[16], double u, double v, double P[3], double *raw) {
    double n0[4] = {u * 2 - 1, 1 - v * 2, 1, 1}, n1[4] = {u * 2 - 1, 1 - v * 2, 0, 1}, a[4], b[4];
    for (int k = 0; k < 4; k++) { a[k] = inv[k] * n0[0] + inv[4 + k] * n0[1] + inv[8 + k] * n0[2] + inv[12 + k]; b[k] = inv[k] * n1[0] + inv[4 + k] * n1[1] + inv[8 + k] * n1[2] + inv[12 + k]; }
    double A[3] = {a[0] / a[3], a[1] / a[3], a[2] / a[3]}, D[3] = {b[0] / b[3] - A[0], b[1] / b[3] - A[1], b[2] / b[3] - A[2]}, best = 1e30; int what = 0;
    if (D[1] < -1e-12) { double t = -A[1] / D[1]; if (t > 0 && t < best) { best = t; what = 1; } }
    if (D[2] < -1e-12) { double t = (WALL_Z - A[2]) / D[2], y = A[1] + t * D[1]; if (t > 0 && t < best && y >= 0 && y <= 300) { best = t; what = 2; } }
    *raw = 0; if (!what) return 0;
    for (int k = 0; k < 3; k++) P[k] = A[k] + best * D[k];
    double c[4]; for (int r = 0; r < 4; r++) c[r] = m[r] * P[0] + m[4 + r] * P[1] + m[8 + r] * P[2] + m[12 + r];
    if (c[3] <= 0) return 0;
    *raw = 0.5 + 0.5 * c[2] / c[3]; if (*raw <= 0.0005) { *raw = 0; return 0; }
    return what;
}
// One frame's depth, lit scene and G-buffer normal (octahedral in xy) under camera m
static void world_frame(const double m[16], const double inv[16], uint32_t fw, uint32_t fh, float *raw, float *rgba, float *gb) {
    for (uint32_t y = 0; y < fh; y++) for (uint32_t x = 0; x < fw; x++) {
        double P[3] = {0, 0, 0}, rw; int what = see(inv, m, (x + 0.5) / fw, (y + 0.5) / fh, P, &rw); size_t i = (size_t)y * fw + x;
        raw[i] = (float)rw; float sun = what == 1 && sin(P[0] / 90) * sin(P[2] / 90) > -0.2 ? 1 : 0;   // sunlit patches fixed to the ground
        float c[3] = {what == 1 ? 0.06f + sun * 1.9f : 0.05f, what == 1 ? 0.06f + sun * 1.5f : 0.05f, what == 1 ? 0.06f + sun * 0.9f : 0.05f};
        if (!what) c[0] = c[1] = c[2] = 4;   // the sky is bright, and no source: no ray ends on it
        memcpy(rgba + i * 4, c, sizeof c); rgba[i * 4 + 3] = 1;
        gb[i * 4] = 0.5f; gb[i * 4 + 1] = what == 1 ? 1.0f : 0.5f; gb[i * 4 + 2] = 0; gb[i * 4 + 3] = 0;   // (0, 1, 0) the ground, (0, 0, 1) the wall
    }
}
// Frames of the camera drifting, the chain accumulating. track: reproj from the camera block (1) or the identity although the camera moves (0). The last frame's mean
// error against a many-ray reference of that frame: of one frame's rays (*e_raw), of one frame's rays blurred, with no history (*e_out), and of the accumulated result (*e_acc), over the wall's foot
static void drift(int track, int use_gbuf, const char *tune, double speed, int frames, uint32_t fw, uint32_t fh, double *e_raw, double *e_acc, double *e_out, double *counts, double *signal, double *nrm_diff) {
    uint32_t w, h; nxr_ao_half(fw, fh, &w, &h);
    char tn[128]; snprintf(tn, sizeof tn, "zoff=0.0001667%s%s", tune ? "," : "", tune ? tune : ""); nxr_gi_cfg c; nxr_gi_cfg_parse("1", tn, &c, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", "fov=0.36397", NULL, &ao, NULL, 0);
    float *raw = malloc((size_t)fw * fh * sizeof *raw), *rgba = malloc((size_t)fw * fh * 4 * sizeof *rgba), *gb = malloc((size_t)fw * fh * 4 * sizeof *gb);
    nxr_cam_state st = {0}; nxr_cam_rule rule = nxr_cam_rule_default(); nxr_camera b;
    double eye[3] = {30000, 150, -27000}, yaw = 0.05, pitch = 0.30, m[16], inv[16]; float mf[16];
    rig r = {0}; __strong id<MTLTexture> T[NXR_GI_TARGETS] = {nil}; *nrm_diff = 0;
    for (int f = 0; f < frames; f++) @autoreleasepool {
        if (f) { eye[0] += speed; eye[2] -= 2; yaw += 0.002; }
        cam_w2p(eye, yaw, pitch, m); for (int i = 0; i < 16; i++) mf[i] = (float)m[i]; double mm[16]; for (int i = 0; i < 16; i++) mm[i] = (double)mf[i]; nxr_cam_inverse(mm, inv);
        nxr_cam_block(&st, mf, 700 + (uint64_t)f, &rule, &b);
        world_frame(mm, inv, fw, fh, raw, rgba, gb);
        rig n = {0}; rig_make(&n, depth_tex(raw, fw, fh), rgba_tex(rgba, fw, fh), use_gbuf ? rgba_tex(gb, fw, fh) : nil, 0);
        if (f) for (int k = 0; k < NXR_GI_TARGETS; k++) n.T[k] = T[k];   // the targets live across frames; the inputs are each frame's own
        for (int k = 0; k < NXR_GI_TARGETS; k++) T[k] = n.T[k];
        r = n;
        nxr_camera use = b; if (!track) { memset(use.reproj, 0, sizeof use.reproj); use.reproj[0] = use.reproj[5] = use.reproj[10] = use.reproj[15] = 1; }
        frame(&r, &c, &ao, f & 1, &use, f > 0 && b.flags[1] != 0, (uint64_t)f, 0, NXR_GI_PASSES);
    }
    int cur = (frames - 1) & 1; float *acc = read_rgba(r.T[1 + cur]), *out;
    // the reference: this frame's rays 64 times over with other noise, in targets of its own; and one frame's rays
    rig ref = r; for (int k = 0; k < NXR_GI_TARGETS; k++) ref.T[k] = nil; nxr_gi_targets(dev, fw, fh, ref.T);
    nxr_gi_cfg cdef = c; c.checker = 0;   // the reference and the one frame it is compared with: rays for every texel
    double *mean = calloc((size_t)w * h * 3, sizeof *mean); float *one = NULL;
    for (int s = 0; s < 64; s++) { frame(&ref, &c, &ao, 0, &b, 0, 1000 + (uint64_t)s, 0, NXR_GI_TRACE + 1); float *v = read_rgba(ref.T[0]);
        for (size_t i = 0; i < (size_t)w * h; i++) for (int k = 0; k < 3; k++) mean[i * 3 + k] += v[i * 4 + k] / 64.0;
        if (s == 0) one = v; else free(v); }
    frame(&ref, &cdef, &ao, 0, &b, 0, 1000, 0, NXR_GI_PASSES); out = read_rgba(ref.T[1]);   // one frame through the blur alone, as the host runs it (the checkerboard)
    if (use_gbuf) {   // the same rays with the normals rebuilt from the depth: the two agree where the G-buffer's convention and the block's view rows are right
        rig nd = ref; nd.gbuf = nil; double *m2 = calloc((size_t)w * h * 3, sizeof *m2), a = 0, d = 0;
        for (int s = 0; s < 64; s++) { frame(&nd, &c, &ao, 0, &b, 0, 1000 + (uint64_t)s, 0, NXR_GI_TRACE + 1); float *v = read_rgba(nd.T[0]); for (size_t i = 0; i < (size_t)w * h; i++) m2[i * 3] += v[i * 4] / 64.0; free(v); }
        for (uint32_t y = 4; y < h - 4; y++) for (uint32_t x = 4; x < w - 4; x++) { size_t i = (size_t)y * w + x; a += mean[i * 3]; d += fabs(mean[i * 3] - m2[i * 3]); }
        *nrm_diff = a > 0 ? d / a : 1; free(m2);
    }
    double er = 0, ea = 0, eo = 0, cn = 0, sg = 0; int n = 0;
    for (uint32_t y = h / 8; y < h * 7 / 8; y++) for (uint32_t x = w / 4; x < w * 3 / 4; x++) { size_t i = (size_t)y * w + x; if (!(mean[i * 3] > 0.02)) continue;   // where there is a bounce to speak of
        for (int k = 0; k < 3; k++) { er += fabs(one[i * 4 + k] - mean[i * 3 + k]); ea += fabs(acc[i * 4 + k] - mean[i * 3 + k]); eo += fabs(out[i * 4 + k] - mean[i * 3 + k]); sg += mean[i * 3 + k]; }
        cn += acc[i * 4 + 3]; n++; }
    *e_raw = er / (3.0 * n); *e_acc = ea / (3.0 * n); *e_out = eo / (3.0 * n); *counts = cn / n; *signal = sg / (3.0 * n);
    free(acc); free(out); free(one); free(mean); free(raw); free(rgba); free(gb);
}
// A still camera on the corner: 16 frames with the floor sunlit, then the sun gone. What is left of the bounce at the wall's foot, as a share of what it was, after
// `dark` frames
static double lights_out(const char *tune, int dark) {
    enum { FW = 640, FH = 360 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_gi_cfg c; nxr_gi_cfg_parse("1", tune, &c, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    float *raw, *lit, *raw2, *off; int meet = corner(FW, FH, 6, 0, 1, 0.02f, &raw, &lit) / 2; corner(FW, FH, 6, 0, 0.1f, 0.02f, &raw2, &off);
    id<MTLTexture> d = depth_tex(raw, FW, FH); rig r = {0}; rig_make(&r, d, rgba_tex(lit, FW, FH), nil, 0); id<MTLTexture> dark_scene = rgba_tex(off, FW, FH);
    nxr_camera still = {.flags = {1, 1, 1, 0}}; still.reproj[0] = still.reproj[5] = still.reproj[10] = still.reproj[15] = 1; double was[3], is[3];
    for (int f = 0; f < 16 + dark; f++) { if (f == 16) { float *v = read_rgba(r.T[1 + ((f - 1) & 1)]); stats(v, w, (uint32_t)meet - 10, (uint32_t)meet - 2, w / 4, w * 3 / 4, was); free(v); r.scene = dark_scene; }
        frame(&r, &c, &ao, f & 1, &still, f > 0, (uint64_t)f, 0, NXR_GI_PASSES); }
    float *v = read_rgba(r.T[1 + ((16 + dark - 1) & 1)]); stats(v, w, (uint32_t)meet - 10, (uint32_t)meet - 2, w / 4, w * 3 / 4, is); free(v);
    free(raw); free(lit); free(raw2); free(off);
    return was[0] > 0 ? is[0] / was[0] : 1;
}
static void t_temporal(void) {
    double er, ea, eo, cn, sg, nd, er0, ea0, eo0, cn0, sg0, nd0, er1, ea1, eo1, cn1, sg1, nd1, er2, ea2, eo2, cn2, sg2, nd2, er3, ea3, eo3, cn3, sg3, nd3;
    drift(1, 1, NULL, 6, 16, 480, 270, &er, &ea, &eo, &cn, &sg, &nd);
    drift(1, 0, NULL, 6, 16, 480, 270, &er1, &ea1, &eo1, &cn1, &sg1, &nd1);
    drift(1, 1, "checker=0", 6, 16, 480, 270, &er2, &ea2, &eo2, &cn2, &sg2, &nd2);
    drift(1, 1, "rays=8,checker=0", 30, 16, 480, 270, &er3, &ea3, &eo3, &cn3, &sg3, &nd3);   // many rays: what is left is where the history was read
    drift(0, 1, "rays=8,checker=0", 30, 16, 480, 270, &er0, &ea0, &eo0, &cn0, &sg0, &nd0);
    printf("bounce over 16 frames of a camera drifting about 6 half-size texels a frame, where the wall takes one (mean %.3f): mean error against 64 frames' rays %.4f for one frame's, %.4f for one frame of the checkerboard blurred, %.4f accumulated (%.1f frames on average); with normals from the depth %.4f; with rays for every texel %.4f. Drifting 30 texels a frame with 8 rays for every texel: %.4f, and %.4f with no reprojection\n",
           sg, er, eo, ea, cn, ea1, ea2, ea3, ea0);
    CHECK(sg > 0.03, "the wall's foot takes a bounce from the sunlit ground (mean %.4f)", sg);
    CHECK(eo < er * 0.8, "one frame of the checkerboard through the 3x3 blur is already less noisy than a frame of rays for every texel (%.4f against %.4f)", eo, er);
    CHECK(ea < er * 0.25 && ea < eo * 0.6, "the accumulated bounce is less than a quarter as noisy as one frame's rays, and well under one frame's blurred (%.4f against %.4f and %.4f)", ea, er, eo);
    CHECK(cn > 12, "the history is followed across the drift (%.1f frames accumulated on average of 16)", cn);
    CHECK(ea2 < ea && ea < ea2 * 2.5, "rays for every texel (checker=0) are less noisy still, by less than the 2.5 times their cost (%.4f against %.4f)", ea2, ea);
    CHECK(cn3 > 10 && ea0 > ea3 * 1.3, "at 30 texels a frame the history is still followed (%.1f frames); without the camera block's reprojection the same frames are off by %.4f against %.4f: the history is read where the point was", cn3, ea0, ea3);
    CHECK(nd < 0.12, "the G-buffer normal through the block's view rows gathers what the normal rebuilt from the depth does (the two differ by %.3f of the mean): the conventions agree", nd);
    CHECK(ea1 < er1 * 0.25, "with no G-buffer normal (the depth's) it accumulates as well (%.4f against %.4f)", ea1, er1);
    double keep = lights_out(NULL, 4), keep_off = lights_out("floor=1,forget=0", 4), gone = lights_out(NULL, 24);
    printf("the sun gone under a still camera: %.2f of the bounce is left after 4 frames (%.2f with the neighbourhood clamp off), %.3f after 24\n", keep, keep_off, gone);
    CHECK(keep < 0.65 && keep < keep_off - 0.1 && keep_off > 0.7, "the 3x3 variance clamp pulls a history that the frame's rays contradict: %.2f of a bounce whose source is gone is left after 4 frames, against %.2f by averaging alone", keep, keep_off);
    CHECK(gone < 0.03, "and after 24 frames it is gone (%.3f)", gone);
    (void)cn0; (void)sg0; (void)nd0; (void)eo0; (void)er0; (void)cn1; (void)sg1; (void)nd1; (void)eo1; (void)er2; (void)eo2; (void)cn2; (void)sg2; (void)nd2; (void)er3; (void)eo3; (void)sg3; (void)nd3;
}

// The smoothing's two dispatches over a result, as the host encodes them. s: its targets, made here. The GPU time in ms
static double smooth(const nxr_gi_cfg *c, id<MTLTexture> key, id<MTLTexture> res, __strong id<MTLTexture> s[NXR_GI_SMOOTH]) {
    uint32_t w = (uint32_t)res.width, h = (uint32_t)res.height; if (!s[0] && nxr_gi_smooth_targets(dev, w, h, s)) { printf("FAIL: no smoothing targets\n"); g_fail++; return 0; }
    uint64_t rid[NXR_GI_SMOOTH] = {s[0].gpuResourceID._impl, s[1].gpuResourceID._impl}; id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int rep = 0; rep < g_reps; rep++) for (int i = 0; i < NXR_GI_SMOOTH; i++) {
        nxr_gi_sargs a = nxr_gi_smooth_plan(c, i, w, h, key.gpuResourceID._impl, res.gpuResourceID._impl, rid);
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder]; [e useResource:key usage:MTLResourceUsageRead]; [e useResource:i ? s[0] : res usage:MTLResourceUsageRead]; [e useResource:s[i] usage:MTLResourceUsageWrite];
        [e setComputePipelineState:g_sm]; [e setBytes:&a length:sizeof a atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding]; }
    return run(cb) / g_reps;
}
static void t_smooth(void) {
    enum { W = 200, H = 120 }; nxr_gi_cfg c, off; nxr_gi_cfg_parse("1", NULL, &c, NULL, 0); nxr_gi_cfg_parse("1", "smooth=0", &off, NULL, 0);
    CHECK(c.smooth == 1 && off.smooth == 0, "on by default, smooth=0 turns it off");
    // A tilted plane to the left of column 100 and a flat one four times as far to the right, sky over both; the near one lit, the far one not, and a lone dot on the far one
    float *k = calloc(W * H, sizeof *k), *v = calloc(W * H * 4, sizeof *v);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { size_t i = (size_t)y * W + x; if (y < 20) continue;
        k[i] = x < 100 ? 0.04f + 0.0002f * (float)x + 0.0003f * (float)y : 0.015f; v[i * 4] = x < 100 ? 1 : 0; v[i * 4 + 1] = x < 100 ? 0.5f : 0; v[i * 4 + 3] = 16; }
    for (int y = 69; y < 72; y++) for (int x = 149; x < 152; x++) v[((size_t)y * W + x) * 4 + 2] = 1;
    id<MTLTexture> key = upload(MTLPixelFormatR32Float, k, W, H, 4, MTLTextureUsageShaderRead), res = rgba_tex(v, W, H); __strong id<MTLTexture> s[NXR_GI_SMOOTH] = {nil};
    smooth(&c, key, res, s); float *o = read_rgba(s[1]), *same = read_rgba(res); int leak = 0, sky = 0, moved = 0; double sum = 0, top = 0;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { size_t i = (size_t)y * W + x; const float *p = o + i * 4;
        if (y < 20) sky += p[0] != 0 || p[3] != 0; else if (x < 100) leak += fabsf(p[0] - 1) > 2e-3f || fabsf(p[1] - 0.5f) > 2e-3f || p[2] != 0; else leak += p[0] != 0 || p[1] != 0;
        moved += memcmp(same + i * 4, v + i * 4, 16) != 0; sum += p[2]; if (p[2] > top) top = p[2]; }
    CHECK(!leak && !sky, "a lit surface keeps its light to its very edge, a tilted one too, and gives none to the surface behind it or the sky (%d and %d texels do not)", leak, sky);
    CHECK(fabs(sum - 9) < 0.1 && top < 0.12, "a lone 3x3 square is spread, not lost: its sum is 9 still (%.3f) and its brightest texel %.3f of what it was", sum, top);
    CHECK(!moved, "the accumulated result, which the next frame reads, is as it was");
    free(o); free(same); free(k); free(v);
    // The corner after 16 frames of a still camera: how far beside texels are from each other, before and after
    enum { FW = 960, FH = 540 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    float *raw, *rgba; int meet = corner(FW, FH, 6, 0, 1, 0.02f, &raw, &rgba) / 2; rig r = {0}; rig_make(&r, depth_tex(raw, FW, FH), rgba_tex(rgba, FW, FH), nil, 0); free(raw); free(rgba);
    nxr_camera still = {.flags = {1, 1, 1, 0}}; still.reproj[0] = still.reproj[5] = still.reproj[10] = still.reproj[15] = 1;
    for (int f = 0; f < 16; f++) frame(&r, &c, &ao, f & 1, &still, f > 0, (uint64_t)f, 0, NXR_GI_PASSES);
    __strong id<MTLTexture> s2[NXR_GI_SMOOTH] = {nil}; smooth(&c, r.key, r.T[2], s2); double rough[2], mean[2];
    for (int j = 0; j < 2; j++) { float *a = read_rgba(j ? s2[1] : r.T[2]); double d = 0, m = 0; int n = 0;
        for (uint32_t y = (uint32_t)meet - 40; y < (uint32_t)meet - 2; y++) for (uint32_t x = w / 4; x < w * 3 / 4; x++) { size_t i = ((size_t)y * w + x) * 4; d += fabsf(a[i + 4] - a[i]); m += a[i]; n++; }
        rough[j] = d / n; mean[j] = m / n; free(a); }
    printf("the smoothing at a wall's foot: a texel differs from the one beside it by %.4f before, %.4f after, of a mean of %.4f and %.4f\n", rough[0], rough[1], mean[0], mean[1]);
    CHECK(rough[1] < rough[0] * 0.2 && fabs(mean[1] / mean[0] - 1) < 0.1, "after 16 frames the bounce is less than a fifth as rough, and as bright");
    { __strong id<MTLTexture> s4[NXR_GI_SMOOTH] = {nil}; float *kk = malloc(1920 * 1080 * 4), *vv = calloc(1920 * 1080 * 4, 4); for (int i = 0; i < 1920 * 1080; i++) kk[i] = 0.02f;
      id<MTLTexture> bk = upload(MTLPixelFormatR32Float, kk, 1920, 1080, 4, MTLTextureUsageShaderRead), bv = rgba_tex(vv, 1920, 1080); free(kk); free(vv); double best = 1e9; g_reps = 4;
      for (int i = 0; i < 12; i++) { double m = smooth(&c, bk, bv, s4); if (m < best) best = m; }
      g_reps = 1; printf("the smoothing at a 3840x2160 depth's half size: %.2f ms (a quarter of that at 1920x1080)\n", best); }
}

static void t_read(void) {
    enum { W = 37, H = 23, FW = 73, FH = 45 };   // an odd full size: the half size is rounded up
    float px[W * H * 4]; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { float *p = px + (y * W + x) * 4; p[0] = (float)x * 0.125f; p[1] = (float)y * 0.25f; p[2] = 1.5f; p[3] = 0.5f; }
    float *v = read_rgba(read_full(rgba_tex(px, W, H), FW, FH, NULL)); int bad = 0, mid = 0;
    for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) { const float *p = v + (y * FW + x) * 4;
        if (!(x & 1) && !(y & 1)) bad += fabsf(p[0] - (float)(x / 2) * 0.125f) > 1e-3f || fabsf(p[1] - (float)(y / 2) * 0.25f) > 1e-3f || p[2] != 1.5f;   // texel (x / 2, y / 2) itself
        else if ((x & 1) && x / 2 + 1 < W && !(y & 1)) mid += fabsf(p[0] - ((float)(x / 2) + 0.5f) * 0.125f) > 1e-3f; }   // half way to the next
    CHECK(!bad && !mid && v[3] == 1, "one bilinear tap: pixel (2i, 2j) reads texel (i, j) exactly and the pixel between two texels their mean (%d and %d do not)", bad, mid);
    free(v);
    static const float zero[4]; v = read_rgba(read_full(rgba_tex(zero, 1, 1), FW, FH, NULL)); bad = 0; for (int i = 0; i < FW * FH; i++) bad += v[i * 4] != 0 || v[i * 4 + 1] != 0 || v[i * 4 + 2] != 0 || v[i * 4 + 3] != 0;
    CHECK(!bad, "the 1x1 stand-in reads as no bounce, and the shader can tell (nxr_half_gi_has)"); free(v);
}

// DM_HALF_RES_AO's four dispatches over the same depth, for scale: the handoff has them at 1.6 ms at 3840x2160 on an idle M2 Pro
static id<MTLComputePipelineState> g_aops[NXR_AO_PASSES];
static double ao_chain(id<MTLTexture> depth, __strong id<MTLTexture> t[3]) {
    uint32_t w = (uint32_t)t[1].width, h = (uint32_t)t[1].height; nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0); nxr_ao_args plan[NXR_AO_PASSES];
    nxr_ao_plan(&c, (uint32_t)depth.width, (uint32_t)depth.height, w, h, depth.gpuResourceID._impl, t[0].gpuResourceID._impl, t[1].gpuResourceID._impl, t[2].gpuResourceID._impl, plan);
    id<MTLBuffer> ab = [dev newBufferWithBytes:plan length:sizeof plan options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int r = 0; r < g_reps; r++) for (int i = 0; i < NXR_AO_PASSES; i++) {
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder]; [e useResource:depth usage:MTLResourceUsageRead];
        id<MTLTexture> dst = i == NXR_AO_KEY ? t[0] : i == NXR_AO_BLUR_X ? t[2] : t[1];
        for (int k = 0; k < 3; k++) [e useResource:t[k] usage:t[k] == dst ? MTLResourceUsageWrite : MTLResourceUsageRead];
        [e setComputePipelineState:g_aops[i]]; [e setBuffer:ab offset:(NSUInteger)i * sizeof plan[0] atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding];
    }
    return run(cb) / g_reps;
}
// worst: every pixel a surface with relief and every surface a source, so every ray that stays in the picture ends in a hit; else the corner (a sunlit floor, a dim wall)
// out: [0] the median of all, [1] the fastest, [2] the same rays at full size, [3] the occlusion's chain. What else draws on this GPU comes and goes between samples and
// lengthens a short pass more than a long one, so nothing is judged from those: the rest is taken only from the samples in which the occlusion's chain, measured beside
// it, took no more than its known time on an idle M2 Pro (1.6 ms at 3840x2160, by the pixel; under 1.75 ms there), and only when there are three or more of them:
// [4] the least of all / the occlusion's chain, [5] of all / the rays at full size, [6] of the half-size rays / the rays at full size, [7] the fastest all; each -1
// when there were too few such samples. The least, since a burst that falls between a sample's own measurements only ever makes a ratio larger
static void time_scene(uint32_t fw, uint32_t fh, int worst, double out[8]) {
    enum { RUNS = 11 }; const double quiet = 1.75 * ((double)fw * fh) / (3840.0 * 2160.0);
    nxr_gi_cfg c, call; nxr_gi_cfg_parse("1", NULL, &c, NULL, 0); nxr_gi_cfg_parse("1", "checker=0", &call, NULL, 0); nxr_ao_cfg ao; nxr_ao_cfg_parse("1", NULL, NULL, &ao, NULL, 0);
    nxr_camera cam = {.wv = {{1, 0, 0, 0}, {0, 0.9f, 0.436f, 0}, {0, -0.436f, 0.9f, 0}}, .flags = {1, 1, 0, 0}}; cam.reproj[0] = cam.reproj[5] = cam.reproj[10] = cam.reproj[15] = 1; cam.reproj[12] = 0.002f;   // a camera that moves: the history's full path
    float *raw, *rgba; corner(fw, fh, 6, worst, 1, worst ? 1.0f : 0.02f, &raw, &rgba); float *gb = malloc((size_t)fw * fh * 4 * sizeof *gb);
    for (size_t i = 0; i < (size_t)fw * fh; i++) { gb[i * 4] = 0.5f; gb[i * 4 + 1] = (i / fw) * 2 > fh ? 1.0f : 0.5f; gb[i * 4 + 2] = gb[i * 4 + 3] = 0; }
    id<MTLTexture> d = depth_tex(raw, fw, fh), sc = rgba_tex(rgba, fw, fh), g = rgba_tex(gb, fw, fh); free(raw); free(rgba); free(gb);
    rig half = {0}, full = {0}; rig_make(&half, d, sc, g, 0); rig_make(&full, d, sc, g, 1);
    __strong id<MTLTexture> at[3]; nxr_ao_targets(dev, fw, fh, at);
    double tr[RUNS], tt[RUNS], rd[RUNS], all[RUNS], ft[RUNS], aot[RUNS]; g_reps = 4;
    // A sample: the heavy pass first (what a composite pays: rays for every pixel), which also brings the GPU's clock up after a stretch of light work (the first scene of
    // the whole test otherwise had its light passes at half speed and the reference, measured after the heavy one, at full); then the occlusion's chain on both sides of
    // the passes that are judged, so that the reference saw what they saw. aot: the slower of the two (is the GPU quiet); aom: their mean (the ratio's reference)
    double aom[RUNS];
    for (int i = -4; i < RUNS; i++) @autoreleasepool {   // four samples first, not counted
        uint64_t nz = (uint64_t)(i + 4);
        double f = frame(&full, &call, &ao, 0, &cam, 0, nz, NXR_GI_TRACE, NXR_GI_TRACE + 1), o1 = ao_chain(d, at);
        double a = frame(&half, &c, &ao, i & 1, &cam, 1, nz, NXR_GI_TRACE, NXR_GI_TRACE + 1), b = frame(&half, &c, &ao, i & 1, &cam, 1, nz, NXR_GI_TEMPORAL, NXR_GI_PASSES), r; read_full(half.T[1 + (i & 1)], fw, fh, &r);
        double o2 = ao_chain(d, at);
        if (i >= 0) { tr[i] = a; tt[i] = b; rd[i] = r; all[i] = a + b + r; ft[i] = f; aot[i] = o1 > o2 ? o1 : o2; aom[i] = (o1 + o2) / 2; }
    }
    g_reps = 1;
    double ra[RUNS], rf[RUNS], rt[RUNS], idle = -1; int nidle = 0; for (int i = 0; i < RUNS; i++) if (aot[i] < quiet) { ra[nidle] = all[i] / aom[i]; rf[nidle] = all[i] / ft[i]; rt[nidle] = tr[i] / ft[i]; if (idle < 0 || all[i] < idle) idle = all[i]; nidle++; }
    qsort(ra, (size_t)nidle, sizeof(double), cmp_d); qsort(rf, (size_t)nidle, sizeof(double), cmp_d); qsort(rt, (size_t)nidle, sizeof(double), cmp_d);
    double *v[6] = {tr, tt, rd, all, ft, aot}; for (int k = 0; k < 6; k++) qsort(v[k], RUNS, sizeof(double), cmp_d);
    printf("  %ux%u %s: rays %.2f ms, blur and history %.2f ms at %ux%u; the full-size read %.2f ms; %.2f ms in all (fastest %.2f). The same rays at full size: %.2f ms. DM_HALF_RES_AO's four dispatches in the same runs: %.2f ms (fastest %.2f)\n",
           fw, fh, worst ? "worst case" : "corner", tr[RUNS / 2], tt[RUNS / 2], half.w, half.h, rd[RUNS / 2], all[RUNS / 2], all[0], ft[RUNS / 2], aot[RUNS / 2], aot[0]);
    out[0] = all[RUNS / 2]; out[1] = all[0]; out[2] = ft[RUNS / 2]; out[3] = aot[RUNS / 2]; out[4] = nidle >= 3 ? ra[0] : -1; out[5] = nidle >= 3 ? rf[0] : -1; out[6] = nidle >= 3 ? rt[0] : -1; out[7] = nidle >= 3 ? idle : -1;
}
static void t_time(void) {
    static const uint32_t sizes[][2] = {{2560, 1440}, {3200, 1800}, {3840, 2160}}; int judged = 0;
    printf("GPU time on %s, median (and fastest) of 11:\n", dev.name.UTF8String);
    for (size_t si = 0; si < sizeof sizes / sizeof sizes[0]; si++) @autoreleasepool {
        uint32_t fw = sizes[si][0], fh = sizes[si][1]; double wc[8], cn[8];
        time_scene(fw, fh, 0, cn); time_scene(fw, fh, 1, wc);
        // Each holds for a scene whose samples found the GPU quiet (time_scene), and is not judged for one that did not. 0.27, 0.14 and 0.84 were seen at 3840x2160
        printf("  %ux%u, of the samples taken on a quiet GPU: all / the full-size rays %.2f (worst case), the half-size rays / the full-size rays %.2f, all / DM_HALF_RES_AO's four dispatches %.2f (worst case) and %.2f (corner); the fastest all %.2f and %.2f ms (-1: too few quiet samples, not judged)\n",
               fw, fh, wc[5], wc[6], wc[4], cn[4], wc[7], cn[7]);
        judged += (wc[7] >= 0) + (cn[7] >= 0);
        CHECK(wc[5] < 0.5, "%ux%u: the half-size pass with its history and its read takes less than half of the rays alone for every pixel at full size (%.2f of them)", fw, fh, wc[5]);
        CHECK(wc[6] < 0.3, "%ux%u: the rays at half size take less than 0.3 of the rays at full size (%.2f)", fw, fh, wc[6]);
        CHECK(wc[4] < 1.15 && cn[4] < 1.15, "%ux%u: all of it takes less than 1.15 of DM_HALF_RES_AO's four dispatches (%.2f of them in the worst case, %.2f on the corner)", fw, fh, wc[4], cn[4]);
        if (fw == 3840)   // the budget: under 1.5 ms at 3840x2160 with the composite's read
            CHECK(wc[7] < 1.5 && cn[7] < 1.5, "3840x2160: on a quiet GPU the pass, its history and the composite's read fit in 1.5 ms (%.2f ms in the worst case, %.2f on the corner)", wc[7], cn[7]);
    }
    printf("  %d of the 6 scenes were judged%s\n", judged, judged < 6 ? ": something else was drawing on this GPU during the others, whose times above are longer than the pass's own" : "");
}

int main(int argc, char **argv) { @autoreleasepool {
    dev = MTLCreateSystemDefaultDevice(); if (!dev) { printf("SKIP: no Metal device\n"); return 0; }
    q = [dev newCommandQueue];
    NSError *e = nil;
    NSString *aok = [NSString stringWithContentsOfFile:@"../msl/nxr_ao.metal" encoding:NSUTF8StringEncoding error:&e], *ker = [NSString stringWithContentsOfFile:@"../msl/nxr_gi.metal" encoding:NSUTF8StringEncoding error:&e],
             *mod = [NSString stringWithContentsOfFile:@"../nvn/nvn_remix_gi.metal" encoding:NSUTF8StringEncoding error:&e];
    if (!aok || !ker || !mod) { printf("FAIL: ../msl/nxr_ao.metal, ../msl/nxr_gi.metal or ../nvn/nvn_remix_gi.metal cannot be read (run from dm/gfx/tests)\n"); return 1; }
    id<MTLLibrary> al = [dev newLibraryWithSource:aok options:nil error:&e], lib = [dev newLibraryWithSource:ker options:nil error:&e];
    if (!al || !lib) { printf("FAIL: the kernels do not compile: %s\n", e.localizedDescription.UTF8String); return 1; }
    g_key = [dev newComputePipelineStateWithFunction:[al newFunctionWithName:@"nxr_ao_key"] error:&e];
    for (int i = 0; i < NXR_AO_PASSES; i++) g_aops[i] = [dev newComputePipelineStateWithFunction:[al newFunctionWithName:@(nxr_ao_fn[i])] error:&e];
    for (int i = 0; i < NXR_GI_PASSES; i++) { g_ps[i] = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@(nxr_gi_fn[i])] error:&e]; if (!g_ps[i] || !g_key) { printf("FAIL: no pipeline for %s: %s\n", nxr_gi_fn[i], e.localizedDescription.UTF8String); return 1; } }
    g_sm = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"nxr_gi_smooth"] error:&e]; if (!g_sm) { printf("FAIL: no pipeline for nxr_gi_smooth: %s\n", e.localizedDescription.UTF8String); return 1; }
    NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\n%@\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
        "fragment float4 fs(V in [[stage_in]], texture2d<float> nxr_half_gi [[texture(%d)]]) {\n"
        "    return float4(nxr_half_gi_read(nxr_half_gi, in.p.xy), nxr_half_gi_has(nxr_half_gi) ? 1.0 : 0.0); }\n", mod, NXR_SLOT_HALF_GI];
    id<MTLLibrary> rl = [dev newLibraryWithSource:src options:nil error:&e];
    if (!rl) { printf("FAIL: nvn_remix_gi.metal does not compile in a fragment shader: %s\n", e.localizedDescription.UTF8String); return 1; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [rl newFunctionWithName:@"vs"]; pd.fragmentFunction = [rl newFunctionWithName:@"fs"]; pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
    g_read = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
    if (!g_read) { printf("FAIL: no pipeline for the full-size read: %s\n", e.localizedDescription.UTF8String); return 1; }
    int only_time = argc > 1 && !strcmp(argv[1], "time");
    if (!only_time) { t_switch(); t_targets(); t_energy(); t_nan(); t_temporal(); t_smooth(); t_read(); }
    t_time();
    printf("t_remix_halfres_ssgi: %d checks, %d failed (Metal validation %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off");
    return g_fail != 0;
} }
