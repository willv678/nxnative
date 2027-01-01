// DM_HALF_RES_SSGI (nvn_remix.inc nxr_gi_run, nvn_remix_gi.h): one bounce of indirect light gathered on screen, at half the scene depth's size, for a shader edited outside
// the chain to add with one bilinear tap of fragment texture slot 7 (nvn_remix_gi.metal). Two dispatches over the half-size grid, after DM_HALF_RES_AO's (whose key target
// the first reads: R32Float, the depth key of depth texel (2i, 2j), 0 on the far plane):
//   nxr_gi_trace     key, the lit scene, the G-buffer normal -> dst (RGBA16Float): RGB the mean radiance `rays` rays found, A the key (0 on the far plane); and the
//                    key again -> kdst (R16Float), which is kept for the next frame. G at buffer 0
//   nxr_gi_temporal  that, last frame's key and last frame's accumulated result -> out (RGB accumulated, A frames accumulated). T at buffer 0. This
//                    frame's rays go in blurred over their 3x3 without crossing depth edges, so the history holds a blurred signal and is never blurred again itself
// With `checker` the rays are marched for half the texels a frame, those with (x + y + phase) even, the other half the next frame: a texel with rays takes itself and its
// four diagonal neighbours, a texel without takes the four beside it, which all have. Each then holds four or five texels' rays a frame for the cost of half of them
// The gather is nx-remix's ssgi_bounce.metal moved to a kernel: for each ray a direction drawn with density cos / pi about the surface normal, marched in view space over
// the key; where it first goes behind the scene, the scene point there is what the ray sees if it lies within a narrow cone about the ray, and its lit colour arrives. A
// ray that leaves the picture, ends, or goes behind a point outside the cone brings nothing, and a miss counts as 0 in the mean. With that density the mean is the Lambert
// integral over pi, so a reader that adds albedo * RGB adds what a Lambert surface of that albedo reflects of what was gathered: per channel never more than
// albedo * the largest radiance a ray found, every other factor being in 0..1.
// View space is nxr_ao.metal's: x right, y down, z forward, distance 1 / (key + zoff) up to a constant, so only tan(fov / 2) is needed and the reach is a fraction of the
// pixel's own distance.
#include <metal_stdlib>
using namespace metal;
constexpr sampler nxr_gi_lin(coord::normalized, address::clamp_to_edge, filter::linear, mip_filter::none);
constexpr sampler nxr_gi_pt(coord::normalized, address::clamp_to_edge, filter::nearest, mip_filter::none);

struct G { texture2d<float> key; texture2d<float> scene; texture2d<float> gbuf; texture2d<float, access::write> dst; texture2d<float, access::write> kdst; ulong pad2;
           float4 wv[3];
           uint w, h, fw, fh; float tan_fov, reach, cone, bias; float src_lo, src_hi, lclamp, exposure; uint rays, steps, normal, has_view; float noise, edge, zoff, kmin; uint checker, phase, pad0, pad1; };

static inline float nxr_gi_luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
static inline float nxr_gi_ign(float2 p) { return fract(52.9829189 * fract(dot(p, float2(0.06711056, 0.00583715)))); }
static inline float3 nxr_gi_p(float2 uv, float k, float zoff, float2 t) { float z = 1.0 / max(k + zoff, 1e-6); return float3((uv * 2.0 - 1.0) * t * z, z); }
// The half-size texel a uv lies in (its depth texel's block), and that texel's own uv (the centre of depth texel (2i, 2j))
static inline uint2 nxr_gi_texel(float2 uv, float2 hsz, uint2 hi) { return min(uint2(clamp(uv, 0.0, 1.0) * hsz), hi); }   // hsz: depth texels across / depth texels a texel
static inline float2 nxr_gi_tuv(uint2 c, float2 tsc, float2 tof) { return float2(c) * tsc + tof; }
// A G-buffer world normal: normal 1 octahedral in xy (Fire Emblem: Three Houses), 2 xyz * 2 - 1
static inline float3 nxr_gi_nw(float4 e, uint enc) {
  if (enc == 2u) return normalize(e.xyz * 2.0 - 1.0);
  float2 f = e.xy * 2.0 - 1.0; float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
  if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * select(float2(-1.0), float2(1.0), n.xy >= 0.0);
  return normalize(n); }
static inline float3 nxr_gi_to_view(constant G &a, float3 nw) { return float3(dot(a.wv[0].xyz, nw), -dot(a.wv[1].xyz, nw), -dot(a.wv[2].xyz, nw)); }   // the block's rows: x right, y up, z towards the viewer
// A direction with density cos / pi about n. u1: the azimuth, u2: sin^2 of the angle from n
static inline float3 nxr_gi_dir(float3 n, float u1, float u2) {
  float3 ax = abs(n.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), t = normalize(cross(ax, n)), b = cross(n, t);
  float phi = 6.2831853 * u1, s = sqrt(u2);
  return t * (cos(phi) * s) + b * (sin(phi) * s) + n * sqrt(1.0 - u2); }

// With `checker` the grid is half as wide (nvn_remix_gi.h nxr_gi_grid_w): thread (x, y) marches the rays of texel (2x + ((y + phase) & 1), y) and writes the key alone
// for the texel beside it, so every thread of a group has rays to march
kernel void nxr_gi_trace(constant G &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (a.checker != 0u) {
    if (g.y >= a.h) return;
    uint x = g.x * 2u + ((g.y + a.phase) & 1u), xo = x ^ 1u;
    if (xo < a.w) { float ko = max(a.key.read(uint2(xo, g.y), 0).x, 0.0); a.dst.write(float4(0, 0, 0, ko), uint2(xo, g.y)); a.kdst.write(float4(ko), uint2(xo, g.y)); }
    g.x = x; }
  if (g.x >= a.w || g.y >= a.h) return;
  float k = a.key.read(g, 0).x;
  if (!(k > 0.0)) { a.dst.write(float4(0.0), g); a.kdst.write(float4(0.0), g); return; }   // the far plane: no bounce, and no key
  a.kdst.write(float4(k), g);
  if (!(k > a.kmin)) { a.dst.write(float4(0, 0, 0, k), g); return; }   // further than the setting: the key alone
  uint2 hi = uint2(a.w - 1, a.h - 1);
  float2 fsz = float2(a.fw, a.fh), t = float2(a.tan_fov * fsz.x / fsz.y, a.tan_fov), st = ceil(fsz / float2(a.w, a.h));   // st: 2 for a half-size grid, 1 for a full-size one
  float2 hsz = fsz / st, tsc = st / fsz, tof = 0.5 / fsz;
  float2 uv = nxr_gi_tuv(g, tsc, tof);
  float3 p = nxr_gi_p(uv, k, a.zoff, t), n;
  bool gb = a.normal != 0u && a.gbuf.get_width() > 1u, world = gb && a.has_view != 0u;
  if (world) n = normalize(nxr_gi_to_view(a, nxr_gi_nw(a.gbuf.sample(nxr_gi_pt, uv, level(0)), a.normal)));
  else {   // from the key's nearer neighbour on each axis, as nxr_ao_gtao
    int2 c = int2(g), h2 = int2(hi);
    #define NXR_GI_PK(q) nxr_gi_p(nxr_gi_tuv(uint2(clamp(q, int2(0), h2)), tsc, tof), a.key.read(uint2(clamp(q, int2(0), h2)), 0).x, a.zoff, t)
    float3 l = NXR_GI_PK(c - int2(1, 0)), r = NXR_GI_PK(c + int2(1, 0)), u = NXR_GI_PK(c - int2(0, 1)), d = NXR_GI_PK(c + int2(0, 1));
    #undef NXR_GI_PK
    float3 dx = abs(l.z - p.z) < abs(r.z - p.z) ? p - l : r - p, dy = abs(u.z - p.z) < abs(d.z - p.z) ? p - u : d - p;
    n = cross(dx, dy); float nl = length(n);
    if (!(nl > 0.0)) { a.dst.write(float4(0, 0, 0, k), g); return; }
    n /= nl; if (dot(n, p) > 0.0) n = -n; }
  if (any(isnan(n))) { a.dst.write(float4(0, 0, 0, k), g); return; }
  float reach = a.reach * p.z; float3 o = p + n * (a.bias * p.z);
  float j1 = fract(nxr_gi_ign(float2(g)) + a.noise), j2 = fract(nxr_gi_ign(float2(g) + float2(17.0, 43.0)) + a.noise * 0.754878), j3 = fract(nxr_gi_ign(float2(g) + float2(71.0, 5.0)) + a.noise * 0.569840);
  uint rays = clamp(a.rays, 1u, 8u), steps = clamp(a.steps, 1u, 16u);
  float3 acc = float3(0.0);
  for (uint ri = 0; ri < rays; ri++) {
    float u1 = (float(ri) + j1) / float(rays), u2 = (float(rays - 1u - ri) + j2) / float(rays);   // one stratum of the azimuths a ray, the elevations' in the other order
    float3 dir = nxr_gi_dir(n, u1, min(u2, 0.999));
    float tp = 0.0;
    for (uint i = 0; i < steps; i++) {
      float tu = (float(i) + 0.35 + 0.65 * j3) / float(steps), tt = tu * tu;   // quadratic: the taps are dense near the surface
      float3 q = o + dir * (reach * tt);
      if (!(q.z > p.z * 0.02)) break;
      float2 s = q.xy / (q.z * t) * 0.5 + 0.5;
      if (any(s < 0.0) || any(s > 1.0)) break;
      uint2 sc = nxr_gi_texel(s, hsz, hi); float ks = a.key.read(sc, 0).x;
      if (!(ks > 0.0) || !(q.z > 1.0 / (ks + a.zoff))) { tp = tt; continue; }   // in front of the scene, or over the sky
      float tm = 0.5 * (tp + tt); float3 qm = o + dir * (reach * tm);   // one bisection of the step that crossed
      float2 sm = qm.xy / (qm.z * t) * 0.5 + 0.5; uint2 mc = nxr_gi_texel(sm, hsz, hi); float km = a.key.read(mc, 0).x;
      if (km > 0.0 && qm.z > 1.0 / (km + a.zoff)) { sc = mc; ks = km; }
      float2 huv = nxr_gi_tuv(sc, tsc, tof);
      float3 v = nxr_gi_p(huv, ks, a.zoff, t) - o; float len = length(v);   // the scene point the ray went behind
      if (dot(v, dir) < a.cone * len || len > reach * 1.1) break;           // not what the ray points at: the ray is hidden behind it
      float3 L = a.scene.sample(nxr_gi_lin, huv, level(0)).xyz * a.exposure;
      L = select(max(L, float3(0.0)), float3(0.0), isnan(L) || isinf(L));
      float lum = nxr_gi_luma(L);
      L *= min(1.0, a.lclamp / max(lum, 1e-6));                             // no fireflies from a lamp or the sun's disk
      float wgt = smoothstep(a.src_lo, a.src_hi, lum) * (1.0 - smoothstep(0.75, 1.0, len / reach));
      float2 e = min(huv, 1.0 - huv); wgt *= smoothstep(0.0, max(a.edge, 1e-6), min(e.x, e.y));
      if (gb) {
        float3 ne = nxr_gi_nw(a.gbuf.sample(nxr_gi_pt, huv, level(0)), a.normal);
        if (world) wgt *= saturate(dot(nxr_gi_to_view(a, ne), -dir) * 4.0); }   // seen from its front
      acc += L * wgt;
      break; } }
  acc *= 1.0 / float(rays);
  acc = select(acc, float3(0.0), isnan(acc) || isinf(acc));
  a.dst.write(float4(acc, k), g); }

struct T { texture2d<float> cur; texture2d<float> hist; texture2d<float> prevk; texture2d<float, access::write> out; float4x4 reproj;
           uint w, h, usable, still; uint forward_z; float depthtol, gamma, frames; float forget, sharp; uint checker, phase; float floor_k; uint pad0, pad1, pad2; };
// As nxr_ao.metal's nxr_ao_temporal, for three channels and with the blur in it. This frame's value is the mean of the rays in the texel's 3x3 (all nine, or the texel's
// half of a checkerboard), each counting by how close its distance is to the centre's and not at all past 1 / sharp of it. The texel's surface point is taken to where it
// was last frame by the camera block's reproj, last frame's accumulated value is read there from the texels whose key (prevk: last frame's) says they were that
// surface, pulled into the 3x3's spread (mean +- gamma deviations, a channel at a time), and averaged in. A few texels' rays that all missed say little about a
// bounce that one ray in ten finds, so the spread is never taken as narrower than floor_k of the larger of the two values: only a history several times off is pulled
kernel void nxr_gi_temporal(constant T &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (g.x >= a.w || g.y >= a.h) return;
  float4 c = a.cur.read(g, 0); float k = c.w;
  if (!(k > 0.0)) { a.out.write(float4(0.0), g); return; }   // the far plane: nothing, and no history kept
  int2 hi = int2(int(a.w) - 1, int(a.h) - 1);
  bool chk = a.checker != 0u, own = !chk || ((g.x + g.y + a.phase) & 1u) == 0u;   // own: this texel has rays this frame
  float3 m1 = float3(0.0), m2 = float3(0.0), blur = float3(0.0); float kk = 0.0, ws = 0.0;
  if (own) { m1 = c.xyz; m2 = c.xyz * c.xyz; blur = c.xyz; kk = 1.0; ws = 1.0; }
  // The neighbours with rays: all eight, or of a checkerboard the diagonal ones of a texel that has its own and the four beside one that has none.
  // rd, rp: how far each one's distance is from the centre's, as a fraction; 1 where there is none
  float4 rd = float4(1.0), rp = float4(1.0);   // (-1,-1) (1,1) (1,-1) (-1,1); (-1,0) (1,0) (0,-1) (0,1)
  const int2 od[4] = {int2(-1, -1), int2(1, 1), int2(1, -1), int2(-1, 1)}, op[4] = {int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)};
  for (int s = (chk && !own) ? 1 : 0; s < ((chk && own) ? 1 : 2); s++) for (int i = 0; i < 4; i++) {
    int2 q = int2(g) + (s ? op[i] : od[i]); if (any(q < int2(0)) || any(q > hi)) continue;
    float4 t = a.cur.read(uint2(q), 0); if (!(t.w > 0.0)) continue;
    float rel = abs(k / t.w - 1.0), w = (s ? 0.61 : 0.37) * saturate(1.0 - rel * a.sharp);   // a Gaussian of deviation 1
    if (s) rp[i] = rel; else rd[i] = rel;
    m1 += t.xyz; m2 += t.xyz * t.xyz; kk += 1.0; blur += t.xyz * w; ws += w; }
  bool have = ws > 0.0; if (have) blur /= ws;
  if (!a.usable) { a.out.write(float4(blur, have ? 1.0 : 0.0), g); return; }
  float2 size = float2(a.w, a.h), uv = (float2(g) + 0.5) / size;
  float raw = a.forward_z ? 1.0 - k : k;
  float3 p = float3(uv, raw); bool ok = true;
  if (!a.still) {
    float4 q = a.reproj * float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, raw * 2.0 - 1.0, 1.0);
    ok = q.w > 1e-12; float3 nd = q.xyz / max(q.w, 1e-12);
    p = float3(0.5 + 0.5 * nd.x, 0.5 - 0.5 * nd.y, 0.5 + 0.5 * nd.z); }
  ok = ok && all(p.xy >= 0.0) && all(p.xy <= 1.0) && p.z > 0.0 && p.z <= 1.0;
  bool zero_vel = a.still != 0u || (ok && length((p.xy - uv) * size) < 0.25);
  bool lock_tap = a.still != 0u || (ok && length((p.xy - uv) * size) < 0.08);
  // How far the surface's distance changes from one texel to the next, as a fraction of it, the smaller side on each axis so that a silhouette beside the texel does not
  // count: history a texel away from where the point was may differ by that much and still be the same surface (a floor seen at a low angle). From the four beside the
  // texel, or, where only the diagonal ones were read, from those: on a plane the larger of the two diagonals' changes is the sum of the two axes'
  float slope = chk && own ? max(min(rd.x, rd.y), min(rd.z, rd.w)) : min(rp.x, rp.y) + min(rp.z, rp.w);
  float tol = a.depthtol + min(slope, 0.5);
  float3 h = blur; float n = 0.0;
  if (ok) {
    float kp = a.forward_z ? 1.0 - p.z : p.z;
    if (lock_tap) {
      float pk = a.prevk.read(g, 0).x;
      if (pk > 0.0 && abs(kp / max(pk, 1e-12) - 1.0) <= tol) {
        float4 t = a.hist.read(g, 0); if (t.w > 0.0) { h = t.xyz; n = min(t.w, a.frames); } }
    } else {
      float2 f = p.xy * size - 0.5, b = floor(f), fr = f - b, guv = (b + 1.0) / size;
      // The keys of the four texels a bilinear tap reads, in one gather: (0,1) (1,1) (1,0) (0,0). Where all four were this surface, the tap itself (a texel among them
      // that holds no history, which a surface's seldom does, then dims it by its share); else the ones that were, one by one
      float4 pk = a.prevk.gather(nxr_gi_pt, guv, int2(0), component::x);
      bool4 good = pk > float4(0.0) && abs(kp / max(pk, float4(1e-12)) - 1.0) <= float4(tol);
      if (all(good)) { float4 t = a.hist.sample(nxr_gi_lin, p.xy, level(0)); if (t.w > 0.0) { h = t.xyz; n = min(t.w, a.frames); } }
      else if (any(good)) {
        float4 wq = float4((1.0 - fr.x) * fr.y, fr.x * fr.y, fr.x * (1.0 - fr.y), (1.0 - fr.x) * (1.0 - fr.y)) + 1e-4;
        const int2 off[4] = {int2(0, 1), int2(1, 1), int2(1, 0), int2(0, 0)};
        float3 acc = float3(0.0); float cnt = 0.0, hs = 0.0;
        for (int i = 0; i < 4; i++) { if (!good[i]) continue; float4 t = a.hist.read(uint2(clamp(int2(b) + off[i], int2(0), hi)), 0); if (!(t.w > 0.0)) continue; acc += t.xyz * wq[i]; cnt += t.w * wq[i]; hs += wq[i]; }
        if (hs > 0.0) { h = acc / hs; n = min(cnt / hs, a.frames); } } } }
  float far = 0.0;
  if (n > 0.0 && kk > 1.5) {
    float3 mean = m1 / kk, dev = sqrt(max(m2 / kk - mean * mean, float3(0.0))), box = max(max(dev * a.gamma, a.floor_k * max(h, mean)), float3(1e-4)), d = h - mean, far3 = abs(d) / box;
    far = max(far3.x, max(far3.y, far3.z));
    if (far > 1.0) { h = mean + d / far; n *= 1.0 - a.forget * saturate(far - 1.0); } }
  float w_new = (zero_vel && n >= a.frames - 0.5 && far <= 1.0) ? min(1.0 / (n + 1.0), 0.025) : 1.0 / (n + 1.0);
  float3 o = n > 0.0 ? (have ? mix(h, blur, w_new) : h) : blur;   // no rays near this texel this frame: last frame's value as it is
  float cnt = have ? min(n + 1.0, a.frames) : n;
  if (any(isnan(o)) || any(isinf(o))) { o = float3(0.0); cnt = 0.0; }
  a.out.write(float4(o, cnt), g); }

struct S { texture2d<float> key; texture2d<float> src; texture2d<float, access::write> dst; ulong pad0; uint w, h; int step; float sharp; };
// What the picture reads (setting `smooth`): the accumulated result through a 5x5 B-spline whose taps lie `step` texels apart, run twice (2, then 4). A ray in ten finds a
// light, so on a dark cloth the accumulated value is a few 3x3 squares that were hit among many that were not; over the some hundred texels of these two passes it is the
// mean the rays were drawn for. Only texels of the same surface count: the key is 1 / distance, which on a plane changes evenly across the picture, so the centre's key and
// its slope say what the plane's key is at a tap, and a tap further than 1 / sharp from it weighs nothing. Never read back by the next frame: the history stays as it was
kernel void nxr_gi_smooth(constant S &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (g.x >= a.w || g.y >= a.h) return;
  float k = a.key.read(g, 0).x; float4 c = a.src.read(g, 0);
  if (!(k > 0.0)) { a.dst.write(float4(0.0), g); return; }   // the far plane
  int2 hi = int2(int(a.w) - 1, int(a.h) - 1), p = int2(g);
  float2 dk = float2(0.0);   // the key's slope: on each axis the smaller side's, so a silhouette beside the texel does not count
  for (int i = 0; i < 2; i++) {
    int2 o = i ? int2(0, 1) : int2(1, 0); float l = a.key.read(uint2(max(p - o, int2(0))), 0).x, r = a.key.read(uint2(min(p + o, hi)), 0).x;
    float dl = l > 0.0 ? k - l : 1e9, dr = r > 0.0 ? r - k : 1e9; if (p[i] == 0) dl = dr; if (p[i] == hi[i]) dr = dl;
    float d = abs(dl) < abs(dr) ? dl : dr; dk[i] = abs(d) < 0.25 * k ? d : 0.0; }
  const float b[3] = {0.375, 0.25, 0.0625};
  float3 acc = c.xyz * (b[0] * b[0]); float ws = b[0] * b[0];
  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {
    if (x == 0 && y == 0) continue;
    int2 o = int2(x, y) * a.step, q = p + o; if (any(q < int2(0)) || any(q > hi)) continue;
    float kq = a.key.read(uint2(q), 0).x, kp = k + dot(dk, float2(o)); if (!(kq > 0.0) || !(kp > 0.0)) continue;
    float w = b[abs(x)] * b[abs(y)] * saturate(1.0 - abs(kp / kq - 1.0) * a.sharp);
    acc += a.src.read(uint2(q), 0).xyz * w; ws += w; }
  a.dst.write(float4(acc / ws, c.w), g); }
