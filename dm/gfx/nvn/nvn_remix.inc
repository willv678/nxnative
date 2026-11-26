// Opt-in hooks for shader and texture replacement work outside this repository (docs/nxremix_hooks_proposal.md). All of it is off unless one of three environment switches is set;
// with none set the fragment argument table keeps its one texture slot and every call site below is one untaken branch.
//
//   DM_EXPOSE_SCENE_DEPTH=1    the frame's scene depth texture in fragment texture slot NXR_SLOT_SCENE_DEPTH of every game render pass that does not attach it
//   DM_TEX_DUMP_DIR=<dir>      each 2D texture uploaded from the game's storage, once per content hash, as <dir>/<hash>.png, with a row in <dir>/manifest.tsv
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
#define NXR_KTX2_MAX_DIM 16384u

static int g_nxr_depth_on, g_nxr_ready;   // g_nxr_any, g_nxr_tex_on, g_nxr_ovr_on: declared in nvn_mtl.m, before their first use
static const char *g_nxr_dump_dir, *g_nxr_ovr_dir;
static uint64_t g_nxr_fb_rid[3], g_nxr_cur[3];                       // the stand-ins' resource IDs and what each slot holds now, by slot - 1
static id<MTLTexture> g_nxr_fb[3];
static id<MTLTexture> g_nxr_depth; static uint64_t g_nxr_depth_area, g_nxr_depth_frame = ~0ull;   // this frame's scene depth so far
static NSMutableDictionary<NSNumber *, NSNumber *> *g_nxr_have;      // hash -> the kinds the override folder holds (bit 0 albedo, 1 normal, 2 rough), read once at start
static NSMutableDictionary<NSNumber *, id> *g_nxr_ov;                 // hash -> its loaded NxrOv, kept for the run
static NSMutableSet<NSNumber *> *g_nxr_seen;                          // hashes dumped or found dumped already
static NSMutableArray *g_nxr_pend; static uint64_t g_nxr_pend_frame;  // dumps waiting for their uploads to run: @[texture, hash, NVN format, levels]
static char g_nxr_key;                                                // the association key: an uploaded MTLTexture -> its NxrOv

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
static const MTLPixelFormat g_nxr_srgb_pairs[][2] = {   // {linear, sRGB} of the formats that have both
    {MTLPixelFormatRGBA8Unorm, MTLPixelFormatRGBA8Unorm_sRGB}, {MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm_sRGB},
    {MTLPixelFormatBC1_RGBA, MTLPixelFormatBC1_RGBA_sRGB}, {MTLPixelFormatBC2_RGBA, MTLPixelFormatBC2_RGBA_sRGB}, {MTLPixelFormatBC3_RGBA, MTLPixelFormatBC3_RGBA_sRGB},
    {MTLPixelFormatBC7_RGBAUnorm, MTLPixelFormatBC7_RGBAUnorm_sRGB},
    {MTLPixelFormatASTC_4x4_LDR, MTLPixelFormatASTC_4x4_sRGB}, {MTLPixelFormatASTC_5x4_LDR, MTLPixelFormatASTC_5x4_sRGB}, {MTLPixelFormatASTC_5x5_LDR, MTLPixelFormatASTC_5x5_sRGB},
    {MTLPixelFormatASTC_6x5_LDR, MTLPixelFormatASTC_6x5_sRGB}, {MTLPixelFormatASTC_6x6_LDR, MTLPixelFormatASTC_6x6_sRGB}, {MTLPixelFormatASTC_8x5_LDR, MTLPixelFormatASTC_8x5_sRGB},
    {MTLPixelFormatASTC_8x6_LDR, MTLPixelFormatASTC_8x6_sRGB}, {MTLPixelFormatASTC_8x8_LDR, MTLPixelFormatASTC_8x8_sRGB}, {MTLPixelFormatASTC_10x5_LDR, MTLPixelFormatASTC_10x5_sRGB},
    {MTLPixelFormatASTC_10x6_LDR, MTLPixelFormatASTC_10x6_sRGB}, {MTLPixelFormatASTC_10x8_LDR, MTLPixelFormatASTC_10x8_sRGB}, {MTLPixelFormatASTC_10x10_LDR, MTLPixelFormatASTC_10x10_sRGB},
    {MTLPixelFormatASTC_12x10_LDR, MTLPixelFormatASTC_12x10_sRGB}, {MTLPixelFormatASTC_12x12_LDR, MTLPixelFormatASTC_12x12_sRGB},
};
#define NXR_NPAIRS (sizeof g_nxr_srgb_pairs / sizeof *g_nxr_srgb_pairs)
static int nxr_pf_is_srgb(MTLPixelFormat pf) { for (size_t i = 0; i < NXR_NPAIRS; i++) if (g_nxr_srgb_pairs[i][1] == pf) return 1; return 0; }
static MTLPixelFormat nxr_pf_as(MTLPixelFormat pf, int srgb) {   // the same format with or without sRGB decoding; itself when it has no twin
    for (size_t i = 0; i < NXR_NPAIRS; i++) if (g_nxr_srgb_pairs[i][0] == pf || g_nxr_srgb_pairs[i][1] == pf) return g_nxr_srgb_pairs[i][srgb != 0];
    return pf;
}
static int nxr_pf_depth(MTLPixelFormat pf) { return pf == MTLPixelFormatDepth16Unorm || pf == MTLPixelFormatDepth32Float || pf == MTLPixelFormatDepth32Float_Stencil8; }
static int nxr_pf_ds(MTLPixelFormat pf) { return nxr_pf_depth(pf) || pf == MTLPixelFormatStencil8 || pf == MTLPixelFormatX32_Stencil8; }
// A KTX2 file's vkFormat: the Metal format and its block (width, height, bytes). 0 for a format the hooks do not take
static MTLPixelFormat nxr_vk_format(uint32_t vk, uint32_t *bw, uint32_t *bh, uint32_t *bpb) {
    *bw = *bh = 4; *bpb = 16;
    switch (vk) {
        case 37: *bw = *bh = 1; *bpb = 4; return MTLPixelFormatRGBA8Unorm;
        case 43: *bw = *bh = 1; *bpb = 4; return MTLPixelFormatRGBA8Unorm_sRGB;
        case 131: case 133: *bpb = 8; return MTLPixelFormatBC1_RGBA;        // BC1 RGB and RGBA: Metal has the one format
        case 132: case 134: *bpb = 8; return MTLPixelFormatBC1_RGBA_sRGB;
        case 135: return MTLPixelFormatBC2_RGBA;
        case 136: return MTLPixelFormatBC2_RGBA_sRGB;
        case 137: return MTLPixelFormatBC3_RGBA;
        case 138: return MTLPixelFormatBC3_RGBA_sRGB;
        case 139: *bpb = 8; return MTLPixelFormatBC4_RUnorm;
        case 141: return MTLPixelFormatBC5_RGUnorm;
        case 145: return MTLPixelFormatBC7_RGBAUnorm;
        case 146: return MTLPixelFormatBC7_RGBAUnorm_sRGB;
    }
    if (vk >= 157 && vk <= 184) {   // ASTC 4x4 UNORM, 4x4 SRGB, 5x4 UNORM ... 12x12 SRGB, in Vulkan's and this table's order
        static const uint8_t fp[14][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
        uint32_t i = (vk - 157) / 2; *bw = fp[i][0]; *bh = fp[i][1];
        return g_nxr_srgb_pairs[6 + i][(vk - 157) & 1];
    }
    return MTLPixelFormatInvalid;
}

// ---------- KTX2 ----------
// One 2D texture with its mip chain, not supercompressed: what Track 4's packer writes. nil (with one log line saying why) for anything else
static id<MTLTexture> nxr_ktx2_load(const char *path) {
    static const uint8_t magic[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    NSData *data = [NSData dataWithContentsOfFile:@(path) options:NSDataReadingMappedIfSafe error:nil];
    const uint8_t *p = data.bytes; uint64_t n = data.length;
    #define NXR_KTX_FAIL(...) do { MLOG("[RED] texture override " __VA_ARGS__); return nil; } while (0)
    if (!p || n < 80 + 24 || memcmp(p, magic, 12)) NXR_KTX_FAIL("%s: not a KTX2 file", path);
    uint32_t vk = nxr_rd32(p + 12), w = nxr_rd32(p + 20), h = nxr_rd32(p + 24), depth = nxr_rd32(p + 28), layers = nxr_rd32(p + 32), faces = nxr_rd32(p + 36), levels = nxr_rd32(p + 40), super = nxr_rd32(p + 44);
    uint32_t bw, bh, bpb; MTLPixelFormat pf = nxr_vk_format(vk, &bw, &bh, &bpb);
    if (pf == MTLPixelFormatInvalid) NXR_KTX_FAIL("%s: vkFormat %u is not RGBA8, BC1-5, BC7 or ASTC LDR", path, vk);
    if (super) NXR_KTX_FAIL("%s: supercompression scheme %u (only uncompressed level data is read)", path, super);
    if (!w || !h || w > NXR_KTX2_MAX_DIM || h > NXR_KTX2_MAX_DIM || depth || layers > 1 || faces != 1) NXR_KTX_FAIL("%s: %ux%u depth %u layers %u faces %u is not one 2D image", path, w, h, depth, layers, faces);
    if (!levels) levels = 1;
    uint32_t full = 1; while ((MAX(w, h) >> full) != 0) full++;
    if (levels > full || n < 80 + 24ull * levels) NXR_KTX_FAIL("%s: %u levels for %ux%u", path, levels, w, h);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:w height:h mipmapped:NO];
    d.mipmapLevelCount = levels; d.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView; d.storageMode = MTLStorageModeShared;
    id<MTLTexture> t = [g_dev newTextureWithDescriptor:d];
    if (!t) NXR_KTX_FAIL("%s: cannot create a %ux%u texture of Metal format %lu", path, w, h, (unsigned long)pf);
    for (uint32_t l = 0; l < levels; l++) {
        uint64_t off = nxr_rd64(p + 80 + 24 * l), len = nxr_rd64(p + 88 + 24 * l);
        uint32_t lw = MAX(w >> l, 1u), lh = MAX(h >> l, 1u); uint64_t row = (uint64_t)((lw + bw - 1) / bw) * bpb, need = row * ((lh + bh - 1) / bh);
        if (off > n || len > n - off || len < need) NXR_KTX_FAIL("%s: level %u holds %llu bytes at %llu of %llu, %llu needed", path, l, (unsigned long long)len, (unsigned long long)off, (unsigned long long)n, (unsigned long long)need);
        [t replaceRegion:MTLRegionMake2D(0, 0, lw, lh) mipmapLevel:l withBytes:p + off bytesPerRow:(NSUInteger)row];
    }
    #undef NXR_KTX_FAIL
    res_add(t);
    return t;
}

// ---------- Start ----------
// Read once, when the device is made: the fragment argument table's texture slot count depends on it
static int nxr_ft_textures(void) {
    const char *e = getenv("DM_EXPOSE_SCENE_DEPTH"); g_nxr_depth_on = e && atoi(e) != 0;
    e = getenv("DM_TEX_DUMP_DIR"); if (e && *e) { g_nxr_dump_dir = strdup(e); mkdir(e, 0755); g_nxr_seen = [NSMutableSet set]; g_nxr_pend = [NSMutableArray array]; }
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
    g_nxr_tex_on = g_nxr_dump_dir || g_nxr_ovr_on; g_nxr_any = g_nxr_depth_on || g_nxr_tex_on;
    if (g_nxr_dump_dir) MLOG("DM_TEX_DUMP_DIR: 2D textures uploaded from the game's storage are saved once per content hash as %s/<hash>.png", g_nxr_dump_dir);
    if (g_nxr_depth_on) MLOG("DM_EXPOSE_SCENE_DEPTH: the frame's scene depth in fragment texture slot %d of the render passes that do not attach it", NXR_SLOT_SCENE_DEPTH);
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
    for (NSArray *e in list) {
        id<MTLTexture> t = e[0]; uint64_t hash = [e[1] unsignedLongLongValue]; int srgb = nxr_pf_is_srgb(t.pixelFormat);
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
static NxrOv *nxr_override(uint64_t hash) {
    NSNumber *key = @(hash); int have = g_nxr_have[key].intValue; if (!have) return nil;
    NxrOv *ov = g_nxr_ov[key]; if (ov) return ov;
    ov = [NxrOv new]; g_nxr_ov[key] = ov;   // kept even when a file fails to load: one log line, not one per upload
    static const char *kind[3] = {"albedo", "normal", "rough"}; char path[1100];
    for (int k = 0; k < 3; k++) { if (!(have >> k & 1)) continue;
        snprintf(path, sizeof path, "%s/%016llx_%s.ktx2", g_nxr_ovr_dir, (unsigned long long)hash, kind[k]);
        id<MTLTexture> t = nxr_ktx2_load(path); if (!t) continue;
        if (k == 0) ov->albedo = t; else if (k == 1) { ov->normal = t; ov->n_rid = t.gpuResourceID._impl; } else { ov->rough = t; ov->r_rid = t.gpuResourceID._impl; }
    }
    static int nl; if (nl++ < 16) MLOG("texture override %016llx: albedo %lux%lu levels %lu%s%s", (unsigned long long)hash, (unsigned long)ov->albedo.width, (unsigned long)ov->albedo.height,
                                       (unsigned long)ov->albedo.mipmapLevelCount, ov->normal ? ", normal" : "", ov->rough ? ", roughness" : "");
    return ov;
}
// A texture just uploaded from the game's storage (first upload or re-upload; submit thread): mt holds, or will hold once the upload batch runs, the bytes at t->mem. *count: the
// uploads of this storage so far
static void nxr_uploaded(const tex_t *t, id<MTLTexture> mt, uint8_t *count) {
    if (!mt) return;
    if (g_nxr_ovr_on) objc_setAssociatedObject(mt, &g_nxr_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);   // a reused texture object: its earlier content's override goes
    for (NSUInteger i = 0; i < g_nxr_pend.count; i++) if (g_nxr_pend[i][0] == mt) { [g_nxr_seen removeObject:g_nxr_pend[i][1]]; [g_nxr_pend removeObjectAtIndex:i--]; }   // and its dump, not yet taken
    if (*count >= NXR_REUP_MAX) return;
    ++*count;
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh); MTLPixelFormat pf = mt.pixelFormat;
    if (t->d.target != NVN_TEXTURE_TARGET_2D || t->d.samples > 1 || !bpb || mt.textureType != MTLTextureType2D || nxr_pf_ds(pf) || mtl_pf_dpf(pf) != NVN_DPF_FLOAT) return;
    if ((t->pool && nvn_sparse_pool(t->pool)) || !t->mem || !nvn_host_readable((uint64_t)(uintptr_t)t->mem, t->L.size)) return;
    uint32_t w, h; tex_lsize(t, 0, &w, &h, NULL);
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
    if (g_nxr_dump_dir && ![g_nxr_seen containsObject:@(hash)]) {
        [g_nxr_seen addObject:@(hash)];
        char path[1100]; snprintf(path, sizeof path, "%s/%016llx.png", g_nxr_dump_dir, (unsigned long long)hash);
        if (access(path, F_OK)) { if (!g_nxr_pend.count) g_nxr_pend_frame = atomic_load(&g_cur_frame); [g_nxr_pend addObject:@[mt, @(hash), @(t->d.format), @(t->d.levels)]]; }
    }
}

// ---------- Draw: the override in place of the game's texture, and its maps ----------
// *tp: the 2D texture a fragment binding resolved to. With an albedo override for its content, *tp and *rid become the override, read through the game view's swizzle and
// with its sRGB decoding. pbr[0] / pbr[1] take the normal / roughness map of the first binding that has one
static void nxr_bind(__unsafe_unretained id<MTLTexture> *tp, uint64_t *rid, uint64_t pbr[2]) {
    __unsafe_unretained id<MTLTexture> t = *tp, root = t; NSUInteger lv = 0;
    while (root.parentTexture) { lv += root.parentRelativeLevel; root = root.parentTexture; }
    NxrOv *ov = objc_getAssociatedObject(root, &g_nxr_key); if (!ov) return;
    if (ov->n_rid && !pbr[0]) pbr[0] = ov->n_rid;
    if (ov->r_rid && !pbr[1]) pbr[1] = ov->r_rid;
    if (!ov->albedo || lv) return;   // a view that starts below level 0 names levels the override does not have one for one
    MTLPixelFormat pf = nxr_pf_as(ov->albedo.pixelFormat, nxr_pf_is_srgb(t.pixelFormat)); MTLTextureSwizzleChannels sw = t.swizzle;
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
// Called as a game render pass opens, the one before it ended. The scene depth is the depth attachment of the largest pass so far in the frame that draws colour and depth
// (the latest among equals): a shadow pass has no colour target, a post-process pass no depth. Level 0 of a single-sampled 2D texture only
static void nxr_pass_open(MTL4RenderPassDescriptor *pd) {
    if (!g_nxr_ready) nxr_ready();
    uint64_t f = atomic_load(&g_cur_frame);
    if (g_nxr_pend.count && f != g_nxr_pend_frame) nxr_dump_flush();
    if (!g_nxr_depth_on) return;
    if (f != g_nxr_depth_frame) { g_nxr_depth_frame = f; g_nxr_depth = nil; g_nxr_depth_area = 0; }
    id<MTLTexture> dt = pd.depthAttachment.texture ?: pd.stencilAttachment.texture, droot = dt, sroot = g_nxr_depth;
    while (droot.parentTexture) droot = droot.parentTexture;
    while (sroot.parentTexture) sroot = sroot.parentTexture;
    nxr_slot_set(0, g_nxr_depth && sroot != droot ? g_nxr_depth.gpuResourceID._impl : g_nxr_fb_rid[0]);
    dt = pd.depthAttachment.texture;
    if (!dt || !pd.colorAttachments[0].texture || pd.depthAttachment.level || dt.textureType != MTLTextureType2D || dt.sampleCount > 1 || !nxr_pf_depth(dt.pixelFormat) || !(dt.usage & MTLTextureUsageShaderRead)) return;
    uint64_t area = (uint64_t)dt.width * dt.height;
    if (area < g_nxr_depth_area) return;
    if (dt != g_nxr_depth) { static int nl; if (nl++ < 8) MLOG("scene depth: %lux%lu Metal format %lu mtl=%p from pass %llu of frame %llu", (unsigned long)dt.width, (unsigned long)dt.height, (unsigned long)dt.pixelFormat, (__bridge void *)dt, g_stat_pass + 1, (unsigned long long)f); }
    g_nxr_depth = dt; g_nxr_depth_area = area;
}
