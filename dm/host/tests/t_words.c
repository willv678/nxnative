// words.h: rows chosen by the environment, and nothing written when the table does not fit the image
#include "../words.h"
static int g_n, g_bad;
#define EXPECT(what, ok) do { g_n++; if (!(ok)) { g_bad++; printf("FAIL %s\n", what); } } while (0)
static int run(uint32_t *img, const char *t, char *err) { char b[512]; snprintf(b, sizeof b, "%s", t); img[0] = 1; img[1] = 2; img[2] = 3; img[3] = 4; return words_apply((uint8_t *)img, 16, b, err, 128); }
int main(void) {
    uint32_t m[4]; char err[128];
    setenv("T_SHAPE", "16x10", 1); setenv("T_RES", "1440", 1); unsetenv("T_NONE");
    EXPECT("always and chosen rows", run(m, "# note\nwhen\toffset\tstock\tnew\tnote\n-\t0x0\t00000001\t0000000a\tx\nT_SHAPE=16x10,T_RES=1440\t0x4\t2\tb\ty\nT_SHAPE=16x9\t0x4\t2\tc\ty\nT_NONE=1\t0x8\t3\td\n", err) == 2);
    EXPECT("values", m[0] == 0xa && m[1] == 0xb && m[2] == 3 && m[3] == 4);
    const char *bad[] = {"-\t0x0\t1\ta\n-\t0x4\t9\tb\n", "-\t0x0\t1\ta\nT_NONE=1\t0x4\t9\tb\n", "-\t0x0\t1\ta\n-\t0x10\t0\t1\n", "-\t0x0\t1\ta\n-\t0x2\t0\t1\n", "-\t0x0\t1\ta\n-\t0x0\t1\tb\n", "-\t0x0\t1\ta\nT_SHAPE\t0x4\t2\tb\n", "-\t0x0\t1\ta\ngarbage\n"};
    for (int i = 0; i < 7; i++) { EXPECT(bad[i], run(m, bad[i], err) == -1 && m[0] == 1 && m[1] == 2); }
    printf("== %d checks, %d failed ==\n", g_n, g_bad); return g_bad != 0;
}
