// KTX2 files in the layout the NXRemix asset factory writes (nx-remix core/assets/ktx2.py write_ktx2, its README's "KTX2 layout"), for t_remix_ktx2.c and t_remix_ktx2_mtl.m:
// 2D, one layer, one face, no supercompression, a full mip chain to 1x1 (each level max(1, previous / 2)), the level index in level order with the level data stored
// smallest level first, each level starting on a multiple of lcm(block bytes, 4), one basic data format descriptor, then the key/value data (KTXorientation=rd, KTXwriter).
// The level bytes are a pattern, not encoded pictures: byte i of level l is fx_byte(l, i). Any bytes are a valid BC7, BC4 or RGBA8 image, and the parser reads none of them.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *p; uint64_t n; uint32_t levels; uint64_t off[16], len[16]; uint32_t w[16], h[16]; } fx_file;

static inline uint8_t fx_byte(uint32_t level, uint64_t i) { return (uint8_t)(level * 37u + i * 11u + 5u); }
static inline void fx_u32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline void fx_u64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static inline uint64_t fx_lcm4(uint64_t b) { return b % 4 == 0 ? b : b % 2 == 0 ? b * 2 : b * 4; }
static inline uint32_t fx_kv(uint8_t *p, const char *key, const char *val) {   // one key/value entry: length, key\0value\0, padded to 4 bytes
    uint32_t kl = (uint32_t)strlen(key) + 1, vl = (uint32_t)strlen(val) + 1, n = kl + vl;
    fx_u32(p, n); memcpy(p + 4, key, kl); memcpy(p + 4 + kl, val, vl);
    return 4 + ((n + 3) & ~3u);
}
// vk: the vkFormat; bw, bh, bpb: its block; srgb: its transfer function, for the descriptor. The caller frees f->p
static inline void fx_make(fx_file *f, uint32_t vk, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh, uint32_t bpb, int srgb) {
    memset(f, 0, sizeof *f);
    uint32_t w = width, h = height;
    for (;;) { f->w[f->levels] = w; f->h[f->levels] = h; f->len[f->levels] = (uint64_t)((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bpb; f->levels++;
        if (w == 1 && h == 1) break;
        w = w / 2 ? w / 2 : 1; h = h / 2 ? h / 2 : 1; }
    uint32_t nsamp = bw == 1 ? bpb : 1, dfd_len = 4 + 24 + 16 * nsamp;   // uncompressed: a sample per channel; compressed: one sample over the block
    uint8_t kvd[256]; uint32_t kvd_len = fx_kv(kvd, "KTXorientation", "rd"); kvd_len += fx_kv(kvd + kvd_len, "KTXwriter", "nxnative t_remix_ktx2 fixture");
    uint64_t dfd_off = 80 + 24ull * f->levels, kvd_off = dfd_off + dfd_len, pos = kvd_off + kvd_len, align = fx_lcm4(bpb);
    for (uint32_t i = f->levels; i-- > 0;) { pos = (pos + align - 1) / align * align; f->off[i] = pos; pos += f->len[i]; }   // smallest level first
    f->n = pos; f->p = calloc(1, (size_t)pos); if (!f->p) abort();
    static const uint8_t magic[12] = {0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A};
    uint8_t *p = f->p; memcpy(p, magic, 12);
    fx_u32(p + 12, vk); fx_u32(p + 16, 1); fx_u32(p + 20, width); fx_u32(p + 24, height); fx_u32(p + 28, 0); fx_u32(p + 32, 0); fx_u32(p + 36, 1); fx_u32(p + 40, f->levels); fx_u32(p + 44, 0);
    fx_u32(p + 48, (uint32_t)dfd_off); fx_u32(p + 52, dfd_len); fx_u32(p + 56, (uint32_t)kvd_off); fx_u32(p + 60, kvd_len); fx_u64(p + 64, 0); fx_u64(p + 72, 0);
    for (uint32_t i = 0; i < f->levels; i++) { fx_u64(p + 80 + 24 * i, f->off[i]); fx_u64(p + 88 + 24 * i, f->len[i]); fx_u64(p + 96 + 24 * i, f->len[i]); }
    uint8_t *d = p + dfd_off; uint32_t model = bw == 1 ? 1 : bpb == 8 ? 131 : vk >= 157 ? 162 : 134;   // RGBSDA, BC4, ASTC, BC7
    fx_u32(d, dfd_len); fx_u32(d + 4, 0); fx_u32(d + 8, 2 | (24 + 16 * nsamp) << 16); fx_u32(d + 12, model | 1 << 8 | (srgb ? 2u : 1u) << 16);
    fx_u32(d + 16, (bw - 1) | (bh - 1) << 8); fx_u32(d + 20, bpb); fx_u32(d + 24, 0);
    for (uint32_t s = 0; s < nsamp; s++) { uint32_t bits = bw == 1 ? 8 : bpb * 8, ch = bw == 1 ? (s == 3 ? 15 : s) : 0;
        fx_u32(d + 28 + 16 * s, (bw == 1 ? 8 * s : 0) | (bits - 1) << 16 | ch << 24); fx_u32(d + 32 + 16 * s, 0); fx_u32(d + 36 + 16 * s, 0); fx_u32(d + 40 + 16 * s, bw == 1 ? 255 : 0xFFFFFFFFu); }
    memcpy(p + kvd_off, kvd, kvd_len);
    for (uint32_t l = 0; l < f->levels; l++) for (uint64_t i = 0; i < f->len[l]; i++) p[f->off[l] + i] = fx_byte(l, i);
}
