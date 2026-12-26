// The size of the 3D views follows the GPU's load, for builds with a render-scale stub (state page +0x10): full size while a frame's GPU time fits the shortest hold, one or two
// steps of a tenth less while it does not (DM_RENDER_SCALE_MIN, the smallest scale; off without it). A view that is a millisecond too heavy otherwise costs half the frame rate:
// Tears of the Kingdom over Lookout Landing at 2560x1440 on an M2 Pro takes 14.4 ms of GPU time and falls to 30 fps; at 0.9 it takes 12.7 and holds 60.
// Pure: no Metal, no clock; hle_nvn.c fstep_tick feeds it a frame's GPU time in units of the shortest hold and writes the scale. The thresholds are apart by more than one step is
// worth, and an increase that does not last makes the next one wait longer, so a view at the limit does not swing between two sizes
#pragma once
#include <math.h>

#define ASCALE_STEP 0.1f     // one step
#define ASCALE_HIGH 0.82     // smaller above this share of the shortest hold (the CPU's part of the frame and the present need the rest)
#define ASCALE_ROOM 0.77     // larger again only when the larger size would stay below this
#define ASCALE_POW 1.2       // GPU time grows as the scale to this power (measured: 0.9 → 1.0 takes 1.13 times as long, 0.8 → 0.9 1.09 times)
#define ASCALE_DOWN 15       // frames in a row above ASCALE_HIGH
#define ASCALE_SETTLE 20     // frames after a change that say nothing: GPU times arrive up to 8 frames late, and the first frames build targets
#define ASCALE_UP 120        // frames in a row with room; doubled, up to ASCALE_UP_MAX, each time an increase lasts less than ASCALE_KEPT
#define ASCALE_UP_MAX 1920
#define ASCALE_KEPT 600

typedef struct {
    float min, scale;        // the smallest scale (0 = off), the scale now
    double ema;              // mean GPU time of about the last 8 frames
    int settle, over, room;  // frames left to ignore, frames in a row too heavy / with room
    int up_wait, since_up;   // the wait before an increase; frames since the last one (0 = none)
    int eager, eager_n;      // a decrease that no probe has answered yet, and the frames since
    unsigned long long downs, ups;
} nvn_autoscale;

static inline void nvn_autoscale_init(nvn_autoscale *a, float min) { *a = (nvn_autoscale){.min = min, .scale = 1, .up_wait = ASCALE_UP}; }

// One frame: its GPU time as a share of the shortest hold (< 0: not known). Returns 1 when the scale changed
static inline int nvn_autoscale_next(nvn_autoscale *a, double gpu) {
    if (!(a->min > 0) || !(gpu >= 0)) return 0;
    if (a->since_up && a->since_up <= ASCALE_KEPT && ++a->since_up > ASCALE_KEPT) a->up_wait = ASCALE_UP;   // the increase lasted
    if (a->settle > 0) { a->settle--; a->ema = gpu; return 0; }
    a->ema += (gpu - a->ema) / 8;
    a->over = a->ema > ASCALE_HIGH ? a->over + 1 : 0;
    float to = a->scale;
    if (a->over >= ASCALE_DOWN && a->scale - ASCALE_STEP > a->min - 0.01f) {
        to = a->scale - ASCALE_STEP; a->downs++; a->eager = 1; a->eager_n = 0;
        if (a->since_up && a->since_up <= ASCALE_KEPT && a->up_wait < ASCALE_UP_MAX) a->up_wait *= 2;
        a->since_up = 0;
    } else if (a->scale < 0.99f) {
        float up = a->scale + ASCALE_STEP;
        a->room = a->ema * pow(up / a->scale, ASCALE_POW) < ASCALE_ROOM ? a->room + 1 : 0;
        if (a->room >= a->up_wait) { to = up > 0.99f ? 1 : up; a->ups++; a->since_up = 1; }
    }
    if (to == a->scale) return 0;
    a->scale = to; a->settle = ASCALE_SETTLE; a->over = a->room = 0;
    return 1;
}

// The views just became smaller, so what a longer hold cost before says nothing: one probe of the shortest hold at once (FSTEP_SLOW_FAST), once the smaller frames are the ones
// measured. longer: frames are held longer than the shortest hold; probed: the frame step started a probe with the last frame. Without it Tears of the Kingdom stayed at 30 fps
// for 8 s after a load's late frames, at a size that held 60
static inline int nvn_autoscale_probe(nvn_autoscale *a, int longer, int probed) {
    if (!a->eager) return 0;
    a->eager_n++;
    if (probed || (!longer && a->eager_n > 3 * ASCALE_SETTLE)) { a->eager = 0; return 0; }
    return longer && a->eager_n > ASCALE_SETTLE;
}
