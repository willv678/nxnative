// Texture packs (nvn_texpack.h): the key, the lookup, and files that must be refused
#include "../nvn/nvn_texpack.h"
#include <stdio.h>
static int ok, bad;
#define T(c, name) do { if (c) ok++; else { bad++; printf("FAIL %s\n", name); } } while (0)
static size_t build(uint8_t *b, int n, uint64_t k0) {   // n pictures of 8x8 with 4 levels (4 + 1 + 1 + 1 blocks)
    nvn_texpack_head h = {NVN_TEXPACK_MAGIC, NVN_TEXPACK_VERSION, (uint32_t)n, 0}; memcpy(b, &h, sizeof h); size_t off = sizeof h + (size_t)n * sizeof(nvn_texpack_ent);
    for (int i = 0; i < n; i++) { nvn_texpack_ent e = {k0 + (uint64_t)i * 10, 4, 4, 0x42, 1, 204, 8, 8, 4, off, 112}; memcpy(b + sizeof h + (size_t)i * sizeof e, &e, sizeof e); memset(b + off, i + 1, 112); off += 112; }
    return off;
}
int main(void) {
    static _Alignas(8) uint8_t b[4096]; nvn_texpack p; uint8_t s[100]; for (int i = 0; i < 100; i++) s[i] = (uint8_t)(i * 7 + 3);
    T(nvn_texpack_key(s, 100) == 0x4c9ea811f9464953ull, "key of 100 bytes, as texpack.py has it"); T(nvn_texpack_key(s, 64) == 0xfe97db2792969175ull, "key of 64 bytes, as texpack.py has it");
    uint64_t k = nvn_texpack_key(s, 100); s[99] ^= 1; T(nvn_texpack_key(s, 100) != k, "last byte counts"); s[99] ^= 1; s[0] ^= 1; T(nvn_texpack_key(s, 100) != k, "first byte counts"); s[0] ^= 1;
    size_t n = build(b, 3, 100);
    T(!nvn_texpack_check(b, n, &p) && p.n == 3, "a good pack");
    T(nvn_texpack_find(&p, 110) == &p.ent[1] && nvn_texpack_find(&p, 100) == &p.ent[0] && nvn_texpack_find(&p, 120) == &p.ent[2], "found");
    T(!nvn_texpack_find(&p, 99) && !nvn_texpack_find(&p, 111) && !nvn_texpack_find(&p, 121), "not found");
    T(nvn_texpack_fits(&p, 4, 4, 0x42, 1) && !nvn_texpack_fits(&p, 4, 4, 0x42, 2) && !nvn_texpack_fits(&p, 8, 4, 0x42, 1), "fits");
    T(nvn_texpack_check(b, n - 1, &p) && !p.n, "cut short"); T(nvn_texpack_check(b, 40, &p) != NULL, "table cut short"); T(nvn_texpack_check(b, 3, &p) != NULL, "no header");
    nvn_texpack_ent *e = (nvn_texpack_ent *)(b + sizeof(nvn_texpack_head));
    e[1].key = 100; T(nvn_texpack_check(b, n, &p) != NULL, "a key twice"); e[1].key = 110;
    e[1].off = ~0ull - 8; T(nvn_texpack_check(b, n, &p) != NULL, "offset past the end"); build(b, 3, 100);
    e[2].levels = 5; T(nvn_texpack_check(b, n, &p) != NULL, "a level below 1x1"); build(b, 3, 100);
    T(nvn_texpack_block(204) == 4 && nvn_texpack_block(206) == 5 && nvn_texpack_block(208) == 6 && nvn_texpack_block(190) == 6 && nvn_texpack_block(152) == 4 && !nvn_texpack_block(70), "texels along a block");
    T(nvn_texpack_level_size(2048, 1024, 0, 6) == 342 * 171 * 16 && nvn_texpack_level_size(2048, 1024, 11, 6) == 16, "6x6 levels");
    e[1].pixel_format = 208; T(!nvn_texpack_check(b, n, &p), "8x8 of 6x6 blocks: 4 + 1 + 1 + 1 too"); e[1].pixel_format = 70; T(nvn_texpack_check(b, n, &p) != NULL, "an uncompressed picture"); build(b, 3, 100);
    e[1].off = e[0].off; T(!nvn_texpack_check(b, n, &p), "two textures share a picture"); build(b, 3, 100);
    e[0].w = 0; T(nvn_texpack_check(b, n, &p) != NULL, "no width"); build(b, 3, 100);
    b[4] = 9; T(nvn_texpack_check(b, n, &p) != NULL, "another version"); build(b, 3, 100); b[0] = 0; T(nvn_texpack_check(b, n, &p) != NULL, "not a pack");
    n = build(b, 0, 0); T(!nvn_texpack_check(b, n, &p) && !nvn_texpack_find(&p, 5), "an empty pack");
    T(nvn_texpack_open("/nonexistent/pack", &p) != NULL && !p.n, "a missing file");
    T(nvn_texpack_view_format(204, 134) == 204 && nvn_texpack_view_format(204, 135) == 186 && nvn_texpack_view_format(186, 130) == 204 && nvn_texpack_view_format(190, 131) == 190, "a BC view of an ASTC picture");
    T(nvn_texpack_view_format(190, 186) == 190 && nvn_texpack_view_format(190, 204) == 208 && nvn_texpack_view_format(208, 186) == 190, "a 4x4 view of a 6x6 picture");
    T(nvn_texpack_view_format(134, 135) == 135 && nvn_texpack_view_format(204, 186) == 186 && nvn_texpack_view_format(70, 71) == 71, "other views as asked for");
    printf("t_texpack: %d passed, %d failed\n", ok, bad); return bad != 0;
}
