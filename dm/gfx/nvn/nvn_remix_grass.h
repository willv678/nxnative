// DM_SHELL_GRASS: what the host and a fragment shader agree on (nvn_remix.inc "Shell grass"; the fragment side is nvn_remix_grass.metal), in plain C so that
// dm/gfx/tests/t_remix_grass.m draws with the same constants and the same moves as the host.
#pragma once
#include <math.h>
#include <stdint.h>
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
