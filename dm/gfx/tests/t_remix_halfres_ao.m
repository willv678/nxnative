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
    NSUInteger w = t.width, h = t.height, n = t.pixelFormat == MTLPixelFormatRG16Float ? 2 : 1;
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
    CHECK(nxr_ft_slots(0, 0, 0) == 1 && nxr_ft_slots(1, 0, 0) == 4 && nxr_ft_slots(1, 1, 0) == 5, "off: the fragment argument table has the slots it had (1, 4, or 5 with the G-buffer target)");
    CHECK(nxr_ft_slots(1, 0, 1) == NXR_SLOT_HALF_AO + 1 && nxr_ft_slots(1, 1, 1) == 6 && NXR_SLOT_HALF_AO == 5, "on: six slots, the result in slot 5");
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
    t_switch(); t_targets(); t_occlusion(); t_edges(); t_time();
    printf("t_remix_halfres_ao: %d checks, %d failed (Metal validation %s)\n", g_checks, g_fail, getenv("MTL_DEBUG_LAYER") ? "on" : "off");
    return g_fail != 0;
} }
