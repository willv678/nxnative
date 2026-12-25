// DM_TARGET_SCALE (nvn_tscale.h): the switch's value, which textures are made larger, and rectangles carried into them
#include "../nvn/nvn_tscale.h"

static int fails;
#define CHECK(c, what) do { if (!(c)) { printf("FAIL %s\n", what); fails++; } } while (0)

static nvn_texdesc tex(uint32_t w, uint32_t h, int flags) {
    nvn_texdesc d = {0}; d.target = 1; d.width = w; d.height = h; d.depth = 1; d.levels = 1; d.flags = flags; return d;
}
int main(void) {
    const char *off[] = {NULL, "", "0", "1", "0.5", "5", "x", "2x", "2:", "2:640x", "nan"};
    for (unsigned i = 0; i < sizeof off / sizeof *off; i++) CHECK(nvn_tscale_parse(off[i]).k == 1.0, off[i] ? off[i] : "unset");
    nvn_tscale s = nvn_tscale_parse("2"), t = nvn_tscale_parse("1.5:1280");
    CHECK(s.k == 2.0 && s.min_w == 640 && t.k == 1.5 && t.min_w == 1280, "factor and least width");
    nvn_texdesc d = tex(1280, 720, 0xc);
    CHECK(nvn_tscale_of(s, &d) == 2.0, "a 1280x720 target");
    CHECK(nvn_tscale_of(nvn_tscale_parse(NULL), &d) == 1.0, "switch off: as it is");
    d = tex(640, 360, 0xc); CHECK(nvn_tscale_of(s, &d) == 2.0 && nvn_tscale_of(t, &d) == 1.0, "the least width");
    d = tex(1920, 1088, 0xc); CHECK(nvn_tscale_of(s, &d) == 2.0, "a height rounded to a block");
    d = tex(1280, 720, 0x1); CHECK(nvn_tscale_of(s, &d) == 2.0, "a window texture");
    d = tex(1280, 720, 0); CHECK(nvn_tscale_of(s, &d) == 2.0, "a target without flags");
    d.target = 4; CHECK(nvn_tscale_of(s, &d) == 2.0, "an array of one layer"); d.depth = 2; CHECK(nvn_tscale_of(s, &d) == 1.0, "of two");
    d = tex(1280, 720, 0xc); d.samples = 4; CHECK(nvn_tscale_of(s, &d) == 1.0, "multisample");
    d = tex(1280, 720, 0x18); CHECK(nvn_tscale_of(s, &d) == 1.0, "linear");
    d = tex(2048, 2048, 0xc); CHECK(nvn_tscale_of(s, &d) == 1.0, "a shadow map");
    d = tex(1280, 720, 0xc); d.levels = 4; CHECK(nvn_tscale_of(s, &d) == 1.0, "mip levels");
    int32_t a = 3, n = 5, b = 8, m = 5;   // [3, 8) and [8, 13)
    nvn_tscale_span(&a, &n, 1.5); nvn_tscale_span(&b, &m, 1.5);
    CHECK(a + n == b, "neighbours stay neighbours");
    a = 0; n = 1280; nvn_tscale_span(&a, &n, 2); CHECK(a == 0 && n == 2560, "the whole width");
    a = 0; n = INT32_MAX; nvn_tscale_span(&a, &n, 2); CHECK(n == INT32_MAX, "an open-ended scissor stays in range");
    printf("tscale: %s\n", fails ? "FAILED" : "passed");
    return fails != 0;
}
