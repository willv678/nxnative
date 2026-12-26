// Texture copies drawn as a render pass: colour, depth and stencil (nvn_mtl.m copy_t2t_draw)
#include <metal_stdlib>
using namespace metal;
struct V { float4 p [[position]]; };
vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
// p[0] = source origin (texels) + source texels per destination texel, p[1] = destination origin + source level size, p[2] = the lowest and highest source coordinates
// sampled (COPY_T2T_EDGE: the source region's first and last texel centres, so a band of the destination past the region repeats its last column and row; else unbounded)
fragment float4 fs(V in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float4 *p [[buffer(0)]]) {
  float2 st = clamp(p[0].xy + (in.p.xy - p[1].xy) * p[0].zw, p[2].xy, p[2].zw); return t.sample(s, st / p[1].zw, level(0)); }
// DLSS's alpha-only pass: p[2] bounds the input content's texel centers. Clamp before sampling so padding around a dynamic or offset input never contributes alpha.
fragment float4 fsa(V in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float4 *p [[buffer(0)]]) {
  float2 st = p[0].xy + (in.p.xy - p[1].xy) * p[0].zw; st = clamp(st, p[2].xy, p[2].zw); return float4(0, 0, 0, t.sample(s, st / p[1].zw, level(0)).a); }
// fs with each colour channel squared, keeping its sign: c * |c| (COPY_T2T_SQUARE: an upscaler's square-rooted input into linear colour, up_mfx_encode)
fragment float4 fsq(V in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float4 *p [[buffer(0)]]) {
  float2 st = clamp(p[0].xy + (in.p.xy - p[1].xy) * p[0].zw, p[2].xy, p[2].zw); float4 c = t.sample(s, st / p[1].zw, level(0)); return float4(c.rgb * abs(c.rgb), c.a); }
// Robust contrast-adaptive sharpening, after AMD FidelityFX FSR 1's RCAS (MIT licence): each texel against its four neighbours, by at most what keeps every channel within
// 0 to 1, so edges get no halo. p.xy = the destination's corner, p.z = strength (DM_DLSS_SHARPEN), p.w = livelier colours after it (DM_DLSS_VIBRANCE)
// Livelier colours, on display values: each pixel moves away from its own grey, most where its colour is dull and hardly where it is strong already (none clips), at a third for skin hues.
// Its brightness stays, so texture detail does. A soft curve around the middle keeps the richer colours from looking flat
static float3 vibrance(float3 c, float v) {
  float g = dot(c, float3(0.2126f, 0.7152f, 0.0722f)), hi = max(c.r, max(c.g, c.b)), lo = min(c.r, min(c.g, c.b)), sat = (hi - lo) / max(hi, 1e-4f);
  float skin = smoothstep(0.0f, 0.06f, c.r - c.g) * smoothstep(0.0f, 0.06f, c.g - c.b) * smoothstep(0.35f, 0.6f, hi);
  float k = 1.1f * v * (1 - sat) * smoothstep(0.02f, 0.12f, sat) * (1 - 0.67f * skin);
  k = min(k, min(hi > g ? (1 - g) / max(hi - g, 1e-4f) : 9.0f, g / max(g - lo, 1e-4f)) - 1);
  c = g + (c - g) * (1 + max(k, 0.0f)); return mix(c, c * c * (3 - 2 * c), 0.08f * v); }
fragment float4 fs_rcas(V in [[stage_in]], texture2d<float> t [[texture(0)]], constant float4 &p [[buffer(0)]]) {
  int2 q = int2(in.p.xy - p.xy), m = int2(t.get_width(), t.get_height()) - 1;
  float3 e = t.read(uint2(q)).rgb, b = t.read(uint2(q.x, max(q.y - 1, 0))).rgb, d = t.read(uint2(max(q.x - 1, 0), q.y)).rgb, f = t.read(uint2(min(q.x + 1, m.x), q.y)).rgb, h = t.read(uint2(q.x, min(q.y + 1, m.y))).rgb;
  float3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h)), l = max(-min(lo, e) / max(4 * hi, 1e-5f), (1 - max(hi, e)) / min(4 * lo - 4, -1e-5f));
  float w = clamp(max(l.r, max(l.g, l.b)), -0.1875f, 0.0f) * p.z; float3 c = ((b + d + f + h) * w + e) / (4 * w + 1); return float4(p.w > 0 ? vibrance(saturate(c), p.w) : c, 1); }
struct D { float d [[depth(any)]]; };
fragment D fsd(V in [[stage_in]], depth2d<float> t [[texture(0)]], sampler s [[sampler(0)]], constant float4 *p [[buffer(0)]]) {
  float2 st = p[0].xy + (in.p.xy - p[1].xy) * p[0].zw; D o; o.d = t.read(uint2(st)); return o; }
struct DS { float d [[depth(any)]]; uint s [[stencil]]; };
fragment DS fsds(V in [[stage_in]], depth2d<float> t [[texture(0)]], texture2d<uint> ts [[texture(1)]], constant float4 *p [[buffer(0)]]) {
  float2 st = p[0].xy + (in.p.xy - p[1].xy) * p[0].zw; DS o; o.d = t.read(uint2(st)); o.s = ts.read(uint2(st)).r; return o; }
