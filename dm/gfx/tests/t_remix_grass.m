// DM_SHELL_GRASS, checked without a game: the fragment module (../nvn/nvn_remix_grass.metal) compiled as a shader takes it in, and drawn the way the host draws a grass
// draw (../nvn/nvn_remix.inc "Shell grass"): the surface once with the constants of mode 1, then again per shell with the viewport moved up by nxr_grass_shifts' pixels and
// the constants of mode 2, depth test and depth write on. What is checked is the contract's geometry, which no game run is needed for:
//   - mode 0 leaves every pixel as it was (a draw that gets no shells, and a host started without DM_SHELL_GRASS);
//   - a ground seen at an angle gets blades, they stand above its far edge (the silhouette), and none is further up than the reach;
//   - a surface seen face on, and a ceiling, get none;
//   - a flipped viewport (up_y = 1) gives the same picture upside down;
//   - a shell is seen only where its ground would be (the slope-scaled depth bias, nxr_grass_slope): a ground with a floor laid 5 cm over it gets no blade through the
//     floor, whichever is drawn first, and with `stand 1` (the root's depth) it gets a carpet of them, which is what a game run showed;
//   - no blades where the tagged texture is not the albedo's (the register mask) or the weight is 0, fewer at half weight;
//   - DM_SHELL_GRASS_CULL (nvn_remix_grass.h): the number of shells a draw gets falls with its nearest view depth and never rises, is all of them up to the near
//     distance and none from the far one; the box around a draw's vertices and its least clip w are right for 32-bit and 16-bit positions, with and without indices; and
//     under a fragment shader that fades its blades with distance by the same rule, a ground drawn with only the shells the rule keeps is the same picture, byte for
//     byte, as with all of them, at every distance, while one shell fewer than the rule keeps is not.
// ./t_remix_grass [out.png] also saves the ground's picture.
#import <Metal/Metal.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <CoreGraphics/CoreGraphics.h>
#include <simd/simd.h>
#include "../nvn/nvn_remix_grass.h"

enum { W = 640, H = 480 };
static int g_checks, g_fail;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *k_harness =
    "struct U { float4x4 mvp; float weight; float cover; float lod_near, lod_far, lod_keep, lod_slope; };\n"
    "struct V { float4 p [[position]]; float2 uv; };\n"
    "vertex V vs(uint id [[vertex_id]], constant U& u [[buffer(0)]], const device float4 *verts [[buffer(1)]]) {\n"
    "    float4 a = verts[id]; V o; o.p = u.mvp * float4(a.xyz, 1.0); o.uv = a.xz * 0.5; return o; }\n"   // a texture 2 units wide
    "fragment float4 fs(V in [[stage_in]], constant U& u [[buffer(0)]], constant nxr_grass_params& g [[buffer(27)]]) {\n"
    "    bool kill; float k = nxr_grass(g, in.uv, 1.0, in.p, nxr_grass_weight(g, 3u) * u.weight, kill);\n"   // the albedo is the texture of register 3
    "    if (u.lod_far > 0.0 && g.mode == 2u) {\n"   // a module that fades with distance, as nx-remix's foliage_v2.metal: none from lod_far, shorter from lod_near
    "        float dist = 1.0 / in.p.w, nk = 1.0 - smoothstep(min(u.lod_near, u.lod_far - 1e-3), u.lod_far, dist);\n"
    "        if (dist >= u.lod_far || g.shift_lo >= g.reach * (u.lod_keep + u.lod_slope * nk)) kill = true; }\n"
    "    if (kill) discard_fragment();\n"
    "    if (u.cover > 0.0) return float4(0.5, 0.5, 0.5, 0.25);\n"
    "    float2 c = floor(in.uv * 2.0); float chk = abs(fmod(c.x + c.y, 2.0));\n"
    "    float3 albedo = mix(float3(0.25, 0.50, 0.15), float3(0.32, 0.60, 0.22), chk);\n"
    "    return float4(albedo * k, g.mode == 2u ? 1.0 : 0.5); }\n";   // alpha: 255 a blade, 128 the surface, 64 a floor over it, 0 nothing

static simd_float4x4 persp(float fovy, float aspect, float n, float f) {   // Metal's clip space: z 0 near, 1 far
    float t = 1.0f / tanf(fovy * 0.5f);
    return (simd_float4x4){{{t / aspect, 0, 0, 0}, {0, t, 0, 0}, {0, 0, f / (n - f), -1}, {0, 0, n * f / (n - f), 0}}};
}
static simd_float4x4 view(simd_float3 eye, float pitch) {   // looking along -z, turned by pitch about x (negative: down)
    float c = cosf(pitch), s = sinf(pitch);
    simd_float4x4 r = {{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}, {0, 0, 0, 1}}};   // the inverse of the camera's rotation
    simd_float4x4 tr = matrix_identity_float4x4; tr.columns[3] = simd_make_float4(-eye.x, -eye.y, -eye.z, 1);
    return simd_mul(r, tr);
}

typedef struct { int base, blade; int top_base, top_blade, bot_base, bot_blade; uint8_t *px; } shot;
typedef struct { simd_float4x4 mvp; float weight, cover, near, far, keep, slope, pad[2]; } uni;
// What the draws below vary, beside the surface: stand (grass.tsv's, 1 = the root's depth), the weight the shader passes, the registers with a tagged texture, and a floor
// 5 cm over the ground and larger than it (cover 1: drawn before the ground and its shells, 2: after)
// lod: the fragment shader's distance rule (far 0: none); keep: how many of the shells are drawn (-1: all), as the host's DM_SHELL_GRASS_CULL leaves them
static struct { float stand, weight; uint32_t tex; int cover; nxr_grass_lod lod; int keep; } T = {0.1f, 1, 1u << 3, 0, {0, 0, 1, 0}, -1};
static int g_shells;   // the shells the last draw() drew
// One surface (two triangles), drawn as the host draws a grass draw. mode0: with the constants that say none, and no shells. flipped: under a viewport of negative height
static shot draw(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> ps, id<MTLDepthStencilState> ds, simd_float4x4 mvp, const float (*quad)[4], int mode0, int flipped, int layers, int *last_shift) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModeShared;
    id<MTLTexture> ct = [dev newTextureWithDescriptor:td];
    td.pixelFormat = MTLPixelFormatDepth32Float; td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> dt = [dev newTextureWithDescriptor:td];
    float verts[6][4]; static const int ix[6] = {0, 1, 2, 0, 2, 3}; for (int i = 0; i < 6; i++) memcpy(verts[i], quad[ix[i]], sizeof verts[i]);
    id<MTLBuffer> vb = [dev newBufferWithBytes:verts length:sizeof verts options:MTLResourceStorageModeShared];
    uni un[2] = {{mvp, T.weight, 0, T.lod.near, T.lod.far, T.lod.keep, T.lod.slope, {0, 0}}, {mvp, 1, 1, 0, 0, 0, 0, {0, 0}}};
    id<MTLBuffer> ub = [dev newBufferWithBytes:un length:sizeof un options:MTLResourceStorageModeShared];
    static const float cq[4][4] = {{-5, 0.05f, -0.5f, 0}, {5, 0.05f, -0.5f, 0}, {5, 0.05f, -9, 0}, {-5, 0.05f, -9, 0}}; float cverts[6][4]; for (int i = 0; i < 6; i++) memcpy(cverts[i], cq[ix[i]], sizeof cverts[i]);
    id<MTLBuffer> cvb = [dev newBufferWithBytes:cverts length:sizeof cverts options:MTLResourceStorageModeShared];
    nxr_grass_params none = {0}; id<MTLBuffer> nb = [dev newBufferWithBytes:&none length:sizeof none options:MTLResourceStorageModeShared];
    int shift[NXR_GRASS_MAX_LAYERS + 1]; float reach = 0.05f * H;
    int n = nxr_grass_shifts(layers, reach, shift); if (last_shift) *last_shift = shift[n];
    nxr_grass_params par[NXR_GRASS_MAX_LAYERS + 1]; float up = flipped ? 1 : -1;
    for (int j = 0; j <= n; j++) par[j] = (nxr_grass_params){.mode = mode0 ? 0 : j ? 2 : 1, .shift_hi = (float)shift[j], .shift_lo = j ? (float)shift[j - 1] : 0, .up_y = up, .height = 0.06f, .density = 60,
                                                              .reach = reach, .frame = 0, .wind = 0.12f, .ao = 0.45f, .layer = (float)j / (float)n, .tex = T.tex};
    id<MTLBuffer> pb = [dev newBufferWithBytes:par length:sizeof par options:MTLResourceStorageModeShared];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = ct; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0); rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.depthAttachment.texture = dt; rp.depthAttachment.loadAction = MTLLoadActionClear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = MTLStoreActionDontCare;
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
    [en setRenderPipelineState:ps]; [en setDepthStencilState:ds]; [en setCullMode:MTLCullModeNone];
    #define COVER() do { [en setViewport:(MTLViewport){0, flipped ? H : 0, W, flipped ? -H : H, 0, 1}]; [en setDepthBias:0 slopeScale:0 clamp:0]; [en setVertexBuffer:ub offset:sizeof(uni) atIndex:0]; [en setFragmentBuffer:ub offset:sizeof(uni) atIndex:0]; \
        [en setVertexBuffer:cvb offset:0 atIndex:1]; [en setFragmentBuffer:nb offset:0 atIndex:NXR_BUF_GRASS]; [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6]; } while (0)
    if (T.cover == 1) COVER();
    [en setVertexBuffer:ub offset:0 atIndex:0]; [en setFragmentBuffer:ub offset:0 atIndex:0]; [en setVertexBuffer:vb offset:0 atIndex:1];
    g_shells = mode0 ? 0 : T.keep >= 0 && T.keep < n ? T.keep : n;
    for (int j = 0; j <= g_shells; j++) {
        MTLViewport v = {0, 0, W, H, 0, 1};
        if (flipped) { v.originY += v.height; v.height = -v.height; }
        v.originY += (double)up * shift[j];   // nxr_grass_viewport
        [en setViewport:v]; [en setFragmentBuffer:pb offset:(NSUInteger)j * sizeof(nxr_grass_params) atIndex:NXR_BUF_GRASS];
        [en setDepthBias:0 slopeScale:nxr_grass_slope(shift[j], T.stand) clamp:0];   // nxr_grass_bias, under a LESS compare
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    }
    if (T.cover == 2) COVER();
    [en endEncoding]; [cb commit]; [cb waitUntilCompleted];
    shot s = {0, 0, H, H, -1, -1, malloc(W * H * 4)};
    [ct getBytes:s.px bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint8_t a = s.px[(y * W + x) * 4 + 3];
        if (a == 255) { s.blade++; if (y < s.top_blade) s.top_blade = y; if (y > s.bot_blade) s.bot_blade = y; }
        else if (a == 128) { s.base++; if (y < s.top_base) s.top_base = y; if (y > s.bot_base) s.bot_base = y; } }
    return s;
}
static void png(const char *path, const uint8_t *px) {
    uint8_t *o = malloc(W * H * 4); for (int i = 0; i < W * H; i++) { memcpy(o + i * 4, px + i * 4, 3); o[i * 4 + 3] = 255; if (!px[i * 4 + 3]) { o[i * 4] = 150; o[i * 4 + 1] = 180; o[i * 4 + 2] = 220; } }
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, o, W * H * 4, NULL);
    CGImageRef img = CGImageCreate(W, H, 8, 32, W * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipLast, dp, NULL, false, kCGRenderingIntentDefault);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL);
    if (d) { CGImageDestinationAddImage(d, img, NULL); if (CGImageDestinationFinalize(d)) printf("saved %s\n", path); CFRelease(d); }
    CFRelease(url); CGImageRelease(img); CGDataProviderRelease(dp); CGColorSpaceRelease(cs); free(o);
}

int main(int argc, char **argv) { @autoreleasepool {
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice(); if (!dev) { printf("t_remix_grass: no Metal device, skipped\n"); return 0; }
    NSError *e = nil;
    NSString *mod = [NSString stringWithContentsOfFile:@"../nvn/nvn_remix_grass.metal" encoding:NSUTF8StringEncoding error:&e];
    if (!mod) { printf("FAIL: ../nvn/nvn_remix_grass.metal cannot be read (run from dm/gfx/tests)\n"); return 1; }
    NSString *src = [NSString stringWithFormat:@"#include <metal_stdlib>\nusing namespace metal;\n%@\n%s", mod, k_harness];
    id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&e];
    if (!lib) { printf("FAIL: the module does not compile: %s\n", e.localizedDescription.UTF8String); return 1; }
    MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
    pd.vertexFunction = [lib newFunctionWithName:@"vs"]; pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
    pd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm; pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
    id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
    if (!ps) { printf("FAIL: no pipeline: %s\n", e.localizedDescription.UTF8String); return 1; }
    MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new]; dd.depthCompareFunction = MTLCompareFunctionLess; dd.depthWriteEnabled = YES;
    id<MTLDepthStencilState> ds = [dev newDepthStencilStateWithDescriptor:dd];
    id<MTLCommandQueue> q = [dev newCommandQueue];

    simd_float4x4 proj = persp(0.8f, (float)W / H, 0.1f, 100);
    simd_float4x4 cam = simd_mul(proj, view(simd_make_float3(0, 1.6f, 0), -0.45f));
    static const float ground[4][4] = {{-3, 0, -1.5f, 0}, {3, 0, -1.5f, 0}, {3, 0, -6, 0}, {-3, 0, -6, 0}};
    int last = 0;
    shot plain = draw(dev, q, ps, ds, cam, ground, 1, 0, 10, NULL), g = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, &last);
    if (argc > 1) png(argv[1], g.px);
    // mode 0: the albedo untouched, in every pixel the surface covers
    int off = 0; for (int i = 0; i < W * H; i++) if (plain.px[i * 4 + 3]) { const uint8_t *p = plain.px + i * 4; off += !((p[0] == 64 || p[0] == 82) && (p[1] == 128 || p[1] == 153)); }
    CHECK(plain.base > W * H / 8 && !plain.blade && !off, "mode 0: %d surface pixels, %d blade pixels, %d pixels not the albedo", plain.base, plain.blade, off);
    // the ground: blades, over a fair part of it, standing above its far edge but never further than the last shell's move, and none below its near edge
    CHECK(g.blade > plain.base / 5, "the ground has %d blade pixels over %d surface pixels", g.blade, plain.base);
    CHECK(g.top_blade < plain.top_base, "no blade stands above the ground's far edge (blades from row %d, the ground from row %d)", g.top_blade, plain.top_base);
    CHECK(g.top_blade >= plain.top_base - last, "a blade is %d rows above the ground's far edge, past the last shell's %d", plain.top_base - g.top_blade, last);
    CHECK(g.bot_blade <= plain.bot_base, "a blade is below the ground's near edge (row %d, the ground ends at %d)", g.bot_blade, plain.bot_base);
    printf("ground: %d surface pixels; with shells %d of the picture's pixels are blades, the highest %d rows above the far edge (last shell %d pixels up)\n", plain.base, g.blade, plain.top_base - g.top_blade, last);
    // a flipped viewport: the same picture upside down
    shot f = draw(dev, q, ps, ds, cam, ground, 0, 1, 10, NULL);
    int diff = 0; for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) diff += (f.px[((H - 1 - y) * W + x) * 4 + 3] == 255) != (g.px[(y * W + x) * 4 + 3] == 255);
    CHECK(f.blade > 0 && diff * 50 <= g.blade, "flipped viewport: %d blade pixels (%d upright), %d differ after turning it over", f.blade, g.blade, diff);
    // seen face on (the camera straight above): no blades
    static const float small[4][4] = {{-1, 0, -1, 0}, {1, 0, -1, 0}, {1, 0, 1, 0}, {-1, 0, 1, 0}};
    shot top = draw(dev, q, ps, ds, simd_mul(proj, view(simd_make_float3(0, 3, 0), -1.5707963f)), small, 0, 0, 10, NULL);
    CHECK(top.base > 1000 && !top.blade, "face on: %d surface pixels, %d blade pixels", top.base, top.blade);
    // a ceiling (the same camera, the surface above it): no blades
    static const float ceil_[4][4] = {{-3, 3.2f, -1.5f, 0}, {3, 3.2f, -1.5f, 0}, {3, 3.2f, -6, 0}, {-3, 3.2f, -6, 0}};
    shot up = draw(dev, q, ps, ds, simd_mul(proj, view(simd_make_float3(0, 1.6f, 0), 0.45f)), ceil_, 0, 0, 10, NULL);
    CHECK(up.base > 1000 && !up.blade, "ceiling: %d surface pixels, %d blade pixels", up.base, up.blade);
    // a wall facing the camera's side (tilted about the screen's vertical): no blades
    static const float wall[4][4] = {{2, 0, -1.5f, 0}, {2, 3, -1.5f, 0}, {2, 3, -6, 0}, {2, 0, -6, 0}};
    shot side = draw(dev, q, ps, ds, simd_mul(proj, view(simd_make_float3(0, 1.6f, 0), 0)), wall, 0, 0, 10, NULL);
    CHECK(side.base > 1000 && side.blade * 100 <= side.base, "side wall: %d surface pixels, %d blade pixels", side.base, side.blade);
    // The shells' depth. Over the ground itself the bias changes nothing: the same pixels are blades as with the root's depth
    T.stand = 1; shot root = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.stand = 0.1f;
    int inside = 0, changed = 0, other_blade = 0; for (int i = 0; i < W * H; i++) if (plain.px[i * 4 + 3]) { inside++; changed += (g.px[i * 4 + 3] == 255) != (root.px[i * 4 + 3] == 255); other_blade += memcmp(g.px + i * 4, root.px + i * 4, 3) != 0; }
    CHECK(changed * 200 <= inside, "over the ground, %d of %d pixels are a blade with the bias and not with the root's depth, or the reverse", changed, inside);
    CHECK(other_blade * 50 <= inside, "over the ground, %d of %d pixels show another blade with the bias than with the root's depth: the shells do not order by their roots", other_blade, inside);
    printf("the bias against the root's depth, over the ground: %d of %d pixels differ in being a blade, %d in which blade\n", changed, inside, other_blade);
    // A floor 5 cm over the ground hides it and every blade, whether it is drawn before or after; with the root's depth the blades stand on the floor
    T.cover = 1; shot cb = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.cover = 2; shot ca = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL);
    CHECK(!cb.blade && !cb.base && !ca.blade && !ca.base, "a floor over the ground: %d blade and %d ground pixels show with the floor drawn first, %d and %d with it drawn last", cb.blade, cb.base, ca.blade, ca.base);
    T.stand = 1; T.cover = 1; shot rb = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.cover = 2; shot ra = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.stand = 0.1f; T.cover = 0;
    CHECK(rb.blade > g.blade / 10 && ra.blade > g.blade / 10 && !rb.base && !ra.base, "stand 1 (the root's depth) under a floor: %d blade pixels with the floor drawn first, %d with it drawn last, of %d without a floor", rb.blade, ra.blade, g.blade);
    printf("a floor 5 cm over the ground: %d / %d blade pixels through it with the bias (floor first / last), %d / %d with the root's depth\n", cb.blade, ca.blade, rb.blade, ra.blade);
    // the camera rolled 20 degrees: depth also changes along x, and the bias (the larger of the two slopes) still puts the shells on the ground
    { float cr = cosf(0.35f), sr = sinf(0.35f); simd_float4x4 roll = {{{cr, sr, 0, 0}, {-sr, cr, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
      simd_float4x4 rc = simd_mul(proj, simd_mul(roll, view(simd_make_float3(0, 1.6f, 0), -0.45f)));
      T.stand = 1; shot r1 = draw(dev, q, ps, ds, rc, ground, 0, 0, 10, NULL); T.stand = 0.1f; shot r0 = draw(dev, q, ps, ds, rc, ground, 0, 0, 10, NULL);
      CHECK(r1.blade > 1000 && r0.blade * 10 >= r1.blade * 8, "rolled camera: %d blade pixels with the bias, %d with the root's depth", r0.blade, r1.blade);
      printf("rolled 20 degrees: %d blade pixels with the bias, %d with the root's depth\n", r0.blade, r1.blade); }
    // The weight: none where the tagged texture is in another register than the albedo's, none at weight 0 (and the ground as it was), fewer at half
    T.tex = 1u << 2; shot other = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.tex = 1u << 3;
    int dark = 0; for (int i = 0; i < W * H; i++) dark += memcmp(other.px + i * 4, plain.px + i * 4, 3) != 0;
    CHECK(!other.blade && other.base == plain.base && !dark, "tagged texture in another register: %d blade pixels, %d surface pixels (%d plain), %d not the albedo", other.blade, other.base, plain.base, dark);
    T.weight = 0; shot w0 = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.weight = 0.5f; shot w5 = draw(dev, q, ps, ds, cam, ground, 0, 0, 10, NULL); T.weight = 1;
    CHECK(!w0.blade && w0.base == plain.base, "weight 0: %d blade pixels, %d surface pixels (%d plain)", w0.blade, w0.base, plain.base);
    CHECK(w5.blade * 10 > g.blade * 2 && w5.blade * 10 < g.blade * 8, "weight 0.5: %d blade pixels, %d at weight 1", w5.blade, g.blade);
    printf("weight 0.5: %d blade pixels, weight 1: %d\n", w5.blade, g.blade);
    // fewer layers reach as far: the moves end at the same pixel
    int l4 = 0, l32 = 0; shot a = draw(dev, q, ps, ds, cam, ground, 0, 0, 4, &l4), b = draw(dev, q, ps, ds, cam, ground, 0, 0, 32, &l32);
    CHECK(l4 == last && l32 >= last && a.blade > 0 && b.blade >= g.blade * 9 / 10, "layers: 4 end %d pixels up with %d blade pixels, 10 end %d with %d, 32 end %d with %d", l4, a.blade, last, g.blade, l32, b.blade);
    // ---------- DM_SHELL_GRASS_CULL ----------
    {   // the rule: all the shells up to the near distance, never more further away, none from the far distance
        int shift[NXR_GRASS_MAX_LAYERS + 1], n = nxr_grass_shifts(10, 64.8f, shift), prev = n, rises = 0, steps = 0; nxr_grass_lod fol = {1200, 2500, 0.55f, 0.60f}, cut = {1200, 2500, 1, 0}, none = {0, 0, 1, 0};
        CHECK(n == 10 && nxr_grass_keep(n, shift, 64.8f, 0, &fol) == n && nxr_grass_keep(n, shift, 64.8f, 1200, &fol) == n && nxr_grass_keep(n, shift, 64.8f, -50, &fol) == n, "up to the near distance, and for a draw that reaches behind the camera, every shell is drawn");
        for (double z = 0; z <= 3000; z += 5) { int k = nxr_grass_keep(n, shift, 64.8f, z, &fol); rises += k > prev; steps += k < prev; prev = k; }
        CHECK(!rises && steps >= 3 && prev == 0, "between the two the count only falls with the distance, in %d steps, to none", steps);
        CHECK(nxr_grass_keep(n, shift, 64.8f, 2499, &fol) > 0 && nxr_grass_keep(n, shift, 64.8f, 2500, &fol) > 0 && nxr_grass_keep(n, shift, 64.8f, 2501, &fol) == 0 && nxr_grass_keep(n, shift, 64.8f, 1e9, &fol) == 0, "from the far distance on, none; at it, rounded towards drawing, still some");
        int k24 = nxr_grass_keep(n, shift, 64.8f, 2499, &fol); float lim = 64.8f * 0.55f;
        CHECK(k24 < n && (float)shift[k24 - 1] < lim * 1.01f && (float)shift[k24] >= lim, "just short of it, the shells whose lower move is under reach * keep (%d of %d: moves under %.1f pixels)", k24, n, lim);
        CHECK(nxr_grass_keep(n, shift, 64.8f, 2499, &cut) == n && nxr_grass_keep(n, shift, 64.8f, 2501, &cut) == 0, "with no keep and slope (a module that only has a far distance): all of them up to it, then none");
        CHECK(nxr_grass_keep(n, shift, 64.8f, 1e9, &none) == n && nxr_grass_keep(n, shift, 64.8f, (double)NAN, &fol) == n, "with no rule, or a draw whose distance is not known, every shell is drawn");
    }
    {   // the box around a draw's vertices, and its least clip w
        float vf[8][4] = {{9, 9, 9, 0}, {-1, 0, -4, 0}, {2, 0.5f, -4, 0}, {2, 0, -7, 0}, {-1, 0.25f, -7, 0}, {50, 50, 50, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
        uint16_t ix[7] = {0, 1, 2, 0xffff, 2, 3, 0}; uint32_t ix32[6] = {0, 1, 2, 0, 2, 3}; float lo[3], hi[3]; int64_t a, b;
        nxr_grass_vsrc v = {(const uint8_t *)vf, sizeof vf, 16, 0};
        int r1 = nxr_grass_bounds(&v, ix, 2, 7, 1, lo, hi, &a, &b);
        CHECK(!r1 && lo[0] == -1 && lo[1] == 0 && lo[2] == -7 && hi[0] == 2 && hi[1] == 0.5f && hi[2] == -4 && a == 1 && b == 4, "16-bit indices with a base vertex and a restart index: the box of vertices 1 to 4 (%g %g %g .. %g %g %g)", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
        float lo2[3], hi2[3]; int r2 = nxr_grass_bounds(&v, ix32, 4, 6, 1, lo2, hi2, &a, &b), r3 = nxr_grass_bounds(&v, NULL, 0, 4, 1, lo, hi, &a, &b);
        CHECK(!r2 && !r3 && !memcmp(lo, lo2, 12) && !memcmp(hi, hi2, 12) && a == 1 && b == 4, "the same box from 32-bit indices and from a draw with none");
        _Float16 vh[5][4]; for (int i = 0; i < 5; i++) for (int k = 0; k < 4; k++) vh[i][k] = (_Float16)vf[i][k];
        nxr_grass_vsrc h16 = {(const uint8_t *)vh, sizeof vh, 8, 1}; int r4 = nxr_grass_bounds(&h16, ix, 2, 7, 1, lo2, hi2, &a, &b);
        CHECK(!r4 && !memcmp(lo, lo2, 12) && !memcmp(hi, hi2, 12) && nxr_grass_half(0x3c00) == 1 && nxr_grass_half(0xc000) == -2 && nxr_grass_half(0x0001) > 0 && isinf(nxr_grass_half(0x7c00)), "and from 16-bit float positions");
        nxr_grass_vsrc shrt = {(const uint8_t *)vf, 16 * 3 + 8, 16, 0}; float nanv[2][4] = {{0, 0, 0, 0}, {0, NAN, 0, 0}}; nxr_grass_vsrc nv = {(const uint8_t *)nanv, sizeof nanv, 16, 0};
        CHECK(nxr_grass_bounds(&shrt, ix, 2, 7, 1, lo2, hi2, &a, &b) == -1 && nxr_grass_bounds(&nv, NULL, 0, 2, 0, lo2, hi2, &a, &b) == -1 && nxr_grass_bounds(&v, NULL, 0, 0, 0, lo2, hi2, &a, &b) == -1 && nxr_grass_bounds(&v, NULL, 0, 2, -1, lo2, hi2, &a, &b) == -1,
              "a vertex past the end of the bound range, a position that is not finite, a draw of no vertices, a vertex before the stream: no box");
        // the least clip w: under the camera of the pictures above, never more than any vertex's, and exactly the least corner's
        float m[16]; memcpy(m, &cam, 64); double least = 1e30, corner = 1e30;
        for (int i = 1; i <= 4; i++) { simd_float4 c = simd_mul(cam, simd_make_float4(vf[i][0], vf[i][1], vf[i][2], 1)); if (c.w < least) least = c.w; }
        for (int i = 0; i < 8; i++) { simd_float4 c = simd_mul(cam, simd_make_float4(i & 1 ? hi[0] : lo[0], i & 2 ? hi[1] : lo[1], i & 4 ? hi[2] : lo[2], 1)); if (c.w < corner) corner = c.w; }
        double w = nxr_grass_box_w(m, NULL, lo, hi);
        CHECK(w <= least + 1e-5 && fabs(w - corner) < 1e-5 && w > 3, "the least clip w of the box (%.4f) is its nearest corner's (%.4f) and no more than any vertex's (%.4f)", w, corner, least);
        float l2w[12] = {1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, -3}, lo3[3] = {lo[0] - 0.5f, lo[1], lo[2] + 3}, hi3[3] = {hi[0] - 0.5f, hi[1], hi[2] + 3};   // the same box in a local space, and the matrix that puts it back
        CHECK(fabs(nxr_grass_box_w(m, l2w, lo3, hi3) - w) < 1e-4, "the same through a local-to-world matrix (three rows of a 3x4)");
        float bad[16]; memcpy(bad, m, 64); bad[7] = NAN; CHECK(isnan(nxr_grass_box_w(bad, NULL, lo, hi)), "a matrix that is not finite gives no distance");
    }
    {   // the pictures: a fragment shader that fades its blades between 4 and 9 units of view depth, strips of ground further and further away
        nxr_grass_lod lod = {4, 9, 0.55f, 0.60f}; T.lod = lod; float m[16]; memcpy(m, &cam, 64);
        static const float z0[] = {1.5f, 3.0f, 4.5f, 6.0f, 7.5f, 9.0f, 11.0f}; int kept[7], total[7], same = 0, fewer = 0, half = 0, any = 0, prev = 99, mono = 1, blades_near = 0; double zs[7];
        for (int i = 0; i < 7; i++) {
            float gq[4][4] = {{-3, 0, -z0[i], 0}, {3, 0, -z0[i], 0}, {3, 0, -z0[i] - 2.5f, 0}, {-3, 0, -z0[i] - 2.5f, 0}}, lo[3], hi[3]; int64_t a, b;
            nxr_grass_vsrc v = {(const uint8_t *)gq, sizeof gq, 16, 0}; nxr_grass_bounds(&v, NULL, 0, 4, 0, lo, hi, &a, &b); zs[i] = nxr_grass_box_w(m, NULL, lo, hi);
            int shift[NXR_GRASS_MAX_LAYERS + 1], n = nxr_grass_shifts(10, 0.05f * H, shift); total[i] = n; kept[i] = nxr_grass_keep(n, shift, 0.05f * H, zs[i], &lod);
            T.keep = -1; shot all = draw(dev, q, ps, ds, cam, (const float (*)[4])gq, 0, 0, 10, NULL); int drawn_all = g_shells;
            T.keep = kept[i]; shot cut = draw(dev, q, ps, ds, cam, (const float (*)[4])gq, 0, 0, 10, NULL);
            same += !memcmp(all.px, cut.px, W * H * 4) && drawn_all == n && g_shells == kept[i]; if (i == 0) blades_near = all.blade;
            if (kept[i] > 0) { T.keep = kept[i] - 1; shot less = draw(dev, q, ps, ds, cam, (const float (*)[4])gq, 0, 0, 10, NULL); fewer += memcmp(all.px, less.px, W * H * 4) != 0; free(less.px);
                T.keep = kept[i] / 2; shot hf = draw(dev, q, ps, ds, cam, (const float (*)[4])gq, 0, 0, 10, NULL); half += memcmp(all.px, hf.px, W * H * 4) != 0; free(hf.px); any++; }
            mono = mono && kept[i] <= prev; prev = kept[i]; free(all.px); free(cut.px);
        }
        T.keep = -1; T.lod = (nxr_grass_lod){0, 0, 1, 0};
        printf("shells drawn of %d, by the strip's nearest view depth:", total[0]); for (int i = 0; i < 7; i++) printf(" %.1f: %d", zs[i], kept[i]); printf("\n");
        CHECK(same == 7, "at every distance the ground with only the shells the rule keeps is the picture with all of them, byte for byte (%d of 7 are)", same);
        CHECK(kept[0] == total[0] && blades_near > 1000 && zs[0] < 4, "close up (nearest view depth %.1f, under the near distance) every shell is drawn, and it has blades (%d pixels)", zs[0], blades_near);
        CHECK(mono && kept[6] == 0 && zs[6] > 9 && kept[4] > 0 && kept[4] < total[4] && kept[5] <= kept[4], "the count falls with the distance and never rises: %d of %d at %.1f, %d at %.1f, none at %.1f", kept[4], total[4], zs[4], kept[5], zs[5], zs[6]);
        CHECK(half == any && any == 6 && fewer >= 1, "the comparison can fail: half the shells the rule keeps is another picture at each of the %d distances that keep any, and one shell fewer at %d of them (the top shells hold few blade tips)", any, fewer);
    }
    printf("t_remix_grass: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
} }
