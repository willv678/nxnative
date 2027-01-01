// DM_HALF_RES_AO, the fragment side of the contract (docs/nxremix_hooks_proposal.md, Half-resolution ambient occlusion). Not compiled into the host: a fragment shader edited
// outside the chain takes this file in, declares
//     depth2d<float> nxr_scene_depth [[texture(1)]], texture2d<float> nxr_half_ao [[texture(5)]]
// on its entry point and calls
//     float vis = nxr_half_ao_read(nxr_half_ao, nxr_scene_depth, gl_FragCoord.xy);     // 1 open, 0 closed
// in place of its own occlusion taps. gl_FragCoord is the [[position]] input of a pass as large as the scene depth; for another size pass uv * the depth's size.
//
// The host's texture (dm/gfx/msl/nxr_ao.metal) is RG16Float at half the scene depth's size, rounded up: texel (i, j) belongs to depth texel (2i, 2j), R is the blurred
// visibility and G that texel's key, k = d of a reversed depth buffer (1 near, 0 far; the default) or 1 - d of a forward one (define NXR_AO_FORWARD_Z, with
// DM_HALF_RES_AO_TUNE's forward=1). View distance is 1 / k up to a constant, so |k / k_i - 1| is how far, as a fraction of the pixel's distance, texel i lies from it.
// The read is two gathers: the four texels around the pixel, weighted bilinearly and by that fraction, none past 1 / NXR_AO_SHARP of it. A pixel on the near side of a
// depth edge therefore takes nothing from the far side's texels. Where no texel of the four is close in depth (a thin object between them) the closest one is used.
// A 1x1 texture is the host's stand-in (the switch off, or no occlusion computed for this pass yet): visibility 1, or the shader's own occlusion if it keeps one
// (nxr_half_ao_has).
#ifndef NXR_AO_SHARP
#define NXR_AO_SHARP 33.0   // 1 / the depth difference, as a fraction of the pixel's distance, at which a texel stops counting (DM_HALF_RES_AO_TUNE's sharp, the blur's)
#endif
constexpr sampler nxr_ao_s(coord::normalized, address::clamp_to_edge, filter::nearest, mip_filter::none);

static inline bool nxr_half_ao_has(texture2d<float> ao) { return ao.get_width() > 1; }

static inline float nxr_half_ao_read(texture2d<float> ao, depth2d<float> depth, float2 frag_xy)
{
    if (ao.get_width() <= 1) return 1.0;
    float2 hs = float2(ao.get_width(), ao.get_height());
    uint2 fs = uint2(depth.get_width(), depth.get_height());
    uint2 px = min(uint2(frag_xy), fs - 1u);
    float d = depth.read(px, 0);
#ifdef NXR_AO_FORWARD_Z
    float k = 1.0 - d;
#else
    float k = d;
#endif
    if (k <= 0.0) return 1.0;                                    // the far plane
    float2 step = ceil(float2(fs) / hs);                         // depth texels per texel: 2
    float2 f = float2(px) / step, i0 = floor(f), fr = f - i0;    // texel i0 is the pixel's own block; i0 + 1 the next
    float2 uv = (i0 + 1.0) / hs;
    float4 v = ao.gather(nxr_ao_s, uv, int2(0), component::x), kk = ao.gather(nxr_ao_s, uv, int2(0), component::y);   // (0,1) (1,1) (1,0) (0,0)
    float4 bil = float4((1.0 - fr.x) * fr.y, fr.x * fr.y, fr.x * (1.0 - fr.y), (1.0 - fr.x) * (1.0 - fr.y));
    float4 rel = abs(k / max(kk, float4(1e-12)) - 1.0);
    rel = select(rel, float4(1e9), kk <= float4(0.0));           // a sky texel is at no distance from anything
    float4 w = bil * saturate(1.0 - rel * NXR_AO_SHARP);
    float ws = w.x + w.y + w.z + w.w;
    if (ws > 1e-4) return dot(v, w) / ws;
    float best = min(min(rel.x, rel.y), min(rel.z, rel.w));     // nothing close: the texel nearest in depth, whatever its place
    if (best >= 1e9) return 1.0;
    return rel.x == best ? v.x : rel.y == best ? v.y : rel.z == best ? v.z : v.w;
}
