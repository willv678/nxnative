// DM_HALF_RES_AO: what the host's pass (nvn_remix.inc nxr_ao_run) and its test (dm/gfx/tests/t_remix_halfres_ao.m) share: the switch's settings, the size of the targets, the
// constants of the four dispatches of dm/gfx/msl/nxr_ao.metal, and the targets themselves. Plain C but for nxr_ao_targets, which is compiled only where Metal is.
#ifndef NVN_REMIX_AO_H
#define NVN_REMIX_AO_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NXR_SLOT_HALF_AO 5        // the fragment texture slot of the result (texture2d<float>, RG16Float: R visibility, G the key)
#define NXR_AO_PF_KEY 55          // MTLPixelFormatR32Float: the key keeps a float's precision, which the normals are rebuilt from
#define NXR_AO_PF_OUT 65          // MTLPixelFormatRG16Float
#define NXR_SLOT_HALF_PREV 6      // DM_HALF_RES_TEMPORAL: last frame's accumulated result (RGBA16Float: R visibility, G last frame's key, B frames accumulated)
#define NXR_AO_PF_HIST 115        // MTLPixelFormatRGBA16Float
#define NXR_AO_FS_MAX 32

// The fragment argument table's texture slots: 1 with no hook, slots 1 to 3 with any, slot 4 with DM_EXPOSE_SCENE_GBUF or DM_HALF_RES_AO, slot 5 with DM_HALF_RES_AO
// and slot 6 with DM_HALF_RES_TEMPORAL
static inline int nxr_ft_slots(int any, int gbuf, int ao, int temporal) { return !any ? 1 : ao && temporal ? NXR_SLOT_HALF_PREV + 1 : ao ? NXR_SLOT_HALF_AO + 1 : gbuf ? 5 : 4; }
// The targets' size: half the scene depth's, rounded up, so that texel (i, j) is depth texel (2i, 2j) for every depth texel
static inline void nxr_ao_half(uint32_t fw, uint32_t fh, uint32_t *w, uint32_t *h) { *w = (fw + 1) / 2; *h = (fh + 1) / 2; }

typedef struct {
    int on;
    float tan_fov, radius, falloff, power, sharp;   // tan(vertical field of view / 2); the search radius and where occluders begin to fade, as fractions of the pixel's distance; contrast; 1 / the blur's depth tolerance
    uint32_t slices, steps, forward_z, taps;         // directions and steps each way per pixel; 1: a depth buffer with 0 near; the blur's taps each side
    int nfs; char fs[NXR_AO_FS_MAX][20];             // DM_HALF_RES_AO_FS: the fragment shaders that read the result (keys or their beginnings)
    float frames, gamma, depthtol, forget;           // DM_HALF_RES_TEMPORAL: the longest history; the neighbourhood box's half-width in deviations; how far, as a fraction of its distance, history may lie from where it should; the share of the history dropped when the box moved it a whole width
} nxr_ao_cfg;

// on: DM_HALF_RES_AO, tune: DM_HALF_RES_AO_TUNE ("fov=0.4142,radius=0.06,..."), fs: DM_HALF_RES_AO_FS ("<key>,<key>"), each NULL when unset. Unset or 0 leaves *c off and
// reads nothing else. 0, or -1 with err naming the first field that was not taken (the rest are still read)
static inline int nxr_ao_cfg_parse(const char *on, const char *tune, const char *fs, nxr_ao_cfg *c, char *err, size_t nerr) {
    *c = (nxr_ao_cfg){0}; if (nerr) err[0] = 0;
    if (!on || atoi(on) == 0) return 0;
    *c = (nxr_ao_cfg){.on = 1, .tan_fov = 0.4142f, .radius = 0.06f, .falloff = 0.6f, .power = 1.4f, .sharp = 33.0f, .slices = 2, .steps = 4, .forward_z = 0, .taps = 2,
                    .frames = 16.0f, .gamma = 1.25f, .depthtol = 0.03f, .forget = 0.5f};
    int bad = 0; char buf[512];
    if (tune && *tune) {
        snprintf(buf, sizeof buf, "%s", tune);
        for (char *sv = NULL, *tok = strtok_r(buf, ", ", &sv); tok; tok = strtok_r(NULL, ", ", &sv)) {
            char *eq = strchr(tok, '='), *end = NULL; double v = eq ? strtod(eq + 1, &end) : 0; int ok = eq && end != eq + 1 && !*end;
            if (ok) { *eq = 0;
                if (!strcmp(tok, "fov") && v > 0.01 && v < 10) c->tan_fov = (float)v;
                else if (!strcmp(tok, "radius") && v > 0 && v <= 1) c->radius = (float)v;
                else if (!strcmp(tok, "falloff") && v >= 0 && v < 1) c->falloff = (float)v;
                else if (!strcmp(tok, "power") && v > 0 && v <= 8) c->power = (float)v;
                else if (!strcmp(tok, "sharp") && v >= 1 && v <= 1000) c->sharp = (float)v;
                else if (!strcmp(tok, "slices") && v >= 1 && v <= 8) c->slices = (uint32_t)v;
                else if (!strcmp(tok, "steps") && v >= 1 && v <= 16) c->steps = (uint32_t)v;
                else if (!strcmp(tok, "taps") && v >= 1 && v <= 4) c->taps = (uint32_t)v;
                else if (!strcmp(tok, "forward") && (v == 0 || v == 1)) c->forward_z = (uint32_t)v;
                else if (!strcmp(tok, "frames") && v >= 1 && v <= 64) c->frames = (float)v;
                else if (!strcmp(tok, "gamma") && v > 0 && v <= 8) c->gamma = (float)v;
                else if (!strcmp(tok, "depthtol") && v > 0 && v <= 1) c->depthtol = (float)v;
                else if (!strcmp(tok, "forget") && v >= 0 && v <= 1) c->forget = (float)v;
                else ok = 0;
                if (!ok) *eq = '='; }
            if (!ok && !bad++ && nerr) snprintf(err, nerr, "%s", tok);
        }
    }
    if (fs && *fs) {
        snprintf(buf, sizeof buf, "%s", fs);
        for (char *sv = NULL, *tok = strtok_r(buf, ", ", &sv); tok; tok = strtok_r(NULL, ", ", &sv)) {
            if (c->nfs < NXR_AO_FS_MAX && strlen(tok) < sizeof c->fs[0] && strspn(tok, "0123456789abcdef") == strlen(tok)) strcpy(c->fs[c->nfs++], tok);
            else if (!bad++ && nerr) snprintf(err, nerr, "%s", tok);
        }
    }
    return bad ? -1 : 0;
}
static inline int nxr_ao_fs_match(const nxr_ao_cfg *c, const char *key) {
    for (int i = 0; i < c->nfs; i++) if (!strncmp(key, c->fs[i], strlen(c->fs[i]))) return 1;
    return 0;
}

// `A` of nxr_ao.metal: four resource IDs, then the grid and the settings
typedef struct { uint64_t depth, key, src, dst; uint32_t w, h, fw, fh; float tan_fov, radius, falloff, power; uint32_t slices, steps, forward_z, dir; float sharp; uint32_t taps; float noise; uint32_t pad; } nxr_ao_args;   // noise: added to the per-texel noise, 0 without DM_HALF_RES_TEMPORAL
_Static_assert(sizeof(nxr_ao_args) == 96, "nxr_ao.metal's A");
enum { NXR_AO_KEY, NXR_AO_GTAO, NXR_AO_BLUR_X, NXR_AO_BLUR_Y, NXR_AO_PASSES };   // the dispatches, in order
static const char *const nxr_ao_fn[NXR_AO_PASSES] = {"nxr_ao_key", "nxr_ao_gtao", "nxr_ao_blur", "nxr_ao_blur"};
// The constants of the four dispatches over a w x h grid for an fw x fh depth texture. key: the R32Float target; t0, t1: the two RG16Float ones. The result ends in t0
static inline void nxr_ao_plan(const nxr_ao_cfg *c, uint32_t fw, uint32_t fh, uint32_t w, uint32_t h, uint64_t depth, uint64_t key, uint64_t t0, uint64_t t1, nxr_ao_args out[NXR_AO_PASSES]) {
    nxr_ao_args a = {.depth = depth, .key = key, .src = t0, .dst = key, .w = w, .h = h, .fw = fw, .fh = fh, .tan_fov = c->tan_fov, .radius = c->radius, .falloff = c->falloff, .power = c->power,
                     .slices = c->slices, .steps = c->steps, .forward_z = c->forward_z, .dir = 0, .sharp = c->sharp, .taps = c->taps};
    out[NXR_AO_KEY] = a; out[NXR_AO_KEY].key = t1;   // the key target is written here: nothing it names as readable is the one it writes
    a.dst = t0; a.src = t1; out[NXR_AO_GTAO] = a;
    a.src = t0; a.dst = t1; out[NXR_AO_BLUR_X] = a;
    a.src = t1; a.dst = t0; a.dir = 1; out[NXR_AO_BLUR_Y] = a;
}
// DM_HALF_RES_TEMPORAL. `T` of nxr_ao.metal's nxr_ao_temporal, the fifth dispatch: this frame's result (cur: t0) accumulated with last frame's (hist) into out, both
// RGBA16Float (R visibility, G the key, B frames accumulated). reproj: the camera block's (nvn_remix_cam.h), this frame's ndc to last frame's clip. usable: 0 when there
// is no history to take (the first frame, another size, no camera this frame or a cut): out is then this frame's result with count 1
typedef struct { uint64_t cur, hist, out, pad0; float reproj[16]; uint32_t w, h, usable, still; uint32_t forward_z; float depthtol, gamma, frames; float forget; uint32_t pad1[3]; } nxr_ao_targs;
_Static_assert(sizeof(nxr_ao_targs) == 144, "nxr_ao.metal's T");
static inline void nxr_ao_tplan(const nxr_ao_cfg *c, uint32_t w, uint32_t h, uint64_t cur, uint64_t hist, uint64_t out, const float reproj[16], int usable, int still, nxr_ao_targs *t) {
    *t = (nxr_ao_targs){.cur = cur, .hist = hist, .out = out, .w = w, .h = h, .usable = usable != 0, .still = still != 0, .forward_z = c->forward_z, .depthtol = c->depthtol, .gamma = c->gamma, .frames = c->frames, .forget = c->forget};
    static const float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; memcpy(t->reproj, usable && reproj ? reproj : id, sizeof t->reproj);
}
// The per-texel noise of frame f: another direction and step phase each frame, the same sequence in every run
static inline float nxr_ao_noise(uint64_t frame) { return (float)(frame % 64) * 0.618034f; }

#ifdef __OBJC__
#import <Metal/Metal.h>
_Static_assert(NXR_AO_PF_KEY == MTLPixelFormatR32Float && NXR_AO_PF_OUT == MTLPixelFormatRG16Float && NXR_AO_PF_HIST == MTLPixelFormatRGBA16Float, "nvn_remix_ao.h: the values of Metal's pixel formats");
// The three private targets for an fw x fh scene depth: [0] the key, [1] the result (t0), [2] the blur's other side (t1). 0 with all three made, -1 with none
static inline int nxr_ao_targets(id<MTLDevice> dev, uint32_t fw, uint32_t fh, __strong id<MTLTexture> t[3]) {
    uint32_t w, h; nxr_ao_half(fw, fh, &w, &h);
    for (int i = 0; i < 3; i++) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)(i ? NXR_AO_PF_OUT : NXR_AO_PF_KEY) width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
        t[i] = [dev newTextureWithDescriptor:d];
        if (!t[i]) { for (int j = 0; j <= i; j++) t[j] = nil; return -1; }
    }
    return 0;
}
// DM_HALF_RES_TEMPORAL: the two history targets of that size, written in turn (one frame's output is the next frame's history). 0, or -1 with neither made
static inline int nxr_ao_history(id<MTLDevice> dev, uint32_t fw, uint32_t fh, __strong id<MTLTexture> t[2]) {
    uint32_t w, h; nxr_ao_half(fw, fh, &w, &h);
    for (int i = 0; i < 2; i++) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:(MTLPixelFormat)NXR_AO_PF_HIST width:w height:h mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
        t[i] = [dev newTextureWithDescriptor:d];
        if (!t[i]) { t[0] = t[1] = nil; return -1; }
    }
    return 0;
}
#endif
#endif
