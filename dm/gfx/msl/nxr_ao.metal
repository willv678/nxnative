// DM_HALF_RES_AO (nvn_remix.inc nxr_ao_run, nvn_remix_ao.h): ambient occlusion from the scene depth alone, at half its size, for a shader edited outside the chain to read in
// fragment texture slot 5. Four dispatches over the half-size grid, each with its own A (nxr_ao_args) at buffer 0:
//   nxr_ao_key   depth -> dst (R32Float): the key of one texel of each 2x2 block, k = d for a reversed depth buffer (1 near, 0 far), 1 - d for a forward one. The view
//                distance is 1 / k up to a constant, so k keeps its relative precision at every distance and the sky is exactly 0
//   nxr_ao_gtao  key -> dst (RG16Float): R the visibility (1 open, 0 closed), G the key again, for the blur's and the reader's depth weights
//   nxr_ao_blur  src -> dst, along x (dir 0) then y (dir 1): a Gaussian whose taps count by how close their distance is to the centre's, and not at all past 1 / sharp of it
// The occlusion is the horizon integral of Jimenez et al. 2016 in the form XeGTAO uses, scale-free as nx-remix's gtao.metal has it: the search radius is a fraction of the
// pixel's own distance, so only the vertical field of view is needed, and only for the shape of the normals, which are rebuilt from the key's nearer neighbour on each axis
#include <metal_stdlib>
using namespace metal;
struct A { depth2d<float> depth; texture2d<float> key; texture2d<float> src; texture2d<float, access::write> dst;
           uint w, h, fw, fh; float tan_fov, radius, falloff, power; uint slices, steps, forward_z, dir; float sharp; uint taps, pad0, pad1; };

kernel void nxr_ao_key(constant A &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (g.x >= a.w || g.y >= a.h) return;
  uint2 s = uint2((a.fw + a.w - 1) / a.w, (a.fh + a.h - 1) / a.h);   // 2 for a half-size grid, 1 for a full-size one
  float d = a.depth.read(min(g * s, uint2(a.fw - 1, a.fh - 1)), 0);
  a.dst.write(float4(a.forward_z ? 1.0 - d : d, 0, 0, 0), g); }

// View space: x right, y down, z forward. t: (tan(fov / 2) * aspect, tan(fov / 2))
static inline float3 nxr_p(float2 px, float k, float2 size, float2 t) { float z = 1.0 / max(k, 1e-6); return float3((px / size * 2.0 - 1.0) * t * z, z); }
static inline float3 nxr_pk(texture2d<float> key, int2 p, int2 hi, float2 size, float2 t) { p = clamp(p, int2(0), hi); return nxr_p(float2(p) + 0.5, key.read(uint2(p), 0).x, size, t); }
static inline float nxr_ign(float2 p) { return fract(52.9829189 * fract(dot(p, float2(0.06711056, 0.00583715)))); }   // interleaved gradient noise

kernel void nxr_ao_gtao(constant A &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (g.x >= a.w || g.y >= a.h) return;
  int2 c = int2(g), hi = int2(int(a.w) - 1, int(a.h) - 1);
  float k = a.key.read(g, 0).x;
  if (k <= 0.0) { a.dst.write(float4(1, 0, 0, 0), g); return; }   // the far plane: open
  float2 size = float2(a.w, a.h), t = float2(a.tan_fov * float(a.fw) / float(a.fh), a.tan_fov);
  float3 p = nxr_p(float2(c) + 0.5, k, size, t);
  float3 l = nxr_pk(a.key, c - int2(1, 0), hi, size, t), r = nxr_pk(a.key, c + int2(1, 0), hi, size, t), u = nxr_pk(a.key, c - int2(0, 1), hi, size, t), d = nxr_pk(a.key, c + int2(0, 1), hi, size, t);
  float3 dx = abs(l.z - p.z) < abs(r.z - p.z) ? p - l : r - p, dy = abs(u.z - p.z) < abs(d.z - p.z) ? p - u : d - p;
  float3 n = cross(dx, dy); float nl = length(n);
  if (!(nl > 0.0)) { a.dst.write(float4(1, k, 0, 0), g); return; }   // at the edge of the grid both neighbours are the texel itself
  n /= nl; if (dot(n, p) > 0.0) n = -n;
  float3 v = normalize(-p);
  float radius = a.radius * p.z, from = radius * a.falloff, fmul = -1.0 / max(radius - from, 1e-6), fadd = radius / max(radius - from, 1e-6);
  float2 rpx = a.radius / (2.0 * t) * size;   // the radius in texels of this grid
  float ndir = nxr_ign(float2(c)), nstep = nxr_ign(float2(c) + float2(17.0, 43.0));
  const float pi = 3.14159265;
  uint slices = clamp(a.slices, 1u, 8u), steps = clamp(a.steps, 1u, 16u);
  float vis = 0.0;
  for (uint s = 0; s < slices; s++) {
    float phi = (float(s) + ndir) / float(slices) * pi;
    float2 om = float2(cos(phi), sin(phi));
    float3 dir = float3(om, 0.0), ortho = dir - dot(dir, v) * v, axis = normalize(cross(ortho, v)), pn = n - axis * dot(n, axis);
    float pl = max(length(pn), 1e-5), cn = saturate(dot(pn, v) / pl), an = sign(dot(ortho, pn)) * acos(cn);
    float low0 = cos(an + pi * 0.5), low1 = cos(an - pi * 0.5), h0c = low0, h1c = low1;
    for (uint i = 0; i < steps; i++) {
      float f = (float(i) + nstep) / float(steps);
      float2 off = om * (f * f) * rpx + om;   // quadratic steps, at least one texel out
      // A step that leaves the grid finds nothing: the edge texel in its place lies off the slice's line and would read as an occluder (a dark frame around the picture)
      int2 q0 = int2(floor(float2(c) + 0.5 + off)), q1 = int2(floor(float2(c) + 0.5 - off));
      if (all(q0 >= int2(0)) && all(q0 <= hi)) { float3 d0 = nxr_pk(a.key, q0, hi, size, t) - p; float l0 = max(length(d0), 1e-6); h0c = max(h0c, mix(low0, dot(d0 / l0, v), saturate(l0 * fmul + fadd))); }
      if (all(q1 >= int2(0)) && all(q1 <= hi)) { float3 d1 = nxr_pk(a.key, q1, hi, size, t) - p; float l1 = max(length(d1), 1e-6); h1c = max(h1c, mix(low1, dot(d1 / l1, v), saturate(l1 * fmul + fadd))); } }
    float h0 = an + clamp(-acos(clamp(h1c, -1.0, 1.0)) - an, -pi * 0.5, pi * 0.5), h1 = an + clamp(acos(clamp(h0c, -1.0, 1.0)) - an, -pi * 0.5, pi * 0.5);
    vis += pl * ((cn + 2.0 * h0 * sin(an) - cos(2.0 * h0 - an)) + (cn + 2.0 * h1 * sin(an) - cos(2.0 * h1 - an))) * 0.25; }
  a.dst.write(float4(pow(saturate(vis / float(slices)), a.power), k, 0, 0), g); }

kernel void nxr_ao_blur(constant A &a [[buffer(0)]], uint2 g [[thread_position_in_grid]]) {
  if (g.x >= a.w || g.y >= a.h) return;
  float2 c = a.src.read(g, 0).xy;
  if (c.y <= 0.0) { a.dst.write(float4(1, 0, 0, 0), g); return; }
  int n = int(clamp(a.taps, 1u, 4u)), lim = int(a.dir ? a.h : a.w), at = int(a.dir ? g.y : g.x);
  float sigma = float(n) * 0.5 + 0.5, acc = c.x, ws = 1.0;
  for (int i = -n; i <= n; i++) {
    int q = at + i; if (!i || q < 0 || q >= lim) continue;
    float2 s = a.src.read(a.dir ? uint2(g.x, uint(q)) : uint2(uint(q), g.y), 0).xy;
    if (s.y <= 0.0) continue;
    float w = exp(-float(i * i) / (2.0 * sigma * sigma)) * saturate(1.0 - abs(c.y / s.y - 1.0) * a.sharp);   // |z tap - z centre| / z centre, in keys
    acc += s.x * w; ws += w; }
  a.dst.write(float4(acc / ws, c.y, 0, 0), g); }
