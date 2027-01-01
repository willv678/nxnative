// DM_SHELL_GRASS: what the host and a fragment shader agree on (nvn_remix.inc "Shell grass"; the fragment side is nvn_remix_grass.metal), in plain C so that
// dm/gfx/tests/t_remix_grass.m draws with the same constants and the same moves as the host.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#define NXR_BUF_GRASS 27           // the fragment argument table's buffer index of the constants: translated shaders read buffer 0 there, the host's own words are 28 to 30 (dmsh_abi.h)
#define NXR_GRASS_MAX_LAYERS 32
// One draw's constants: struct nxr_grass_params of nvn_remix_grass.metal, field for field
// tex: bit r is set when the 2D texture in the fragment stage's texture register r is one grass.tsv names (registers 0 to 31), so a shader can tell whether its albedo is the grass
typedef struct { uint32_t mode; float shift_hi, shift_lo, up_y, height, density, reach, frame, wind, ao, layer; uint32_t tex; } nxr_grass_params;
_Static_assert(sizeof(nxr_grass_params) == 48, "nxr_grass_params is 48 bytes in nvn_remix_grass.metal");
// How far up the screen each shell is moved, in pixels: shift[1..n], with shift[0] = 0 for the draw itself; n is returned. Whole pixels, so a shell rasterizes the samples the
// draw did; each at least one more than the one before; closer together near the root, where a blade is widest; none past reach_px, so a small target has fewer than `layers`
static inline int nxr_grass_shifts(int layers, float reach_px, int shift[NXR_GRASS_MAX_LAYERS + 1]) {
    int n = 0; shift[0] = 0;
    if (layers > NXR_GRASS_MAX_LAYERS) layers = NXR_GRASS_MAX_LAYERS;
    for (int j = 1; j <= layers; j++) {
        int s = (int)lroundf(reach_px * powf((float)j / (float)layers, 1.35f)); if (s <= shift[n]) s = shift[n] + 1;
        if ((float)s > reach_px + 0.5f) break;
        shift[++n] = s;
    }
    return n;
}
// A shell's slope-scaled depth bias, in pixels of slope (Metal adds slopeScale * max(|dz/dx|, |dz/dy|) to a fragment's depth; negate it for a GREATER compare). A shell moved
// s pixels up the screen carries the depth of the surface point s pixels below. On the ground under an upright camera depth changes along the target's y only, so a bias of
// s pixels of slope gives the shell the depth the surface itself has (or, past its edge, would have) at the pixel the shell covers: it is then seen exactly where its ground
// would be, and whatever hides the ground there hides it (a floor laid over the lawn, a wall the lawn runs under). `stand` of the move is left out of the bias: each shell
// lies that much in front of the ground, a later shell (a root nearer the eye) in front of an earlier one. stand 1: no bias, the root's depth
static inline float nxr_grass_slope(int shift_px, float stand) {
    if (stand < 0) stand = 0; if (stand > 1) stand = 1;
    return (float)shift_px * (1.0f - stand);
}

// ---------- DM_SHELL_GRASS_CULL: fewer shells for a draw that is far away ----------
// A fragment module that fades its blades with distance (nx-remix's foliage_v2.metal: shorter from 12 m, none from 25 m, by 1 / gl_FragCoord.w) discards every fragment
// of a far draw's upper shells, and of all its shells past the far distance, after the host has rasterized them. The host skips those shells instead, by the nearest view
// depth any point of the draw can have (zmin: the least clip w over the box around its vertices, nxr_grass_box_w), with the rule the module itself applies to a
// fragment, grass.tsv's `lod <near> <far> [<keep> [<slope>]]`:
//   - at a view depth of `far` or more no blade is drawn: a draw whose zmin is there gets no shells;
//   - nearer, a shell whose lower move (shift_lo) is at least reach * (keep + slope * nk) pixels holds no blade, nk = 1 - smoothstep(near, far, depth). nk only falls
//     with depth, so a shell that is empty at zmin is empty at every fragment of the draw. keep 1, slope 0 (the default) is no such rule: every shell up to `far`.
// So what is skipped is what the module would have discarded, provided the row says what the module does: foliage_v2.metal's `shift_lo >= len * (tall + 0.15)` with
// len <= reach and tall <= 0.40 + 0.60 * nk is `lod 1200 2500 0.55 0.60` in centimetres. A draw near the camera keeps every shell; one the host cannot measure does too.
// The shells kept are the first ones, with the constants they had: only the count changes.
typedef struct { float near, far, keep, slope; } nxr_grass_lod;   // far <= 0: no rule
static inline float nxr_grass_smooth(float a, float b, float x) { float t = (x - a) / (b - a); t = t < 0 ? 0 : t > 1 ? 1 : t; return t * t * (3 - 2 * t); }
// How many of a draw's n shells are drawn (the first that many). shift: nxr_grass_shifts' moves ([0] is 0, shell j's lower move is shift[j - 1]); reach_px: the reach in
// pixels as the constants have it; zmin: the draw's nearest view depth, NaN when it is not known. Rounded towards more shells
static inline int nxr_grass_keep(int n, const int *shift, float reach_px, double zmin, const nxr_grass_lod *l) {
    if (!(l->far > 0) || !(zmin == zmin)) return n;
    if (zmin >= (double)l->far * 1.0001) return 0;
    float near = l->near < l->far - 1e-3f ? l->near : l->far - 1e-3f;
    float nk = 1.0f - nxr_grass_smooth(near, l->far, (float)zmin), lim = reach_px * (l->keep + l->slope * nk) * 1.0001f + 1e-3f;
    int k = 0; while (k < n && (float)shift[k] < lim) k++;
    return k;
}
// The least clip w a point of the box lo..hi can have under w2p (64 bytes, column-major, clip = M * float4(world, 1): the camera table's mW2P) after l2w (48 bytes, three
// rows of a 3x4; NULL: the box is in world space). w is linear in the point, so the least is at the corner each axis' sign picks. NaN for values that are not finite
static inline double nxr_grass_box_w(const float w2p[16], const float *l2w, const float lo[3], const float hi[3]) {
    double r[4] = {(double)w2p[3], (double)w2p[7], (double)w2p[11], (double)w2p[15]}, c[4] = {r[0], r[1], r[2], r[3]};
    if (l2w) { for (int k = 0; k < 4; k++) c[k] = r[0] * (double)l2w[k] + r[1] * (double)l2w[4 + k] + r[2] * (double)l2w[8 + k]; c[3] += r[3]; }
    double w = c[3]; for (int a = 0; a < 3; a++) w += c[a] * (double)(c[a] >= 0 ? lo[a] : hi[a]);
    return isfinite(w) ? w : (double)NAN;
}
static inline float nxr_grass_half(uint16_t h) {   // an IEEE 16-bit float
    uint32_t e = (h >> 10) & 31, m = h & 1023; float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m | 1024), (int)e - 25);
    return h & 0x8000 ? -v : v;
}
// A vertex stream's positions: `base` is the first vertex's position, `avail` the bytes from there to the end of the bound range, three floats (f16: 16-bit ones) a vertex
typedef struct { const uint8_t *base; uint64_t avail; uint32_t stride; int f16; } nxr_grass_vsrc;
static inline int nxr_grass_pos(const nxr_grass_vsrc *v, int64_t i, float p[3]) {   // 0, or -1 for a vertex outside the range or a position that is not finite
    uint64_t n = v->f16 ? 6 : 12; if (i < 0 || (uint64_t)i * v->stride + n > v->avail) return -1;
    const uint8_t *q = v->base + (uint64_t)i * v->stride;
    if (v->f16) { uint16_t h[3]; memcpy(h, q, 6); for (int k = 0; k < 3; k++) p[k] = nxr_grass_half(h[k]); } else memcpy(p, q, 12);
    return isfinite(p[0]) && isfinite(p[1]) && isfinite(p[2]) ? 0 : -1;
}
static inline int64_t nxr_grass_index(const void *idx, int isz, uint32_t k) {   // index k; -1 for the restart value
    if (isz == 1) { uint8_t x = ((const uint8_t *)idx)[k]; return x == 0xff ? -1 : x; }
    if (isz == 2) { uint16_t x; memcpy(&x, (const uint8_t *)idx + 2 * (size_t)k, 2); return x == 0xffff ? -1 : x; }
    uint32_t x; memcpy(&x, (const uint8_t *)idx + 4 * (size_t)k, 4); return x == 0xffffffffu ? -1 : (int64_t)x;
}
// The box around the vertices a draw reads: `count` indices of isz bytes at idx, each plus `first` (the base vertex), or with idx NULL the vertices first .. first + count - 1.
// *vlo, *vhi: the lowest and highest vertex read. 0, or -1 with no box (no vertex, one outside the stream, a position that is not finite)
static inline int nxr_grass_bounds(const nxr_grass_vsrc *v, const void *idx, int isz, uint32_t count, int64_t first, float lo[3], float hi[3], int64_t *vlo, int64_t *vhi) {
    int any = 0; float p[3];
    for (uint32_t k = 0; k < count; k++) {
        int64_t i = first + (idx ? nxr_grass_index(idx, isz, k) : (int64_t)k); if (idx && i < first) continue;
        if (nxr_grass_pos(v, i, p)) return -1;
        if (!any) { memcpy(lo, p, 12); memcpy(hi, p, 12); *vlo = *vhi = i; any = 1; continue; }
        for (int a = 0; a < 3; a++) { if (p[a] < lo[a]) lo[a] = p[a]; if (p[a] > hi[a]) hi[a] = p[a]; }
        if (i < *vlo) *vlo = i; if (i > *vhi) *vhi = i;
    }
    return any ? 0 : -1;
}
