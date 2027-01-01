// Texture packs (DM_NVN_TEXPACK): a packaged texture whose level 0 bytes a pack knows is drawn from the pack's own picture, usually a larger one.
// The key is the storage as the game's file holds it (block-linear), so it is the same on every run and every device. Host-independent: nvn_mtl.m makes the Metal texture.
// File: header, entries sorted by key, then the levels of each picture, largest first, rows packed with no padding. Little endian.
#pragma once
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define NVN_TEXPACK_MAGIC 0x5054584eu   // "NXTP"
#define NVN_TEXPACK_VERSION 1u
typedef struct { uint32_t magic, version, count, pad; } nvn_texpack_head;
typedef struct {
    uint64_t key;
    uint32_t src_w, src_h, src_format, src_levels;   // the texture replaced: a hash is only worked out for one that fits an entry
    uint32_t pixel_format, w, h, levels;             // MTLPixelFormat (a format of 16-byte blocks, nvn_texpack_block), and the size of level 0
    uint64_t off, size;
} nvn_texpack_ent;
_Static_assert(sizeof(nvn_texpack_ent) == 56, "texture pack entry");
typedef struct { const uint8_t *base; size_t len; const nvn_texpack_ent *ent; uint32_t n; } nvn_texpack;

// Four lanes of multiply-rotate over 32 bytes at a time, then the tail; the key of a pack entry (nx-remix core/assets/texpack.py has the same)
static inline uint64_t nvn_texpack_key(const void *p, size_t n) {
    const uint64_t P = 0x9e3779b185ebca87ull, Q = 0xc2b2ae3d27d4eb4full; const uint8_t *s = p; uint64_t v[4] = {P, Q, ~P, ~Q}; size_t i = 0;
    for (; i + 32 <= n; i += 32) for (int k = 0; k < 4; k++) { uint64_t x; memcpy(&x, s + i + 8 * k, 8); x = v[k] + x * Q; v[k] = (x << 31 | x >> 33) * P; }
    uint64_t h = n; for (int k = 0; k < 4; k++) { h ^= v[k]; h = (h << 27 | h >> 37) * P + Q; }
    for (; i < n; i++) { h ^= s[i] * Q; h = (h << 11 | h >> 53) * P; }
    h ^= h >> 33; h *= Q; h ^= h >> 29; return h;
}
// Texels along a block's side: the square ASTC formats up to 6x6 (MTLPixelFormat, sRGB and LDR); 4 for the other 16-byte block formats (BC2, BC3, BC5, BC6H, BC7); 0: not one a pack may hold
static inline uint32_t nvn_texpack_block(uint32_t f) {
    switch (f) { case 188: case 206: return 5; case 190: case 208: return 6; case 186: case 204: case 132: case 133: case 134: case 135: case 142: case 143: case 150: case 151: case 152: case 153: return 4; } return 0;
}
static inline uint64_t nvn_texpack_level_size(uint32_t w, uint32_t h, uint32_t level, uint32_t block) {
    uint32_t lw = w >> level ? w >> level : 1, lh = h >> level ? h >> level : 1; return (uint64_t)((lw + block - 1) / block) * ((lh + block - 1) / block) * 16;
}
// 0 = usable; otherwise what is wrong with the file (nothing of it is used then)
static inline const char *nvn_texpack_check(const uint8_t *b, size_t len, nvn_texpack *o) {
    memset(o, 0, sizeof *o); nvn_texpack_head h; if (len < sizeof h) return "too short"; memcpy(&h, b, sizeof h);
    if (h.magic != NVN_TEXPACK_MAGIC) return "not a texture pack"; if (h.version != NVN_TEXPACK_VERSION) return "another version";
    if (h.count > (len - sizeof h) / sizeof(nvn_texpack_ent)) return "cut short";
    const nvn_texpack_ent *e = (const nvn_texpack_ent *)(b + sizeof h);
    for (uint32_t i = 0; i < h.count; i++) {
        uint32_t bl = nvn_texpack_block(e[i].pixel_format); if (!bl) return "a picture of an unknown format";
        uint64_t need = 0; if (!e[i].w || !e[i].h || e[i].w > 16384 || e[i].h > 16384 || !e[i].levels || e[i].levels > 15) return "a picture with no valid size";
        if ((e[i].w > e[i].h ? e[i].w : e[i].h) >> (e[i].levels - 1) == 0) return "a picture with too many levels";
        for (uint32_t l = 0; l < e[i].levels; l++) need += nvn_texpack_level_size(e[i].w, e[i].h, l, bl);
        if (need != e[i].size || e[i].off > len || e[i].size > len - e[i].off) return "a picture outside the file";
        if (i && e[i].key <= e[i - 1].key) return "keys out of order";
    }
    o->base = b; o->len = len; o->ent = e; o->n = h.count; return NULL;
}
static inline const char *nvn_texpack_open(const char *path, nvn_texpack *o) {
    memset(o, 0, sizeof *o); int fd = open(path, O_RDONLY | O_CLOEXEC); if (fd < 0) return "cannot be opened";
    struct stat st; void *m = fstat(fd, &st) || st.st_size <= 0 ? MAP_FAILED : mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
    if (m == MAP_FAILED) return "cannot be read";
    const char *bad = nvn_texpack_check(m, (size_t)st.st_size, o); if (bad) munmap(m, (size_t)st.st_size); return bad;
}
static inline int nvn_texpack_fits(const nvn_texpack *p, uint32_t w, uint32_t h, uint32_t format, uint32_t levels) {
    for (uint32_t i = 0; i < p->n; i++) if (p->ent[i].src_w == w && p->ent[i].src_h == h && p->ent[i].src_format == format && p->ent[i].src_levels == levels) return 1;
    return 0;
}
static inline const nvn_texpack_ent *nvn_texpack_find(const nvn_texpack *p, uint64_t key) {
    uint32_t a = 0, b = p->n; while (a < b) { uint32_t m = (a + b) / 2; if (p->ent[m].key < key) a = m + 1; else b = m; }
    return a < p->n && p->ent[a].key == key ? &p->ent[a] : NULL;
}
// A view of a pack's ASTC picture asked for in the game's own compressed format, BC or ASTC of another block size (Metal pixel formats): the picture's format, as sRGB or not as the
// view's. Any other pair: the view's. Metal has no view between block sizes, so no picture of the game's own is concerned
static inline uint32_t nvn_texpack_view_format(uint32_t picture, uint32_t view) {
    int bc = view >= 130 && view <= 153, astc_srgb = view >= 186 && view <= 200, astc = astc_srgb || (view >= 204 && view <= 218);
    if ((!bc && !astc) || picture < 186 || picture > 218 || (picture > 200 && picture < 204)) return view;
    uint32_t linear = picture < 204 ? picture + 18 : picture;
    return view == 131 || view == 133 || view == 135 || view == 153 || astc_srgb ? linear - 18 : linear;
}
