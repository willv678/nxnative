// The KTX2 files DM_TEX_OVERRIDE_DIR reads (nvn_remix.inc; docs/nxremix_hooks_proposal.md): the formats, the parser and the texture made from a parsed file. Plain C but
// for the last function, so dm/gfx/tests/t_remix_ktx2.c runs the parser the host uses with no Metal; t_remix_ktx2_mtl.m runs the texture function on a device.
// Pixel formats are MTLPixelFormat values written as numbers (nvn_remix.inc checks each against Metal's enum when the host is compiled).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __OBJC__
#import <Metal/Metal.h>
#endif

enum {
    NXR_PF_R8 = 10, NXR_PF_RGBA8 = 70, NXR_PF_RGBA8_SRGB = 71, NXR_PF_BGRA8 = 80, NXR_PF_BGRA8_SRGB = 81,
    NXR_PF_BC1 = 130, NXR_PF_BC1_SRGB = 131, NXR_PF_BC2 = 132, NXR_PF_BC2_SRGB = 133, NXR_PF_BC3 = 134, NXR_PF_BC3_SRGB = 135,
    NXR_PF_BC4 = 140, NXR_PF_BC5 = 142, NXR_PF_BC7 = 152, NXR_PF_BC7_SRGB = 153,
    NXR_KTX2_MAX_DIM = 16384, NXR_KTX2_MAX_LEVELS = 15,   // 16384 = 2^14: 15 levels
};
// {linear, sRGB} of the formats that have both. Rows 6 to 19 are ASTC 4x4, 5x4, 5x5, 6x5, 6x6, 8x5, 8x6, 8x8, 10x5, 10x6, 10x8, 10x10, 12x10, 12x12: Vulkan's order
static const uint16_t g_nxr_srgb_pairs[20][2] = {
    {NXR_PF_RGBA8, NXR_PF_RGBA8_SRGB}, {NXR_PF_BGRA8, NXR_PF_BGRA8_SRGB}, {NXR_PF_BC1, NXR_PF_BC1_SRGB}, {NXR_PF_BC2, NXR_PF_BC2_SRGB}, {NXR_PF_BC3, NXR_PF_BC3_SRGB},
    {NXR_PF_BC7, NXR_PF_BC7_SRGB},
    {204, 186}, {205, 187}, {206, 188}, {207, 189}, {208, 190}, {210, 192}, {211, 193}, {212, 194}, {213, 195}, {214, 196}, {215, 197}, {216, 198}, {217, 199}, {218, 200},
};
static const uint8_t g_nxr_astc_block[14][2] = {{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
static inline int nxr_pf_is_srgb(uint32_t pf) { for (int i = 0; i < 20; i++) if (g_nxr_srgb_pairs[i][1] == pf) return 1; return 0; }
// The same format with (srgb) or without sRGB decoding; itself when it has no twin (R8, BC4, BC5)
static inline uint32_t nxr_pf_as(uint32_t pf, int srgb) {
    for (int i = 0; i < 20; i++) if (g_nxr_srgb_pairs[i][0] == pf || g_nxr_srgb_pairs[i][1] == pf) return g_nxr_srgb_pairs[i][srgb != 0];
    return pf;
}
// A KTX2 file's vkFormat: the Metal format and its block (width, height, bytes). 0 for a format the hooks do not take
static inline uint32_t nxr_vk_format(uint32_t vk, uint32_t *bw, uint32_t *bh, uint32_t *bpb) {
    *bw = *bh = 4; *bpb = 16;
    switch (vk) {
        case 9: *bw = *bh = 1; *bpb = 1; return NXR_PF_R8;                 // R8_UNORM
        case 37: *bw = *bh = 1; *bpb = 4; return NXR_PF_RGBA8;             // R8G8B8A8_UNORM
        case 43: *bw = *bh = 1; *bpb = 4; return NXR_PF_RGBA8_SRGB;        // R8G8B8A8_SRGB
        case 131: case 133: *bpb = 8; return NXR_PF_BC1;                   // BC1 RGB and RGBA: Metal has the one format
        case 132: case 134: *bpb = 8; return NXR_PF_BC1_SRGB;
        case 135: return NXR_PF_BC2;
        case 136: return NXR_PF_BC2_SRGB;
        case 137: return NXR_PF_BC3;
        case 138: return NXR_PF_BC3_SRGB;
        case 139: *bpb = 8; return NXR_PF_BC4;                             // BC4_UNORM
        case 141: return NXR_PF_BC5;                                       // BC5_UNORM
        case 145: return NXR_PF_BC7;
        case 146: return NXR_PF_BC7_SRGB;
    }
    if (vk >= 157 && vk <= 184) {   // ASTC 4x4 UNORM, 4x4 SRGB, 5x4 UNORM ... 12x12 SRGB
        uint32_t i = (vk - 157) / 2; *bw = g_nxr_astc_block[i][0]; *bh = g_nxr_astc_block[i][1];
        return g_nxr_srgb_pairs[6 + i][(vk - 157) & 1];
    }
    return 0;
}

typedef struct {
    uint32_t vk, pf, width, height, levels, bw, bh, bpb;    // pf: the MTLPixelFormat of vkFormat as the file declares it
    struct { uint64_t off, len; uint32_t w, h, row; } lv[NXR_KTX2_MAX_LEVELS];   // level 0 is the full size, wherever the file stores it; row: bytes of one row of blocks
} nxr_ktx2;

static inline uint32_t nxr_ktx2_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t nxr_ktx2_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
// One 2D image with its mip chain, not supercompressed, in a format above. 0 and *k filled, or -1 and the reason in err. Reads nothing past p + n.
// Level data may lie in any order (the specification stores the smallest level first); the data format descriptor and the key/value data are not read: vkFormat says it all
static inline int nxr_ktx2_parse(const uint8_t *p, uint64_t n, nxr_ktx2 *k, char *err, size_t errn) {
    static const uint8_t magic[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    #define NXR_KTX_FAIL(...) do { snprintf(err, errn, __VA_ARGS__); return -1; } while (0)
    memset(k, 0, sizeof *k);
    if (!p || n < 80 + 24 || memcmp(p, magic, 12)) NXR_KTX_FAIL("not a KTX2 file");
    uint32_t depth = nxr_ktx2_u32(p + 28), layers = nxr_ktx2_u32(p + 32), faces = nxr_ktx2_u32(p + 36), super = nxr_ktx2_u32(p + 44);
    k->vk = nxr_ktx2_u32(p + 12); k->width = nxr_ktx2_u32(p + 20); k->height = nxr_ktx2_u32(p + 24); k->levels = nxr_ktx2_u32(p + 40);
    k->pf = nxr_vk_format(k->vk, &k->bw, &k->bh, &k->bpb);
    if (!k->pf) NXR_KTX_FAIL("vkFormat %u is not R8, RGBA8, BC1-5, BC7 or ASTC LDR", k->vk);
    if (super) NXR_KTX_FAIL("supercompression scheme %u (only uncompressed level data is read)", super);
    if (!k->width || !k->height || k->width > NXR_KTX2_MAX_DIM || k->height > NXR_KTX2_MAX_DIM || depth || layers > 1 || faces != 1)
        NXR_KTX_FAIL("%ux%u depth %u layers %u faces %u is not one 2D image of at most %d", k->width, k->height, depth, layers, faces, NXR_KTX2_MAX_DIM);
    if (!k->levels) k->levels = 1;   // 0 asks the reader to make the mips: the one level is taken
    uint32_t full = 1, big = k->width > k->height ? k->width : k->height; while (big >> full) full++;
    if (k->levels > full || n < 80 + 24ull * k->levels) NXR_KTX_FAIL("%u levels for %ux%u", k->levels, k->width, k->height);
    for (uint32_t l = 0; l < k->levels; l++) {
        uint64_t off = nxr_ktx2_u64(p + 80 + 24 * l), len = nxr_ktx2_u64(p + 88 + 24 * l);
        uint32_t lw = k->width >> l ? k->width >> l : 1, lh = k->height >> l ? k->height >> l : 1;
        uint64_t row = (uint64_t)((lw + k->bw - 1) / k->bw) * k->bpb, need = row * ((lh + k->bh - 1) / k->bh);
        if (off < 80 + 24ull * k->levels || off > n || len > n - off || len != need)
            NXR_KTX_FAIL("level %u (%ux%u) holds %llu bytes at %llu of %llu, %llu expected", l, lw, lh, (unsigned long long)len, (unsigned long long)off, (unsigned long long)n, (unsigned long long)need);
        k->lv[l].off = off; k->lv[l].len = len; k->lv[l].w = lw; k->lv[l].h = lh; k->lv[l].row = (uint32_t)row;
    }
    #undef NXR_KTX_FAIL
    return 0;
}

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
static inline uint64_t nxr_xxh64(const uint8_t *p, size_t len, uint64_t seed) {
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
// The content hash of the dump and override hooks, the one the asset factory names its files by (core/assets: XXH64, seed 0, of level 0 in the texture's own format): over rows
// of whole blocks, each `pitch` bytes (ceil(width / block width) x block bytes), packed. src holds them `stride` bytes apart (a copy's row stride, a readback's): the bytes
// between rows are not part of the hash, so a texture gives one hash whichever way its bytes reached the host. 0 and *hash, or -1 with no memory for the packed rows
static inline int nxr_hash_rows(const uint8_t *src, size_t stride, size_t pitch, size_t rows, uint64_t *hash) {
    if (stride == pitch || rows <= 1) { *hash = nxr_xxh64(src, pitch * rows, 0); return 0; }
    uint8_t *px = malloc(pitch * rows); if (!px) return -1;
    for (size_t r = 0; r < rows; r++) memcpy(px + r * pitch, src + r * stride, pitch);
    *hash = nxr_xxh64(px, pitch * rows, 0); free(px); return 0;
}

#ifdef __OBJC__
// The texture of a parsed file (p: the file's bytes): shared storage, every level filled, readable through views of its format's sRGB twin. linear: made in the format without
// sRGB decoding whatever vkFormat says, for data that is not colour (a normal or roughness map). nil when the device refuses the format or the size
static inline id<MTLTexture> nxr_ktx2_texture(id<MTLDevice> dev, const nxr_ktx2 *k, const uint8_t *p, int linear) {
    MTLPixelFormat pf = (MTLPixelFormat)(linear ? nxr_pf_as(k->pf, 0) : k->pf);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf width:k->width height:k->height mipmapped:NO];
    d.mipmapLevelCount = k->levels; d.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView; d.storageMode = MTLStorageModeShared;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    for (uint32_t l = 0; t && l < k->levels; l++)
        [t replaceRegion:MTLRegionMake2D(0, 0, k->lv[l].w, k->lv[l].h) mipmapLevel:l withBytes:p + k->lv[l].off bytesPerRow:k->lv[l].row];
    return t;
}
// Level 0, layer 0 of a 2D texture into buf at off, in the texture's own format: rows of whole blocks, `pitch` bytes each (the layout nxr_hash_rows takes with stride == pitch)
static inline void nxr_level0_to_buffer(id<MTLBlitCommandEncoder> b, id<MTLTexture> t, id<MTLBuffer> buf, NSUInteger off, NSUInteger pitch, NSUInteger rows) {
    [b copyFromTexture:t sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(t.width, t.height, 1) toBuffer:buf destinationOffset:off destinationBytesPerRow:pitch destinationBytesPerImage:pitch * rows];
}
#endif
