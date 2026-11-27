// Opt-in hooks for shader and texture replacement work outside this repository (docs/nxremix_hooks_proposal.md). All of it is off unless one of three environment switches is set;
// with none set the fragment argument table keeps its one texture slot and every call site below is one untaken branch.
//
//   DM_EXPOSE_SCENE_DEPTH=1    the frame's scene depth in fragment texture slot NXR_SLOT_SCENE_DEPTH of every game render pass (a copy in the passes that attach it)
//   DM_TEX_DUMP_DIR=<dir>      each 2D texture uploaded from the game's storage, once per content hash, as <dir>/<hash>.png, with a row in <dir>/manifest.tsv
//     DM_TEX_DUMP_MIN_DIM=<px> only textures whose width and height are both at least <px>; the others are not hashed either unless DM_TEX_OVERRIDE_DIR needs them
//     DM_TEX_DUMP_SCENE=1      nothing is dumped at upload; the Mac's DM_CTL "texdump_scene" dumps the textures fragment shaders bind in the next frame (dm_gfx_texdump_scene)
//   DM_TEX_OVERRIDE_DIR=<dir>  <dir>/<hash>_albedo.ktx2 drawn in place of the texture with that hash; <hash>_normal.ktx2 and <hash>_rough.ktx2 in fragment texture
//                              slots NXR_SLOT_NORMAL and NXR_SLOT_ROUGH of the draws that bind it
//
// The slots are direct texture bindings of the fragment stage's argument table (g_ft), which the translated shaders do not use: they read every texture through their argument
// block. A shader edited outside the chain declares `depth2d<float> d [[texture(1)]]`, `texture2d<float> n [[texture(2)]]`, `texture2d<float> r [[texture(3)]]` on its entry
// point and samples them with a constexpr sampler. A slot always holds a texture once the first render pass has opened: a 1x1 stand-in when there is nothing to expose, so
// get_width() > 1 tells a real one.
//
// <hash> is XXH64 (seed 0) of level 0, layer 0 of the texture in its own format and row order (deswizzled, blocks as stored, rows of whole blocks), as 16 lowercase hex digits.
#define NXR_SLOT_SCENE_DEPTH 1
#define NXR_SLOT_NORMAL 2
#define NXR_SLOT_ROUGH 3
#define NXR_FT_TEXTURES 4          // the fragment argument table's texture slots with a hook on: slot 0 as before, then the three above
#define NXR_REUP_MAX 8             // uploads of one texture's storage that are hashed: past them the CPU is rewriting it (a movie frame, a streamed atlas) and it is left alone
#include "nvn_remix_ktx2.h"       // the override files: formats, parser, texture (plain C but for the last, shared with dm/gfx/tests/t_remix_ktx2*)

static int g_nxr_depth_on, g_nxr_ready;   // g_nxr_any, g_nxr_tex_on, g_nxr_ovr_on: declared in nvn_mtl.m, before their first use
static const char *g_nxr_dump_dir, *g_nxr_ovr_dir;
static uint64_t g_nxr_fb_rid[3], g_nxr_cur[3];                       // the stand-ins' resource IDs and what each slot holds now, by slot - 1
static id<MTLTexture> g_nxr_fb[3];
static id<MTLTexture> g_nxr_depth; static uint64_t g_nxr_depth_frame = ~0ull;   // this frame's scene depth so far
static NSMutableDictionary<NSNumber *, NSNumber *> *g_nxr_have;      // hash -> the kinds the override folder holds (bit 0 albedo, 1 normal, 2 rough), read once at start
static NSMutableDictionary<NSNumber *, id> *g_nxr_ov;                 // hash -> its loaded NxrOv, kept for the run
static NSMutableSet<NSNumber *> *g_nxr_seen;                          // hashes dumped or found dumped already
static NSMutableArray *g_nxr_pend; static uint64_t g_nxr_pend_frame;  // dumps waiting for their uploads to run: @[texture, hash, NVN format, levels]
static char g_nxr_key;                                                // the association key: an uploaded MTLTexture -> its NxrOv
static char g_nxr_hkey;                                               // and, with a dump folder, -> @[hash, NVN format, levels] of what was uploaded into it
static uint32_t g_nxr_min_dim; static int g_nxr_scene;                // DM_TEX_DUMP_MIN_DIM, DM_TEX_DUMP_SCENE
static _Atomic int g_nxr_cap_req;                                     // DM_CTL texdump_scene asked (any thread); the submit thread takes it at the next pass open
static uint64_t g_nxr_cap_frame = ~0ull; static int g_nxr_cap_on;     // the frame whose fragment textures are being collected, and whether that has begun
static NSMutableDictionary<NSNumber *, NSArray *> *g_nxr_cap;         // hash -> @[texture, hash, NVN format, levels], bound in that frame
static uint64_t g_nxr_cap_unhashed;                                   // its 2D bindings with no hash: render targets, textures under the size floor, those the dump skips

@interface NxrOv : NSObject { @public id<MTLTexture> albedo, normal, rough; uint64_t n_rid, r_rid; id<MTLTexture> var_t[4]; uint64_t var_key[4]; int nvar; } @end
@implementation NxrOv @end

// ---------- XXH64 (Yann Collet's xxHash, the 64-bit variant; this is the reference algorithm, unaligned little-endian reads) ----------
#define NXR_P1 0x9E3779B185EBCA87ull
#define NXR_P2 0xC2B2AE3D27D4EB4Full
#define NXR_P3 0x165667B19E3779F9ull
#define NXR_P4 0x85EBCA77C2B2AE63ull
#define NXR_P5 0x27D4EB2F165667C5ull
static inline uint64_t nxr_rotl(uint64_t x, int r) { return x << r | x >> (64 - r); }
static inline uint64_t nxr_rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t nxr_rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t nxr_round(uint64_t acc, uint64_t in) { return nxr_rotl(acc + in * NXR_P2, 31) * NXR_P1; }
static inline uint64_t nxr_merge(uint64_t h, uint64_t v) { return (h ^ nxr_round(0, v)) * NXR_P1 + NXR_P4; }
static uint64_t nxr_xxh64(const uint8_t *p, size_t len, uint64_t seed) {
    const uint8_t *end = p + len; uint64_t h;
    if (len >= 32) {
        uint64_t v1 = seed + NXR_P1 + NXR_P2, v2 = seed + NXR_P2, v3 = seed, v4 = seed - NXR_P1;
        do { v1 = nxr_round(v1, nxr_rd64(p)); v2 = nxr_round(v2, nxr_rd64(p + 8)); v3 = nxr_round(v3, nxr_rd64(p + 16)); v4 = nxr_round(v4, nxr_rd64(p + 24)); p += 32; } while (p + 32 <= end);
        h = nxr_rotl(v1, 1) + nxr_rotl(v2, 7) + nxr_rotl(v3, 12) + nxr_rotl(v4, 18);
        h = nxr_merge(h, v1); h = nxr_merge(h, v2); h = nxr_merge(h, v3); h = nxr_merge(h, v4);
    } else h = seed + NXR_P5;
    h += (uint64_t)len;
    for (; p + 8 <= end; p += 8) h = nxr_rotl(h ^ nxr_round(0, nxr_rd64(p)), 27) * NXR_P1 + NXR_P4;
    if (p + 4 <= end) { h = nxr_rotl(h ^ nxr_rd32(p) * NXR_P1, 23) * NXR_P2 + NXR_P3; p += 4; }
    for (; p < end; p++) h = nxr_rotl(h ^ *p * NXR_P5, 11) * NXR_P1;
    h ^= h >> 33; h *= NXR_P2; h ^= h >> 29; h *= NXR_P3; h ^= h >> 32;
    return h;
}

// ---------- Formats ----------
// nvn_remix_ktx2.h writes MTLPixelFormat values as numbers so its parser compiles without Metal: each one against Metal's own
#define NXR_PF_IS(n, name) _Static_assert((n) == MTLPixelFormat##name, "nvn_remix_ktx2.h: the value of MTLPixelFormat" #name)
NXR_PF_IS(NXR_PF_R8, R8Unorm); NXR_PF_IS(NXR_PF_RGBA8, RGBA8Unorm); NXR_PF_IS(NXR_PF_RGBA8_SRGB, RGBA8Unorm_sRGB); NXR_PF_IS(NXR_PF_BGRA8, BGRA8Unorm); NXR_PF_IS(NXR_PF_BGRA8_SRGB, BGRA8Unorm_sRGB);
NXR_PF_IS(NXR_PF_BC1, BC1_RGBA); NXR_PF_IS(NXR_PF_BC1_SRGB, BC1_RGBA_sRGB); NXR_PF_IS(NXR_PF_BC2, BC2_RGBA); NXR_PF_IS(NXR_PF_BC2_SRGB, BC2_RGBA_sRGB); NXR_PF_IS(NXR_PF_BC3, BC3_RGBA); NXR_PF_IS(NXR_PF_BC3_SRGB, BC3_RGBA_sRGB);
NXR_PF_IS(NXR_PF_BC4, BC4_RUnorm); NXR_PF_IS(NXR_PF_BC5, BC5_RGUnorm); NXR_PF_IS(NXR_PF_BC7, BC7_RGBAUnorm); NXR_PF_IS(NXR_PF_BC7_SRGB, BC7_RGBAUnorm_sRGB);
NXR_PF_IS(204, ASTC_4x4_LDR); NXR_PF_IS(186, ASTC_4x4_sRGB); NXR_PF_IS(205, ASTC_5x4_LDR); NXR_PF_IS(187, ASTC_5x4_sRGB); NXR_PF_IS(206, ASTC_5x5_LDR); NXR_PF_IS(188, ASTC_5x5_sRGB);
NXR_PF_IS(207, ASTC_6x5_LDR); NXR_PF_IS(189, ASTC_6x5_sRGB); NXR_PF_IS(208, ASTC_6x6_LDR); NXR_PF_IS(190, ASTC_6x6_sRGB); NXR_PF_IS(210, ASTC_8x5_LDR); NXR_PF_IS(192, ASTC_8x5_sRGB);
NXR_PF_IS(211, ASTC_8x6_LDR); NXR_PF_IS(193, ASTC_8x6_sRGB); NXR_PF_IS(212, ASTC_8x8_LDR); NXR_PF_IS(194, ASTC_8x8_sRGB); NXR_PF_IS(213, ASTC_10x5_LDR); NXR_PF_IS(195, ASTC_10x5_sRGB);
NXR_PF_IS(214, ASTC_10x6_LDR); NXR_PF_IS(196, ASTC_10x6_sRGB); NXR_PF_IS(215, ASTC_10x8_LDR); NXR_PF_IS(197, ASTC_10x8_sRGB); NXR_PF_IS(216, ASTC_10x10_LDR); NXR_PF_IS(198, ASTC_10x10_sRGB);
NXR_PF_IS(217, ASTC_12x10_LDR); NXR_PF_IS(199, ASTC_12x10_sRGB); NXR_PF_IS(218, ASTC_12x12_LDR); NXR_PF_IS(200, ASTC_12x12_sRGB);
#undef NXR_PF_IS
static int nxr_pf_depth(MTLPixelFormat pf) { return pf == MTLPixelFormatDepth16Unorm || pf == MTLPixelFormatDepth32Float || pf == MTLPixelFormatDepth32Float_Stencil8; }
static int nxr_pf_ds(MTLPixelFormat pf) { return nxr_pf_depth(pf) || pf == MTLPixelFormatStencil8 || pf == MTLPixelFormatX32_Stencil8; }

// ---------- KTX2 ----------
// An override file as a texture in the residency set. linear: a normal or roughness map, never sRGB-decoded whatever the file declares. nil with one red line saying why
static id<MTLTexture> nxr_ktx2_load(const char *path, int linear) {
    NSData *data = [NSData dataWithContentsOfFile:@(path) options:NSDataReadingMappedIfSafe error:nil];
    nxr_ktx2 k; char err[240];
    if (!data) { MLOG("[RED] texture override %s: cannot be read", path); return nil; }
    if (nxr_ktx2_parse(data.bytes, data.length, &k, err, sizeof err)) { MLOG("[RED] texture override %s: %s", path, err); return nil; }
    id<MTLTexture> t = nxr_ktx2_texture(g_dev, &k, data.bytes, linear);
    if (!t) { MLOG("[RED] texture override %s: cannot create a %ux%u texture of Metal format %u", path, k.width, k.height, k.pf); return nil; }
    res_add(t);
    return t;
}

// ---------- Start ----------
// Read once, when the device is made: the fragment argument table's texture slot count depends on it
static int nxr_ft_textures(void) {
    const char *e = getenv("DM_EXPOSE_SCENE_DEPTH"); g_nxr_depth_on = e && atoi(e) != 0;
    e = getenv("DM_TEX_DUMP_DIR"); if (e && *e) { g_nxr_dump_dir = strdup(e); mkdir(e, 0755); g_nxr_seen = [NSMutableSet set]; g_nxr_pend = [NSMutableArray array]; g_nxr_cap = [NSMutableDictionary dictionary]; }
    e = getenv("DM_TEX_DUMP_MIN_DIM"); if (e && *e) g_nxr_min_dim = (uint32_t)strtoul(e, NULL, 0);
    e = getenv("DM_TEX_DUMP_SCENE"); g_nxr_scene = e && atoi(e) != 0;
    e = getenv("DM_TEX_OVERRIDE_DIR");
    if (e && *e) {
        g_nxr_ovr_dir = strdup(e); g_nxr_ovr_on = 1; g_nxr_have = [NSMutableDictionary dictionary]; g_nxr_ov = [NSMutableDictionary dictionary];
        static const char *kind[3] = {"_albedo.ktx2", "_normal.ktx2", "_rough.ktx2"}; unsigned nfile = 0;
        DIR *dir = opendir(e); struct dirent *de;
        while (dir && (de = readdir(dir))) {
            const char *nm = de->d_name; if (strlen(nm) < 17 || strspn(nm, "0123456789abcdef") != 16) continue;
            for (int k = 0; k < 3; k++) if (!strcmp(nm + 16, kind[k])) { NSNumber *key = @(strtoull(nm, NULL, 16)); g_nxr_have[key] = @(g_nxr_have[key].intValue | 1 << k); nfile++; }
        }
        if (dir) closedir(dir);
        MLOG("DM_TEX_OVERRIDE_DIR: %u override files for %lu textures in %s%s; normal and roughness maps in fragment texture slots %d and %d", nfile, (unsigned long)g_nxr_have.count, e, dir ? "" : " (cannot be read)", NXR_SLOT_NORMAL, NXR_SLOT_ROUGH);
    }
    g_nxr_tex_on = g_nxr_dump_dir || g_nxr_ovr_on; g_nxr_any = g_nxr_depth_on || g_nxr_tex_on; g_nxr_bind_on = g_nxr_ovr_on;
    if (g_nxr_dump_dir) {
        char floor_s[64] = ""; if (g_nxr_min_dim) snprintf(floor_s, sizeof floor_s, " at least %ux%u", g_nxr_min_dim, g_nxr_min_dim);
        MLOG("DM_TEX_DUMP_DIR: 2D textures%s %s are saved once per content hash as %s/<hash>.png", floor_s,
             g_nxr_scene ? "that fragment shaders bind in the frame after each DM_CTL texdump_scene (DM_TEX_DUMP_SCENE: none at upload)" : "uploaded from the game's storage", g_nxr_dump_dir);
    }
    if (g_nxr_depth_on) MLOG("DM_EXPOSE_SCENE_DEPTH: the frame's scene depth in fragment texture slot %d of every render pass (a copy in the passes that attach it)", NXR_SLOT_SCENE_DEPTH);
    return g_nxr_any ? NXR_FT_TEXTURES : 1;
}
static void nxr_slot_set(int i, uint64_t rid) { if (g_nxr_cur[i] == rid) return; g_nxr_cur[i] = rid; [g_ft setTexture:(MTLResourceID){rid} atIndex:(NSUInteger)(NXR_SLOT_SCENE_DEPTH + i)]; }
// The stand-ins, made at the first render pass: depth 1 (the far plane after the vertex shaders' depth rewrite), a flat normal and roughness 1, the colour ones with alpha 0
static void nxr_ready(void) {
    g_nxr_ready = 1;
    MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:1 height:1 mipmapped:NO];
    dd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; dd.storageMode = MTLStorageModePrivate;
    g_nxr_fb[0] = [g_dev newTextureWithDescriptor:dd];
    MTLTextureDescriptor *cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    cd.usage = MTLTextureUsageShaderRead; cd.storageMode = MTLStorageModeShared;
    static const uint8_t flat[2][4] = {{128, 128, 255, 0}, {255, 255, 255, 0}};
    for (int i = 0; i < 2; i++) { g_nxr_fb[1 + i] = [g_dev newTextureWithDescriptor:cd]; [g_nxr_fb[1 + i] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:flat[i] bytesPerRow:4]; }
    if (!g_nxr_fb[0] || !g_nxr_fb[1] || !g_nxr_fb[2]) MDIE("cannot create the stand-in textures of the fragment texture slots");
    id<MTLCommandBuffer> cb = q_cb(); MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.depthAttachment.texture = g_nxr_fb[0]; rp.depthAttachment.loadAction = MTLLoadActionClear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = MTLStoreActionStore;
    [[cb renderCommandEncoderWithDescriptor:rp] endEncoding]; [cb commit]; [cb waitUntilCompleted];
    for (int i = 0; i < 3; i++) { res_add(g_nxr_fb[i]); g_nxr_fb_rid[i] = g_nxr_fb[i].gpuResourceID._impl; nxr_slot_set(i, g_nxr_fb_rid[i]); }
}

// ---------- Texture dump ----------
static int nxr_png(const char *path, const uint8_t *rgba, size_t w, size_t h) {   // straight alpha, written beside the name and renamed so a reader never sees half a file
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.part", path);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rgba, w * h * 4, NULL);
    CGImageRef img = dp ? CGImageCreate(w, h, 8, 32, w * 4, cs, (CGBitmapInfo)kCGImageAlphaLast | kCGBitmapByteOrderDefault, dp, NULL, false, kCGRenderingIntentDefault) : NULL;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)tmp, (CFIndex)strlen(tmp), false);
    CGImageDestinationRef dst = url ? CGImageDestinationCreateWithURL(url, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL) : NULL;
    int ok = 0;
    if (img && dst) { CGImageDestinationAddImage(dst, img, NULL); ok = CGImageDestinationFinalize(dst) && !rename(tmp, path); }
    if (dst) CFRelease(dst); if (url) CFRelease(url); CGImageRelease(img); CGDataProviderRelease(dp); CGColorSpaceRelease(cs);
    return ok;
}
// The queued textures, once their uploads have run: level 0 drawn into RGBA8 (an sRGB texture into RGBA8 sRGB, so the file holds its stored values) and read back
static void nxr_dump_flush(void) {
    static id<MTLRenderPipelineState> ps[2]; static id<MTLSamplerState> sp; static int failed;
    NSArray *list = [g_nxr_pend copy]; [g_nxr_pend removeAllObjects];
    if (failed) return;
    rp_end(); if (g_blit) { enc_b_end(g_blit); g_blit = nil; }
    mtl_finish_gpu();
    if (!ps[0]) {
        static const char *src_msl =
            "#include <metal_stdlib>\nusing namespace metal;\n"
            "struct V { float4 p [[position]]; float2 uv; };\n"
            "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o; }\n"
            "fragment float4 fs(V in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return t.sample(s, in.uv, level(0)); }\n";
        NSError *e = nil; id<MTLLibrary> lib = dev_lib(@(src_msl), &e);
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"vs"]; d.fragmentFunction = [lib newFunctionWithName:@"fs"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm; ps[0] = dev_rps(d, &e);
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm_sRGB; ps[1] = dev_rps(d, &e);
        sp = [g_dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
        if (!ps[0] || !ps[1] || !sp) { failed = 1; MLOG("[RED] DM_TEX_DUMP_DIR: the dump pipeline failed: %s", e.localizedDescription.UTF8String); return; }
    }
    char mp[1100]; snprintf(mp, sizeof mp, "%s/manifest.tsv", g_nxr_dump_dir);
    FILE *mf = fopen(mp, "a"); if (mf && !ftello(mf)) fputs("hash\twidth\theight\tlevels\tnvn_format\tmetal_format\tsrgb\n", mf);
    unsigned nok = 0;
    for (NSArray *e in list) @autoreleasepool {   // a scene load queues thousands: each one's readback texture and buffer (16 MB at 2048x2048) go before the next
        id<MTLTexture> t = e[0]; uint64_t hash = [e[1] unsignedLongLongValue]; int srgb = nxr_pf_is_srgb((uint32_t)t.pixelFormat);
        NSUInteger w = t.width, h = t.height;
        MTLTextureDescriptor *od = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
        od.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; od.storageMode = MTLStorageModePrivate;
        id<MTLTexture> o = [g_dev newTextureWithDescriptor:od]; id<MTLBuffer> buf = [g_dev newBufferWithLength:w * h * 4 options:MTLResourceStorageModeShared];
        if (!o || !buf) { MLOG("[RED] DM_TEX_DUMP_DIR: no memory for a %lux%lu readback", (unsigned long)w, (unsigned long)h); continue; }
        id<MTLCommandBuffer> cb = q_cb(); MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = o; rp.colorAttachments[0].loadAction = MTLLoadActionDontCare; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps[srgb]]; [en setFragmentTexture:t atIndex:0]; [en setFragmentSamplerState:sp atIndex:0];
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [en endEncoding];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:o sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:buf destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:w * h * 4];
        [b endEncoding]; [cb commit]; [cb waitUntilCompleted];
        char path[1100]; snprintf(path, sizeof path, "%s/%016llx.png", g_nxr_dump_dir, (unsigned long long)hash);
        if (cb.status != MTLCommandBufferStatusCompleted || !nxr_png(path, buf.contents, w, h)) { static int nl; if (nl++ < 8) MLOG("[RED] DM_TEX_DUMP_DIR: %s was not written", path); continue; }
        if (mf) fprintf(mf, "%016llx\t%lu\t%lu\t%d\t%#x\t%lu\t%d\n", (unsigned long long)hash, (unsigned long)w, (unsigned long)h, [e[3] intValue], [e[2] intValue], (unsigned long)t.pixelFormat, srgb);
        nok++;
    }
    if (mf) fclose(mf);
    static uint64_t total; total += nok; MLOG("DM_TEX_DUMP_DIR: %u textures saved (%llu in this run)", nok, (unsigned long long)total);
}

// ---------- Upload: the hash, the dump request and the override ----------
static void nxr_dump_want(id<MTLTexture> mt, uint64_t hash, uint32_t fmt, int levels) {   // once per hash, and not when its file is there from an earlier run
    if ([g_nxr_seen containsObject:@(hash)]) return;
    [g_nxr_seen addObject:@(hash)];
    char path[1100]; snprintf(path, sizeof path, "%s/%016llx.png", g_nxr_dump_dir, (unsigned long long)hash);
    if (access(path, F_OK)) { if (!g_nxr_pend.count) g_nxr_pend_frame = atomic_load(&g_cur_frame); [g_nxr_pend addObject:@[mt, @(hash), @(fmt), @(levels)]]; }
}
static NxrOv *nxr_override(uint64_t hash) {
    NSNumber *key = @(hash); int have = g_nxr_have[key].intValue; if (!have) return nil;
    NxrOv *ov = g_nxr_ov[key]; if (ov) return ov;
    ov = [NxrOv new]; g_nxr_ov[key] = ov;   // kept even when a file fails to load: one log line, not one per upload
    static const char *kind[3] = {"albedo", "normal", "rough"}; char path[1100];
    for (int k = 0; k < 3; k++) { if (!(have >> k & 1)) continue;
        snprintf(path, sizeof path, "%s/%016llx_%s.ktx2", g_nxr_ovr_dir, (unsigned long long)hash, kind[k]);
        id<MTLTexture> t = nxr_ktx2_load(path, k != 0); if (!t) continue;   // the albedo as its file declares; the maps as linear data
        if (k == 0) ov->albedo = t; else if (k == 1) { ov->normal = t; ov->n_rid = t.gpuResourceID._impl; } else { ov->rough = t; ov->r_rid = t.gpuResourceID._impl; }
    }
    static int nl; if (nl++ < 16) MLOG("texture override %016llx: albedo %lux%lu levels %lu%s%s", (unsigned long long)hash, (unsigned long)ov->albedo.width, (unsigned long)ov->albedo.height,
                                       (unsigned long)ov->albedo.mipmapLevelCount, ov->normal ? ", normal" : "", ov->rough ? ", roughness" : "");
    return ov;
}
// A texture just uploaded from the game's storage (submit thread): mt holds, or will hold once the upload batch runs, the bytes at t->mem. *count: the uploads of this storage
// so far. Three places in nvn_mtl.m call it, one for each way the storage's bytes reach a host texture:
//   - tex_mtl_: the first upload of a texture the CPU wrote before its first use, and each re-upload after the CPU writes it again (NvPkg, which keeps the count);
//   - tex_init_fill: a texture made on first use and filled once from its storage, in a pool the CPU cannot access or does not cache, or flushed by the CPU first. Most of a
//     game's packaged assets come this way: Fire Emblem: Three Houses loads its models' textures (up to 2048x2048 BC1 / BC3) into CPU_NO_ACCESS pools, about 16,000 of them on
//     the way into a monastery scene against about 950 of the first kind, and with only the first kind hooked a dump held 22 interface textures and no environment texture.
// A buffer -> texture copy (copy_b2t) is not one: its bytes are a staging buffer's, in the copy's own layout, and may cover part of a level
static void nxr_uploaded(const tex_t *t, id<MTLTexture> mt, uint8_t *count) {
    if (!mt) return;
    if (g_nxr_ovr_on) objc_setAssociatedObject(mt, &g_nxr_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);   // a reused texture object: its earlier content's override goes
    if (g_nxr_dump_dir) {   // and its hash, its dump not yet taken, and its place in a frame being collected
        objc_setAssociatedObject(mt, &g_nxr_hkey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        for (NSUInteger i = 0; i < g_nxr_pend.count; i++) if (g_nxr_pend[i][0] == mt) { [g_nxr_seen removeObject:g_nxr_pend[i][1]]; [g_nxr_pend removeObjectAtIndex:i--]; }
        if (g_nxr_cap_on) for (NSNumber *k in g_nxr_cap.allKeys) if (g_nxr_cap[k][0] == mt) [g_nxr_cap removeObjectForKey:k];
    }
    if (*count >= NXR_REUP_MAX) return;
    ++*count;
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh); MTLPixelFormat pf = mt.pixelFormat;
    if (t->d.target != NVN_TEXTURE_TARGET_2D || t->d.samples > 1 || !bpb || mt.textureType != MTLTextureType2D || nxr_pf_ds(pf) || mtl_pf_dpf(pf) != NVN_DPF_FLOAT) return;
    if ((t->pool && nvn_sparse_pool(t->pool)) || !t->mem || !nvn_host_readable((uint64_t)(uintptr_t)t->mem, t->L.size)) return;
    uint32_t w, h; tex_lsize(t, 0, &w, &h, NULL);
    int small = g_nxr_min_dim && (w < g_nxr_min_dim || h < g_nxr_min_dim);   // DM_TEX_DUMP_MIN_DIM: no dump, and no hash unless an override may want it
    if (small && !g_nxr_ovr_on) return;
    size_t pitch = (size_t)((w + (uint32_t)bw - 1) / (uint32_t)bw) * (size_t)bpb, rows = (h + (uint32_t)bh - 1) / (uint32_t)bh, n = pitch * rows;
    uint8_t *px = malloc(n ? n : 1); if (!px) return;
    int ok = 1;
    if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {
        size_t srow = tex_linear_row(t); ok = srow >= pitch && srow * rows <= t->L.size;
        for (size_t r = 0; ok && r < rows; r++) memcpy(px + r * pitch, (const uint8_t *)t->mem + r * srow, pitch);
    } else ok = !nvn_deswizzle(&t->d, 0, 0, t->mem, px, pitch);
    uint64_t hash = ok ? nxr_xxh64(px, n, 0) : 0; free(px);
    if (!ok) return;
    if (g_nxr_ovr_on) { NxrOv *ov = nxr_override(hash); if (ov) objc_setAssociatedObject(mt, &g_nxr_key, ov, OBJC_ASSOCIATION_RETAIN_NONATOMIC); }
    if (g_nxr_dump_dir && !small) {
        objc_setAssociatedObject(mt, &g_nxr_hkey, @[@(hash), @(t->d.format), @(t->d.levels)], OBJC_ASSOCIATION_RETAIN_NONATOMIC);   // for texdump_scene
        if (!g_nxr_scene) nxr_dump_want(mt, hash, t->d.format, t->d.levels);
    }
}

// ---------- DM_CTL texdump_scene: the textures of one frame ----------
// Any thread (hle_hid.c ctl_main). The frame after the one going on when the submit thread next opens a game render pass is collected: every 2D texture a fragment shader's
// argument block binds in it (encode_args_full re-encodes each block at least once per pass, so a pass's every binding is seen), once per hash, then dumped as the upload
// path would, skipping hashes saved before. Textures under DM_TEX_DUMP_MIN_DIM were not hashed and are counted, not dumped. The dump is one wait on the GPU and one PNG per texture
void dm_gfx_texdump_scene(void) {
    if (!g_nxr_dump_dir) { MLOG("[RED] DM_CTL texdump_scene: DM_TEX_DUMP_DIR is not set"); return; }
    atomic_store(&g_nxr_cap_req, 1); MLOG("DM_CTL: the fragment textures of the next frame -> %s", g_nxr_dump_dir);
}
static void nxr_cap_note(__unsafe_unretained id<MTLTexture> root) {   // a 2D texture a fragment binding resolves to, during the frame being collected
    NSArray *h = objc_getAssociatedObject(root, &g_nxr_hkey);
    if (!h) { g_nxr_cap_unhashed++; return; }
    if (!g_nxr_cap[h[0]]) g_nxr_cap[h[0]] = @[root, h[0], h[1], h[2]];
}
static void nxr_cap_step(uint64_t f) {   // at each game render pass open, before pending dumps are flushed
    if (atomic_exchange(&g_nxr_cap_req, 0) && g_nxr_cap_frame == ~0ull) g_nxr_cap_frame = f + 1;
    if (g_nxr_cap_frame == ~0ull || f < g_nxr_cap_frame) return;
    if (!g_nxr_cap_on) { g_nxr_cap_frame = f; g_nxr_cap_on = 1; g_nxr_bind_on = 1; [g_nxr_cap removeAllObjects]; g_nxr_cap_unhashed = 0; return; }   // the first pass of that frame or later
    if (f == g_nxr_cap_frame) return;
    int was_empty = !g_nxr_pend.count; NSUInteger before = g_nxr_seen.count, nb = g_nxr_cap.count;
    for (NSArray *e in g_nxr_cap.allValues) nxr_dump_want(e[0], [e[1] unsignedLongLongValue], [e[2] unsignedIntValue], [e[3] intValue]);
    if (was_empty && g_nxr_pend.count) g_nxr_pend_frame = g_nxr_cap_frame;   // their uploads ran before that frame drew them: flushed at once
    MLOG("DM_CTL texdump_scene: frame %llu bound %lu hashed 2D textures in fragment shaders, %lu not saved before; %llu bindings had no hash%s", (unsigned long long)g_nxr_cap_frame,
         (unsigned long)nb, (unsigned long)(g_nxr_seen.count - before), (unsigned long long)g_nxr_cap_unhashed, g_nxr_min_dim ? " (DM_TEX_DUMP_MIN_DIM or not hashable)" : " (not hashable)");
    [g_nxr_cap removeAllObjects]; g_nxr_cap_on = 0; g_nxr_bind_on = g_nxr_ovr_on; g_nxr_cap_frame = ~0ull;
}

// ---------- Draw: the override in place of the game's texture, and its maps ----------
// *tp: the 2D texture a fragment binding resolved to (called with an override folder, or while texdump_scene collects a frame). With an albedo override for its content, *tp and *rid become the override, read through the game view's swizzle and
// with its sRGB decoding. pbr[0] / pbr[1] take the normal / roughness map of the first binding that has one
static void nxr_bind(__unsafe_unretained id<MTLTexture> *tp, uint64_t *rid, uint64_t pbr[2]) {
    __unsafe_unretained id<MTLTexture> t = *tp, root = t; NSUInteger lv = 0;
    while (root.parentTexture) { lv += root.parentRelativeLevel; root = root.parentTexture; }
    if (g_nxr_cap_on) nxr_cap_note(root);   // texdump_scene: the game's own texture, before any override
    if (!g_nxr_ovr_on) return;
    NxrOv *ov = objc_getAssociatedObject(root, &g_nxr_key); if (!ov) return;
    if (ov->n_rid && !pbr[0]) pbr[0] = ov->n_rid;
    if (ov->r_rid && !pbr[1]) pbr[1] = ov->r_rid;
    if (!ov->albedo || lv) return;   // a view that starts below level 0 names levels the override does not have one for one
    MTLPixelFormat pf = (MTLPixelFormat)nxr_pf_as((uint32_t)ov->albedo.pixelFormat, nxr_pf_is_srgb((uint32_t)t.pixelFormat)); MTLTextureSwizzleChannels sw = t.swizzle;   // the game view's decoding, not the file's
    uint64_t key = (uint64_t)pf << 32 | (uint64_t)sw.red << 24 | (uint64_t)sw.green << 16 | (uint64_t)sw.blue << 8 | sw.alpha;
    for (int i = 0; i < ov->nvar; i++) if (ov->var_key[i] == key) { if (ov->var_t[i]) { *tp = ov->var_t[i]; *rid = ov->var_t[i].gpuResourceID._impl; } return; }   // nil: no such view, the game's own texture is drawn
    if (ov->nvar >= 4) return;   // more views of one texture than expected: the game's own texture is drawn
    id<MTLTexture> v = ov->albedo;
    if (pf != v.pixelFormat || sw.red != MTLTextureSwizzleRed || sw.green != MTLTextureSwizzleGreen || sw.blue != MTLTextureSwizzleBlue || sw.alpha != MTLTextureSwizzleAlpha)
        v = [ov->albedo newTextureViewWithPixelFormat:pf textureType:MTLTextureType2D levels:NSMakeRange(0, ov->albedo.mipmapLevelCount) slices:NSMakeRange(0, 1) swizzle:sw];
    if (!v) { RED_ONCE(179, "texture override: no view of Metal format %lu for an override of format %lu", (unsigned long)pf, (unsigned long)ov->albedo.pixelFormat); ov->var_key[ov->nvar] = key; ov->var_t[ov->nvar++] = nil; return; }
    ov->var_key[ov->nvar] = key; ov->var_t[ov->nvar++] = v;
    *tp = v; *rid = v.gpuResourceID._impl;
}
// Before a draw whose fragment arguments are sh's block: the maps that block's textures have, or the stand-ins
static inline void nxr_pbr_apply(const uint64_t pbr[2]) {
    if (!g_nxr_ready) return;
    nxr_slot_set(1, pbr[0] ? pbr[0] : g_nxr_fb_rid[1]); nxr_slot_set(2, pbr[1] ? pbr[1] : g_nxr_fb_rid[2]);
}

// ---------- Render pass: the scene depth ----------
// The scene depth is the depth attachment of the pass so far in the frame with the most colour targets, then the largest, then the latest, among passes that draw colour and
// depth: a G-buffer pass before a shadow pass that also writes a colour target, however large the shadow map (Fire Emblem: Three Houses draws its 1024x1024 shadow depth beside
// an R32Float target, and its G-buffer has four). Level 0 of a single-sampled 2D texture only.
// A pass that does not attach it reads the texture itself. A pass that attaches it (Three Houses' tone mapping and interface passes keep the scene depth attached) cannot, and
// reads a copy, taken as that pass opens. It is taken again only when both hold:
//   - a pass that had the scene depth attached wrote depth since the copy: a depth clear (the pass's load action or a clear triangle) or a draw with the depth test and depth
//     writes on, which is what fb_prepare records in g_fb_dwrote for the host's own same-pass depth reads. A pass that only tests against it (the interface, a decal pass) does
//     not. With DM_NVN_FB_SNAP=0 fb_prepare records nothing, so every pass that attached it counts as a writer;
//   - the opening pass is not the one before it going on: the host ends and reopens a long pass on the same targets (DM_NVN_PASS_SPLIT, a mid-pass copy, a compute
//     dispatch), and NVN has no passes, only the targets the game set, so those draws keep the copy the first part opened with, as they would unsplit
static id<MTLTexture> g_nxr_dsnap; static int g_nxr_dsnap_stale = 1, g_nxr_dsnap_valid, g_nxr_depth_att; static uint64_t g_nxr_depth_rank, g_nxr_dsnaps, g_nxr_dsnap_kept; static const void *g_nxr_last_c0, *g_nxr_last_d; static uint64_t g_nxr_last_nc;   // last_*: the targets of the game pass opened before this one
static void nxr_pass_end(void) {   // a game render pass ends (rp_end_at), its write record still in place
    if (g_nxr_depth_att && (!fb_mode() || (g_fb_pass == g_stat_pass && (g_fb_dwrote & FB_DS_DEPTH)))) g_nxr_dsnap_stale = 1;
    g_nxr_depth_att = 0;
}
static uint64_t nxr_depth_copy(int going_on) {   // the copy's resource ID, 0 when it cannot be made. going_on: the pass before, reopened: a copy that exists is kept
    __unsafe_unretained id<MTLTexture> d = g_nxr_depth; int had = g_nxr_dsnap_valid;   // a copy of this texture taken in this frame
    if (!g_nxr_dsnap || g_nxr_dsnap.width != d.width || g_nxr_dsnap.height != d.height || g_nxr_dsnap.pixelFormat != d.pixelFormat) {
        MTLTextureDescriptor *sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:d.pixelFormat width:d.width height:d.height mipmapped:NO];
        sd.usage = MTLTextureUsageShaderRead; sd.storageMode = MTLStorageModePrivate;
        if (g_nxr_dsnap) defer_obj_release(g_nxr_dsnap);
        g_nxr_dsnap = [g_dev newTextureWithDescriptor:sd]; g_nxr_dsnap_stale = 1; had = g_nxr_dsnap_valid = 0;
        if (!g_nxr_dsnap) { RED_ONCE(180, "scene depth: cannot create the %lux%lu copy for the passes that attach it", (unsigned long)d.width, (unsigned long)d.height); return 0; }
        res_add(g_nxr_dsnap);
    }
    if (g_nxr_dsnap_stale && going_on && had) g_nxr_dsnap_kept++;
    else if (g_nxr_dsnap_stale) {
        id<MTL4ComputeCommandEncoder> bl = blit();
        enc_b_copy_texture(bl, d, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(d.width, d.height, 1), g_nxr_dsnap, 0, 0, MTLOriginMake(0, 0, 0));
        g_nxr_dsnap_stale = 0; g_nxr_dsnap_valid = 1; g_nxr_dsnaps++;
        if (g_nxr_dsnaps == 1 || g_nxr_dsnaps == 10 || g_nxr_dsnaps == 100 || g_nxr_dsnaps % 10000 == 0)
            MLOG("scene depth: copy #%llu for a pass that attaches it (frame %llu, pass %llu, %lux%lu; %llu reopened passes kept theirs)", (unsigned long long)g_nxr_dsnaps, (unsigned long long)atomic_load(&g_cur_frame), g_stat_pass + 1, (unsigned long)d.width, (unsigned long)d.height, (unsigned long long)g_nxr_dsnap_kept);
    }
    return g_nxr_dsnap.gpuResourceID._impl;
}
// Called as a game render pass opens, the one before it ended
static void nxr_pass_open(MTL4RenderPassDescriptor *pd) {
    if (!g_nxr_ready) nxr_ready();
    uint64_t f = atomic_load(&g_cur_frame);
    if (g_nxr_dump_dir) nxr_cap_step(f);
    if (g_nxr_pend.count && f != g_nxr_pend_frame) nxr_dump_flush();
    if (!g_nxr_depth_on) return;
    if (f != g_nxr_depth_frame) { g_nxr_depth_frame = f; g_nxr_depth = nil; g_nxr_depth_rank = 0; g_nxr_dsnap_stale = 1; g_nxr_dsnap_valid = 0; g_nxr_last_c0 = g_nxr_last_d = NULL; }
    id<MTLTexture> dt = pd.depthAttachment.texture ?: pd.stencilAttachment.texture, droot = dt, sroot = g_nxr_depth;
    while (droot.parentTexture) droot = droot.parentTexture;
    while (sroot.parentTexture) sroot = sroot.parentTexture;
    uint64_t nc = 0; for (NSUInteger i = 0; i < 8; i++) nc += pd.colorAttachments[i].texture != nil;
    const void *c0 = (__bridge const void *)pd.colorAttachments[0].texture, *dp = (__bridge const void *)droot;
    int going_on = dp && c0 == g_nxr_last_c0 && dp == g_nxr_last_d && nc == g_nxr_last_nc;   // the same targets as the pass before: that pass, reopened
    g_nxr_last_c0 = c0; g_nxr_last_d = dp; g_nxr_last_nc = nc;
    g_nxr_depth_att = g_nxr_depth && sroot == droot;
    uint64_t rid = !g_nxr_depth ? 0 : g_nxr_depth_att ? nxr_depth_copy(going_on) : g_nxr_depth.gpuResourceID._impl;
    nxr_slot_set(0, rid ? rid : g_nxr_fb_rid[0]);
    dt = pd.depthAttachment.texture;
    if (!dt || pd.depthAttachment.level || dt.textureType != MTLTextureType2D || dt.sampleCount > 1 || !nxr_pf_depth(dt.pixelFormat) || !(dt.usage & MTLTextureUsageShaderRead)) return;
    uint64_t rank = nc << 48 | (uint64_t)dt.width * dt.height;
    if (!nc || rank < g_nxr_depth_rank) return;
    g_nxr_depth_rank = rank;
    if (dt == g_nxr_depth) return;
    { static int nl; if (nl++ < 8) MLOG("scene depth: %lux%lu Metal format %lu mtl=%p from pass %llu of frame %llu (%llu colour targets)", (unsigned long)dt.width, (unsigned long)dt.height, (unsigned long)dt.pixelFormat, (__bridge void *)dt, g_stat_pass + 1, (unsigned long long)f, (unsigned long long)nc); }
    g_nxr_depth = dt; g_nxr_dsnap_stale = 1; g_nxr_dsnap_valid = 0; g_nxr_depth_att = 1;   // this pass attaches it: its writes make the copy stale
}
