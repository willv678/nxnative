// DM_TEX_OVERRIDE_DIR's KTX2 reader (nvn_remix_ktx2.h, the parser nvn_remix.inc calls): files in the NXRemix asset factory's layout parse to the right size, level count,
// level ranges and MTLPixelFormat with no error; a normal or roughness map is linear whatever its file declares and an albedo follows the game view; damaged files are
// refused without a read past their end (the test runs under the address sanitizer). With a folder as its argument, or /tmp/nxremix_ktx2_interop when that exists, every
// .ktx2 file in it (the asset factory's own output) must parse too. No Metal, GPU or game files.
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

int main(int argc, char **argv) {
    good(); decoding(); bad();
    const char *dir = argc > 1 ? argv[1] : "/tmp/nxremix_ktx2_interop";
    int n = folder(dir);
    if (n < 0 && argc > 1) { printf("FAIL %s: cannot be read\n", dir); fails++; }
    else if (n < 0) printf("remix_ktx2: no %s: generated fixtures only\n", dir);
    else { printf("remix_ktx2: %d files of %s parsed\n", n, dir); if (argc > 1 && !n) { printf("FAIL %s holds no .ktx2 file\n", dir); fails++; } }
    printf("remix_ktx2: %d checks, %s\n", checks, fails ? "FAILED" : "passed");
    return fails != 0;
}
