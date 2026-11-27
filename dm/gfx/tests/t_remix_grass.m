// DM_SHELL_GRASS, checked without a game: the fragment module (../nvn/nvn_remix_grass.metal) compiled as a shader takes it in, and drawn the way the host draws a grass
// draw (../nvn/nvn_remix.inc "Shell grass"): the surface once with the constants of mode 1, then again per shell with the viewport moved up by nxr_grass_shifts' pixels and
// the constants of mode 2, depth test and depth write on. What is checked is the contract's geometry, which no game run is needed for:
//   - mode 0 leaves every pixel as it was (a draw that gets no shells, and a host started without DM_SHELL_GRASS);
//   - a ground seen at an angle gets blades, they stand above its far edge (the silhouette), and none is further up than the reach;
//   - a surface seen face on, and a ceiling, get none;
//   - a flipped viewport (up_y = 1) gives the same picture upside down.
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
    "struct U { float4x4 mvp; };\n"
    "struct V { float4 p [[position]]; float2 uv; };\n"
    "vertex V vs(uint id [[vertex_id]], constant U& u [[buffer(0)]], const device float4 *verts [[buffer(1)]]) {\n"
    "    float4 a = verts[id]; V o; o.p = u.mvp * float4(a.xyz, 1.0); o.uv = a.xz * 0.5; return o; }\n"   // a texture 2 units wide
    "fragment float4 fs(V in [[stage_in]], constant nxr_grass_params& g [[buffer(27)]]) {\n"
    "    bool kill; float k = nxr_grass(g, in.uv, 1.0, in.p, kill);\n"
    "    if (kill) discard_fragment();\n"
    "    float2 c = floor(in.uv * 2.0); float chk = abs(fmod(c.x + c.y, 2.0));\n"
    "    float3 albedo = mix(float3(0.25, 0.50, 0.15), float3(0.32, 0.60, 0.22), chk);\n"
    "    return float4(albedo * k, g.mode == 2u ? 1.0 : 0.5); }\n";   // alpha: 255 a blade, 128 the surface, 0 nothing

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
// One surface (two triangles), drawn as the host draws a grass draw. mode0: with the constants that say none, and no shells. flipped: under a viewport of negative height
static shot draw(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLRenderPipelineState> ps, id<MTLDepthStencilState> ds, simd_float4x4 mvp, const float (*quad)[4], int mode0, int flipped, int layers, int *last_shift) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModeShared;
    id<MTLTexture> ct = [dev newTextureWithDescriptor:td];
    td.pixelFormat = MTLPixelFormatDepth32Float; td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> dt = [dev newTextureWithDescriptor:td];
    float verts[6][4]; static const int ix[6] = {0, 1, 2, 0, 2, 3}; for (int i = 0; i < 6; i++) memcpy(verts[i], quad[ix[i]], sizeof verts[i]);
    id<MTLBuffer> vb = [dev newBufferWithBytes:verts length:sizeof verts options:MTLResourceStorageModeShared];
    id<MTLBuffer> ub = [dev newBufferWithBytes:&mvp length:sizeof mvp options:MTLResourceStorageModeShared];
    int shift[NXR_GRASS_MAX_LAYERS + 1]; float reach = 0.05f * H;
    int n = nxr_grass_shifts(layers, reach, shift); if (last_shift) *last_shift = shift[n];
    nxr_grass_params par[NXR_GRASS_MAX_LAYERS + 1]; float up = flipped ? 1 : -1;
    for (int j = 0; j <= n; j++) par[j] = (nxr_grass_params){.mode = mode0 ? 0 : j ? 2 : 1, .shift_hi = (float)shift[j], .shift_lo = j ? (float)shift[j - 1] : 0, .up_y = up, .height = 0.06f, .density = 60,
                                                              .reach = reach, .frame = 0, .wind = 0.12f, .ao = 0.45f, .layer = (float)j / (float)n};
    id<MTLBuffer> pb = [dev newBufferWithBytes:par length:sizeof par options:MTLResourceStorageModeShared];
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = ct; rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0); rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.depthAttachment.texture = dt; rp.depthAttachment.loadAction = MTLLoadActionClear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = MTLStoreActionDontCare;
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
    [en setRenderPipelineState:ps]; [en setDepthStencilState:ds]; [en setCullMode:MTLCullModeNone];
    [en setVertexBuffer:ub offset:0 atIndex:0]; [en setVertexBuffer:vb offset:0 atIndex:1];
    for (int j = 0; j <= (mode0 ? 0 : n); j++) {
        MTLViewport v = {0, 0, W, H, 0, 1};
        if (flipped) { v.originY += v.height; v.height = -v.height; }
        v.originY += (double)up * shift[j];   // nxr_grass_viewport
        [en setViewport:v]; [en setFragmentBuffer:pb offset:(NSUInteger)j * sizeof(nxr_grass_params) atIndex:NXR_BUF_GRASS];
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    }
    [en endEncoding]; [cb commit]; [cb waitUntilCompleted];
    shot s = {0, 0, H, H, -1, -1, malloc(W * H * 4)};
    [ct getBytes:s.px bytesPerRow:W * 4 fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0];
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { uint8_t a = s.px[(y * W + x) * 4 + 3];
        if (a == 255) { s.blade++; if (y < s.top_blade) s.top_blade = y; if (y > s.bot_blade) s.bot_blade = y; }
        else if (a) { s.base++; if (y < s.top_base) s.top_base = y; if (y > s.bot_base) s.bot_base = y; } }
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
    // fewer layers reach as far: the moves end at the same pixel
    int l4 = 0, l32 = 0; shot a = draw(dev, q, ps, ds, cam, ground, 0, 0, 4, &l4), b = draw(dev, q, ps, ds, cam, ground, 0, 0, 32, &l32);
    CHECK(l4 == last && l32 >= last && a.blade > 0 && b.blade >= g.blade * 9 / 10, "layers: 4 end %d pixels up with %d blade pixels, 10 end %d with %d, 32 end %d with %d", l4, a.blade, last, g.blade, l32, b.blade);
    printf("t_remix_grass: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail != 0;
} }
