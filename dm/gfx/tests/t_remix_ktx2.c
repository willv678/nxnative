// DM_TEX_OVERRIDE_DIR's KTX2 reader (nvn_remix_ktx2.h, the parser nvn_remix.inc calls): files in the NXRemix asset factory's layout parse to the right size, level count,
// level ranges and MTLPixelFormat with no error; a normal or roughness map is linear whatever its file declares and an albedo follows the game view; damaged files are
// refused without a read past their end (the test runs under the address sanitizer). With a folder as its argument, or /tmp/nxremix_ktx2_interop when that exists, every
// .ktx2 file in it (the asset factory's own output) must parse too. The content hash the dump and override hooks share with the asset factory gives the reference values
// (hashing). No Metal, GPU or game files.
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../nvn/nvn_remix_ktx2.h"
#include "t_remix_ktx2_fixture.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// vkFormat, block, sRGB, the MTLPixelFormat it must give (the numbers of Metal's enum: RGBA8Unorm 70, BC7_RGBAUnorm 152, ASTC_4x4_LDR 204, ...)
static const struct { const char *name; uint32_t vk, bw, bh, bpb; int srgb; uint32_t pf, pf_linear; } FMT[] = {
    {"astc albedo ASTC_4x4_SRGB", 158, 4, 4, 16, 1, 186, 204},  {"astc normal / rough ASTC_4x4_UNORM", 157, 4, 4, 16, 0, 204, 204},
    {"astc albedo 6x6 SRGB", 166, 6, 6, 16, 1, 190, 208},       {"astc albedo 8x8 SRGB", 172, 8, 8, 16, 1, 194, 212},
    {"astc albedo 6x6 UNORM", 165, 6, 6, 16, 0, 208, 208},      {"astc 12x12 SRGB", 184, 12, 12, 16, 1, 200, 218},
    {"bc7 albedo BC7_SRGB", 146, 4, 4, 16, 1, 153, 152},        {"bc7 normal BC7_UNORM", 145, 4, 4, 16, 0, 152, 152},
    {"bc7 rough BC4_UNORM", 139, 4, 4, 8, 0, 140, 140},         {"BC5_UNORM", 141, 4, 4, 16, 0, 142, 142},
    {"rgba8 albedo R8G8B8A8_SRGB", 43, 1, 1, 4, 1, 71, 70},     {"rgba8 normal / rough R8G8B8A8_UNORM", 37, 1, 1, 4, 0, 70, 70},
    {"rgba8 rough R8_UNORM", 9, 1, 1, 1, 0, 10, 10},            {"BC1_RGBA_SRGB", 134, 4, 4, 8, 1, 131, 130},
    {"BC3_UNORM", 137, 4, 4, 16, 0, 134, 134},
};
static const uint32_t SIZE[][2] = {{64, 64}, {256, 128}, {100, 36}, {1, 1}, {5, 3}, {4096, 4}, {2, 1024}};

static void good(void) {
    for (size_t i = 0; i < sizeof FMT / sizeof *FMT; i++) for (size_t s = 0; s < sizeof SIZE / sizeof *SIZE; s++) {
        fx_file f; fx_make(&f, FMT[i].vk, SIZE[s][0], SIZE[s][1], FMT[i].bw, FMT[i].bh, FMT[i].bpb, FMT[i].srgb);
        nxr_ktx2 k; char err[240] = "";
        int r = nxr_ktx2_parse(f.p, f.n, &k, err, sizeof err);
        CHECK(r == 0, "%s %ux%u: refused: %s", FMT[i].name, SIZE[s][0], SIZE[s][1], err);
        if (!r) {
            CHECK(k.pf == FMT[i].pf, "%s: MTLPixelFormat %u, expected %u", FMT[i].name, k.pf, FMT[i].pf);
            CHECK(nxr_pf_as(k.pf, 0) == FMT[i].pf_linear, "%s: as linear data MTLPixelFormat %u, expected %u", FMT[i].name, nxr_pf_as(k.pf, 0), FMT[i].pf_linear);
            CHECK(nxr_pf_is_srgb(k.pf) == FMT[i].srgb, "%s: sRGB %d", FMT[i].name, nxr_pf_is_srgb(k.pf));
            CHECK(k.width == SIZE[s][0] && k.height == SIZE[s][1], "%s: %ux%u, expected %ux%u", FMT[i].name, k.width, k.height, SIZE[s][0], SIZE[s][1]);
            CHECK(k.levels == f.levels, "%s %ux%u: %u levels, expected %u", FMT[i].name, SIZE[s][0], SIZE[s][1], k.levels, f.levels);
            CHECK(k.bw == FMT[i].bw && k.bh == FMT[i].bh && k.bpb == FMT[i].bpb, "%s: block %ux%u of %u bytes", FMT[i].name, k.bw, k.bh, k.bpb);
            for (uint32_t l = 0; l < k.levels && l < f.levels; l++) {
                CHECK(k.lv[l].off == f.off[l] && k.lv[l].len == f.len[l] && k.lv[l].w == f.w[l] && k.lv[l].h == f.h[l], "%s %ux%u level %u: %ux%u, %llu bytes at %llu", FMT[i].name, SIZE[s][0], SIZE[s][1], l,
                      k.lv[l].w, k.lv[l].h, (unsigned long long)k.lv[l].len, (unsigned long long)k.lv[l].off);
                CHECK(k.lv[l].row == (f.w[l] + FMT[i].bw - 1) / FMT[i].bw * FMT[i].bpb, "%s level %u: %u bytes a row of blocks", FMT[i].name, l, k.lv[l].row);
                CHECK(f.p[k.lv[l].off] == fx_byte(l, 0) && f.p[k.lv[l].off + k.lv[l].len - 1] == fx_byte(l, k.lv[l].len - 1), "%s level %u: its range holds another level's bytes", FMT[i].name, l);
                if (l) CHECK(k.lv[l].off < k.lv[l - 1].off, "%s: level %u is not stored before level %u (the fixture stores the smallest first)", FMT[i].name, l, l - 1);
            }
        }
        free(f.p);
    }
}

// The decoding rules of nvn_remix.inc: a map is made as nxr_pf_as(file, 0); an albedo is read as nxr_pf_as(file, the game view decodes sRGB)
static void decoding(void) {
    static const uint32_t pair[][2] = {{70, 71}, {130, 131}, {134, 135}, {152, 153}, {204, 186}, {208, 190}, {212, 194}, {218, 200}};
    for (size_t i = 0; i < sizeof pair / sizeof *pair; i++) for (int file_srgb = 0; file_srgb < 2; file_srgb++) {
        uint32_t file = pair[i][file_srgb];
        CHECK(nxr_pf_as(file, 0) == pair[i][0], "a normal or roughness map declared as format %u must be linear %u, got %u", file, pair[i][0], nxr_pf_as(file, 0));
        CHECK(!nxr_pf_is_srgb(nxr_pf_as(file, 0)), "format %u as a map still decodes sRGB", file);
        CHECK(nxr_pf_as(file, 1) == pair[i][1], "an albedo declared as %u under an sRGB game view must be %u, got %u", file, pair[i][1], nxr_pf_as(file, 1));
        CHECK(nxr_pf_as(file, 0) == pair[i][0], "an albedo declared as %u under a linear game view must be %u", file, pair[i][0]);
    }
    CHECK(nxr_pf_as(10, 1) == 10 && nxr_pf_as(140, 1) == 140 && nxr_pf_as(142, 1) == 142, "R8, BC4 and BC5 have no sRGB twin and stay as they are");
}

static void bad(void) {
    fx_file f; nxr_ktx2 k; char err[240];
    #define REFUSED(what) do { err[0] = 0; CHECK(nxr_ktx2_parse(f.p, f.n, &k, err, sizeof err) == -1 && err[0], "%s was not refused", what); } while (0)
    #define FRESH() do { free(f.p); fx_make(&f, 146, 64, 32, 4, 4, 16, 1); } while (0)
    f.p = NULL; FRESH();
    CHECK(nxr_ktx2_parse(f.p, f.n, &k, err, sizeof err) == 0, "the base file of the damaged cases: %s", err);
    f.p[0] ^= 1; REFUSED("a wrong identifier"); FRESH();
    fx_u32(f.p + 12, 143); REFUSED("BC6H (vkFormat 143)"); FRESH();
    fx_u32(f.p + 12, 0); REFUSED("VK_FORMAT_UNDEFINED (Basis universal)"); FRESH();
    fx_u32(f.p + 44, 2); REFUSED("Zstandard supercompression"); FRESH();
    fx_u32(f.p + 36, 6); REFUSED("a cube map"); FRESH();
    fx_u32(f.p + 32, 4); REFUSED("an array"); FRESH();
    fx_u32(f.p + 28, 8); REFUSED("a 3D texture"); FRESH();
    fx_u32(f.p + 20, 0); REFUSED("width 0"); FRESH();
    fx_u32(f.p + 20, 32768); REFUSED("width 32768"); FRESH();
    fx_u32(f.p + 40, 9); REFUSED("more levels than a 64x32 image has"); FRESH();
    fx_u32(f.p + 40, 0x10000000); REFUSED("a level count far past the file"); FRESH();
    fx_u64(f.p + 88, f.len[0] - 16); REFUSED("a level one block short"); FRESH();
    fx_u64(f.p + 80, f.n); REFUSED("a level that starts at the end of the file"); FRESH();
    fx_u64(f.p + 80, ~0ull - 8); REFUSED("a level offset that wraps"); FRESH();
    fx_u64(f.p + 80 + 24, 16); REFUSED("a level inside the header"); FRESH();
    { uint64_t n = f.n; f.n = f.off[0] + f.len[0] - 1; REFUSED("a file cut one byte short"); f.n = 90; REFUSED("a file cut inside the level index"); f.n = 11; REFUSED("an 11-byte file"); f.n = 0; REFUSED("an empty file"); f.n = n; }
    { uint8_t *p = f.p; f.p = NULL; REFUSED("no data"); f.p = p; }
    // exactly the bytes of the file and no more: a parser that reads past the end faults here under the address sanitizer
    { uint8_t *tight = malloc((size_t)f.n); memcpy(tight, f.p, (size_t)f.n); CHECK(nxr_ktx2_parse(tight, f.n, &k, err, sizeof err) == 0, "a file in an exact allocation: %s", err); free(tight); }
    free(f.p);
    #undef REFUSED
    #undef FRESH
}

// The asset factory's own files: <hash>_albedo.ktx2, <hash>_normal.ktx2, <hash>_rough.ktx2. Returns how many it read, -1 with no folder
static int folder(const char *dir) {
    DIR *d = opendir(dir); if (!d) return -1;
    int n = 0; struct dirent *de;
    while ((de = readdir(d))) {
        size_t nl = strlen(de->d_name); if (nl < 6 || strcmp(de->d_name + nl - 5, ".ktx2")) continue;
        char path[2048]; snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        FILE *fp = fopen(path, "rb"); CHECK(fp != NULL, "%s: cannot be opened", path); if (!fp) continue;
        fseek(fp, 0, SEEK_END); long sz = ftell(fp); fseek(fp, 0, SEEK_SET);
        uint8_t *p = malloc(sz > 0 ? (size_t)sz : 1); size_t got = fread(p, 1, sz > 0 ? (size_t)sz : 0, fp); fclose(fp);
        nxr_ktx2 k; char err[240] = "";
        int r = nxr_ktx2_parse(p, got, &k, err, sizeof err);
        CHECK(r == 0, "%s: refused: %s", de->d_name, err);
        if (!r) {
            uint32_t full = 1, big = k.width > k.height ? k.width : k.height; while (big >> full) full++;
            int map = strstr(de->d_name, "_normal.ktx2") || strstr(de->d_name, "_rough.ktx2");
            uint32_t made = map ? nxr_pf_as(k.pf, 0) : k.pf;
            CHECK(k.levels == full, "%s: %u levels, a full chain for %ux%u has %u", de->d_name, k.levels, k.width, k.height, full);
            CHECK(!map || !nxr_pf_is_srgb(made), "%s: a map made as sRGB format %u", de->d_name, made);
            printf("  %s: %ux%u, %u levels, vkFormat %u, MTLPixelFormat %u%s\n", de->d_name, k.width, k.height, k.levels, k.vk, made, map && made != k.pf ? " (declared sRGB, made linear)" : "");
            n++;
        }
        free(p);
    }
    closedir(d);
    return n;
}

// The content hash (nxr_xxh64, nxr_hash_rows): the values the asset factory's xxhash (core/assets/common.py: xxhash.xxh64, seed 0) gives for bytes (i * 131 + 7) & 255, at
// lengths on both sides of every branch of the algorithm; and rows a copy or a readback holds further apart than their own length hash as the packed rows do
static void hashing(void) {
    static const struct { size_t n; uint64_t h; } REF[] = {{0, 0xef46db3751d8e999ull}, {1, 0xa96c7f0ce858bbb7ull}, {3, 0xbed43740ee6332bbull}, {4, 0xfa212ae44b3bb23dull}, {7, 0x2744460dd675d2c0ull},
        {8, 0x994b676b71ce94ddull}, {31, 0x6711d55e306b5d8full}, {32, 0x07f7b8e3bc5d6e25ull}, {33, 0x09f85eeb4e1cbe9full}, {63, 0xb7c9968c066cb6a5ull}, {64, 0x50d4159a0411632eull},
        {1000, 0x0bf0bdbcc82eb373ull}, {4096, 0xcf05adf75aca30cfull}};
    uint8_t *b = malloc(4096 + 1);
    for (size_t i = 0; i < 4096; i++) b[1 + i] = (uint8_t)(i * 131 + 7);   // at an odd address: unaligned reads
    for (size_t i = 0; i < sizeof REF / sizeof *REF; i++) { uint64_t h = nxr_xxh64(b + 1, REF[i].n, 0); CHECK(h == REF[i].h, "XXH64 of %zu bytes: %016llx, the reference gives %016llx", REF[i].n, (unsigned long long)h, (unsigned long long)REF[i].h); }
    CHECK(nxr_xxh64((const uint8_t *)"abc", 3, 0) == 0x44bc2cf5ad770999ull, "XXH64 of \"abc\"");
    // a 2048x2048 BC3 level in miniature: 12 rows of 40 bytes (10 blocks of 4 bytes here), packed, then 56 and 4096 bytes apart with other bytes between
    enum { PITCH = 40, ROWS = 12 };
    uint64_t packed = nxr_xxh64(b + 1, PITCH * ROWS, 0), h = 0;
    CHECK(nxr_hash_rows(b + 1, PITCH, PITCH, ROWS, &h) == 0 && h == packed, "packed rows must hash as their bytes");
    static const size_t STRIDE[] = {56, 4096};
    for (size_t k = 0; k < 2; k++) {
        size_t st = STRIDE[k]; uint8_t *wide = malloc(st * (ROWS - 1) + PITCH);   // no byte after the last row: the address sanitizer catches a read past it
        memset(wide, 0xA5, st * (ROWS - 1) + PITCH);
        for (size_t r = 0; r < ROWS; r++) memcpy(wide + r * st, b + 1 + r * PITCH, PITCH);
        h = 0; CHECK(nxr_hash_rows(wide, st, PITCH, ROWS, &h) == 0 && h == packed, "rows %zu bytes apart: %016llx, packed %016llx", st, (unsigned long long)h, (unsigned long long)packed);
        free(wide);
    }
    h = 0; CHECK(nxr_hash_rows(b + 1, 4096, PITCH, 1, &h) == 0 && h == nxr_xxh64(b + 1, PITCH, 0), "one row: its stride is not read");
    free(b);
}

int main(int argc, char **argv) {
    good(); decoding(); bad(); hashing();
    const char *dir = argc > 1 ? argv[1] : "/tmp/nxremix_ktx2_interop";
    int n = folder(dir);
    if (n < 0 && argc > 1) { printf("FAIL %s: cannot be read\n", dir); fails++; }
    else if (n < 0) printf("remix_ktx2: no %s: generated fixtures only\n", dir);
    else { printf("remix_ktx2: %d files of %s parsed\n", n, dir); if (argc > 1 && !n) { printf("FAIL %s holds no .ktx2 file\n", dir); fails++; } }
    printf("remix_ktx2: %d checks, %s\n", checks, fails ? "FAILED" : "passed");
    return fails != 0;
}
