// DM_TARGET_SCALE=<factor>[:<least width>]: the host makes the game's screen-sized render targets larger than the game asked for (2 = twice as wide and as high), so a game whose own
// resolution is fixed is drawn sharper with no change to its code. The game keeps seeing its own sizes: only the Metal texture is larger, and what the game gives in texels of a scaled
// target (viewport, scissor, copy, clear and present rectangles) is scaled on the way to Metal. Texture coordinates are fractions of a texture and need nothing.
// What a shader itself counts in pixels (its position in the target, a fetch by texel, a texture's size) is in the larger target's pixels.
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "nvn_tex.h"

typedef struct { double k; uint32_t min_w; } nvn_tscale;

// "2", "1.5:640"; anything else, or a factor outside (1, 4], is off (1)
static inline nvn_tscale nvn_tscale_parse(const char *e) {
    nvn_tscale s = {1.0, 640}; double k; unsigned w; char extra;
    if (!e) return s;
    int n = sscanf(e, "%lf:%u%c", &k, &w, &extra);
    if (n == 1) { if (sscanf(e, "%lf%c", &k, &extra) != 1) return s; }
    else if (n != 2) return s;
    if (!(k > 1.0 && k <= 4.0)) return s;
    s.k = k; if (n == 2) s.min_w = w;
    return s;
}
// The factor a GPU texture is made at: a 2D one (or an array of one layer) of one level in the screen's shape (16:9 within 5 %, which takes sizes rounded to a block), from min_w wide.
// No flag tells a target from a picture (Super Mario Odyssey's depth targets have none), and a picture copied in is only drawn larger; a linear texture lies in the game's memory row by
// row and stays as it is
static inline double nvn_tscale_of(nvn_tscale s, const nvn_texdesc *d) {
    enum { LINEAR = 0x10, SPARSE = 0x20, LINEAR_RT = 0x40 };
    if (s.k == 1.0 || (d->target != 1 && d->target != 4) || d->levels > 1 || d->depth > 1 || d->samples > 1 || (d->flags & (LINEAR | SPARSE | LINEAR_RT))) return 1.0;
    if (d->width < s.min_w || !d->height || fabs((double)d->width / d->height / (16.0 / 9.0) - 1.0) > 0.05) return 1.0;
    return s.k;
}
static inline uint32_t nvn_tscale_len(uint32_t n, double k) { return (uint32_t)lround(n * k); }
// A rectangle [at, at + len) in the game's texels, in the scaled target's: neighbouring rectangles stay neighbours
static inline void nvn_tscale_span(int32_t *at, int32_t *len, double k) {
    double a = floor(*at * k + 0.5), b = floor(((double)*at + *len) * k + 0.5);
    if (b > INT32_MAX) b = INT32_MAX;
    *at = (int32_t)a; *len = (int32_t)(b - a);
}
