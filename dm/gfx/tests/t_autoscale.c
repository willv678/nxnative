// Unit test of the render scale that follows the GPU's load (../nvn/nvn_autoscale.h). Pure: no Metal, no clock.
#include "../nvn/nvn_autoscale.h"
#include <stdio.h>

static int checks, failed;
#define CHECK(c, label) do { checks++; if (!(c)) { failed++; printf("FAIL: %s\n", label); } } while (0)

// n frames of a scene that takes `full` at full size; returns the changes
static int run(nvn_autoscale *a, double full, int n) {
    int c = 0;
    for (int i = 0; i < n; i++) c += nvn_autoscale_next(a, full * pow(a->scale, ASCALE_POW));
    return c;
}
static int is(const nvn_autoscale *a, double s) { return fabs(a->scale - s) < 0.001; }

int main(void) {
    nvn_autoscale a;
    nvn_autoscale_init(&a, 0); CHECK(!run(&a, 2, 1000) && is(&a, 1), "off without a smallest scale");
    nvn_autoscale_init(&a, 0.8f);
    CHECK(!run(&a, 0.78, 5000) && is(&a, 1), "a scene that fits keeps the full size");
    CHECK(!run(&a, 2, 5) && !run(&a, 0.5, 100), "a few heavy frames change nothing");
    CHECK(run(&a, 0.87, 100) == 1 && is(&a, 0.9), "a view a little too heavy: one step");
    CHECK(!run(&a, 0.87, 5000) && is(&a, 0.9), "and it stays there: the full size would not fit");
    CHECK(run(&a, 0.6, 100) == 0 && run(&a, 0.6, 100) == 1 && is(&a, 1), "a light view: full size after two seconds");
    CHECK(run(&a, 1.5, 1000) == 2 && is(&a, 0.8), "a view far too heavy: no smaller than the smallest");
    CHECK(run(&a, 0.6, 1000) == 2 && a.scale == 1, "both steps back, to exactly 1");
    // A scene whose time jumps back as soon as the size is raised: each wait is twice the last
    nvn_autoscale_init(&a, 0.9f); int ups = 0;
    for (int i = 0; i < 36000; i++) { nvn_autoscale_next(&a, a.scale < 0.95f ? 0.6 : 0.9); ups = (int)a.ups; }
    CHECK(ups >= 4 && ups <= 25, "increases that do not last get rarer"); CHECK(a.up_wait == ASCALE_UP_MAX, "up to the longest wait");
    CHECK(run(&a, 0.5, 6000) && a.scale == 1 && a.up_wait == ASCALE_UP, "one that lasts starts afresh");
    nvn_autoscale_init(&a, 0.8f); CHECK(!nvn_autoscale_next(&a, -1) && !nvn_autoscale_next(&a, NAN), "a time that is not known is ignored");
    nvn_autoscale_init(&a, 0.8f); CHECK(!nvn_autoscale_probe(&a, 1, 0), "no decrease: no probe");
    run(&a, 0.87, 60); CHECK(is(&a, 0.9) && !nvn_autoscale_probe(&a, 1, 0), "not before the smaller frames are measured");
    for (int i = 0; i < ASCALE_SETTLE; i++) nvn_autoscale_probe(&a, 1, 0);
    CHECK(nvn_autoscale_probe(&a, 1, 0), "then a probe"); CHECK(!nvn_autoscale_probe(&a, 1, 1) && !nvn_autoscale_probe(&a, 1, 0), "one only");
    printf("t_autoscale: %d checks, %d failed\n", checks, failed); return failed != 0;
}
