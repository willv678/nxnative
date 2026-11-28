// DM_HALF_RES_AO, checked without a game: the host's own kernels (../msl/nxr_ao.metal, compiled here from source) run with the constants and targets the host gives them
// (../nvn/nvn_remix_ao.h: nxr_ao_plan, nxr_ao_targets), and the fragment side of the contract (../nvn/nvn_remix_ao.metal nxr_half_ao_read) drawn at full size. The host
// encodes the dispatches through Metal 4's compute encoder and its argument table; here they go through the plain Metal API, the same four in the same order.
//   - the switch: unset is off, reads nothing else, makes no texture and leaves the fragment argument table's slot count as it was;
//   - the targets are exactly half the scene depth's size, rounded up, at 1920x1080, 2560x1440, 3200x1800, 3840x2160 and an odd size, and making them again for another
//     size (a resolution change) runs clean under Metal's validation;
//   - the occlusion: 1 on the far plane and on a flat wall, darker in the crease of a floor and a wall than on the open floor, and the half-size result read at full size
//     agrees with the same kernels run at full size;
//   - no bleeding across a steep depth edge: a dark side and an open side stay exactly themselves through the blur and through the full-size read, at an edge that does not
//     lie on the half-size grid, while the same values with no depth edge between them do mix (so the check can fail);
//   - the stand-in (1x1) reads as open;
//   - GPU time at 3840x2160: the kernels at full size against the half-size chain plus the full-size read.
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#include <math.h>
#include "../nvn/nvn_remix_ao.h"
#include "../nvn/nvn_remix_cam.h"

static int g_checks, g_fail;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static id<MTLDevice> dev; static id<MTLCommandQueue> q;
static id<MTLComputePipelineState> g_ps[NXR_AO_PASSES]; static id<MTLRenderPipelineState> g_read;
#define K_NEAR 0.1f   // the depth of the scenes: reversed, d = K_NEAR / distance

static id<MTLTexture> tex(MTLPixelFormat pf, uint32_t w, uint32_t h, MTLTextureUsage usage, MTLStorageMode sm) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
    d.usage = usage; d.storageMode = sm; return [dev newTextureWithDescriptor:d];
}
static double run(id<MTLCommandBuffer> cb) { [cb commit]; [cb waitUntilCompleted]; if (cb.status != MTLCommandBufferStatusCompleted) { printf("FAIL: a command buffer did not complete: %s\n", cb.error.localizedDescription.UTF8String); g_fail++; } return (cb.GPUEndTime - cb.GPUStartTime) * 1e3; }
// A depth texture from distances (0 or less: the far plane)
static id<MTLTexture> depth_tex(const float *z, uint32_t w, uint32_t h) {
    id<MTLBuffer> b = [dev newBufferWithLength:(NSUInteger)w * h * 4 options:MTLResourceStorageModeShared]; float *d = b.contents;
    for (size_t i = 0; i < (size_t)w * h; i++) d[i] = z[i] > 0 ? K_NEAR / z[i] : 0;
    id<MTLTexture> t = tex(MTLPixelFormatDepth32Float, w, h, MTLTextureUsageShaderRead, MTLStorageModePrivate);
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromBuffer:b sourceOffset:0 sourceBytesPerRow:(NSUInteger)w * 4 sourceBytesPerImage:(NSUInteger)w * h * 4 sourceSize:MTLSizeMake(w, h, 1) toTexture:t destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
    [e endEncoding]; run(cb); return t;
}
// Passes [from, to) of the chain over t (key, t0, t1), as the host dispatches them. The GPU time in ms
static int g_reps = 1;   // t_time: the same work this many times in one command buffer, so that the GPU is busy while it is timed (its clock follows its load)
static double chain(const nxr_ao_cfg *c, id<MTLTexture> depth, __strong id<MTLTexture> t[3], int from, int to) {
    uint32_t w = (uint32_t)t[1].width, h = (uint32_t)t[1].height; nxr_ao_args plan[NXR_AO_PASSES];
    nxr_ao_plan(c, (uint32_t)depth.width, (uint32_t)depth.height, w, h, depth.gpuResourceID._impl, t[0].gpuResourceID._impl, t[1].gpuResourceID._impl, t[2].gpuResourceID._impl, plan);
    id<MTLBuffer> ab = [dev newBufferWithBytes:plan length:sizeof plan options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int r = 0; r < g_reps; r++) for (int i = from; i < to; i++) {   // an encoder each: what one writes the next reads
        id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e useResource:depth usage:MTLResourceUsageRead];
        id<MTLTexture> dst = i == NXR_AO_KEY ? t[0] : i == NXR_AO_BLUR_X ? t[2] : t[1];
        for (int k = 0; k < 3; k++) [e useResource:t[k] usage:t[k] == dst ? MTLResourceUsageWrite : MTLResourceUsageRead];
        [e setComputePipelineState:g_ps[i]]; [e setBuffer:ab offset:(NSUInteger)i * sizeof plan[0] atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding];
    }
    return run(cb) / g_reps;
}
// Channel `ch` of an RG16Float or R16Float texture as floats (the caller frees)
static float *read_f16(id<MTLTexture> t, int ch, double *ms) {
    NSUInteger w = t.width, h = t.height, n = t.pixelFormat == MTLPixelFormatRGBA16Float ? 4 : t.pixelFormat == MTLPixelFormatRG16Float ? 2 : 1;
    id<MTLBuffer> b = [dev newBufferWithLength:w * h * n * 2 options:MTLResourceStorageModeShared];
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> e = [cb blitCommandEncoder];
    [e copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:b destinationOffset:0 destinationBytesPerRow:w * n * 2 destinationBytesPerImage:w * h * n * 2];
    [e endEncoding]; double m = run(cb); if (ms) *ms = m;
    float *o = malloc(w * h * sizeof *o); const _Float16 *s = b.contents;
    for (NSUInteger i = 0; i < w * h; i++) o[i] = (float)s[i * n + (NSUInteger)ch];
    return o;
}
// nxr_half_ao_read drawn over a target as large as the depth. *ms: the pass's GPU time
static id<MTLTexture> read_full(id<MTLTexture> ao, id<MTLTexture> depth, double *ms) {
    id<MTLTexture> o = tex(MTLPixelFormatR16Float, (uint32_t)depth.width, (uint32_t)depth.height, MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead, MTLStorageModePrivate);
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = o; rp.colorAttachments[0].loadAction = MTLLoadActionDontCare; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    for (int r = 0; r < g_reps; r++) {
        id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:rp];
        [e setRenderPipelineState:g_read]; [e setFragmentTexture:depth atIndex:1]; [e setFragmentTexture:ao atIndex:NXR_SLOT_HALF_AO];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [e endEncoding];
    }
    double m = run(cb) / g_reps; if (ms) *ms = m;
    return o;
}
static int cmp_d(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double median(double *v, int n) { qsort(v, (size_t)n, sizeof *v, cmp_d); return v[n / 2]; }

// A floor one unit under the eye that meets a wall `wall` units away, seen with a vertical field of view of 2 * atan(0.4142)
static float *corner(uint32_t w, uint32_t h, float wall, int bumps) {
    float *z = malloc((size_t)w * h * sizeof *z);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
        float ny = ((float)y + 0.5f) / (float)h * 2 - 1, d = wall;
        if (ny > 0) { float f = 1.0f / (ny * 0.4142f); if (f < d) d = f; }
        if (bumps) d *= 1.0f + 0.02f * sinf((float)x * 0.11f) * sinf((float)y * 0.13f);   // relief everywhere, so that every pixel's march does work
        z[(size_t)y * w + x] = d;
    }
    return z;
}

static void t_switch(void) {
    nxr_ao_cfg c; char err[64];
    CHECK(nxr_ao_cfg_parse(NULL, "fov=0.5", "abcd", &c, err, sizeof err) == 0 && !c.on && !c.nfs && c.tan_fov == 0, "unset: off, and the other two switches are not read");
    CHECK(nxr_ao_cfg_parse("0", NULL, NULL, &c, err, sizeof err) == 0 && !c.on, "0: off");
    CHECK(nxr_ft_slots(0, 0, 0, 0) == 1 && nxr_ft_slots(1, 0, 0, 0) == 4 && nxr_ft_slots(1, 1, 0, 0) == 5 && nxr_ft_slots(1, 1, 0, 1) == 5, "off: the fragment argument table has the slots it had (1, 4, or 5 with the G-buffer target)");
    CHECK(nxr_ft_slots(1, 0, 1, 0) == NXR_SLOT_HALF_AO + 1 && nxr_ft_slots(1, 1, 1, 0) == 6 && NXR_SLOT_HALF_AO == 5, "on: six slots, the result in slot 5");
    CHECK(nxr_ft_slots(1, 0, 1, 1) == 7 && NXR_SLOT_HALF_PREV == 6 && NXR_BUF_CAMERA == 26, "with the history: seven slots, last frame's result in slot 6; the camera block is fragment buffer 26");
    CHECK(nxr_ao_cfg_parse("1", "frames=8,gamma=2,depthtol=0.05,forget=0.25", NULL, &c, err, sizeof err) == 0 && c.frames == 8 && c.gamma == 2 && c.depthtol == 0.05f && c.forget == 0.25f, "the history's settings are taken");
    CHECK(nxr_ao_cfg_parse("1", NULL, NULL, &c, err, sizeof err) == 0 && c.on && c.tan_fov == 0.4142f && c.radius == 0.06f && c.slices == 2 && c.steps == 4 && c.taps == 2 && c.sharp == 33.0f && !c.forward_z && !c.nfs, "1: on, with the defaults");
    CHECK(nxr_ao_cfg_parse("1", "fov=0.5,radius=0.1 slices=3,steps=6,taps=3,sharp=50,forward=1,power=2,falloff=0.5", "00d7aca2,765f636b8206e97c", &c, err, sizeof err) == 0 && c.tan_fov == 0.5f && c.radius == 0.1f && c.slices == 3 && c.steps == 6 && c.taps == 3 && c.sharp == 50 && c.forward_z == 1 && c.power == 2 && c.falloff == 0.5f && c.nfs == 2, "every setting is taken");
    CHECK(nxr_ao_fs_match(&c, "765f636b8206e97c") && nxr_ao_fs_match(&c, "00d7aca292898f19") && !nxr_ao_fs_match(&c, "10d7aca292898f19"), "a fragment shader is named by its key or the beginning of it");
    CHECK(nxr_ao_cfg_parse("1", "radius=7,steps=4", NULL, &c, err, sizeof err) == -1 && !strcmp(err, "radius=7") && c.radius == 0.06f && c.steps == 4, "a value out of range is refused by name and the rest is kept");
    CHECK(nxr_ao_cfg_parse("1", "blur=2", "xyz", &c, err, sizeof err) == -1 && !strcmp(err, "blur=2") && !c.nfs, "an unknown setting and a key that is not hex are refused");
}

static void t_targets(void) {
    static const uint32_t sizes[][2] = {{1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}, {1281, 721}, {1920, 1080}};
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0);
    NSUInteger before = dev.currentAllocatedSize;
    { nxr_ao_cfg off; nxr_ao_cfg_parse(NULL, NULL, NULL, &off, NULL, 0); CHECK(!off.on && dev.currentAllocatedSize == before, "unset: nothing is allocated on the device"); }
    __strong id<MTLTexture> t[3] = {nil, nil, nil};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) @autoreleasepool {   // one set after the other, as a resolution change makes them
        uint32_t fw = sizes[i][0], fh = sizes[i][1], w, h; nxr_ao_half(fw, fh, &w, &h);
        CHECK(w == (fw + 1) / 2 && h == (fh + 1) / 2 && (fw & 1 || w * 2 == fw) && (fh & 1 || h * 2 == fh), "%ux%u: half is %ux%u", fw, fh, w, h);
        CHECK(nxr_ao_targets(dev, fw, fh, t) == 0, "%ux%u: the targets are made", fw, fh);
        int ok = t[0].pixelFormat == MTLPixelFormatR32Float && t[1].pixelFormat == MTLPixelFormatRG16Float && t[2].pixelFormat == MTLPixelFormatRG16Float;
        for (int k = 0; k < 3; k++) ok = ok && t[k].width == w && t[k].height == h && t[k].mipmapLevelCount == 1 && t[k].storageMode == MTLStorageModePrivate && t[k].usage == (MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite);
        CHECK(ok, "%ux%u: an R32Float key and two RG16Float targets of exactly %ux%u, private, read and written by shaders", fw, fh, w, h);
        CHECK((size_t)w * h * 12 <= (size_t)fw * fh * 3 + 12u * (fw + fh + 1), "%ux%u: 12 bytes a texel at a quarter of the texels", fw, fh);
        float *z = corner(fw, fh, 6, 0); id<MTLTexture> d = depth_tex(z, fw, fh); free(z);
        chain(&c, d, t, 0, NXR_AO_PASSES);
        float *v = read_f16(t[1], 0, NULL), *k = read_f16(t[1], 1, NULL); int bad = 0, keys = 0;
        for (size_t j = 0; j < (size_t)w * h; j++) { bad += !(v[j] >= 0 && v[j] <= 1); keys += k[j] > 0; }
        CHECK(!bad && keys == (int)(w * h), "%ux%u: every texel of the result is a visibility with its key, the last row and column included", fw, fh);
        free(v); free(k);
    }
}

static void t_occlusion(void) {
    enum { FW = 1280, FH = 720 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0);
    __strong id<MTLTexture> t[3]; nxr_ao_targets(dev, FW, FH, t);
    float *z = malloc(FW * FH * sizeof *z);
    // The far plane, and a flat wall
    for (int i = 0; i < FW * FH; i++) z[i] = 0;
    chain(&c, depth_tex(z, FW, FH), t, 0, NXR_AO_PASSES);
    float *v = read_f16(t[1], 0, NULL), *k = read_f16(t[1], 1, NULL); int bad = 0;
    for (uint32_t i = 0; i < w * h; i++) bad += v[i] != 1 || k[i] != 0;
    CHECK(!bad, "the far plane is open, with key 0 (%d texels are not)", bad); free(v); free(k);
    for (int i = 0; i < FW * FH; i++) z[i] = 5;
    chain(&c, depth_tex(z, FW, FH), t, 0, NXR_AO_PASSES);
    v = read_f16(t[1], 0, NULL); float lo = 1; double mean = 0; for (uint32_t i = 0; i < w * h; i++) { mean += v[i]; if (v[i] < lo) lo = v[i]; } mean /= w * h;
    CHECK(mean > 0.98 && lo > 0.93f && v[h / 2 * w + w / 2] > 0.999f, "a flat wall is open, up to the picture's edge, where steps leave the grid (visibility %.3f at the centre, mean %.4f, lowest %.3f, in a corner, where the steps' whole texels lie furthest off their slice)", v[h / 2 * w + w / 2], mean, lo); free(v); free(z);
    // A floor that meets a wall: dark in the crease, open on the floor near the eye and on the wall high up
    z = corner(FW, FH, 6, 0); id<MTLTexture> d = depth_tex(z, FW, FH);
    chain(&c, d, t, 0, NXR_AO_PASSES);
    v = read_f16(t[1], 0, NULL);
    float crease_y = (1.0f / (6 * 0.4142f) + 1) * 0.5f * (float)h; double crease = 0, open = 0, wall = 0; int n = 0;
    for (uint32_t x = w / 4; x < w * 3 / 4; x++, n++) { crease += v[(uint32_t)crease_y * w + x]; open += v[(h - 20) * w + x]; wall += v[(h / 8) * w + x]; }
    crease /= n; open /= n; wall /= n;
    CHECK(crease < 0.75 && open > 0.9 && wall > 0.95 && crease < open - 0.2, "the crease of a floor and a wall is darker (%.3f) than the open floor (%.3f) and the wall (%.3f)", crease, open, wall);
    // The half-size result read at full size against the same kernels at full size
    id<MTLTexture> half_full = read_full(t[1], d, NULL);
    __strong id<MTLTexture> f[3] = {tex(MTLPixelFormatR32Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate),
                                    tex(MTLPixelFormatRG16Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate),
                                    tex(MTLPixelFormatRG16Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate)};
    chain(&c, d, f, 0, NXR_AO_PASSES);
    float *a = read_f16(half_full, 0, NULL), *b = read_f16(f[1], 0, NULL); double diff = 0; float worst = 0;
    for (int i = 0; i < FW * FH; i++) { float e = fabsf(a[i] - b[i]); diff += e; if (e > worst) worst = e; }
    diff /= FW * FH;
    CHECK(diff < 0.02 && worst < 0.35f, "half size read at full size against full size: mean difference %.4f, largest %.3f", diff, worst);
    free(a); free(b); free(v); free(z);
    // The stand-in reads as open
    id<MTLTexture> one = tex(MTLPixelFormatRG16Float, 1, 1, MTLTextureUsageShaderRead, MTLStorageModeShared); static const uint16_t open1[2] = {0x3c00, 0};
    [one replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:open1 bytesPerRow:4];
    a = read_f16(read_full(one, d, NULL), 0, NULL); bad = 0; for (int i = 0; i < FW * FH; i++) bad += a[i] != 1;
    CHECK(!bad, "the 1x1 stand-in reads as visibility 1 everywhere"); free(a);
}

// A dark near side (visibility 0.2 at distance 5) and an open far side (1 at distance 20) through the blur and the full-size read. edge: with the depth edge, or (0) the same
// visibilities on one depth. Returns the worst departure of a pixel from its own side's value, after the blur in *blur and after the full-size read in *full
static void edge_case(int edge, float *blur, float *full) {
    enum { FW = 257, FH = 130, E = 2 * 61 + 1 };   // the edge at an odd column: between the depth texels of two half-size texels
    uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", "taps=4", NULL, &c, NULL, 0);
    float *z = malloc(FW * FH * sizeof *z);
    for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) z[y * FW + x] = edge && x >= E ? 20 : 5;
    id<MTLTexture> d = depth_tex(z, FW, FH);
    // The visibility as nxr_ao_gtao would leave it, written by hand: texel i belongs to depth texel 2i
    __strong id<MTLTexture> t[3] = {tex(MTLPixelFormatR32Float, w, h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate),
                                    tex(MTLPixelFormatRG16Float, w, h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModeShared),
                                    tex(MTLPixelFormatRG16Float, w, h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate)};
    _Float16 *px = malloc((size_t)w * h * 2 * sizeof *px); float *side = malloc((size_t)w * h * sizeof *side);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) { int far = 2 * (int)x >= E; side[y * w + x] = far ? 1.0f : 0.2f; px[(y * w + x) * 2] = (_Float16)side[y * w + x]; px[(y * w + x) * 2 + 1] = (_Float16)(K_NEAR / z[(2 * y) * FW + 2 * x]); }
    [t[1] replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)w * 4];
    chain(&c, d, t, NXR_AO_BLUR_X, NXR_AO_PASSES);
    float *v = read_f16(t[1], 0, NULL); *blur = 0;
    for (uint32_t i = 0; i < w * h; i++) { float e = fabsf(v[i] - side[i]); if (e > *blur) *blur = e; }
    float *a = read_f16(read_full(t[1], d, NULL), 0, NULL); *full = 0;
    for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) { float want = x >= E ? 1.0f : 0.2f, e = fabsf(a[y * FW + x] - want); if (e > *full) *full = e; }
    free(a); free(v); free(px); free(side); free(z);
}
static void t_edges(void) {
    float blur, full;
    edge_case(1, &blur, &full);
    CHECK(blur < 0.002f, "the blur (4 taps a side) leaves each side of a steep depth edge its own visibility (largest change %.4f)", blur);
    CHECK(full < 0.002f, "the full-size read gives every pixel its own side's visibility, at an edge between two half-size texels (largest error %.4f)", full);
    edge_case(0, &blur, &full);
    CHECK(blur > 0.2f && full > 0.2f, "with no depth edge the same two visibilities mix (%.3f after the blur, %.3f at full size): the check above can fail", blur, full);
    // A column one depth texel wide at a depth no half-size texel has: the nearest in depth is read, a visibility all the same
    enum { FW = 64, FH = 32 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0);
    float z[FW * FH]; for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) z[y * FW + x] = x == 21 ? 2 : 9;
    id<MTLTexture> d = depth_tex(z, FW, FH); __strong id<MTLTexture> t[3]; nxr_ao_targets(dev, FW, FH, t);
    chain(&c, d, t, 0, NXR_AO_PASSES);
    float *a = read_f16(read_full(t[1], d, NULL), 0, NULL); int bad = 0; for (int i = 0; i < FW * FH; i++) bad += !(a[i] >= 0 && a[i] <= 1);
    CHECK(!bad, "a pixel with no half-size texel near its depth still reads a visibility (%d do not)", bad); free(a);
}


// ---------- DM_CAMERA_BLOCK ----------
// A camera as Fire Emblem: Three Houses' (the remix track's temporal_pipeline_spec.md): the view looks down its -z, clip w is the view depth, ndc z runs from +1 at the
// near plane to -1 at the far one. Column-major, in double; yaw about the world's y, then pitch about the camera's x (positive looks down)
static void cam_w2p(const double eye[3], double yaw, double pitch, double out[16]) {
    const double tanf = 0.36397, aspect = 16.0 / 9, zn = 25, zf = 150000, a = -(zf + zn) / (zf - zn), b = 2 * zf * zn / (zf - zn);
    double cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
    double r[3][4] = {{cy, 0, -sy, 0}, {-sp * sy, cp, -sp * cy, 0}, {cp * sy, sp, cp * cy, 0}};
    for (int k = 0; k < 3; k++) r[k][3] = -(r[k][0] * eye[0] + r[k][1] * eye[1] + r[k][2] * eye[2]);
    double P[4][4] = {{1 / (tanf * aspect), 0, 0, 0}, {0, 1 / tanf, 0, 0}, {0, 0, -a, b}, {0, 0, -1, 0}};
    for (int row = 0; row < 4; row++) for (int col = 0; col < 4; col++) { double v = 0; for (int k = 0; k < 3; k++) v += P[row][k] * r[k][col]; if (col == 3) v += P[row][3]; out[4 * col + row] = v; }
}
static void to_f32(const double m[16], float o[16]) { for (int i = 0; i < 16; i++) o[i] = (float)m[i]; }
static void to_f64(const float m[16], double o[16]) { for (int i = 0; i < 16; i++) o[i] = (double)m[i]; }
static int project(const double m[16], const double p[3], double uvz[3]) {   // (u, v, raw depth), 0 behind the camera
    double c[4]; for (int r = 0; r < 4; r++) c[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
    if (c[3] <= 0) return 0;
    uvz[0] = 0.5 + 0.5 * c[0] / c[3]; uvz[1] = 0.5 - 0.5 * c[1] / c[3]; uvz[2] = 0.5 + 0.5 * c[2] / c[3]; return 1;
}
static void reproject_f32(const float r[16], const double uvz[3], double out[3]) {   // as a shader does it, in floats (nxr_tr_prev, nxr_ao_temporal)
    float n[4] = {(float)uvz[0] * 2 - 1, 1 - (float)uvz[1] * 2, (float)uvz[2] * 2 - 1, 1}, c[4];
    for (int k = 0; k < 4; k++) c[k] = r[k] * n[0] + r[4 + k] * n[1] + r[8 + k] * n[2] + r[12 + k] * n[3];
    out[0] = 0.5 + 0.5 * (double)(c[0] / c[3]); out[1] = 0.5 - 0.5 * (double)(c[1] / c[3]); out[2] = 0.5 + 0.5 * (double)(c[2] / c[3]);
}
static double frand(uint64_t *s) { *s = *s * 6364136223846793005ull + 1442695040888963407ull; return (double)(*s >> 11) / 9007199254740992.0; }
// The reprojection error in pixels of a 3840x2160 target, over points 1 m to 200 m in front of the camera: against last frame's matrix as the game held it (floats,
// applied in double), and against the exact camera of last frame. reproj: the block's, or one multiplied out in floats (single)
static void reproj_error(const float reproj[16], const double cur_exact[16], const float cur_f[16], const double prev_exact[16], const float prev_f[16], uint64_t *seed, double *held, double *exact) {
    double cf[16], pf[16], inv[16]; to_f64(cur_f, cf); to_f64(prev_f, pf); nxr_cam_inverse(cur_exact, inv);
    for (int i = 0; i < 400; i++) {
        double uv[2] = {frand(seed), frand(seed)}, d = 100 * pow(200.0, frand(seed)), raw = 25.004 / d - 0.0001667;   // a point of the screen at view depth d
        double n[4] = {uv[0] * 2 - 1, 1 - uv[1] * 2, raw * 2 - 1, 1}, w[4]; for (int k = 0; k < 4; k++) w[k] = inv[k] * n[0] + inv[4 + k] * n[1] + inv[8 + k] * n[2] + inv[12 + k] * n[3];
        double P[3] = {w[0] / w[3], w[1] / w[3], w[2] / w[3]}, a[3], b[3], t[3], got[3];
        if (!project(cf, P, a) || !project(pf, P, b) || !project(prev_exact, P, t)) continue;
        reproject_f32(reproj, a, got);
        double e1 = hypot((got[0] - b[0]) * 3840, (got[1] - b[1]) * 2160), e2 = hypot((got[0] - t[0]) * 3840, (got[1] - t[1]) * 2160);
        if (e1 > *held) *held = e1; if (e2 > *exact) *exact = e2;
    }
}
static void t_camera(void) {
    // the table
    static const char text[] = "# shader key\tstage\tuniform block\tbyte offset\tuniform\n00a49b8c9ac64535\tvs\t0\t16\tmW2P\n015a0f937d383bd3\tvs\t0\t0\tmW2P\n1dc3d55359061051 vs 0 32 mW2P\n"
                               "f54830a75e07e14a\tps\t0\t944\tmP2W\nf54830a75e07e14a\tps\t0\t96\tvEye   # the world deferred light\nnotakey\tvs\t0\t0\tmW2P\n00a49b8c9ac64535\tgs\t0\t0\tmW2P\n00a49b8c9ac64535\tvs\t0\t0\tmWV\n";
    nxr_cam_table t = {0}; int line = 0, bad = nxr_cam_table_parse(text, &t, &line);
    CHECK(t.n == 5 && bad == 3 && line == 7, "the table: 5 rows taken, 3 refused, the first at line 7 (%d rows, %d refused, line %d)", t.n, bad, line);
    const nxr_cam_row *r = nxr_cam_find(&t, "1dc3d55359061051", 0, NXR_CAM_W2P), *e = nxr_cam_find(&t, "f54830a75e07e14a", 1, NXR_CAM_EYE);
    CHECK(r && r->off == 32 && r->block == 0 && e && e->off == 96 && nxr_cam_find(&t, "f54830a75e07e14a", 1, NXR_CAM_P2W)->off == 944 && !nxr_cam_find(&t, "1dc3d55359061051", 1, NXR_CAM_W2P) && !nxr_cam_find(&t, "ffffffffffffffff", 0, NXR_CAM_W2P), "a row is found by key, stage and name");
    free(t.row);
    // a drifting camera, 3 m from the world's origin's far corner as the game's is (the eye about 3e4 from the origin)
    nxr_cam_state st = {0}; nxr_cam_rule rule = nxr_cam_rule_default(); nxr_camera b; uint64_t seed = 7;
    double eye[3] = {31250.5, 480.25, -27110.75}, yaw = 0.7, pitch = 0.2, cur[16], prev[16] = {0}; float cf[16], pf[16] = {0};
    cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf);
    CHECK(nxr_cam_block(&st, cf, 100, &rule, &b) == 0 && b.flags[0] == 1 && b.flags[1] == 0 && b.flags[2] == 0 && b.flags[3] == 0 && b.eye[3] == 1, "the first frame with a camera: a block, history not usable");
    { int id = 1; for (int i = 0; i < 16; i++) id = id && b.reproj[i] == (i % 5 == 0); CHECK(id, "and reproj is the identity"); }
    { double de = hypot(hypot((double)b.eye[0] - eye[0], (double)b.eye[1] - eye[1]), (double)b.eye[2] - eye[2]), cy = cos(yaw), sy = sin(yaw), cp = cos(pitch), sp = sin(pitch);
      double want[3][3] = {{cy, 0, -sy}, {-sp * sy, cp, -sp * cy}, {cp * sy, sp, cp * cy}}, dw = 0;
      for (int k = 0; k < 3; k++) for (int c = 0; c < 3; c++) dw = fmax(dw, fabs((double)b.wv[k][c] - want[k][c]));
      CHECK(de < 0.05 && dw < 1e-5, "the eye (%.4f cm off) and the view rows (%.2g off) are read off the matrix alone", de, dw); }
    double held = 0, exact = 0, single = 0, sx = 0; int usable = 1, frames = 0;
    for (int f = 1; f <= 60; f++, frames++) {
        memcpy(prev, cur, sizeof cur); memcpy(pf, cf, sizeof cf);
        eye[0] += 1.5 + 2 * frand(&seed); eye[1] += 0.4 * (frand(&seed) - 0.5); eye[2] -= 2.5 * frand(&seed); yaw += 0.004 * (frand(&seed) - 0.3); pitch += 0.002 * (frand(&seed) - 0.5);
        cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf);
        usable = usable && nxr_cam_block(&st, cf, 100 + (uint64_t)f, &rule, &b) == 0 && b.flags[1] == 1 && b.flags[2] == 0 && b.flags[3] == (float)f;
        reproj_error(b.reproj, cur, cf, prev, pf, &seed, &held, &exact);
        float inv[16], rs[16];   // the same product in single precision, which is what loses it
        { double c64[16], i64[16]; to_f64(cf, c64); nxr_cam_inverse(c64, i64); float fi[16]; to_f32(i64, fi);   // even with an inverse that is exact to a float
          for (int c = 0; c < 4; c++) for (int rr = 0; rr < 4; rr++) { float v = 0; for (int k = 0; k < 4; k++) v += pf[4 * k + rr] * fi[4 * c + k]; rs[4 * c + rr] = v; } (void)inv; }
        reproj_error(rs, cur, cf, prev, pf, &seed, &single, &sx);
    }
    printf("camera block over %d frames of a drifting camera, 400 points a frame at 1 m to 200 m, pixels of 3840x2160: worst error %.4f against last frame's matrix as held, %.4f against its exact camera; multiplied out in single precision %.2f\n", frames, held, exact, single);
    CHECK(usable, "every frame of the drift has a usable history and counts up");
    CHECK(held < 0.1, "reproj, multiplied out in double and applied in floats, is within 0.1 pixel at 3840x2160 of last frame's own matrix (%.4f)", held);
    CHECK(exact < 0.25, "and within 0.25 pixel of last frame's exact camera, which float matrices cannot do better than (%.4f)", exact);
    CHECK(single > held * 4, "the same product in single precision is several times worse (%.3f against %.4f)", single, held);
    // a still camera, a cut, a frame without a camera, a matrix that is not one
    uint64_t f = 161;
    CHECK(nxr_cam_block(&st, cf, f, &rule, &b) == 0 && b.flags[1] == 1 && b.flags[2] == 1, "the same 64 bytes again: usable, and the camera did not move");
    { int id = 1; for (int i = 0; i < 16; i++) id = id && b.reproj[i] == (i % 5 == 0); CHECK(id, "reproj is then the identity itself"); }
    eye[0] += 400; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf);
    CHECK(nxr_cam_block(&st, cf, ++f, &rule, &b) == 0 && b.flags[0] == 1 && b.flags[1] == 0, "the eye 4 m further in one frame: a cut, history not usable");
    eye[0] += 2; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf);
    CHECK(nxr_cam_block(&st, cf, ++f, &rule, &b) == 0 && b.flags[1] == 1, "the frame after a cut is usable again");
    yaw += 0.6; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf);
    CHECK(nxr_cam_block(&st, cf, ++f, &rule, &b) == 0 && b.flags[1] == 0, "a turn of 34 degrees in one frame: a cut");
    eye[0] += 2; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf); f += 2;
    CHECK(nxr_cam_block(&st, cf, f, &rule, &b) == 0 && b.flags[1] == 0, "a frame with no camera in between: not usable");
    float nan16[16]; memcpy(nan16, cf, sizeof cf); nan16[5] = NAN; float zero[16] = {0};
    CHECK(nxr_cam_block(&st, nan16, ++f, &rule, &b) == -1 && b.flags[0] == 0 && !st.have && nxr_cam_block(&st, zero, ++f, &rule, &b) == -1, "64 bytes that are not a camera's matrix: no block, and nothing kept");
    // the struct as Metal lays it out: a kernel returns every field by name
    eye[0] += 2; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf); nxr_cam_block(&st, cf, ++f, &rule, &b);
    eye[0] += 2; yaw += 0.01; cam_w2p(eye, yaw, pitch, cur); to_f32(cur, cf); nxr_cam_block(&st, cf, ++f, &rule, &b); b.jitter[0] = 0.25f; b.jitter[1] = -0.5f; b.jitter[2] = 0.125f; b.jitter[3] = 0.75f;
    NSError *err = nil; id<MTLLibrary> lib = [dev newLibraryWithSource:@"#include <metal_stdlib>\nusing namespace metal;\n"
        "struct nxr_camera { float4x4 reproj; float4 wv[3]; float4 eye; float4 jitter; float4 flags; };\n"
        "kernel void k(constant nxr_camera &c [[buffer(0)]], device float *o [[buffer(1)]]) {\n"
        "  for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) o[4 * i + j] = c.reproj[i][j];\n"
        "  for (int i = 0; i < 3; i++) for (int j = 0; j < 4; j++) o[16 + 4 * i + j] = c.wv[i][j];\n"
        "  for (int j = 0; j < 4; j++) { o[28 + j] = c.eye[j]; o[32 + j] = c.jitter[j]; o[36 + j] = c.flags[j]; } o[40] = float(sizeof(nxr_camera)); }\n" options:nil error:&err];
    id<MTLComputePipelineState> ps = lib ? [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"] error:&err] : nil;
    CHECK(ps != nil, "the block's struct compiles (%s)", err.localizedDescription.UTF8String ?: "");
    if (ps) {
        id<MTLBuffer> in = [dev newBufferWithBytes:&b length:sizeof b options:MTLResourceStorageModeShared], out = [dev newBufferWithLength:41 * 4 options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> en = [cb computeCommandEncoder];
        [en setComputePipelineState:ps]; [en setBuffer:in offset:0 atIndex:0]; [en setBuffer:out offset:0 atIndex:1];
        [en dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)]; [en endEncoding]; run(cb);
        const float *o = out.contents;
        CHECK(!memcmp(o, &b, 160) && o[40] == 160 && b.flags[1] == 1, "Metal reads the 160 bytes the host wrote field for field (reproj 0, wv 64, eye 112, jitter 128, flags 144)");
    }
}

// ---------- DM_HALF_RES_TEMPORAL ----------
static id<MTLComputePipelineState> g_pst;
// One texel's world point on the ground (y = 0) under camera m, as (signal, raw depth); raw 0 for the sky
static void ground(const double inv[16], const double m[16], double u, double v, double eye_y, double *sig, double *raw) {
    double n0[4] = {u * 2 - 1, 1 - v * 2, 1, 1}, n1[4] = {u * 2 - 1, 1 - v * 2, 0, 1}, a[4], b[4];
    for (int k = 0; k < 4; k++) { a[k] = inv[k] * n0[0] + inv[4 + k] * n0[1] + inv[8 + k] * n0[2] + inv[12 + k]; b[k] = inv[k] * n1[0] + inv[4 + k] * n1[1] + inv[8 + k] * n1[2] + inv[12 + k]; }
    double A[3] = {a[0] / a[3], a[1] / a[3], a[2] / a[3]}, B[3] = {b[0] / b[3], b[1] / b[3], b[2] / b[3]}, dy = B[1] - A[1]; (void)eye_y;
    *raw = 0; *sig = 1;
    if (dy >= -1e-9) return;   // looking up: the sky
    double t = -A[1] / dy, P[3] = {A[0] + t * (B[0] - A[0]), 0, A[2] + t * (B[2] - A[2])}, uvz[3];
    if (!project(m, P, uvz) || uvz[2] <= 0.0005) return;
    *raw = uvz[2]; *sig = 0.5 + 0.3 * sin(P[0] / 60) * sin(P[2] / 60);   // a pattern fixed to the ground
}
// Frames of a camera drifting over a ground, the kernel accumulating a noisy signal of it. track: reproj from the camera block (1), or the identity although the camera
// moves (0: what no reprojection would give). Returns the mean error of the last frame's result against the clean signal in *err, the noise's own in *noise
static void drift(int track, const char *tune, int frames, uint32_t w, uint32_t h, double *err, double *noise, int *counts_ok, int *swap_ok, int *sky_ok) {
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", tune, NULL, &c, NULL, 0);
    __strong id<MTLTexture> H[2]; nxr_ao_history(dev, w * 2, h * 2, H);
    id<MTLTexture> cur = tex(MTLPixelFormatRG16Float, w, h, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModeShared);
    nxr_cam_state st = {0}; nxr_cam_rule rule = nxr_cam_rule_default(); nxr_camera b; uint64_t seed = 99;
    double eye[3] = {30000, 150, -27000}, yaw = 0.3, pitch = 0.42, m[16], inv[16]; float mf[16];
    _Float16 *px = malloc((size_t)w * h * 2 * sizeof *px); double *clean = malloc((size_t)w * h * sizeof *clean), *raws = malloc((size_t)w * h * sizeof *raws);
    int hi = 0; *counts_ok = 1; *swap_ok = 1; *sky_ok = 1; *err = *noise = 0;
    for (int f = 0; f < frames; f++) {
        if (f) { eye[0] += 6; eye[2] -= 4; yaw += 0.002; }
        cam_w2p(eye, yaw, pitch, m); to_f32(m, mf); double mm[16]; to_f64(mf, mm); nxr_cam_inverse(mm, inv);
        nxr_cam_block(&st, mf, 500 + (uint64_t)f, &rule, &b);
        double en = 0; int nn = 0;
        for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
            double s, raw; ground(inv, mm, (x + 0.5) / w, (y + 0.5) / h, eye[1], &s, &raw); double nz = raw > 0 ? 0.3 * (frand(&seed) - 0.5) : 0;
            clean[y * w + x] = s; raws[y * w + x] = raw; px[(y * w + x) * 2] = (_Float16)(s + nz); px[(y * w + x) * 2 + 1] = (_Float16)raw; if (raw > 0) { en += fabs(nz); nn++; }
        }
        [cur replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:px bytesPerRow:(NSUInteger)w * 4];
        hi ^= 1; int usable = f > 0 && b.flags[1] != 0;
        nxr_ao_targs ta; static const float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        nxr_ao_tplan(&c, w, h, cur.gpuResourceID._impl, H[hi ^ 1].gpuResourceID._impl, H[hi].gpuResourceID._impl, track ? b.reproj : ident, usable, 0, &ta);
        id<MTLBuffer> ab = [dev newBufferWithBytes:&ta length:sizeof ta options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> e = [cb computeCommandEncoder];
        [e useResource:cur usage:MTLResourceUsageRead]; [e useResource:H[hi ^ 1] usage:MTLResourceUsageRead]; [e useResource:H[hi] usage:MTLResourceUsageWrite];
        [e setComputePipelineState:g_pst]; [e setBuffer:ab offset:0 atIndex:0];
        [e dispatchThreadgroups:MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [e endEncoding]; run(cb);
        float *v = read_f16(H[hi], 0, NULL), *n = read_f16(H[hi], 2, NULL), *k = read_f16(H[hi], 1, NULL), *pn = f ? read_f16(H[hi ^ 1], 2, NULL) : NULL;
        // the counts: 1 in the first frame; later, in the middle of the picture (whose points were on screen last frame), one more than last frame's up to the longest history
        double es = 0; int ne = 0;
        for (uint32_t y = h / 4; y < h * 3 / 4; y++) for (uint32_t x = w / 4; x < w * 3 / 4; x++) { uint32_t i = y * w + x; if (raws[i] <= 0) continue;
            float want = (float)(f + 1 < 16 ? f + 1 : 16);
            if (track && fabsf(n[i] - want) > 0.26f) *counts_ok = 0;   // a bilinear mix of neighbours that all have the same count
            if (fabsf(k[i] - (float)raws[i]) > (float)raws[i] * 0.002f) *counts_ok = 0;
            es += fabs((double)v[i] - clean[i]); ne++; }
        if (pn) { double a = 0, bb = 0; for (uint32_t i = 0; i < w * h; i++) { a += n[i]; bb += pn[i]; } if (track && !(a > bb)) *swap_ok = 0; }   // this frame's target holds more frames than the one it read
        for (uint32_t i = 0; i < w * h; i++) if (raws[i] <= 0 && (v[i] != 1 || k[i] != 0 || n[i] != 0)) *sky_ok = 0;
        if (f == frames - 1) { *err = es / ne; *noise = en / nn; }
        free(v); free(n); free(k); free(pn);
    }
    free(px); free(clean); free(raws);
}
static void t_temporal(void) {
    NSError *e = nil; NSString *ker = [NSString stringWithContentsOfFile:@"../msl/nxr_ao.metal" encoding:NSUTF8StringEncoding error:&e];
    id<MTLLibrary> lib = [dev newLibraryWithSource:ker options:nil error:&e]; g_pst = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"nxr_ao_temporal"] error:&e];
    CHECK(g_pst != nil, "nxr_ao_temporal compiles (%s)", e.localizedDescription.UTF8String ?: ""); if (!g_pst) return;
    // the history targets: exactly half, at every size, made one after the other
    static const uint32_t sizes[][2] = {{1920, 1080}, {2560, 1440}, {3200, 1800}, {3840, 2160}, {1281, 721}};
    NSUInteger before = dev.currentAllocatedSize; { nxr_ao_cfg off; nxr_ao_cfg_parse(NULL, NULL, NULL, &off, NULL, 0); CHECK(!off.on && dev.currentAllocatedSize == before, "unset: no history target is made"); }
    __strong id<MTLTexture> H[2] = {nil, nil};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) @autoreleasepool {
        uint32_t w, h; nxr_ao_half(sizes[i][0], sizes[i][1], &w, &h);
        int ok = nxr_ao_history(dev, sizes[i][0], sizes[i][1], H) == 0 && H[0] != H[1];
        for (int k = 0; ok && k < 2; k++) ok = H[k].width == w && H[k].height == h && H[k].pixelFormat == MTLPixelFormatRGBA16Float && H[k].storageMode == MTLStorageModePrivate;
        CHECK(ok, "%ux%u: two RGBA16Float history targets of exactly %ux%u", sizes[i][0], sizes[i][1], w, h);
    }
    // accumulation under a drifting camera, against the same frames with no reprojection
    double err, noise, err0, noise0, e1, n1; int counts, swap, sky, c0, s0, k0, c1, s1, k1;
    drift(1, NULL, 14, 320, 180, &err, &noise, &c1, &swap, &sky);
    drift(0, NULL, 14, 320, 180, &err0, &noise0, &c0, &s0, &k0);
    drift(1, "forget=0", 20, 320, 180, &e1, &n1, &counts, &s1, &k1);   // nothing dropped for a clip: the count is the frames a point has been seen
    printf("history over 14 frames of a camera drifting about 6 half-size texels a frame: mean error of the accumulated signal %.4f against %.4f for one frame's noise; with no reprojection %.4f\n", err, noise, err0);
    (void)s1; (void)k1; (void)c1;
    CHECK(counts, "with no share dropped for a clip, each texel's count goes up by one a frame to the longest history (16) and stays there for 20 frames, and its key is this frame's: the ground is followed up to the horizon, where its distance changes by more than the tolerance from one texel to the next");
    CHECK(swap, "the two targets are written in turn: this frame's holds more frames than the one it read");
    CHECK(sky, "the far plane stays open, with no history");
    CHECK(err < noise * 0.5, "the accumulated signal is less than half as noisy as one frame (%.4f against %.4f)", err, noise);
    {   // a still camera over two frames, and something nearer in a rectangle of the second: history restarts there and nowhere else; a frame with no usable history restarts everywhere
        enum { W = 96, HH = 64 }; nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0);
        __strong id<MTLTexture> T[2]; nxr_ao_history(dev, W * 2, HH * 2, T);
        id<MTLTexture> cur = tex(MTLPixelFormatRG16Float, W, HH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModeShared);
        _Float16 px[W * HH * 2]; int bad[3] = {0, 0, 0};
        for (int f = 0; f < 3; f++) {
            for (int y = 0; y < HH; y++) for (int x = 0; x < W; x++) { int in = f >= 1 && x >= 30 && x < 50 && y >= 20 && y < 40; px[(y * W + x) * 2] = (_Float16)0.5f; px[(y * W + x) * 2 + 1] = (_Float16)(in ? 0.3f : 0.2f); }
            [cur replaceRegion:MTLRegionMake2D(0, 0, W, HH) mipmapLevel:0 withBytes:px bytesPerRow:W * 4];
            nxr_ao_targs ta; nxr_ao_tplan(&c, W, HH, cur.gpuResourceID._impl, T[(f + 1) & 1].gpuResourceID._impl, T[f & 1].gpuResourceID._impl, NULL, f == 1, f == 1, &ta);   // frame 2: not usable (a cut)
            id<MTLBuffer> ab = [dev newBufferWithBytes:&ta length:sizeof ta options:MTLResourceStorageModeShared];
            id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> en = [cb computeCommandEncoder];
            [en useResource:cur usage:MTLResourceUsageRead]; [en useResource:T[(f + 1) & 1] usage:MTLResourceUsageRead]; [en useResource:T[f & 1] usage:MTLResourceUsageWrite];
            [en setComputePipelineState:g_pst]; [en setBuffer:ab offset:0 atIndex:0]; [en dispatchThreadgroups:MTLSizeMake((W + 7) / 8, (HH + 7) / 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)]; [en endEncoding]; run(cb);
            float *n = read_f16(T[f & 1], 2, NULL);
            for (int y = 2; y < HH - 2; y++) for (int x = 2; x < W - 2; x++) { int in = x >= 30 && x < 50 && y >= 20 && y < 40, edge = (x >= 29 && x <= 50 && y >= 19 && y <= 40) && !(x >= 31 && x < 49 && y >= 21 && y < 39);
                float want = f == 1 ? (in ? 1 : 2) : 1; if (!(f == 1 && edge) && n[y * W + x] != want) bad[f]++; }
            free(n);
        }
        CHECK(!bad[0] && !bad[1], "where the depth changed by more than the tolerance history restarts at one frame, and it goes on everywhere else (%d and %d texels differ)", bad[0], bad[1]);
        CHECK(!bad[2], "a frame with no usable history (a cut, another size, no camera) is that frame alone (%d texels differ)", bad[2]);
    }
    CHECK(err0 > err * 1.5, "without the camera block's reprojection the same frames are off by %.4f: the history is read where the point was", err0);
}

static void t_time(void) {
    enum { FW = 3840, FH = 2160, RUNS = 9 }; uint32_t w, h; nxr_ao_half(FW, FH, &w, &h);
    nxr_ao_cfg c; nxr_ao_cfg_parse("1", NULL, NULL, &c, NULL, 0);
    float *z = corner(FW, FH, 6, 1); id<MTLTexture> d = depth_tex(z, FW, FH); free(z);
    __strong id<MTLTexture> t[3]; nxr_ao_targets(dev, FW, FH, t);
    __strong id<MTLTexture> f[3] = {tex(MTLPixelFormatR32Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate),
                                    tex(MTLPixelFormatRG16Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate),
                                    tex(MTLPixelFormatRG16Float, FW, FH, MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite, MTLStorageModePrivate)};
    double full_gtao[RUNS], full_all[RUNS], half_all[RUNS], half_read[RUNS]; g_reps = 4;
    for (int i = -2; i < RUNS; i++) @autoreleasepool {   // two runs first, not counted
        double a = chain(&c, d, f, 0, NXR_AO_BLUR_X), b = chain(&c, d, f, NXR_AO_BLUR_X, NXR_AO_PASSES), hc = chain(&c, d, t, 0, NXR_AO_PASSES), hr; read_full(t[1], d, &hr);
        if (i >= 0) { full_gtao[i] = a; full_all[i] = a + b; half_all[i] = hc; half_read[i] = hr; }
    }
    g_reps = 1;
    double fg = median(full_gtao, RUNS), fa = median(full_all, RUNS), ha = median(half_all, RUNS), hr = median(half_read, RUNS);
    printf("GPU time at %dx%d on %s (median of %d): occlusion at full size %.2f ms (%.2f ms with the blur); at half size, key + occlusion + blur %.2f ms, the full-size read %.2f ms, %.2f ms in all: %.1fx faster than the full-size occlusion alone\n",
           FW, FH, dev.name.UTF8String, RUNS, fg, fa, ha, hr, ha + hr, fg / (ha + hr));
    // Ratios, with room: the times themselves move with whatever else draws on this GPU (2.0 to 2.6 times faster was seen, 0.25 to 0.29 for the chain)
    CHECK(ha + hr < fg * 0.75, "half size with its read (%.2f ms) takes less than 0.75 of the occlusion at full size (%.2f ms)", ha + hr, fg);
    CHECK(ha < fa * 0.5, "the half-size chain (%.2f ms) takes less than half of the same chain at full size (%.2f ms)", ha, fa);
}

int main(void) { @autoreleasepool {
    dev = MTLCreateSystemDefaultDevice(); if (!dev) { printf("SKIP: no Metal device\n"); return 0; }
    q = [dev newCommandQueue];
    NSError *e = nil;
    NSString *ker = [NSString stringWithContentsOfFile:@"../msl/nxr_ao.metal" encoding:NSUTF8StringEncoding error:&e], *mod = [NSString stringWithContentsOfFile:@"../nvn/nvn_remix_ao.metal" encoding:NSUTF8StringEncoding error:&e];
    if (!ker || !mod) { printf("FAIL: ../msl/nxr_ao.metal or ../nvn/nvn_remix_ao.metal cannot be read (run from dm/gfx/tests)\n"); return 1; }
    id<MTLLibrary> lib = [dev newLibraryWithSource:ker options:nil error:&e];
    if (!lib) { printf("FAIL: nxr_ao.metal does not compile: %s\n", e.localizedDescription.UTF8String); return 1; }
    for (int i = 0; i < NXR_AO_PASSES; i++) { g_ps[i] = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@(nxr_ao_fn[i])] error:&e]; if (!g_ps[i]) { printf("FAIL: no pipeline for %s: %s\n", nxr_ao_fn[i], e.localizedDescription.UTF8String); return 1; } }
    NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\n%@\n"
        "struct V { float4 p [[position]]; };\n"
        "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n"
        "fragment float4 fs(V in [[stage_in]], depth2d<float> nxr_scene_depth [[texture(1)]], texture2d<float> nxr_half_ao [[texture(%d)]]) {\n"
        "    return float4(nxr_half_ao_read(nxr_half_ao, nxr_scene_depth, in.p.xy), nxr_half_ao_has(nxr_half_ao) ? 1.0 : 0.0, 0, 1); }\n", mod, NXR_SLOT_HALF_AO];
    id<MTLLibrary> rl = [dev newLibraryWithSource:src options:nil error:&e];
    if (!rl) { printf("FAIL: nvn_remix_ao.metal does not compile in a fragment shader: %s\n", e.localizedDescription.UTF8String); return 1; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [rl newFunctionWithName:@"vs"]; pd.fragmentFunction = [rl newFunctionWithName:@"fs"]; pd.colorAttachments[0].pixelFormat = MTLPixelFormatR16Float;
    g_read = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
    if (!g_read) { printf("FAIL: no pipeline for the full-size read: %s\n", e.localizedDescription.UTF8String); return 1; }
    t_switch(); t_targets(); t_occlusion(); t_edges(); t_camera(); t_temporal(); t_time();
    printf("t_remix_halfres_ao: %d checks, %d failed (Metal validation %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off");
    return g_fail != 0;
} }
