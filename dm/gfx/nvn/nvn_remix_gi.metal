// DM_HALF_RES_SSGI, the fragment side of the contract (docs/nxremix_hooks_proposal.md, Half-resolution bounce). Not compiled into the host: a fragment shader edited
// outside the chain takes this file in, declares
//     texture2d<float> nxr_half_gi [[texture(7)]]
// on its entry point and adds the bounce to its lit colour before tone mapping:
//     hdr += albedo * nxr_half_gi_read(nxr_half_gi, gl_FragCoord.xy);
// gl_FragCoord is the [[position]] input of a pass as large as the scene depth; for another size pass uv * the depth's size.
//
// The host's texture (dm/gfx/msl/nxr_gi.metal) is RGBA16Float at half the scene depth's size, rounded up: texel (i, j) belongs to depth texel (2i, 2j). RGB is the mean
// radiance the texel's rays gathered, in the units of the lit scene the host read times DM_HALF_RES_SSGI_TUNE's exposure, blurred over 3x3 texels without crossing depth
// edges and accumulated over frames; A is the frames accumulated (0 on the far plane, where RGB is 0). The mean over rays drawn with density cos / pi is the Lambert
// integral over pi, so albedo * RGB is what a surface of that albedo reflects of it: per channel never more than albedo * the brightest radiance a ray found.
// The read is one bilinear tap, so a pixel beside a depth edge takes a share of the other side's texels (the far plane's are 0).
// A 1x1 texture is the host's stand-in (the switch off, no lit scene found, or nothing computed for this pass yet): no bounce.
constexpr sampler nxr_gi_s(coord::normalized, address::clamp_to_edge, filter::linear, mip_filter::none);

static inline bool nxr_half_gi_has(texture2d<float> gi) { return gi.get_width() > 1; }

static inline float3 nxr_half_gi_read(texture2d<float> gi, float2 frag_xy)
{
    if (gi.get_width() <= 1) return float3(0.0);
    float2 hs = float2(gi.get_width(), gi.get_height());
    return max(gi.sample(nxr_gi_s, (frag_xy * 0.5 + 0.25) / hs, level(0)).xyz, float3(0.0));   // texel i's centre is the centre of depth texel 2i
}

