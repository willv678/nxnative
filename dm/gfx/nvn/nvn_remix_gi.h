// DM_HALF_RES_SSGI: what the host's pass (nvn_remix.inc nxr_gi_run) and its test (dm/gfx/tests/t_remix_halfres_ssgi.m) share: the switch's settings, the constants of the
// two dispatches of dm/gfx/msl/nxr_gi.metal, and the targets. Plain C but for nxr_gi_targets, which is compiled only where Metal is.
#ifndef NVN_REMIX_GI_H
#define NVN_REMIX_GI_H
#include "nvn_remix_ao.h"

#define NXR_SLOT_HALF_GI 7        // the fragment texture slot of the result (texture2d<float>, RGBA16Float: RGB the gathered radiance, A the frames accumulated, 0 on the far plane)
#define NXR_GI_PF 115             // MTLPixelFormatRGBA16Float: the rays and the result
#define NXR_GI_PF_KEY 25          // MTLPixelFormatR16Float: the key kept for the next frame
#define NXR_GI_SMOOTH 2             // the smoothing's two dispatches, and its two targets (RGBA16Float; the second is what the picture reads)
#define NXR_GI_TARGETS 5          // [0] this frame's rays (A their key); [1], [2] the accumulated result (A the frames accumulated), written in turn; [3], [4] the key, written in turn

// The fragment argument table's texture slots with DM_HALF_RES_SSGI: slot 7, whatever else is on (slots 4 to 6 then hold their stand-ins where their switches are off)
static inline int nxr_ft_slots_gi(int any, int gbuf, int ao, int temporal, int gi) { return any && ao && gi ? NXR_SLOT_HALF_GI + 1 : nxr_ft_slots(any, gbuf, ao, temporal); }

typedef struct {
    int on;
    float reach, cone, bias;                 // a ray's length as a fraction of the pixel's distance; the cosine a hit lies within of its ray; how far off the surface a ray starts, the same way
    float src_lo, src_hi, lclamp, exposure;  // the luminance over which a surface becomes a source (soft, lo to hi) and the most one ray brings, after the scene is multiplied by exposure
    float edge, zoff, kmin;                  // the uv margin a hit fades over at the picture's edge; added to the key before 1 / key (a projection whose far plane is not at infinity); no bounce at keys at or under this
    uint32_t smooth;                         // 1: the picture reads the result smoothed along each surface (nxr_gi_smooth); 0: as it was accumulated
    uint32_t rays, steps, normal, checker;   // rays a texel and steps a ray; the G-buffer normal's encoding (0: not used, 1: octahedral in xy, 2: xyz * 2 - 1); 1: rays for half the texels a frame, the halves in turn
    float sharp, frames, gamma, depthtol, forget, floor_k;   // the 3x3 blur's 1 / depth tolerance; the history's settings, as DM_HALF_RES_AO_TUNE's; the least half-width of the neighbourhood box, as a fraction of the larger of the history's value and the neighbourhood's mean
} nxr_gi_cfg;

// on: DM_HALF_RES_SSGI, tune: DM_HALF_RES_SSGI_TUNE ("rays=3,reach=0.5,..."), each NULL when unset. Unset or 0 leaves *c off and reads nothing else. 0, or -1 with err
// naming the first field that was not taken (the rest are still read)
static inline int nxr_gi_cfg_parse(const char *on, const char *tune, nxr_gi_cfg *c, char *err, size_t nerr) {
    *c = (nxr_gi_cfg){0}; if (nerr) err[0] = 0;
    if (!on || atoi(on) == 0) return 0;
    *c = (nxr_gi_cfg){.on = 1, .reach = 0.6f, .cone = 0.9f, .bias = 0.004f, .src_lo = 0.30f, .src_hi = 0.75f, .lclamp = 3.0f, .exposure = 1.0f, .edge = 0.04f, .zoff = 0, .kmin = 0,
                    .smooth = 1, .rays = 2, .steps = 4, .normal = 1, .checker = 1, .sharp = 33.0f, .frames = 16.0f, .gamma = 1.5f, .depthtol = 0.03f, .forget = 0.5f, .floor_k = 0.9f};
    int bad = 0; char buf[512];
    if (tune && *tune) {
        snprintf(buf, sizeof buf, "%s", tune);
        for (char *sv = NULL, *tok = strtok_r(buf, ", ", &sv); tok; tok = strtok_r(NULL, ", ", &sv)) {
            char *eq = strchr(tok, '='), *end = NULL; double v = eq ? strtod(eq + 1, &end) : 0; int ok = eq && end != eq + 1 && !*end;
            if (ok) { *eq = 0;
                if (!strcmp(tok, "rays") && v >= 1 && v <= 8) c->rays = (uint32_t)v;
                else if (!strcmp(tok, "steps") && v >= 1 && v <= 16) c->steps = (uint32_t)v;
                else if (!strcmp(tok, "reach") && v > 0 && v <= 4) c->reach = (float)v;
                else if (!strcmp(tok, "cone") && v > 0 && v < 1) c->cone = (float)v;
                else if (!strcmp(tok, "bias") && v >= 0 && v <= 0.1) c->bias = (float)v;
                else if (!strcmp(tok, "src") && v >= 0 && v <= 1e4) { c->src_lo = (float)v; if (c->src_hi <= c->src_lo) c->src_hi = c->src_lo * 2.5f + 1e-3f; }
                else if (!strcmp(tok, "srcfull") && v > 0 && v <= 1e4) c->src_hi = (float)v;
                else if (!strcmp(tok, "clamp") && v > 0 && v <= 1e4) c->lclamp = (float)v;
                else if (!strcmp(tok, "exposure") && v > 0 && v <= 1e6) c->exposure = (float)v;
                else if (!strcmp(tok, "edge") && v >= 0 && v <= 0.5) c->edge = (float)v;
                else if (!strcmp(tok, "zoff") && v >= 0 && v < 1) c->zoff = (float)v;
                else if (!strcmp(tok, "kmin") && v >= 0 && v < 1) c->kmin = (float)v;
                else if (!strcmp(tok, "normal") && (v == 0 || v == 1 || v == 2)) c->normal = (uint32_t)v;
                else if (!strcmp(tok, "smooth") && (v == 0 || v == 1)) c->smooth = (uint32_t)v;
                else if (!strcmp(tok, "checker") && (v == 0 || v == 1)) c->checker = (uint32_t)v;
                else if (!strcmp(tok, "sharp") && v >= 1 && v <= 1000) c->sharp = (float)v;
                else if (!strcmp(tok, "frames") && v >= 1 && v <= 64) c->frames = (float)v;
                else if (!strcmp(tok, "gamma") && v > 0 && v <= 8) c->gamma = (float)v;
                else if (!strcmp(tok, "depthtol") && v > 0 && v <= 1) c->depthtol = (float)v;
                else if (!strcmp(tok, "forget") && v >= 0 && v <= 1) c->forget = (float)v;
                else if (!strcmp(tok, "floor") && v >= 0 && v <= 1) c->floor_k = (float)v;
                else ok = 0;
                if (!ok) *eq = '='; }
            if (!ok && !bad++ && nerr) snprintf(err, nerr, "%s", tok);
        }
        if (c->src_hi <= c->src_lo) c->src_hi = c->src_lo * 2.5f + 1e-3f;
    }
    return bad ? -1 : 0;
}

// `G` of nxr_gi.metal (nxr_gi_trace). key: DM_HALF_RES_AO's key target. gbuf: 0 for none (the kernel is then given any texture and normal 0). wv: the camera block's rows,
// has_view 0 without a camera this frame: the normals are then rebuilt from the key
typedef struct { uint64_t key, scene, gbuf, dst, kdst, pad0; float wv[3][4]; uint32_t w, h, fw, fh; float tan_fov, reach, cone, bias; float src_lo, src_hi, lclamp, exposure;
                 uint32_t rays, steps, normal, has_view; float noise, edge, zoff, kmin; uint32_t checker, phase, pad[2]; } nxr_gi_args;
_Static_assert(sizeof(nxr_gi_args) == 192, "nxr_gi.metal's G");
// `T` (nxr_gi_temporal). cur: this frame's rays; hist: last frame's accumulated result; prevk: last frame's key; out: this frame's
typedef struct { uint64_t cur, hist, prevk, out; float reproj[16]; uint32_t w, h, usable, still; uint32_t forward_z; float depthtol, gamma, frames; float forget, sharp; uint32_t checker, phase; float floor_k; uint32_t pad[3]; } nxr_gi_targs;
_Static_assert(sizeof(nxr_gi_targs) == 160, "nxr_gi.metal's T");
enum { NXR_GI_TRACE, NXR_GI_TEMPORAL, NXR_GI_PASSES };   // the dispatches, in order
static const char *const nxr_gi_fn[NXR_GI_PASSES] = {"nxr_gi_trace", "nxr_gi_temporal"};
typedef struct { nxr_gi_args trace; nxr_gi_targs temporal; } nxr_gi_plan_t;
// The constants of the two dispatches over a w x h grid for an fw x fh scene depth. t: the five targets' resource IDs (NXR_GI_TARGETS); cur: which of each pair this frame
// writes (0 or 1): the result t[1 + cur] and the key t[3 + cur], the other of each being last frame's. gbuf 0: no G-buffer normal. wv NULL: no camera this frame.
// reproj, usable, still: the camera block's (nvn_remix_cam.h); usable 0 when there is no history to take. frame: the presented frame's number, for the rays' noise
// (nxr_ao_noise) and for which half of the checkerboard has rays
static inline void nxr_gi_plan(const nxr_gi_cfg *c, const nxr_ao_cfg *ao, uint32_t fw, uint32_t fh, uint32_t w, uint32_t h, uint64_t key, uint64_t scene, uint64_t gbuf, const uint64_t t[NXR_GI_TARGETS], int cur,
                               const float wv[3][4], const float reproj[16], int usable, int still, uint64_t frame, nxr_gi_plan_t *p) {
    cur = cur != 0; uint32_t phase = (uint32_t)(frame & 1);
    p->trace = (nxr_gi_args){.key = key, .scene = scene, .gbuf = gbuf ? gbuf : scene, .dst = t[0], .kdst = t[3 + cur], .w = w, .h = h, .fw = fw, .fh = fh, .tan_fov = ao->tan_fov, .reach = c->reach, .cone = c->cone, .bias = c->bias,
                             .src_lo = c->src_lo, .src_hi = c->src_hi, .lclamp = c->lclamp, .exposure = c->exposure, .rays = c->rays, .steps = c->steps, .normal = gbuf ? c->normal : 0, .has_view = wv != NULL,
                             .noise = nxr_ao_noise(frame), .edge = c->edge, .zoff = c->zoff, .kmin = c->kmin, .checker = c->checker, .phase = phase};
    if (wv) memcpy(p->trace.wv, wv, sizeof p->trace.wv);
    p->temporal = (nxr_gi_targs){.cur = t[0], .hist = t[1 + (cur ^ 1)], .prevk = t[3 + (cur ^ 1)], .out = t[1 + cur], .w = w, .h = h, .usable = usable != 0, .still = usable && still,
                                 .forward_z = ao->forward_z, .depthtol = c->depthtol, .gamma = c->gamma, .frames = c->frames, .forget = c->forget, .sharp = c->sharp, .checker = c->checker, .phase = phase, .floor_k = c->floor_k};
    static const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; memcpy(p->temporal.reproj, usable && reproj ? reproj : id, sizeof p->temporal.reproj);
}
// The width of dispatch i's grid: the rays' is half the targets' with the checkerboard (each thread has one texel's rays to march and writes the key of the one beside it)
static inline uint32_t nxr_gi_grid_w(const nxr_gi_cfg *c, int i, uint32_t w) { return i == NXR_GI_TRACE && c->checker ? (w + 1) / 2 : w; }
// Dispatch i's constants in the plan, and their size
static inline const void *nxr_gi_plan_at(const nxr_gi_plan_t *p, int i, size_t *n) {
    if (i == NXR_GI_TRACE) { *n = sizeof p->trace; return &p->trace; }
    *n = sizeof p->temporal; return &p->temporal;
}

// `S` (nxr_gi_smooth), dispatch i of two: key as `G`'s; res: the accumulated result; s: the two smoothing targets
typedef struct { uint64_t key, src, dst, pad0; uint32_t w, h; int32_t step; float sharp; } nxr_gi_sargs;
_Static_assert(sizeof(nxr_gi_sargs) == 48, "nxr_gi.metal's S");
static inline nxr_gi_sargs nxr_gi_smooth_plan(const nxr_gi_cfg *c, int i, uint32_t w, uint32_t h, uint64_t key, uint64_t res, const uint64_t s[NXR_GI_SMOOTH]) {
    return (nxr_gi_sargs){.key = key, .src = i ? s[0] : res, .dst = s[i], .w = w, .h = h, .step = i ? 4 : 2, .sharp = c->sharp};
}

#ifdef __OBJC__
_Static_assert(NXR_GI_PF == MTLPixelFormatRGBA16Float && NXR_GI_PF_KEY == MTLPixelFormatR16Float, "nvn_remix_gi.h: the values of Metal's pixel formats");
// The five private targets for an fw x fh scene depth, half its size as DM_HALF_RES_AO's. 0 with all made, -1 with none
static inline int nxr_gi_targets(id<MTLDevice> dev, uint32_t fw, uint32_t fh, __strong id<MTLTexture> t[NXR_GI_TARGETS]) {
    uint32_t w, h; nxr_ao_half(fw, fh, &w, &h);
    for (int i = 0; i < NXR_GI_TARGETS; i++) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)(i < 3 ? NXR_GI_PF : NXR_GI_PF_KEY) width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
        t[i] = [dev newTextureWithDescriptor:d];
        if (!t[i]) { for (int j = 0; j <= i; j++) t[j] = nil; return -1; }
    }
    return 0;
}
// The smoothing's two, of the same size
static inline int nxr_gi_smooth_targets(id<MTLDevice> dev, uint32_t w, uint32_t h, __strong id<MTLTexture> s[NXR_GI_SMOOTH]) {
    for (int i = 0; i < NXR_GI_SMOOTH; i++) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)NXR_GI_PF width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
        s[i] = [dev newTextureWithDescriptor:d]; if (!s[i]) { for (int j = 0; j <= i; j++) s[j] = nil; return -1; }
    }
    return 0;
}
#endif
#endif
