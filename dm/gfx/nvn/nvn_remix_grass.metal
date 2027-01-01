// DM_SHELL_GRASS, the fragment side (the host side: nvn_remix.inc, "Shell grass"; docs/nxremix_hooks_proposal.md). The host does not compile this file. It is the text a
// fragment shader edited outside this repository takes in, so that the draws the host repeats as shells come out as blades of grass; dm/gfx/tests/t_remix_grass.metal
// compiles it (make -C dm/gfx/tests check_t_remix_grass).
//
// The edit to a G-buffer material shader, three lines:
//   - on each fragment entry point:   constant nxr_grass_params& nxr_grass_c [[buffer(27)]]
//   - where the albedo's uv is known, before anything costly and outside any branch:
//         bool nxr_kill; float nxr_g = nxr_grass(nxr_grass_c, uv, float(tex.get_width()) / float(tex.get_height()), gl_FragCoord, nxr_grass_weight(nxr_grass_c, reg), nxr_kill);
//         if (nxr_kill) discard_fragment();
//   - on the albedo the shader writes:   albedo.rgb *= nxr_g;
// uv is the one the game samples its albedo with, before any parallax moves it. gl_FragCoord is the [[position]] input (w = 1 / clip w).
// reg is the NVN texture register of that albedo (the translator names its argument-buffer member fp_t_tcb_<8 + 2 * reg, in hex>): the draw binds a tagged texture
// somewhere among its 2D textures, and only where it is the one this albedo is read from is the surface grass. weight (0..1) is how much of the surface is: a shader
// that blends its albedo with other layers multiplies its blend weight in. Blades thin out as it falls and none is left at 0; the ground is darkened in proportion.
//
// The shader must run only on a host started with at least one of the hook switches (DM_EXPOSE_SCENE_DEPTH, DM_TEX_DUMP_DIR, DM_TEX_OVERRIDE_DIR): such a host keeps
// constants of mode 0 in buffer 27 for every draw that gets no shells, and the shader then computes what it did before. Without one, buffer 27 is not bound.
//
// What a shell is: the host draws the same triangles again, s = shift_hi whole pixels further up the screen, s growing from shell to shell. Such a fragment has the uv,
// depth and derivatives of the surface point s pixels below it: the root of a blade that passes through this pixel if the blade is long enough on screen. How long a blade
// is on screen is measured here, from derivatives alone (the G-buffer shaders have no eye vector and no known projection):
//   - J = d(uv)/d(pixel) has two singular values. A surface seen at an angle has its texture squeezed along the tilt direction, so the small one, s_min, is the
//     texture's true scale (uv per pixel) and s_min / s_max = cos(view angle).
//   - A blade of length `height` (in uv, that is in texture widths) standing on the surface is height / s_min pixels long, seen side on, and sin(view angle) of that
//     at the angle it is seen at. It points along the squeezed direction; a shell moves along the target's y only, so the surface must be tilted about the screen's
//     horizontal (the ground under an upright camera) and the length counts by that direction's y part.
//   - The surface must face up the screen: 1 / depth (gl_FragCoord.w) grows down the screen. A ceiling, or a wall seen side on, gets no blades.
// This assumes square texels on the surface (the texture's aspect ratio is corrected for) and a perspective camera, as the parallax module of the same shaders does.
// The fragment is then at height h = s / (that length) of its blade, 0 at the root and 1 at the tip, and is kept if the blade of its cell reaches that high and is that
// wide there. Shells are several pixels apart near the camera, so each fragment also tries up to NXR_GRASS_SUBSTEPS smaller moves between this shell's and the one
// before (shift_lo), with the root's uv carried along the uv's own y derivative: the blades come out continuous with about a quarter of the draws.
#ifndef NXR_GRASS_SUBSTEPS
#define NXR_GRASS_SUBSTEPS 4          // moves tried between two shells (1..8)
#endif
#ifndef NXR_GRASS_MIN_PX
#define NXR_GRASS_MIN_PX 1.0          // blades shorter than this on screen are not drawn: far grass is the game's own
#endif
#ifndef NXR_GRASS_CELL_PX
#define NXR_GRASS_CELL_PX 1.5         // a blade cell is never smaller than this on screen: the cells double in size with distance instead of turning into noise
#endif
#ifndef NXR_GRASS_RADIUS
#define NXR_GRASS_RADIUS 0.45         // a blade's half width at the root, in cells
#endif
#ifndef NXR_GRASS_WIND_SPEED
#define NXR_GRASS_WIND_SPEED 0.06     // radians of sway per presented frame
#endif

// The host's constants for one draw (nvn_remix_grass.h nxr_grass_params: the same 48 bytes)
struct nxr_grass_params
{
    uint mode;        // 0: not a grass draw. 1: a grass draw's own ground. 2: one of its shells
    float shift_hi;   // a shell: how many pixels up the screen it was moved
    float shift_lo;   // a shell: the same of the shell before it (0 for the first)
    float up_y;       // the screen's up along the target's y: -1 towards row 0, 1 away from it
    float height;     // a blade's length in uv (texture widths)
    float density;    // blade cells across one texture width
    float reach;      // the last shell's move in pixels: the longest a blade is drawn on screen
    float frame;      // the present counter (wraps at 2^20)
    float wind;       // sway of the tip, as a fraction of the blade's length
    float ao;         // how much darker the root is than the tip
    float layer;      // a shell: its number / the number of shells
    uint tex;         // bit r: the 2D texture in the fragment stage's texture register r is one grass.tsv names (registers 0 to 31)
};

// A cell -> three values in 0..1023 / 1023. Integer arithmetic only: the same blades on every GPU and in every frame
static inline float3 nxr_grass_hash(float2 cell)
{
    uint2 q = uint2(int2(cell));
    uint h = (q.x * 0x9E3779B1u) ^ (q.y * 0x85EBCA77u + 0xC2B2AE3Du);
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
    return float3(float(h & 0x3FFu), float((h >> 10) & 0x3FFu), float((h >> 20) & 0x3FFu)) * (1.0 / 1023.0);
}

// 1 when the texture in register reg is a tagged one, else 0: the weight of a shader whose albedo is that texture alone
static inline float nxr_grass_weight(constant nxr_grass_params& g, uint reg)
{
    return reg < 32u && (g.tex >> reg & 1u) != 0u ? 1.0 : 0.0;
}

// The factor for the albedo. kill: the fragment is a shell's and no blade is here; the caller discards it.
// Call it outside any branch: it takes derivatives. aspect: the albedo texture's width / height. weight: how much of the surface is grass here, 0..1
static inline float nxr_grass(constant nxr_grass_params& g, float2 uv, float aspect, float4 frag, float weight, thread bool& kill)
{
    kill = false;
    float2 gx = dfdx(uv), gy = dfdy(uv);
    float wy = dfdy(frag.w);
    if (g.mode == 0u) return 1.0;
    weight = clamp(weight, 0.0, 1.0);
    if (!(weight > 0.0)) { kill = g.mode != 1u; return 1.0; }   // no grass here: the draw's own surface as it was, and nothing of its shells

    // The blade's length on screen along the target's y, in pixels; 0 where the surface gets no blades
    float2 ax = float2(gx.x * aspect, gx.y), ay = float2(gy.x * aspect, gy.y);   // texture widths in both directions
    float E = dot(ax, ax), G = dot(ay, ay), F = dot(ax, ay);
    float ht = 0.5 * (E + G), det = ax.x * ay.y - ay.x * ax.y;
    float disc = sqrt(max(ht * ht - det * det, 0.0));
    float s2max = ht + disc, s2min = max(ht - disc, 0.0);   // the squares of J's singular values
    float len = 0.0;
    if (s2min > 1e-20 && wy * g.up_y < 0.0)
    {
        float2 v = E > G ? float2(s2max - G, F) : float2(F, s2max - E);   // the squeezed direction on screen: the eigenvector of J^T J for s2max
        float vl = length(v);
        if (vl > 1e-20)
        {
            float vy = abs(v.y) / vl;
            float sin_view = sqrt(max(1.0 - s2min / s2max, 0.0));
            len = g.height / sqrt(s2min) * sin_view * vy * smoothstep(0.5, 0.8, vy);
        }
    }
    len = min(len, g.reach);
    if (g.mode == 1u) return 1.0 - g.ao * weight * clamp((len - float(NXR_GRASS_MIN_PX)) * 0.5, 0.0, 1.0);   // the ground under the blades: as dark as their roots, fading in with them
    if (!(len >= float(NXR_GRASS_MIN_PX))) { kill = true; return 1.0; }

    float cell_px = 1.0 / (g.density * sqrt(s2max));   // a cell's smaller extent on screen
    float dens = g.density * exp2(-clamp(ceil(log2(float(NXR_GRASS_CELL_PX) / cell_px)), 0.0, 8.0));
    float gap = g.shift_hi - g.shift_lo;
    int n = clamp(int(gap), 1, int(NXR_GRASS_SUBSTEPS));
    float2 up_uv = gy * g.up_y;   // the uv one pixel up the screen, less this one's
    float phase = g.frame * float(NXR_GRASS_WIND_SPEED);
    for (int k = 0; k < n; k++)   // the largest move first: its root is the nearest to the eye
    {
        float d = gap * float(k) / float(n);
        float h = (g.shift_hi - d) / len;
        if (h >= 1.0) continue;
        float2 r = uv + up_uv * d;   // this blade's root is d pixels above the shell's
        float2 q = float2(r.x * aspect, r.y);
        float2 sway = float2(sin(phase + q.x * 9.0 + q.y * 4.0), cos(phase * 0.83 + q.y * 7.0 - q.x * 3.0)) * (g.wind * g.height * h * h);
        q = (q + sway) * dens;
        q = float2(0.8572 * q.x - 0.5150 * q.y, 0.5150 * q.x + 0.8572 * q.y);   // the cells turned 31 degrees: their rows line up with neither the texture's nor, mostly, the screen's
        float2 cell = floor(q);
        float3 rnd = nxr_grass_hash(cell);
        float2 f = q - cell - 0.5 - (rnd.xy - 0.5) * 0.5;
        if (weight < 1.0 && weight <= 0.02 + 0.96 * fract(rnd.x * 5.0 + rnd.z * 3.0)) continue;   // a blade's cell has its own threshold: fewer blades where less of the surface is grass
        float t = h / (0.4 + 0.6 * rnd.z);   // this blade's own length: 0.4 to 1 of the full one
        if (t >= 1.0) continue;
        float rad = float(NXR_GRASS_RADIUS) * (1.0 - 0.9 * t);
        if (dot(f, f) < rad * rad) return mix(1.0 - g.ao * weight, 1.0, t) * (0.9 + 0.2 * rnd.x);
    }
    kill = true;
    return 1.0;
}
