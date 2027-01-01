// Opt-in hooks for shader and texture replacement work outside this repository (docs/nxremix_hooks_proposal.md). All of it is off unless one of three environment switches is set;
// with none set the fragment argument table keeps its one texture slot and every call site below is one untaken branch.
//
//   DM_EXPOSE_SCENE_DEPTH=1    the frame's scene depth in fragment texture slot NXR_SLOT_SCENE_DEPTH of every game render pass (a copy in the passes that attach it)
//     DM_EXPOSE_SCENE_GBUF=<n> with it: colour attachment <n> (1 to 7) of the pass the scene depth was taken from in fragment texture slot NXR_SLOT_SCENE_GBUF of every game render
//                              pass that does not attach it (never a copy: the stand-in in those that do). The table is one slot wider with it, and only with it
//     DM_HALF_RES_AO=1         with it: ambient occlusion computed from the scene depth at half its size (four compute dispatches, dm/gfx/msl/nxr_ao.metal) before a pass that
//                              may read it, in fragment texture slot NXR_SLOT_HALF_AO; a 1x1 stand-in in the others. The table is six slots wide with it (Half-resolution
//                              ambient occlusion, below)
//       DM_HALF_RES_TEMPORAL=1 with it and DM_CAMERA_BLOCK: that result accumulated over frames (a fifth dispatch, two history targets written in turn), and last
//                              frame's accumulated result in fragment texture slot NXR_SLOT_HALF_PREV. The table is seven slots wide with it
//       DM_HALF_RES_SSGI=1     with it and DM_CAMERA_BLOCK: one bounce of indirect light gathered from the frame's lit scene at the same half size (two more dispatches,
//                              dm/gfx/msl/nxr_gi.metal), accumulated over frames, in fragment texture slot NXR_SLOT_HALF_GI. The table is eight slots wide with it
//                              (Half-resolution bounce, below)
//     DM_CAMERA_BLOCK=1        with it and a table (DM_CAMERA_BLOCK_TABLE): the game's world-to-clip matrix read from a uniform block at a draw of a vertex shader the
//                              table names, and a 160-byte block made of it and last frame's (nvn_remix_cam.h) in fragment buffer NXR_BUF_CAMERA (The camera block, below)
//   DM_TEX_DUMP_DIR=<dir>      each 2D texture the game filled (from its storage, or by a buffer copy of the whole of level 0), once per content hash, as <dir>/<hash>.png,
//                              with a row in <dir>/manifest.tsv
//     DM_TEX_DUMP_MIN_DIM=<px> only textures whose width and height are both at least <px>; the others are not hashed either unless DM_TEX_OVERRIDE_DIR needs them
//     DM_TEX_DUMP_SCENE=1      nothing is dumped at upload; the Mac's DM_CTL "texdump_scene" dumps the textures fragment shaders bind in the next frame (dm_gfx_texdump_scene)
//   DM_TEX_OVERRIDE_DIR=<dir>  <dir>/<hash>_albedo.ktx2 drawn in place of the texture with that hash; <hash>_normal.ktx2 and <hash>_rough.ktx2 in fragment texture
//                              slots NXR_SLOT_NORMAL and NXR_SLOT_ROUGH of the draws that bind it
//
//   DM_SHELL_GRASS=1           with DM_TEX_OVERRIDE_DIR and its grass.tsv: a G-buffer draw that binds a texture the file names is drawn again DM_SHELL_GRASS_LAYERS times, each
//                              a few pixels further up the screen, with the layer's constants in fragment buffer NXR_BUF_GRASS (Shell grass, below)
//
//     DM_SHELL_GRASS_CULL=1    with it, DM_CAMERA_BLOCK's table and grass.tsv's `lod` row: a grass draw whose nearest point is far away gets fewer shells, none past the
//                              far distance (Fewer shells far away, below)
//
// The slots are direct texture bindings of the fragment stage's argument table (g_ft), which the translated shaders do not use: they read every texture through their argument
// block. A shader edited outside the chain declares `depth2d<float> d [[texture(1)]]`, `texture2d<float> n [[texture(2)]]`, `texture2d<float> r [[texture(3)]]` on its entry
// point and samples them with a constexpr sampler. A slot always holds a texture once the first render pass has opened: a 1x1 stand-in when there is nothing to expose, so
// get_width() > 1 tells a real one. With DM_EXPOSE_SCENE_GBUF a fourth, `texture2d<float> g [[texture(4)]]`, follows the same rule (its stand-in is 1x1 RGBA8, all 0).
//
// <hash> is XXH64 (seed 0) of level 0, layer 0 of the texture in its own format and row order (deswizzled, blocks as stored, rows of whole blocks), as 16 lowercase hex digits
// (nxr_xxh64 and nxr_hash_rows in nvn_remix_ktx2.h, which t_remix_ktx2 checks against the reference values). It is taken in three places, all of the same bytes:
// nxr_uploaded (the texture's storage), nxr_copied (the source rows of a buffer copy that fills level 0) and nxr_rb_flush (level 0 read back from the host texture).
#define NXR_SLOT_SCENE_DEPTH 1
#define NXR_SLOT_NORMAL 2
#define NXR_SLOT_ROUGH 3
#define NXR_FT_TEXTURES 4          // the fragment argument table's texture slots with a hook on: slot 0 as before, then the three above
#define NXR_SLOT_SCENE_GBUF 4      // DM_EXPOSE_SCENE_GBUF: a fifth slot, in the table only when that switch is on
#define NXR_REUP_MAX 8             // uploads of one texture's storage, or whole copies into it, that are hashed: past them it is being rewritten (a movie frame, a streamed atlas) and it is left alone
#define NXR_RB_MAX 2               // readbacks of one texture (nxr_rb_flush): each is a wait on the GPU, so a texture the GPU keeps writing is given up on sooner
#define NXR_RB_BATCH (64u << 20)   // bytes read back under one wait
#include <dirent.h>
#include "nvn_remix_cam.h"        // DM_CAMERA_BLOCK: the table, the block and its arithmetic (shared with dm/gfx/tests/t_remix_halfres_ao.m)
#include "nvn_remix_gi.h"         // DM_HALF_RES_SSGI: the settings, the targets and the dispatches' constants (shared with dm/gfx/tests/t_remix_halfres_ssgi.m); takes in nvn_remix_ao.h
#include "nvn_remix_ao.h"         // DM_HALF_RES_AO: the settings, the targets and the dispatches' constants (shared with dm/gfx/tests/t_remix_halfres_ao.m)
#include "nvn_remix_grass.h"      // DM_SHELL_GRASS: the constants and the shells' moves (plain C, shared with dm/gfx/tests/t_remix_grass.m)
#include "nvn_remix_ktx2.h"       // the override files: formats, parser, texture (plain C but for the last, shared with dm/gfx/tests/t_remix_ktx2*)

static int g_nxr_depth_on, g_nxr_ready;   // g_nxr_any, g_nxr_tex_on, g_nxr_ovr_on: declared in nvn_mtl.m, before their first use
static const char *g_nxr_dump_dir, *g_nxr_ovr_dir;
static uint64_t g_nxr_fb_rid[7], g_nxr_cur[7];                       // the stand-ins' resource IDs and what each slot holds now, by slot - 1 ([3]: with DM_EXPOSE_SCENE_GBUF or DM_HALF_RES_AO; [4]: with DM_HALF_RES_AO)
static id<MTLTexture> g_nxr_fb[7];                                    // [5]: with DM_HALF_RES_TEMPORAL or DM_HALF_RES_SSGI; [6]: with DM_HALF_RES_SSGI
static nxr_gi_cfg g_nxr_gic;                                          // DM_HALF_RES_SSGI and its settings (g_nxr_gi_on, declared in nvn_mtl.m, is its `on`)
static int g_nxr_temporal;                                            // DM_HALF_RES_TEMPORAL
static void nxr_cam_start(void); static void nxr_cam_ready(void); static void nxr_cam_frame(void);
static nxr_ao_cfg g_nxr_aoc;                                          // DM_HALF_RES_AO and its settings (g_nxr_ao_on, declared in nvn_mtl.m, is its `on`)
static int g_nxr_gbuf_n; static id<MTLTexture> g_nxr_gbuf;           // DM_EXPOSE_SCENE_GBUF: the colour attachment's index (0 off), and that attachment (its root) of this frame's scene depth pass so far
static id<MTLTexture> g_nxr_depth; static uint64_t g_nxr_depth_frame = ~0ull;   // this frame's scene depth so far
static NSMutableDictionary<NSNumber *, NSNumber *> *g_nxr_have;      // hash -> the kinds the override folder holds (bit 0 albedo, 1 normal, 2 rough), read once at start
static NSMutableDictionary<NSNumber *, id> *g_nxr_ov;                 // hash -> its loaded NxrOv, kept for the run
static NSMutableSet<NSNumber *> *g_nxr_seen;                          // hashes dumped or found dumped already
static NSMutableArray *g_nxr_pend; static uint64_t g_nxr_pend_frame;  // dumps waiting for their uploads to run: @[texture, hash, NVN format, levels]
static char g_nxr_key;                                                // the association key: an uploaded MTLTexture -> its NxrOv
static char g_nxr_hkey;                                               // and, with a dump folder, -> @[hash, NVN format, levels] of what was uploaded into it
static uint32_t g_nxr_min_dim; static int g_nxr_scene;                // DM_TEX_DUMP_MIN_DIM, DM_TEX_DUMP_SCENE
static _Atomic int g_nxr_cap_req;                                     // DM_CTL texdump_scene asked (any thread); the submit thread takes it at the next pass open
static uint64_t g_nxr_cap_frame = ~0ull; static int g_nxr_cap_on;     // the frame whose fragment textures are being collected, and whether that has begun
static NSMutableDictionary<NSNumber *, NSArray *> *g_nxr_cap;         // hash -> @[texture, hash, NVN format, levels], bound in that frame
static NSMutableSet *g_nxr_cap_miss;                                  // its 2D textures with no hash when bound: looked up again once the frame's readbacks have run
static char g_nxr_skey;                                               // the association key: a host texture -> its NxrSt
static NSMutableArray *g_nxr_rbq; static uint64_t g_nxr_rbq_frame;    // textures a fragment binding found unhashed, waiting for their readback: @[texture, NVN format, levels, pitch, rows, small]
static uint64_t g_nxr_nhash[3];                                       // textures hashed from their storage, from a whole copy's source, by readback
// Override coverage (ovrstats): written on the submit thread only (nxr_override, nxr_bind), read anywhere. [0] whole run, [1] since the last DM_CTL ovrstats.
// matched: hashes in the folder that a game texture had (upload, copy or readback); bound: of those, drawn by a fragment binding; albedo / normal / rough: bound ones with that file loaded
static uint64_t g_nxr_ovf[3], g_nxr_ovf_tex;                          // the folder: files of each kind, and the textures they are for
static _Atomic uint64_t g_nxr_ovs_matched[2], g_nxr_ovs_bound[2], g_nxr_ovs_alb[2], g_nxr_ovs_nrm[2], g_nxr_ovs_rgh[2];
static uint64_t g_nxr_ovs_epoch = 1; static NSMutableArray *g_nxr_ovs_list;   // window number, and every bound NxrOv in the order bound (submit thread)
static _Atomic int g_nxr_ovs_req; static char g_nxr_ovs_path[1024]; static pthread_mutex_t g_nxr_ovs_mu = PTHREAD_MUTEX_INITIALIZER;   // DM_CTL ovrstats asked, and its file

// DM_SHELL_GRASS: a grass.tsv row (its own height and density, 0 for the file's), and the association key: a host texture -> the NxrGrass of its content hash
@interface NxrGrass : NSObject { @public float height, density; unsigned seen; } @end
@implementation NxrGrass @end
static NSMutableDictionary<NSNumber *, NxrGrass *> *g_nxr_grass; static char g_nxr_gkey;
static void nxr_grass_start(void); static void nxr_grass_ready(void); static void nxr_grass_cull_start(void);
static void nxr_ovrstats_exit(void);
@interface NxrOv : NSObject { @public id<MTLTexture> albedo, normal, rough; uint64_t n_rid, r_rid; id<MTLTexture> var_t[4]; uint64_t var_key[4]; int nvar;
                              uint64_t hash, first_frame, epoch; uint8_t bound; } @end   // bound: a fragment binding drew it; first_frame: the frame of that; epoch: the ovrstats window it was last bound in
@implementation NxrOv @end
// What the hooks know of one host texture (the root, never a view). hashed: its level 0 has a hash, and with it whatever nxr_hashed tied to the texture. queued: in g_nxr_rbq.
// skip: its content keeps changing, never hashed again. rt: a render pass attached it. norb: it cannot be read back in the game's format. ncopy, nrb: whole copies and readbacks hashed
@interface NxrSt : NSObject { @public uint8_t hashed, queued, skip, rt, norb, ncopy, nrb; } @end
@implementation NxrSt @end

// ---------- Formats ----------
// nvn_remix_ktx2.h writes MTLPixelFormat values as numbers so its parser compiles without Metal: each one against Metal's own
#define NXR_PF_IS(n, name) _Static_assert((n) == MTLPixelFormat##name, "nvn_remix_ktx2.h: the value of MTLPixelFormat" #name)
NXR_PF_IS(NXR_PF_R8, R8Unorm); NXR_PF_IS(NXR_PF_RGBA8, RGBA8Unorm); NXR_PF_IS(NXR_PF_RGBA8_SRGB, RGBA8Unorm_sRGB); NXR_PF_IS(NXR_PF_BGRA8, BGRA8Unorm); NXR_PF_IS(NXR_PF_BGRA8_SRGB, BGRA8Unorm_sRGB);
NXR_PF_IS(NXR_PF_BC1, BC1_RGBA); NXR_PF_IS(NXR_PF_BC1_SRGB, BC1_RGBA_sRGB); NXR_PF_IS(NXR_PF_BC2, BC2_RGBA); NXR_PF_IS(NXR_PF_BC2_SRGB, BC2_RGBA_sRGB); NXR_PF_IS(NXR_PF_BC3, BC3_RGBA); NXR_PF_IS(NXR_PF_BC3_SRGB, BC3_RGBA_sRGB);
NXR_PF_IS(NXR_PF_BC4, BC4_RUnorm); NXR_PF_IS(NXR_PF_BC5, BC5_RGUnorm); NXR_PF_IS(NXR_PF_BC7, BC7_RGBAUnorm); NXR_PF_IS(NXR_PF_BC7_SRGB, BC7_RGBAUnorm_sRGB);
NXR_PF_IS(204, ASTC_4x4_LDR); NXR_PF_IS(186, ASTC_4x4_sRGB); NXR_PF_IS(205, ASTC_5x4_LDR); NXR_PF_IS(187, ASTC_5x4_sRGB); NXR_PF_IS(206, ASTC_5x5_LDR); NXR_PF_IS(188, ASTC_5x5_sRGB);
NXR_PF_IS(207, ASTC_6x5_LDR); NXR_PF_IS(189, ASTC_6x5_sRGB); NXR_PF_IS(208, ASTC_6x6_LDR); NXR_PF_IS(190, ASTC_6x6_sRGB); NXR_PF_IS(210, ASTC_8x5_LDR); NXR_PF_IS(192, ASTC_8x5_sRGB);
NXR_PF_IS(211, ASTC_8x6_LDR); NXR_PF_IS(193, ASTC_8x6_sRGB); NXR_PF_IS(212, ASTC_8x8_LDR); NXR_PF_IS(194, ASTC_8x8_sRGB); NXR_PF_IS(213, ASTC_10x5_LDR); NXR_PF_IS(195, ASTC_10x5_sRGB);
NXR_PF_IS(214, ASTC_10x6_LDR); NXR_PF_IS(196, ASTC_10x6_sRGB); NXR_PF_IS(215, ASTC_10x8_LDR); NXR_PF_IS(197, ASTC_10x8_sRGB); NXR_PF_IS(216, ASTC_10x10_LDR); NXR_PF_IS(198, ASTC_10x10_sRGB);
NXR_PF_IS(217, ASTC_12x10_LDR); NXR_PF_IS(199, ASTC_12x10_sRGB); NXR_PF_IS(218, ASTC_12x12_LDR); NXR_PF_IS(200, ASTC_12x12_sRGB);
#undef NXR_PF_IS
static int nxr_pf_depth(MTLPixelFormat pf) { return pf == MTLPixelFormatDepth16Unorm || pf == MTLPixelFormatDepth32Float || pf == MTLPixelFormatDepth32Float_Stencil8; }
static int nxr_pf_ds(MTLPixelFormat pf) { return nxr_pf_depth(pf) || pf == MTLPixelFormatStencil8 || pf == MTLPixelFormatX32_Stencil8; }

// ---------- KTX2 ----------
// An override file as a texture in the residency set. linear: a normal or roughness map, never sRGB-decoded whatever the file declares. nil with one red line saying why
static id<MTLTexture> nxr_ktx2_load(const char *path, int linear) {
    NSData *data = [NSData dataWithContentsOfFile:@(path) options:NSDataReadingMappedIfSafe error:nil];
    nxr_ktx2 k; char err[240];
    if (!data) { MLOG("[RED] texture override %s: cannot be read", path); return nil; }
    if (nxr_ktx2_parse(data.bytes, data.length, &k, err, sizeof err)) { MLOG("[RED] texture override %s: %s", path, err); return nil; }
    id<MTLTexture> t = nxr_ktx2_texture(g_dev, &k, data.bytes, linear);
    if (!t) { MLOG("[RED] texture override %s: cannot create a %ux%u texture of Metal format %u", path, k.width, k.height, k.pf); return nil; }
    res_add(t);
    return t;
}

// ---------- Start ----------
// Whether fragment bindings are looked at outside a texdump_scene frame: for an override, and for a dump from boot, whose unhashed textures are read back (nxr_rb_want).
// With DM_TEX_DUMP_SCENE a binding costs nothing until a frame is asked for
static int nxr_bind_base(void) { return g_nxr_ovr_on || (g_nxr_dump_dir && !g_nxr_scene); }
// Read once, when the device is made: the fragment argument table's texture slot count depends on it
static int nxr_ft_textures(void) {
    const char *e = getenv("DM_EXPOSE_SCENE_DEPTH"); g_nxr_depth_on = e && atoi(e) != 0;
    e = getenv("DM_TEX_DUMP_DIR"); if (e && *e) { g_nxr_dump_dir = strdup(e); mkdir(e, 0755); g_nxr_seen = [NSMutableSet set]; g_nxr_pend = [NSMutableArray array]; g_nxr_cap = [NSMutableDictionary dictionary]; g_nxr_cap_miss = [NSMutableSet set]; }
    e = getenv("DM_TEX_DUMP_MIN_DIM"); if (e && *e) g_nxr_min_dim = (uint32_t)strtoul(e, NULL, 0);
    e = getenv("DM_TEX_DUMP_SCENE"); g_nxr_scene = e && atoi(e) != 0;
    e = getenv("DM_TEX_OVERRIDE_DIR");
    if (e && *e) {
        g_nxr_ovr_dir = strdup(e); g_nxr_ovr_on = 1; g_nxr_have = [NSMutableDictionary dictionary]; g_nxr_ov = [NSMutableDictionary dictionary];
        static const char *kind[3] = {"_albedo.ktx2", "_normal.ktx2", "_rough.ktx2"}; unsigned nfile = 0;
        DIR *dir = opendir(e); struct dirent *de;
        while (dir && (de = readdir(dir))) {
            const char *nm = de->d_name; if (strlen(nm) < 17 || strspn(nm, "0123456789abcdef") != 16) continue;
            for (int k = 0; k < 3; k++) if (!strcmp(nm + 16, kind[k])) { NSNumber *key = @(strtoull(nm, NULL, 16)); g_nxr_have[key] = @(g_nxr_have[key].intValue | 1 << k); nfile++; g_nxr_ovf[k]++; }
        }
        if (dir) closedir(dir);
        g_nxr_ovf_tex = g_nxr_have.count; g_nxr_ovs_list = [NSMutableArray array];
        { extern void (*dm_gfx_quit_hook)(void); dm_gfx_quit_hook = nxr_ovrstats_exit; }   // hle_nvn.c dm_gfx_quit_begin: the run's coverage at the graceful exit
        MLOG("DM_TEX_OVERRIDE_DIR: %u override files for %lu textures in %s%s; normal and roughness maps in fragment texture slots %d and %d", nfile, (unsigned long)g_nxr_have.count, e, dir ? "" : " (cannot be read)", NXR_SLOT_NORMAL, NXR_SLOT_ROUGH);
    }
    nxr_grass_start();   // DM_SHELL_GRASS: needs the override folder, and makes no hook of its own count
    g_nxr_tex_on = g_nxr_dump_dir || g_nxr_ovr_on; g_nxr_any = g_nxr_depth_on || g_nxr_tex_on; g_nxr_bind_on = nxr_bind_base();
    if (g_nxr_tex_on) g_nxr_rbq = [NSMutableArray array];
    if (g_nxr_dump_dir) {
        char floor_s[64] = ""; if (g_nxr_min_dim) snprintf(floor_s, sizeof floor_s, " at least %ux%u", g_nxr_min_dim, g_nxr_min_dim);
        MLOG("DM_TEX_DUMP_DIR: 2D textures%s %s are saved once per content hash as %s/<hash>.png", floor_s,
             g_nxr_scene ? "that fragment shaders bind in the frame after each DM_CTL texdump_scene (DM_TEX_DUMP_SCENE: none at upload)" : "the game filled from its storage or by a whole buffer copy", g_nxr_dump_dir);
    }
    if (g_nxr_depth_on) MLOG("DM_EXPOSE_SCENE_DEPTH: the frame's scene depth in fragment texture slot %d of every render pass (a copy in the passes that attach it)", NXR_SLOT_SCENE_DEPTH);
    e = getenv("DM_EXPOSE_SCENE_GBUF");
    if (e && atoi(e) != 0) {
        int n = atoi(e);
        if (!g_nxr_depth_on || n < 1 || n > 7) MLOG("DM_EXPOSE_SCENE_GBUF=%s: ignored (it needs DM_EXPOSE_SCENE_DEPTH=1 and a colour attachment index from 1 to 7)", e);
        else { g_nxr_gbuf_n = n; MLOG("DM_EXPOSE_SCENE_GBUF: colour attachment %d of the scene depth's pass in fragment texture slot %d of every render pass that does not attach it (a 1x1 stand-in in the others)", n, NXR_SLOT_SCENE_GBUF); }
    }
    e = getenv("DM_HALF_RES_AO");
    if (e && atoi(e) != 0) {
        char bad[64]; nxr_ao_cfg c;
        int r = nxr_ao_cfg_parse(e, getenv("DM_HALF_RES_AO_TUNE"), getenv("DM_HALF_RES_AO_FS"), &c, bad, sizeof bad);
        if (!g_nxr_depth_on) MLOG("DM_HALF_RES_AO=%s: ignored (it needs DM_EXPOSE_SCENE_DEPTH=1)", e);
        else {
            if (r) MLOG("[RED] DM_HALF_RES_AO: '%s' of DM_HALF_RES_AO_TUNE or DM_HALF_RES_AO_FS is not a setting this host knows; it is left out", bad);
            g_nxr_aoc = c; g_nxr_ao_on = 1;
            char who[96]; if (c.nfs) snprintf(who, sizeof who, "the passes that draw with one of %d named fragment shaders", c.nfs); else snprintf(who, sizeof who, "every pass after the scene depth's that may read it");
            MLOG("DM_HALF_RES_AO: ambient occlusion at half the scene depth's size in fragment texture slot %d of %s (a 1x1 stand-in in the others); tan(fov/2) %g, radius %g, falloff %g, power %g, %u slices of %u steps, blur %u taps a side within 1/%g of the distance%s",
                 NXR_SLOT_HALF_AO, who, c.tan_fov, c.radius, c.falloff, c.power, c.slices, c.steps, c.taps, c.sharp, c.forward_z ? ", depth 0 near" : "");
        }
    }
    nxr_cam_start();
    nxr_grass_cull_start();   // DM_SHELL_GRASS_CULL: needs the camera table
    e = getenv("DM_HALF_RES_TEMPORAL");
    if (e && atoi(e) != 0) {
        if (!g_nxr_ao_on || !g_nxr_cam_on) MLOG("DM_HALF_RES_TEMPORAL=%s: ignored (it needs DM_HALF_RES_AO=1 and DM_CAMERA_BLOCK=1 with its table)", e);
        else { g_nxr_temporal = 1; MLOG("DM_HALF_RES_TEMPORAL: the half-size occlusion accumulated over up to %g frames (history where its depth is within %g of the distance, clipped to %g deviations of the 3x3 around it); fragment texture slot %d holds the accumulated result, slot %d last frame's", g_nxr_aoc.frames, g_nxr_aoc.depthtol, g_nxr_aoc.gamma, NXR_SLOT_HALF_AO, NXR_SLOT_HALF_PREV); }
    }
    e = getenv("DM_HALF_RES_SSGI");
    if (e && atoi(e) != 0) {
        char bad[64]; nxr_gi_cfg c; int r = nxr_gi_cfg_parse(e, getenv("DM_HALF_RES_SSGI_TUNE"), &c, bad, sizeof bad);
        if (!g_nxr_ao_on || !g_nxr_cam_on) MLOG("DM_HALF_RES_SSGI=%s: ignored (it needs DM_HALF_RES_AO=1 and DM_CAMERA_BLOCK=1 with its table)", e);
        else {
            if (r) MLOG("[RED] DM_HALF_RES_SSGI: '%s' of DM_HALF_RES_SSGI_TUNE is not a setting this host knows; it is left out", bad);
            g_nxr_gic = c; g_nxr_gi_on = 1;
            MLOG("DM_HALF_RES_SSGI: one bounce gathered from the frame's lit scene at half the scene depth's size in fragment texture slot %d of the passes DM_HALF_RES_AO serves (a 1x1 stand-in of no bounce in the others); %u rays of %u steps %s, reach %g of the distance, cone %g, "
                 "sources from luminance %g (full at %g, at most %g) of the scene times %g, G-buffer normals %s, key offset %g; accumulated over up to %g frames (clamp %g deviations, never under %g of the value)%s",
                 NXR_SLOT_HALF_GI, c.rays, c.steps, c.checker ? "for half the texels a frame, the halves in turn" : "for every texel", c.reach, c.cone, c.src_lo, c.src_hi, c.lclamp, c.exposure,
                 !g_nxr_gbuf_n || !c.normal ? "not used (DM_EXPOSE_SCENE_GBUF is off or normal=0): rebuilt from the depth" : c.normal == 1 ? "octahedral in xy" : "xyz * 2 - 1", c.zoff, c.frames, c.gamma, c.floor_k,
                 g_nxr_aoc.nfs ? "" : "; DM_HALF_RES_AO_FS is not set, so it is gathered again before every pass that may read it once the lit scene was drawn into");
        }
    }
    _Static_assert(NXR_FT_TEXTURES == 4 && NXR_SLOT_SCENE_GBUF == 4, "nxr_ft_slots");
    return nxr_ft_slots_gi(g_nxr_any, g_nxr_gbuf_n != 0, g_nxr_ao_on, g_nxr_temporal, g_nxr_gi_on);
}
static void nxr_slot_set(int i, uint64_t rid) { if (g_nxr_cur[i] == rid) return; g_nxr_cur[i] = rid; [g_ft setTexture:(MTLResourceID){rid} atIndex:(NSUInteger)(NXR_SLOT_SCENE_DEPTH + i)]; }
// The stand-ins, made at the first render pass: depth 1 (the far plane after the vertex shaders' depth rewrite), a flat normal and roughness 1, the colour ones with alpha 0
static void nxr_ready(void) {
    g_nxr_ready = 1;
    MTLTextureDescriptor *dd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float width:1 height:1 mipmapped:NO];
    dd.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; dd.storageMode = MTLStorageModePrivate;
    g_nxr_fb[0] = [g_dev newTextureWithDescriptor:dd];
    MTLTextureDescriptor *cd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    cd.usage = MTLTextureUsageShaderRead; cd.storageMode = MTLStorageModeShared;
    static const uint8_t flat[2][4] = {{128, 128, 255, 0}, {255, 255, 255, 0}};
    for (int i = 0; i < 2; i++) { g_nxr_fb[1 + i] = [g_dev newTextureWithDescriptor:cd]; [g_nxr_fb[1 + i] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:flat[i] bytesPerRow:4]; }
    if (!g_nxr_fb[0] || !g_nxr_fb[1] || !g_nxr_fb[2]) MDIE("cannot create the stand-in textures of the fragment texture slots");
    id<MTLCommandBuffer> cb = q_cb(); MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.depthAttachment.texture = g_nxr_fb[0]; rp.depthAttachment.loadAction = MTLLoadActionClear; rp.depthAttachment.clearDepth = 1; rp.depthAttachment.storeAction = MTLStoreActionStore;
    [[cb renderCommandEncoderWithDescriptor:rp] endEncoding]; [cb commit]; [cb waitUntilCompleted];
    for (int i = 0; i < 3; i++) { res_add(g_nxr_fb[i]); g_nxr_fb_rid[i] = g_nxr_fb[i].gpuResourceID._impl; nxr_slot_set(i, g_nxr_fb_rid[i]); }
    if (g_nxr_gbuf_n || g_nxr_ao_on) {   // DM_EXPOSE_SCENE_GBUF's stand-in: all 0 (with DM_HALF_RES_AO alone the table has the slot too, and no slot is left empty)
        static const uint8_t zero[4];
        g_nxr_fb[3] = [g_dev newTextureWithDescriptor:cd]; if (!g_nxr_fb[3]) MDIE("cannot create the stand-in texture of the scene G-buffer slot");
        [g_nxr_fb[3] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:zero bytesPerRow:4];
        res_add(g_nxr_fb[3]); g_nxr_fb_rid[3] = g_nxr_fb[3].gpuResourceID._impl; nxr_slot_set(3, g_nxr_fb_rid[3]);
    }
    if (g_nxr_ao_on) {   // DM_HALF_RES_AO's stand-in: visibility 1, key 0
        static const uint16_t open[2] = {0x3c00, 0};   // 1.0 as a 16-bit float
        MTLTextureDescriptor *ad = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRG16Float width:1 height:1 mipmapped:NO];
        ad.usage = MTLTextureUsageShaderRead; ad.storageMode = MTLStorageModeShared;
        g_nxr_fb[4] = [g_dev newTextureWithDescriptor:ad]; if (!g_nxr_fb[4]) MDIE("cannot create the stand-in texture of the half-resolution ambient occlusion slot");
        [g_nxr_fb[4] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:open bytesPerRow:4];
        res_add(g_nxr_fb[4]); g_nxr_fb_rid[4] = g_nxr_fb[4].gpuResourceID._impl; nxr_slot_set(4, g_nxr_fb_rid[4]);
    }
    if (g_nxr_temporal || g_nxr_gi_on) {   // DM_HALF_RES_TEMPORAL's stand-in: visibility 1, no key, no frames (with DM_HALF_RES_SSGI alone the table has the slot too)
        static const uint16_t none[4] = {0x3c00, 0, 0, 0};
        MTLTextureDescriptor *hd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:1 height:1 mipmapped:NO];
        hd.usage = MTLTextureUsageShaderRead; hd.storageMode = MTLStorageModeShared;
        g_nxr_fb[5] = [g_dev newTextureWithDescriptor:hd]; if (!g_nxr_fb[5]) MDIE("cannot create the stand-in texture of the half-resolution history slot");
        [g_nxr_fb[5] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:none bytesPerRow:8];
        res_add(g_nxr_fb[5]); g_nxr_fb_rid[5] = g_nxr_fb[5].gpuResourceID._impl; nxr_slot_set(5, g_nxr_fb_rid[5]);
    }
    if (g_nxr_gi_on) {   // DM_HALF_RES_SSGI's stand-in: no bounce
        static const uint16_t dark[4];
        MTLTextureDescriptor *gd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:1 height:1 mipmapped:NO];
        gd.usage = MTLTextureUsageShaderRead; gd.storageMode = MTLStorageModeShared;
        g_nxr_fb[6] = [g_dev newTextureWithDescriptor:gd]; if (!g_nxr_fb[6]) MDIE("cannot create the stand-in texture of the half-resolution bounce slot");
        [g_nxr_fb[6] replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:dark bytesPerRow:8];
        res_add(g_nxr_fb[6]); g_nxr_fb_rid[6] = g_nxr_fb[6].gpuResourceID._impl; nxr_slot_set(6, g_nxr_fb_rid[6]);
    }
    nxr_cam_ready();
    nxr_grass_ready();
}

// ---------- Texture dump ----------
static int nxr_png(const char *path, const uint8_t *rgba, size_t w, size_t h) {   // straight alpha, written beside the name and renamed so a reader never sees half a file
    char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.part", path);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rgba, w * h * 4, NULL);
    CGImageRef img = dp ? CGImageCreate(w, h, 8, 32, w * 4, cs, (CGBitmapInfo)kCGImageAlphaLast | kCGBitmapByteOrderDefault, dp, NULL, false, kCGRenderingIntentDefault) : NULL;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)tmp, (CFIndex)strlen(tmp), false);
    CGImageDestinationRef dst = url ? CGImageDestinationCreateWithURL(url, (__bridge CFStringRef)UTTypePNG.identifier, 1, NULL) : NULL;
    int ok = 0;
    if (img && dst) { CGImageDestinationAddImage(dst, img, NULL); ok = CGImageDestinationFinalize(dst) && !rename(tmp, path); }
    if (dst) CFRelease(dst); if (url) CFRelease(url); CGImageRelease(img); CGDataProviderRelease(dp); CGColorSpaceRelease(cs);
    return ok;
}
// Before the hooks' own command buffers: no encoder of the host's open, and everything encoded so far run. Only where a render pass may be ended (nxr_pass_open)
static void nxr_gpu_settle(void) { rp_end(); if (g_blit) { enc_b_end(g_blit); g_blit = nil; } mtl_finish_gpu(); }
// The queued textures, once their uploads have run: level 0 drawn into RGBA8 (an sRGB texture into RGBA8 sRGB, so the file holds its stored values) and read back
static void nxr_dump_flush(void) {
    static id<MTLRenderPipelineState> ps[2]; static id<MTLSamplerState> sp; static int failed;
    NSArray *list = [g_nxr_pend copy]; [g_nxr_pend removeAllObjects];
    if (failed) return;
    nxr_gpu_settle();
    if (!ps[0]) {
        static const char *src_msl =
            "#include <metal_stdlib>\nusing namespace metal;\n"
            "struct V { float4 p [[position]]; float2 uv; };\n"
            "vertex V vs(uint id [[vertex_id]]) { float2 uv = float2((id << 1) & 2, id & 2); V o; o.p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1); o.uv = uv; return o; }\n"
            "fragment float4 fs(V in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) { return t.sample(s, in.uv, level(0)); }\n";
        NSError *e = nil; id<MTLLibrary> lib = dev_lib(@(src_msl), &e);
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [lib newFunctionWithName:@"vs"]; d.fragmentFunction = [lib newFunctionWithName:@"fs"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm; ps[0] = dev_rps(d, &e);
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm_sRGB; ps[1] = dev_rps(d, &e);
        sp = [g_dev newSamplerStateWithDescriptor:[MTLSamplerDescriptor new]];
        if (!ps[0] || !ps[1] || !sp) { failed = 1; MLOG("[RED] DM_TEX_DUMP_DIR: the dump pipeline failed: %s", e.localizedDescription.UTF8String); return; }
    }
    char mp[1100]; snprintf(mp, sizeof mp, "%s/manifest.tsv", g_nxr_dump_dir);
    FILE *mf = fopen(mp, "a"); if (mf && !ftello(mf)) fputs("hash\twidth\theight\tlevels\tnvn_format\tmetal_format\tsrgb\n", mf);
    unsigned nok = 0;
    for (NSArray *e in list) @autoreleasepool {   // a scene load queues thousands: each one's readback texture and buffer (16 MB at 2048x2048) go before the next
        id<MTLTexture> t = e[0]; uint64_t hash = [e[1] unsignedLongLongValue]; int srgb = nxr_pf_is_srgb((uint32_t)t.pixelFormat);
        NSUInteger w = t.width, h = t.height;
        MTLTextureDescriptor *od = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
        od.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead; od.storageMode = MTLStorageModePrivate;
        id<MTLTexture> o = [g_dev newTextureWithDescriptor:od]; id<MTLBuffer> buf = [g_dev newBufferWithLength:w * h * 4 options:MTLResourceStorageModeShared];
        if (!o || !buf) { MLOG("[RED] DM_TEX_DUMP_DIR: no memory for a %lux%lu readback", (unsigned long)w, (unsigned long)h); continue; }
        id<MTLCommandBuffer> cb = q_cb(); MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
        rp.colorAttachments[0].texture = o; rp.colorAttachments[0].loadAction = MTLLoadActionDontCare; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps[srgb]]; [en setFragmentTexture:t atIndex:0]; [en setFragmentSamplerState:sp atIndex:0];
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [en endEncoding];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        [b copyFromTexture:o sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:buf destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:w * h * 4];
        [b endEncoding]; [cb commit]; [cb waitUntilCompleted];
        char path[1100]; snprintf(path, sizeof path, "%s/%016llx.png", g_nxr_dump_dir, (unsigned long long)hash);
        if (cb.status != MTLCommandBufferStatusCompleted || !nxr_png(path, buf.contents, w, h)) { static int nl; if (nl++ < 8) MLOG("[RED] DM_TEX_DUMP_DIR: %s was not written", path); continue; }
        if (mf) fprintf(mf, "%016llx\t%lu\t%lu\t%d\t%#x\t%lu\t%d\n", (unsigned long long)hash, (unsigned long)w, (unsigned long)h, [e[3] intValue], [e[2] intValue], (unsigned long)t.pixelFormat, srgb);
        nok++;
    }
    if (mf) fclose(mf);
    static uint64_t total; total += nok; MLOG("DM_TEX_DUMP_DIR: %u textures saved (%llu in this run)", nok, (unsigned long long)total);
}

// ---------- Upload: the hash, the dump request and the override ----------
static void nxr_dump_want(id<MTLTexture> mt, uint64_t hash, uint32_t fmt, int levels) {   // once per hash, and not when its file is there from an earlier run
    if ([g_nxr_seen containsObject:@(hash)]) return;
    [g_nxr_seen addObject:@(hash)];
    char path[1100]; snprintf(path, sizeof path, "%s/%016llx.png", g_nxr_dump_dir, (unsigned long long)hash);
    if (access(path, F_OK)) { if (!g_nxr_pend.count) g_nxr_pend_frame = atomic_load(&g_cur_frame); [g_nxr_pend addObject:@[mt, @(hash), @(fmt), @(levels)]]; }
}
static NxrOv *nxr_override(uint64_t hash) {
    NSNumber *key = @(hash); int have = g_nxr_have[key].intValue; if (!have) return nil;
    NxrOv *ov = g_nxr_ov[key]; if (ov) return ov;
    ov = [NxrOv new]; g_nxr_ov[key] = ov;   // kept even when a file fails to load: one log line, not one per upload
    ov->hash = hash; atomic_fetch_add(&g_nxr_ovs_matched[0], 1); atomic_fetch_add(&g_nxr_ovs_matched[1], 1);
    static const char *kind[3] = {"albedo", "normal", "rough"}; char path[1100];
    for (int k = 0; k < 3; k++) { if (!(have >> k & 1)) continue;
        snprintf(path, sizeof path, "%s/%016llx_%s.ktx2", g_nxr_ovr_dir, (unsigned long long)hash, kind[k]);
        id<MTLTexture> t = nxr_ktx2_load(path, k != 0); if (!t) continue;   // the albedo as its file declares; the maps as linear data
        if (k == 0) ov->albedo = t; else if (k == 1) { ov->normal = t; ov->n_rid = t.gpuResourceID._impl; } else { ov->rough = t; ov->r_rid = t.gpuResourceID._impl; }
    }
    static int nl; if (nl++ < 16) MLOG("texture override %016llx%s: albedo %lux%lu levels %lu%s%s", (unsigned long long)hash, nl == 16 ? " (the last one listed: DM_CTL ovrstats and the exit count them all)" : "", (unsigned long)ov->albedo.width, (unsigned long)ov->albedo.height,
                                       (unsigned long)ov->albedo.mipmapLevelCount, ov->normal ? ", normal" : "", ov->rough ? ", roughness" : "");
    return ov;
}
static NxrSt *nxr_st(__unsafe_unretained id<MTLTexture> root) {
    NxrSt *st = objc_getAssociatedObject(root, &g_nxr_skey);
    if (!st) { st = [NxrSt new]; objc_setAssociatedObject(root, &g_nxr_skey, st, OBJC_ASSOCIATION_RETAIN_NONATOMIC); }
    return st;
}
// The texture's level 0 is about to hold, or holds, other bytes: its hash goes, and with it its override, its dump not yet taken and its place in a frame being collected
static void nxr_forget(__unsafe_unretained id<MTLTexture> mt) {
    NxrSt *st = objc_getAssociatedObject(mt, &g_nxr_skey); if (!st || !st->hashed) return;
    st->hashed = 0;
    if (g_nxr_ovr_on) objc_setAssociatedObject(mt, &g_nxr_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (g_nxr_grass_on) objc_setAssociatedObject(mt, &g_nxr_gkey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (g_nxr_dump_dir) {
        objc_setAssociatedObject(mt, &g_nxr_hkey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        for (NSUInteger i = 0; i < g_nxr_pend.count; i++) if (g_nxr_pend[i][0] == mt) { [g_nxr_seen removeObject:g_nxr_pend[i][1]]; [g_nxr_pend removeObjectAtIndex:i--]; }
        if (g_nxr_cap_on) for (NSNumber *k in g_nxr_cap.allKeys) if (g_nxr_cap[k][0] == mt) [g_nxr_cap removeObjectForKey:k];
    }
}
// The texture's level 0 has this hash: the one place a hash is tied to a texture, whichever of the three ways found it. small: under DM_TEX_DUMP_MIN_DIM, hashed for an override only
static void nxr_hashed(id<MTLTexture> mt, uint64_t hash, uint32_t fmt, int levels, int small) {
    nxr_st(mt)->hashed = 1;
    if (g_nxr_ovr_on) { NxrOv *ov = nxr_override(hash); if (ov) objc_setAssociatedObject(mt, &g_nxr_key, ov, OBJC_ASSOCIATION_RETAIN_NONATOMIC); }
    if (g_nxr_grass_on) { NxrGrass *g = g_nxr_grass[@(hash)]; if (g) { objc_setAssociatedObject(mt, &g_nxr_gkey, g, OBJC_ASSOCIATION_RETAIN_NONATOMIC); if (!g->seen++) MLOG("DM_SHELL_GRASS: texture %016llx is in use (%ux%u)", (unsigned long long)hash, (unsigned)mt.width, (unsigned)mt.height); } }
    if (g_nxr_dump_dir && !small) {
        objc_setAssociatedObject(mt, &g_nxr_hkey, @[@(hash), @(fmt), @(levels)], OBJC_ASSOCIATION_RETAIN_NONATOMIC);   // for texdump_scene
        if (!g_nxr_scene) nxr_dump_want(mt, hash, fmt, levels);
    }
}
// The textures the hooks take: 2D, single-sampled, a float-class Metal format (normalized, float or block-compressed). *bpb: bytes of a block of *bw x *bh texels
static int nxr_kind_ok(const tex_t *t, __unsafe_unretained id<MTLTexture> mt, int *bw, int *bh, int *bpb) {
    MTLPixelFormat pf = mt.pixelFormat; *bpb = nvn_fmt_bpb(t->d.format, bw, bh);
    return t->d.target == NVN_TEXTURE_TARGET_2D && t->d.samples <= 1 && *bpb && mt.textureType == MTLTextureType2D && !nxr_pf_ds(pf) && mtl_pf_dpf(pf) == NVN_DPF_FLOAT;
}
static inline int nxr_small(uint32_t w, uint32_t h) { return g_nxr_min_dim && (w < g_nxr_min_dim || h < g_nxr_min_dim); }   // DM_TEX_DUMP_MIN_DIM: no dump, and no hash unless an override may want it
// A texture just uploaded from the game's storage (submit thread): mt holds, or will hold once the upload batch runs, the bytes at t->mem. *count: the uploads of this storage
// so far. Three places in nvn_mtl.m call it, one for each way the storage's bytes reach a host texture:
//   - tex_mtl_: the first upload of a texture the CPU wrote before its first use, and each re-upload after the CPU writes it again (NvPkg, which keeps the count);
//   - tex_init_fill: a texture made on first use and filled once from its storage, in a pool the CPU cannot access or does not cache, or flushed by the CPU first. Only storage
//     that holds something is taken: a new texture over zeroed storage is not filled from it, and what a copy then puts there is nxr_copied's.
static void nxr_uploaded(const tex_t *t, id<MTLTexture> mt, uint8_t *count) {
    if (!mt) return;
    nxr_forget(mt);   // a reused texture object: what its earlier content had goes
    if (*count >= NXR_REUP_MAX) { nxr_st(mt)->skip = 1; return; }
    ++*count;
    int bw, bh, bpb;
    if (!nxr_kind_ok(t, mt, &bw, &bh, &bpb)) return;
    if ((t->pool && nvn_sparse_pool(t->pool)) || !t->mem || !nvn_host_readable((uint64_t)(uintptr_t)t->mem, t->L.size)) return;
    uint32_t w, h; tex_lsize(t, 0, &w, &h, NULL);
    int small = nxr_small(w, h);
    if (small && !g_nxr_ovr_on) return;
    size_t pitch = (size_t)((w + (uint32_t)bw - 1) / (uint32_t)bw) * (size_t)bpb, rows = (h + (uint32_t)bh - 1) / (uint32_t)bh, n = pitch * rows;
    uint8_t *px = malloc(n ? n : 1); if (!px) return;
    int ok = 1;
    if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {
        size_t srow = tex_linear_row(t); ok = srow >= pitch && srow * rows <= t->L.size;
        for (size_t r = 0; ok && r < rows; r++) memcpy(px + r * pitch, (const uint8_t *)t->mem + r * srow, pitch);
    } else ok = !nvn_deswizzle(&t->d, 0, 0, t->mem, px, pitch);
    uint64_t hash = ok ? nxr_xxh64(px, n, 0) : 0; free(px);
    if (!ok) return;
    g_nxr_nhash[0]++; nxr_hashed(mt, hash, t->d.format, t->d.levels, small);
}
// A buffer -> texture copy into level `level` of mt, as copy_b2t encodes it (submit thread). src: the copy's source as the game laid it out, rows `row` bytes apart in an
// image of `img` bytes, before any reordering for Metal: for a block-linear texture these are the rows its storage holds once deswizzled, so the hash is the one
// nxr_uploaded would take of the same texture. Only a copy of the whole of level 0 of a 2D texture is hashed. Fire Emblem: Three Houses makes its model and environment
// textures (up to 2048x2048 BC1 / BC3, 4096x512) in CPU_NO_ACCESS pools, whose storage the CPU cannot write, so it can only fill them on the GPU; their storage is zeros
// when the host makes the texture, so tex_init_fill takes nothing from it, and with copies unhooked a monastery frame bound 1 hashed texture and 1485 bindings without
// one. That its fill is one whole copy per level is inferred, not yet seen in a run (docs/nxremix_hooks_proposal.md, Texture dump). A copy of part of level 0 only takes
// the hash away: such a texture is hashed when a fragment shader binds it (nxr_rb_want).
// The bytes are read here, when the copy is encoded; the GPU reads them when it runs. A game that rewrites its staging buffer in between gets a hash of what was there now,
// as the host's own store of the copy into the texture's storage does (gsb_store_buf)
static void nxr_copied(const tex_t *t, __unsafe_unretained id<MTLTexture> mt, unsigned level, unsigned layer, int nz, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    if (level || !mt) return;
    while (mt.parentTexture) mt = mt.parentTexture;
    nxr_forget(mt);
    NxrSt *st = objc_getAssociatedObject(mt, &g_nxr_skey); if (st && st->skip) return;
    int bw, bh, bpb; uint32_t w, h; tex_lsize(t, 0, &w, &h, NULL);
    if (layer || nz != 1 || r->xoffset || r->yoffset || (uint32_t)r->width != w || (uint32_t)r->height != h || mt.width != w || mt.height != h || !src || !nxr_kind_ok(t, mt, &bw, &bh, &bpb)) return;
    if (!st) st = nxr_st(mt);
    if (st->ncopy >= NXR_REUP_MAX) { st->skip = 1; return; }
    st->ncopy++;
    int small = nxr_small(w, h);
    if (small && !g_nxr_ovr_on) return;
    size_t pitch = (size_t)((w + (uint32_t)bw - 1) / (uint32_t)bw) * (size_t)bpb, rows = (h + (uint32_t)bh - 1) / (uint32_t)bh;
    uint64_t hash;
    if (!rows || row < pitch || row * (rows - 1) + pitch > img || nxr_hash_rows(src, row, pitch, rows, &hash)) return;
    if (!g_nxr_nhash[1]++) MLOG("texture hash: first one taken from a buffer copy's source: ser=%llu %ux%u format %#x, %016llx", (unsigned long long)t->serial, w, h, t->d.format, (unsigned long long)hash);
    nxr_hashed(mt, hash, t->d.format, t->d.levels, small);
}
// Level 0 of mt was written on the GPU in some other way (a copy of part of it, a texture copy, a clear: ua_note_write's callers, submit thread)
static void nxr_gpu_wrote(__unsafe_unretained id<MTLTexture> mt) { while (mt.parentTexture) mt = mt.parentTexture; nxr_forget(mt); }

// ---------- Readback: the hash of a texture a fragment shader binds and nothing above hashed ----------
// The fallback for whatever fills a texture in a way the two hooks above do not see whole: level 0 in pieces, a texture copy, a compute pass. A binding only queues the
// texture (nxr_rb_want, inside a render pass: nothing is read there). At the first render pass open of the next frame, the pass before ended, the queue is read back
// (nxr_rb_flush): everything encoded so far is run, then level 0 of each queued texture is copied into a buffer and hashed, NXR_RB_BATCH bytes per wait. So a texture
// first bound in frame F has its hash, its override and its place in a texdump_scene frame from frame F + 1. This is a wait on the GPU in each frame that binds new
// unhashed textures; a texture is read back NXR_RB_MAX times at most (a later GPU write takes the hash away again), and never when a render pass attached it.
// Only where the host texture holds the game's own bytes: the Metal format's block is as large as the NVN format's and no channel order was changed on the way in
// (rb_copy_shift). t: the game's description of the texture the binding names
static void nxr_rb_want(__unsafe_unretained id<MTLTexture> root, const tex_t *t) {
    NxrSt *st = nxr_st(root); if (st->hashed || st->queued || st->skip || st->rt || st->norb) return;
    int bw, bh, bpb; uint32_t w, h;
    if (!t || !nxr_kind_ok(t, root, &bw, &bh, &bpb) || root.sampleCount > 1 || root.arrayLength != 1 || root.buffer || rb_copy_shift(t, root) || mtl_pf_block_bytes(root.pixelFormat) != (size_t)bpb) { st->norb = 1; return; }
    tex_lsize(t, 0, &w, &h, NULL);
    if (root.width != w || root.height != h) { st->norb = 1; return; }   // a host texture of another shape than the game's (levels shared with a larger one)
    int small = nxr_small(w, h);
    if (small && !g_nxr_ovr_on) { st->norb = 1; return; }
    if (st->nrb >= NXR_RB_MAX) { st->skip = 1; return; }
    size_t pitch = (size_t)((w + (uint32_t)bw - 1) / (uint32_t)bw) * (size_t)bpb, rows = (h + (uint32_t)bh - 1) / (uint32_t)bh;
    if (!g_nxr_rbq.count) g_nxr_rbq_frame = atomic_load(&g_cur_frame);
    st->queued = 1; [g_nxr_rbq addObject:@[root, @(t->d.format), @(t->d.levels), @(pitch), @(rows), @(small)]];
}
static void nxr_rb_flush(void) {   // from nxr_pass_open only: no render encoder is open there
    NSArray<NSArray *> *list = [g_nxr_rbq copy]; [g_nxr_rbq removeAllObjects];
    nxr_gpu_settle();
    unsigned nok = 0, nbad = 0; NSUInteger i = 0;
    while (i < list.count) @autoreleasepool {
        NSMutableArray *todo = [NSMutableArray array]; size_t bytes = 0;   // @[entry, buffer]
        id<MTLCommandBuffer> cb = q_cb(); id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        for (; i < list.count && (!todo.count || bytes < NXR_RB_BATCH); i++) {
            NSArray *e = list[i]; id<MTLTexture> t = e[0]; NxrSt *st = nxr_st(t); st->queued = 0;
            if (st->hashed || st->skip || st->rt) continue;   // hashed since by a whole copy, or attached
            size_t pitch = [e[3] unsignedLongValue], rows = [e[4] unsignedLongValue];
            id<MTLBuffer> buf = [g_dev newBufferWithLength:pitch * rows options:MTLResourceStorageModeShared];
            if (!buf) { st->norb = 1; nbad++; continue; }
            nxr_level0_to_buffer(b, t, buf, 0, pitch, rows); bytes += pitch * rows; [todo addObject:@[e, buf]];
        }
        [b endEncoding]; [cb commit]; [cb waitUntilCompleted];
        int ok = cb.status == MTLCommandBufferStatusCompleted;
        for (NSArray *p in todo) {
            NSArray *e = p[0]; id<MTLTexture> t = e[0]; id<MTLBuffer> buf = p[1]; NxrSt *st = nxr_st(t);
            if (!ok) { st->norb = 1; nbad++; continue; }
            st->nrb++; g_nxr_nhash[2]++; nok++;
            nxr_hashed(t, nxr_xxh64(buf.contents, buf.length, 0), [e[1] unsignedIntValue], [e[2] intValue], [e[5] intValue]);
        }
    }
    static int nl; if (nbad || nl++ < 8 || !(g_nxr_nhash[2] & (g_nxr_nhash[2] - 1)))
        MLOG("%stexture hash: %u textures read back at frame %llu (%llu in this run), %u could not be", nbad ? "[RED] " : "", nok, (unsigned long long)atomic_load(&g_cur_frame), (unsigned long long)g_nxr_nhash[2], nbad);
}

// ---------- DM_CTL texdump_scene: the textures of one frame ----------
// Any thread (hle_hid.c ctl_main). The frame after the one going on when the submit thread next opens a game render pass is collected: every 2D texture a fragment shader's
// argument block binds in it (encode_args_full re-encodes each block at least once per pass, so a pass's every binding is seen), once per hash, then dumped as the upload
// path would, skipping hashes saved before. A texture with no hash when bound is queued for its readback (nxr_rb_want) and looked up again when the frame is closed, the
// readbacks done. Textures under DM_TEX_DUMP_MIN_DIM, render targets and those that cannot be read back stay unhashed and are counted, not dumped. The dump is one wait on
// the GPU and one PNG per texture
void dm_gfx_texdump_scene(void) {
    if (!g_nxr_dump_dir) { MLOG("[RED] DM_CTL texdump_scene: DM_TEX_DUMP_DIR is not set"); return; }
    atomic_store(&g_nxr_cap_req, 1); MLOG("DM_CTL: the fragment textures of the next frame -> %s", g_nxr_dump_dir);
}
static void nxr_cap_note(__unsafe_unretained id<MTLTexture> root) {   // a 2D texture a fragment binding resolves to, during the frame being collected
    NSArray *h = objc_getAssociatedObject(root, &g_nxr_hkey);
    if (!h) { [g_nxr_cap_miss addObject:root]; return; }
    if (!g_nxr_cap[h[0]]) g_nxr_cap[h[0]] = @[root, h[0], h[1], h[2]];
}
static void nxr_cap_step(uint64_t f) {   // at each game render pass open, before pending dumps are flushed
    if (atomic_exchange(&g_nxr_cap_req, 0) && g_nxr_cap_frame == ~0ull) g_nxr_cap_frame = f + 1;
    if (g_nxr_cap_frame == ~0ull || f < g_nxr_cap_frame) return;
    if (!g_nxr_cap_on) { g_nxr_cap_frame = f; g_nxr_cap_on = 1; g_nxr_bind_on = 1; [g_nxr_cap removeAllObjects]; [g_nxr_cap_miss removeAllObjects]; return; }   // the first pass of that frame or later
    if (f == g_nxr_cap_frame) return;
    NSUInteger late = 0, miss = 0;   // bound with no hash: read back since (nxr_pass_open runs nxr_rb_flush before this), or still without one
    for (id<MTLTexture> t in g_nxr_cap_miss) { NSArray *h = objc_getAssociatedObject(t, &g_nxr_hkey); if (!h) { miss++; continue; } late++; if (!g_nxr_cap[h[0]]) g_nxr_cap[h[0]] = @[t, h[0], h[1], h[2]]; }
    int was_empty = !g_nxr_pend.count; NSUInteger before = g_nxr_seen.count, nb = g_nxr_cap.count;
    for (NSArray *e in g_nxr_cap.allValues) nxr_dump_want(e[0], [e[1] unsignedLongLongValue], [e[2] unsignedIntValue], [e[3] intValue]);
    if (was_empty && g_nxr_pend.count) g_nxr_pend_frame = g_nxr_cap_frame;   // their uploads ran before that frame drew them: flushed at once
    MLOG("DM_CTL texdump_scene: frame %llu bound %lu hashed 2D textures in fragment shaders (%lu of them hashed by readback after the frame), %lu not saved before; %lu textures had no hash%s; "
         "hashed in this run: %llu from storage, %llu from whole buffer copies, %llu by readback", (unsigned long long)g_nxr_cap_frame, (unsigned long)nb, (unsigned long)late,
         (unsigned long)(g_nxr_seen.count - before), (unsigned long)miss, g_nxr_min_dim ? " (render targets, DM_TEX_DUMP_MIN_DIM or not hashable)" : " (render targets or not hashable)",
         (unsigned long long)g_nxr_nhash[0], (unsigned long long)g_nxr_nhash[1], (unsigned long long)g_nxr_nhash[2]);
    [g_nxr_cap removeAllObjects]; [g_nxr_cap_miss removeAllObjects]; g_nxr_cap_on = 0; g_nxr_bind_on = nxr_bind_base(); g_nxr_cap_frame = ~0ull;
}

// ---------- Override coverage: DM_CTL ovrstats and the exit's summary ----------
static void nxr_ovs_count(NxrOv *ov, int w) {
    atomic_fetch_add(&g_nxr_ovs_bound[w], 1);
    if (ov->albedo) atomic_fetch_add(&g_nxr_ovs_alb[w], 1);
    if (ov->normal) atomic_fetch_add(&g_nxr_ovs_nrm[w], 1);
    if (ov->rough) atomic_fetch_add(&g_nxr_ovs_rgh[w], 1);
}
static void nxr_ovs_note(NxrOv *ov) {   // submit thread
    if (!ov->bound) { ov->bound = 1; ov->first_frame = atomic_load(&g_cur_frame); [g_nxr_ovs_list addObject:ov]; nxr_ovs_count(ov, 0); }
    ov->epoch = g_nxr_ovs_epoch; nxr_ovs_count(ov, 1);
}
static void nxr_ovs_log(const char *who, int w) {
    MLOG("%s: texture overrides %s: %llu of %llu override textures bound in fragment shaders (albedo %llu, normal map %llu, roughness map %llu), %llu matched a game texture; "
         "the folder: %llu albedo, %llu normal, %llu roughness files", who, w ? "since the last ovrstats" : "in this run",
         (unsigned long long)atomic_load(&g_nxr_ovs_bound[w]), (unsigned long long)g_nxr_ovf_tex, (unsigned long long)atomic_load(&g_nxr_ovs_alb[w]),
         (unsigned long long)atomic_load(&g_nxr_ovs_nrm[w]), (unsigned long long)atomic_load(&g_nxr_ovs_rgh[w]), (unsigned long long)atomic_load(&g_nxr_ovs_matched[w]),
         (unsigned long long)g_nxr_ovf[0], (unsigned long long)g_nxr_ovf[1], (unsigned long long)g_nxr_ovf[2]);
}
// Any thread (hle_hid.c ctl_main): "ovrstats [path]". Taken at the submit thread's next game render pass (nxr_ovs_step), so the list is read where it is written
void dm_gfx_ovrstats(const char *path) {
    if (!g_nxr_ovr_on) { MLOG("[RED] DM_CTL ovrstats: DM_TEX_OVERRIDE_DIR is not set"); return; }
    pthread_mutex_lock(&g_nxr_ovs_mu); strlcpy(g_nxr_ovs_path, path ? path : "", sizeof g_nxr_ovs_path); pthread_mutex_unlock(&g_nxr_ovs_mu);
    atomic_store(&g_nxr_ovs_req, 1);
}
// The window's and the run's counts, then a new window. With a path, one row per override bound in the run: hash, the files it has, the frame it was first bound in, and
// whether it was bound in the window that just closed (a scene's coverage: ovrstats, go there, ovrstats <path>)
static void nxr_ovs_step(void) {
    if (!atomic_exchange(&g_nxr_ovs_req, 0)) return;
    char path[1024]; pthread_mutex_lock(&g_nxr_ovs_mu); strlcpy(path, g_nxr_ovs_path, sizeof path); pthread_mutex_unlock(&g_nxr_ovs_mu);
    nxr_ovs_log("DM_CTL ovrstats", 1); nxr_ovs_log("DM_CTL ovrstats", 0);
    if (path[0]) {
        char tmp[1100]; snprintf(tmp, sizeof tmp, "%s.part", path); FILE *f = fopen(tmp, "w");
        if (!f) MLOG("[RED] DM_CTL ovrstats: cannot write %s", path);
        else {
            fputs("hash\talbedo\tnormal\trough\tfirst_frame\tin_window\n", f);
            for (NxrOv *ov in g_nxr_ovs_list) fprintf(f, "%016llx\t%d\t%d\t%d\t%llu\t%d\n", (unsigned long long)ov->hash, ov->albedo != nil, ov->normal != nil, ov->rough != nil,
                                                    (unsigned long long)ov->first_frame, ov->epoch == g_nxr_ovs_epoch);
            fclose(f); if (rename(tmp, path)) MLOG("[RED] DM_CTL ovrstats: cannot write %s", path); else MLOG("DM_CTL ovrstats: %lu bound overrides -> %s", (unsigned long)g_nxr_ovs_list.count, path);
        }
    }
    g_nxr_ovs_epoch++;
    atomic_store(&g_nxr_ovs_bound[1], 0); atomic_store(&g_nxr_ovs_alb[1], 0); atomic_store(&g_nxr_ovs_nrm[1], 0); atomic_store(&g_nxr_ovs_rgh[1], 0); atomic_store(&g_nxr_ovs_matched[1], 0);
}
// The graceful exit (hle_nvn.c dm_gfx_quit_begin): the run's counts only, which are atomics (the submit thread may still be drawing)
static void nxr_ovrstats_exit(void) { if (g_nxr_ovr_on) nxr_ovs_log("exit", 0); }

// ---------- Draw: the override in place of the game's texture, and its maps ----------
// *tp: the 2D texture a fragment binding resolved to (called with an override folder, or while texdump_scene collects a frame); tx: the game's description of it, NULL when unknown. With an albedo override for its content, *tp and *rid become the override, read through the game view's swizzle and
// with its sRGB decoding. pbr[0] / pbr[1] take the normal / roughness map of the first binding that has one, pbr[2] the grass.tsv entry of the first that has one (DM_SHELL_GRASS)
// and pbr[3] a bit for the texture register (reg, -1 when the binding has none) of each that has one
static void nxr_bind(__unsafe_unretained id<MTLTexture> *tp, uint64_t *rid, uint64_t pbr[4], const tex_t *tx, int reg) {
    __unsafe_unretained id<MTLTexture> t = *tp, root = t; NSUInteger lv = 0;
    while (root.parentTexture) { lv += root.parentRelativeLevel; root = root.parentTexture; }
    nxr_rb_want(root, tx);   // no hash yet: queued for its readback after this pass (nothing is read here)
    if (g_nxr_cap_on) nxr_cap_note(root);   // texdump_scene: the game's own texture, before any override
    if (!g_nxr_ovr_on) return;
    if (g_nxr_grass_on) { uint64_t g = (uint64_t)(uintptr_t)(__bridge void *)objc_getAssociatedObject(root, &g_nxr_gkey);   // unretained: g_nxr_grass keeps every entry for the run
        if (g) { if (!pbr[2]) pbr[2] = g; if (reg >= 0 && reg < 32) pbr[3] |= 1ull << reg; } }
    NxrOv *ov = objc_getAssociatedObject(root, &g_nxr_key); if (!ov) return;
    if (__builtin_expect(ov->epoch != g_nxr_ovs_epoch, 0)) nxr_ovs_note(ov);   // the first binding of this override in this ovrstats window
    if (ov->n_rid && !pbr[0]) pbr[0] = ov->n_rid;
    if (ov->r_rid && !pbr[1]) pbr[1] = ov->r_rid;
    if (!ov->albedo || lv) return;   // a view that starts below level 0 names levels the override does not have one for one
    MTLPixelFormat pf = (MTLPixelFormat)nxr_pf_as((uint32_t)ov->albedo.pixelFormat, nxr_pf_is_srgb((uint32_t)t.pixelFormat)); MTLTextureSwizzleChannels sw = t.swizzle;   // the game view's decoding, not the file's
    uint64_t key = (uint64_t)pf << 32 | (uint64_t)sw.red << 24 | (uint64_t)sw.green << 16 | (uint64_t)sw.blue << 8 | sw.alpha;
    for (int i = 0; i < ov->nvar; i++) if (ov->var_key[i] == key) { if (ov->var_t[i]) { *tp = ov->var_t[i]; *rid = ov->var_t[i].gpuResourceID._impl; } return; }   // nil: no such view, the game's own texture is drawn
    if (ov->nvar >= 4) return;   // more views of one texture than expected: the game's own texture is drawn
    id<MTLTexture> v = ov->albedo;
    if (pf != v.pixelFormat || sw.red != MTLTextureSwizzleRed || sw.green != MTLTextureSwizzleGreen || sw.blue != MTLTextureSwizzleBlue || sw.alpha != MTLTextureSwizzleAlpha)
        v = [ov->albedo newTextureViewWithPixelFormat:pf textureType:MTLTextureType2D levels:NSMakeRange(0, ov->albedo.mipmapLevelCount) slices:NSMakeRange(0, 1) swizzle:sw];
    if (!v) { RED_ONCE(217, "texture override: no view of Metal format %lu for an override of format %lu", (unsigned long)pf, (unsigned long)ov->albedo.pixelFormat); ov->var_key[ov->nvar] = key; ov->var_t[ov->nvar++] = nil; return; }
    ov->var_key[ov->nvar] = key; ov->var_t[ov->nvar++] = v;
    *tp = v; *rid = v.gpuResourceID._impl;
}
// Before a draw whose fragment arguments are sh's block: the maps that block's textures have, or the stand-ins
static inline void nxr_pbr_apply(const uint64_t pbr[2]) {
    if (!g_nxr_ready) return;
    nxr_slot_set(1, pbr[0] ? pbr[0] : g_nxr_fb_rid[1]); nxr_slot_set(2, pbr[1] ? pbr[1] : g_nxr_fb_rid[2]);
}

// ---------- Render pass: the scene depth ----------
// The scene depth is the depth attachment of the pass so far in the frame with the most colour targets, then the largest, then the latest, among passes that draw colour and
// depth: a G-buffer pass before a shadow pass that also writes a colour target, however large the shadow map (Fire Emblem: Three Houses draws its 1024x1024 shadow depth beside
// an R32Float target, and its G-buffer has four). Level 0 of a single-sampled 2D texture only.
// A pass that does not attach it reads the texture itself. A pass that attaches it (Three Houses' tone mapping and interface passes keep the scene depth attached) cannot, and
// reads a copy, taken as that pass opens. It is taken again only when both hold:
//   - a pass that had the scene depth attached wrote depth since the copy: a depth clear (the pass's load action or a clear triangle) or a draw with the depth test and depth
//     writes on, which is what fb_prepare records in g_fb_dwrote for the host's own same-pass depth reads. A pass that only tests against it (the interface, a decal pass) does
//     not. With DM_NVN_FB_SNAP=0 fb_prepare records nothing, so every pass that attached it counts as a writer;
//   - the opening pass is not the one before it going on: the host ends and reopens a long pass on the same targets (DM_NVN_PASS_SPLIT, a mid-pass copy, a compute
//     dispatch), and NVN has no passes, only the targets the game set, so those draws keep the copy the first part opened with, as they would unsplit
static id<MTLTexture> g_nxr_dsnap; static int g_nxr_dsnap_stale = 1, g_nxr_dsnap_valid, g_nxr_depth_att; static uint64_t g_nxr_depth_rank, g_nxr_dsnaps, g_nxr_dsnap_kept; static const void *g_nxr_last_c0, *g_nxr_last_d; static uint64_t g_nxr_last_nc;   // last_*: the targets of the game pass opened before this one
static id<MTLTexture> g_nxr_lit, g_nxr_lit_open; static int g_nxr_gi_stale = 1, g_nxr_gi_valid;   // DM_HALF_RES_SSGI: the frame's lit scene so far, and the open pass's own target if it may become that (Half-resolution bounce); it was drawn into since the bounce was gathered; the bounce was gathered in this frame
static int g_nxr_ao_stale = 1, g_nxr_ao_valid, g_nxr_ao_want;   // DM_HALF_RES_AO: depth was written since the occlusion was computed; it was computed in this frame for this scene depth; a draw of a named fragment shader asked for it
static inline int nxr_depth_wrote(void) { return g_nxr_depth_att && (!fb_mode() || (g_fb_pass == g_stat_pass && (g_fb_dwrote & FB_DS_DEPTH))); }   // the open pass has the scene depth attached and wrote depth
static void nxr_pass_end(void) {   // a game render pass ends (rp_end_at), its write record still in place
    if (nxr_depth_wrote()) g_nxr_dsnap_stale = g_nxr_ao_stale = 1;
    g_nxr_depth_att = 0;
}
static uint64_t nxr_depth_copy(int going_on) {   // the copy's resource ID, 0 when it cannot be made. going_on: the pass before, reopened: a copy that exists is kept
    __unsafe_unretained id<MTLTexture> d = g_nxr_depth; int had = g_nxr_dsnap_valid;   // a copy of this texture taken in this frame
    if (!g_nxr_dsnap || g_nxr_dsnap.width != d.width || g_nxr_dsnap.height != d.height || g_nxr_dsnap.pixelFormat != d.pixelFormat) {
        MTLTextureDescriptor *sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:d.pixelFormat width:d.width height:d.height mipmapped:NO];
        sd.usage = MTLTextureUsageShaderRead; sd.storageMode = MTLStorageModePrivate;
        if (g_nxr_dsnap) defer_obj_release(g_nxr_dsnap);
        g_nxr_dsnap = [g_dev newTextureWithDescriptor:sd]; g_nxr_dsnap_stale = 1; had = g_nxr_dsnap_valid = 0;
        if (!g_nxr_dsnap) { RED_ONCE(218, "scene depth: cannot create the %lux%lu copy for the passes that attach it", (unsigned long)d.width, (unsigned long)d.height); return 0; }
        res_add(g_nxr_dsnap);
    }
    if (g_nxr_dsnap_stale && going_on && had) g_nxr_dsnap_kept++;
    else if (g_nxr_dsnap_stale) {
        id<MTL4ComputeCommandEncoder> bl = blit();
        enc_b_copy_texture(bl, d, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(d.width, d.height, 1), g_nxr_dsnap, 0, 0, MTLOriginMake(0, 0, 0));
        g_nxr_dsnap_stale = 0; g_nxr_dsnap_valid = 1; g_nxr_dsnaps++;
        if (g_nxr_dsnaps == 1 || g_nxr_dsnaps == 10 || g_nxr_dsnaps == 100 || g_nxr_dsnaps % 10000 == 0)
            MLOG("scene depth: copy #%llu for a pass that attaches it (frame %llu, pass %llu, %lux%lu; %llu reopened passes kept theirs)", (unsigned long long)g_nxr_dsnaps, (unsigned long long)atomic_load(&g_cur_frame), g_stat_pass + 1, (unsigned long)d.width, (unsigned long)d.height, (unsigned long long)g_nxr_dsnap_kept);
    }
    return g_nxr_dsnap.gpuResourceID._impl;
}
static void nxr_rt_note(__unsafe_unretained id<MTLTexture> t) {
    if (!t) return;
    while (t.parentTexture) t = t.parentTexture;
    NxrSt *st = nxr_st(t); st->rt = 1; if (st->hashed) nxr_forget(t);
}
// DM_EXPOSE_SCENE_GBUF: colour attachment g_nxr_gbuf_n of the pass the scene depth is taken from, as the texture itself in the passes that do not attach it. No copy is made:
// a pass that attaches it (the G-buffer pass itself, a decal pass that blends into it) reads the stand-in. The root of a single-sampled 2D texture with shader-read usage only;
// a pass whose attachment is anything else, or that has none at that index, exposes nothing while it is the scene depth's pass
static void nxr_gbuf_bind(MTL4RenderPassDescriptor *pd) {   // as a game pass opens: slot NXR_SLOT_SCENE_GBUF for its draws
    __unsafe_unretained id<MTLTexture> g = g_nxr_gbuf;
    for (NSUInteger i = 0; g && i < 8; i++) {
        __unsafe_unretained id<MTLTexture> c = pd.colorAttachments[i].texture;
        while (c.parentTexture) c = c.parentTexture;
        if (c == g) g = nil;
    }
    nxr_slot_set(3, g ? g.gpuResourceID._impl : g_nxr_fb_rid[3]);
}
static void nxr_gbuf_adopt(MTL4RenderPassDescriptor *pd, uint64_t f) {   // pd is the scene depth's pass from here on
    id<MTLTexture> g = pd.colorAttachments[(NSUInteger)g_nxr_gbuf_n].texture;
    while (g.parentTexture) g = g.parentTexture;
    if (g && (g.textureType != MTLTextureType2D || g.sampleCount > 1 || !(g.usage & MTLTextureUsageShaderRead))) g = nil;
    if (g == g_nxr_gbuf) return;
    g_nxr_gbuf = g;
    static int nl; if (g && nl++ < 8) MLOG("scene G-buffer: colour attachment %d, %lux%lu Metal format %lu mtl=%p from pass %llu of frame %llu", g_nxr_gbuf_n, (unsigned long)g.width, (unsigned long)g.height, (unsigned long)g.pixelFormat, (__bridge void *)g, g_stat_pass + 1, (unsigned long long)f);
}
static void nxr_ao_pass(int going_on, uint64_t nc); static id<MTLTexture> nxr_scene_of(MTL4RenderPassDescriptor *pd, uint64_t nc);
// Called as a game render pass opens, the one before it ended
static void nxr_pass_open(MTL4RenderPassDescriptor *pd) {
    if (!g_nxr_ready) nxr_ready();
    uint64_t f = atomic_load(&g_cur_frame);
    if (g_nxr_tex_on) {   // a texture a render pass attaches is a render target from here on: no hash, no readback
        for (NSUInteger i = 0; i < 8; i++) nxr_rt_note(pd.colorAttachments[i].texture);
        nxr_rt_note(pd.depthAttachment.texture); nxr_rt_note(pd.stencilAttachment.texture);
        if (g_nxr_rbq.count && f != g_nxr_rbq_frame) nxr_rb_flush();   // before a collected frame is closed, so that it has their hashes
    }
    if (g_nxr_dump_dir) nxr_cap_step(f);
    if (g_nxr_ovr_on) nxr_ovs_step();
    if (g_nxr_pend.count && f != g_nxr_pend_frame) nxr_dump_flush();
    if (!g_nxr_depth_on) return;
    if (f != g_nxr_depth_frame) { if (g_nxr_cam_on) nxr_cam_frame(); g_nxr_depth_frame = f; g_nxr_depth = nil; g_nxr_gbuf = nil; g_nxr_depth_rank = 0; g_nxr_dsnap_stale = 1; g_nxr_dsnap_valid = 0; g_nxr_ao_stale = 1; g_nxr_ao_valid = 0; g_nxr_last_c0 = g_nxr_last_d = NULL; g_nxr_lit = g_nxr_lit_open = nil; g_nxr_gi_stale = 1; g_nxr_gi_valid = 0; }
    id<MTLTexture> dt = pd.depthAttachment.texture ?: pd.stencilAttachment.texture, droot = dt, sroot = g_nxr_depth;
    while (droot.parentTexture) droot = droot.parentTexture;
    while (sroot.parentTexture) sroot = sroot.parentTexture;
    uint64_t nc = 0; for (NSUInteger i = 0; i < 8; i++) nc += pd.colorAttachments[i].texture != nil;
    const void *c0 = (__bridge const void *)pd.colorAttachments[0].texture, *dp = (__bridge const void *)droot;
    int going_on = dp && c0 == g_nxr_last_c0 && dp == g_nxr_last_d && nc == g_nxr_last_nc;   // the same targets as the pass before: that pass, reopened
    g_nxr_last_c0 = c0; g_nxr_last_d = dp; g_nxr_last_nc = nc;
    g_nxr_depth_att = g_nxr_depth && sroot == droot;
    uint64_t rid = !g_nxr_depth ? 0 : g_nxr_depth_att ? nxr_depth_copy(going_on) : g_nxr_depth.gpuResourceID._impl;
    nxr_slot_set(0, rid ? rid : g_nxr_fb_rid[0]);
    if (g_nxr_gbuf_n) nxr_gbuf_bind(pd);
    if (g_nxr_gi_on && !going_on && g_nxr_lit_open) { g_nxr_lit = g_nxr_lit_open; g_nxr_lit_open = nil; g_nxr_gi_stale = 1; }   // the pass before drew into it, and has ended
    if (g_nxr_ao_on) nxr_ao_pass(going_on, nc);
    if (g_nxr_gi_on && !going_on) g_nxr_lit_open = nxr_scene_of(pd, nc);
    dt = pd.depthAttachment.texture;
    if (!dt || pd.depthAttachment.level || dt.textureType != MTLTextureType2D || dt.sampleCount > 1 || !nxr_pf_depth(dt.pixelFormat) || !(dt.usage & MTLTextureUsageShaderRead)) return;
    uint64_t rank = nc << 48 | (uint64_t)dt.width * dt.height;
    if (!nc || rank < g_nxr_depth_rank) return;
    g_nxr_depth_rank = rank;
    if (g_nxr_gbuf_n) nxr_gbuf_adopt(pd, f);   // before the test below: a later pass of the same rank on the same depth is the latest, and its target the one exposed
    if (dt == g_nxr_depth) return;
    { static int nl; if (nl++ < 8) MLOG("scene depth: %lux%lu Metal format %lu mtl=%p from pass %llu of frame %llu (%llu colour targets)", (unsigned long)dt.width, (unsigned long)dt.height, (unsigned long)dt.pixelFormat, (__bridge void *)dt, g_stat_pass + 1, (unsigned long long)f, (unsigned long long)nc); }
    g_nxr_depth = dt; g_nxr_dsnap_stale = 1; g_nxr_dsnap_valid = 0; g_nxr_ao_stale = 1; g_nxr_ao_valid = 0; g_nxr_depth_att = 1;   // this pass attaches it: its writes make the copy stale
}

// ---------- Half-resolution ambient occlusion (DM_HALF_RES_AO) ----------
// A shader edited outside the chain that computes ambient occlusion from the scene depth pays for it at every pixel of its target: at 3840x2160, 16 and more depth taps a
// pixel, scattered up to 300 pixels away, were about 5 ms of Fire Emblem: Three Houses' composite on an M2 Pro. Here the host computes it once at half the scene depth's size
// (a quarter of the pixels, and every tap in a texture a quarter as large), blurs it without crossing depth edges, and the shader reads the result with two gathers
// (nvn_remix_ao.metal nxr_half_ao_read). The kernels are dm/gfx/msl/nxr_ao.metal; they run in the copy encoder as the host's other dispatches do (dispatch_enc), ordered by
// its barriers, as a game render pass opens (nxr_pass_open), the pass before it ended.
//
// Which passes. The host does not know which shader reads slot NXR_SLOT_HALF_AO, so by default the occlusion is computed for every pass that may: one that opens after the
// scene depth is known, is not the pass before it going on, draws colour, and either has fewer colour targets than the scene depth's pass (a G-buffer pass and its
// continuations have as many, and write the depth the occlusion is made from) or does not attach the scene depth. It is computed again only when depth was written since
// (the record nxr_depth_copy uses). DM_HALF_RES_AO_FS=<key>[,<key>...] names the fragment shaders that read it instead (keys or their beginnings, as grass.tsv's `fs` rows):
// then it is computed only before a pass in which one of them draws, and a draw of one in an open pass that has none, or whose depth was written since, ends that pass
// first (nxr_ao_draw), as a draw that samples an attachment of a continued pass does. In every other pass the slot holds what it held: the last result of the frame, or
// the 1x1 stand-in (visibility 1) before the first.
//
// The projection. The host does not know the game's. The kernels need none beyond tan(fov / 2), which shapes the normals only: the depth is taken as reversed with the far
// plane at infinity (view distance = 1 / d up to a constant; DM_HALF_RES_AO_TUNE's forward=1 for 0 near) and the radius is a fraction of each pixel's own distance.
// Normals are rebuilt from the depth: the game's own (DM_EXPOSE_SCENE_GBUF) are in an encoding only its shaders know.
static id<MTLTexture> g_nxr_ao_h[2]; static int g_nxr_ao_hi, g_nxr_ao_prev_ok; static uint64_t g_nxr_ao_hframe = ~0ull, g_nxr_ao_rid;   // DM_HALF_RES_TEMPORAL: the two history targets, which one this frame writes, whether the other holds last frame's, the frame last written; and the result's resource ID (slot NXR_SLOT_HALF_AO)
static nxr_camera g_nxr_cam_cur; static uint64_t g_nxr_cam_at = ~0ull;   // DM_CAMERA_BLOCK: this frame's block and the frame it was made in
static id<MTLTexture> g_nxr_ao_t[3]; static uint64_t g_nxr_ao_runs;   // the key, the result and the blur's other side (nxr_ao_targets), for the scene depth's size
static uint64_t nxr_ao_run(void) {   // the result's resource ID, 0 when it cannot be made
    static id<MTLComputePipelineState> ps[NXR_AO_PASSES]; static int failed;
    if (failed) return 0;
    if (!ps[0]) {
        NSError *e = nil; id<MTLLibrary> lib = host_lib("nxr_ao", &e);
        for (int i = 0; i < NXR_AO_PASSES && lib; i++) {   // the two blurs are one kernel
            if (i && !strcmp(nxr_ao_fn[i], nxr_ao_fn[i - 1])) { ps[i] = ps[i - 1]; continue; }
            id<MTLFunction> fn = [lib newFunctionWithName:@(nxr_ao_fn[i])]; ps[i] = fn ? dev_cps(fn, &e) : nil;
        }
        for (int i = 0; i < NXR_AO_PASSES; i++) if (!ps[i]) { failed = 1; ps[0] = nil; MLOG("[RED] DM_HALF_RES_AO: cannot create the kernels: %s; the slot keeps its stand-in", e.localizedDescription.UTF8String); return 0; }
    }
    __unsafe_unretained id<MTLTexture> d = g_nxr_depth; uint32_t fw = (uint32_t)d.width, fh = (uint32_t)d.height, w, h; nxr_ao_half(fw, fh, &w, &h);
    if (!g_nxr_ao_t[0] || g_nxr_ao_t[0].width != w || g_nxr_ao_t[0].height != h) {
        for (int i = 0; i < 3; i++) if (g_nxr_ao_t[i]) { defer_obj_release(g_nxr_ao_t[i]); g_nxr_ao_t[i] = nil; }
        if (nxr_ao_targets(g_dev, fw, fh, g_nxr_ao_t)) { RED_ONCE(219, "DM_HALF_RES_AO: cannot create the %ux%u targets", w, h); return 0; }
        for (int i = 0; i < 3; i++) res_add(g_nxr_ao_t[i]);
        MLOG("DM_HALF_RES_AO: %ux%u targets for a %ux%u scene depth (R32Float key, two RG16Float)", w, h, fw, fh);
    }
    uint64_t f = atomic_load(&g_cur_frame); int temporal = g_nxr_temporal;
    if (temporal && (!g_nxr_ao_h[0] || g_nxr_ao_h[0].width != w || g_nxr_ao_h[0].height != h)) {   // another size: no history
        for (int i = 0; i < 2; i++) if (g_nxr_ao_h[i]) { defer_obj_release(g_nxr_ao_h[i]); g_nxr_ao_h[i] = nil; }
        g_nxr_ao_hframe = ~0ull; g_nxr_ao_prev_ok = 0;
        if (nxr_ao_history(g_dev, fw, fh, g_nxr_ao_h)) { RED_ONCE(220, "DM_HALF_RES_TEMPORAL: cannot create the %ux%u history targets; the occlusion is not accumulated", w, h); temporal = 0; }
        else { for (int i = 0; i < 2; i++) res_add(g_nxr_ao_h[i]); MLOG("DM_HALF_RES_TEMPORAL: two %ux%u RGBA16Float history targets", w, h); }
    }
    static id<MTLComputePipelineState> pst; static int tfailed;
    if (temporal && !pst && !tfailed) { NSError *e = nil; id<MTLLibrary> lib = host_lib("nxr_ao", &e); id<MTLFunction> fn = [lib newFunctionWithName:@"nxr_ao_temporal"]; pst = fn ? dev_cps(fn, &e) : nil;
        if (!pst) { tfailed = 1; MLOG("[RED] DM_HALF_RES_TEMPORAL: cannot create the kernel: %s; the occlusion is not accumulated", e.localizedDescription.UTF8String); } }
    if (!pst) temporal = 0;
    if (temporal && g_nxr_ao_hframe != f) {   // the frame's first run: the other target is written, and the one written last holds last frame's when that was the frame before
        g_nxr_ao_prev_ok = g_nxr_ao_hframe != ~0ull && g_nxr_ao_hframe + 1 == f; g_nxr_ao_hi ^= 1; g_nxr_ao_hframe = f;
    }
    nxr_ao_args plan[NXR_AO_PASSES];
    nxr_ao_plan(&g_nxr_aoc, fw, fh, w, h, d.gpuResourceID._impl, g_nxr_ao_t[0].gpuResourceID._impl, g_nxr_ao_t[1].gpuResourceID._impl, g_nxr_ao_t[2].gpuResourceID._impl, plan);
    int cam = g_nxr_cam_at == f && g_nxr_cam_cur.flags[0] != 0, usable = g_nxr_ao_prev_ok && cam && g_nxr_cam_cur.flags[1] != 0;
    int still = usable && g_nxr_cam_cur.flags[2] != 0;
    int near_still = still;
    if (usable && !near_still) {
        float mr = 0; for (int i = 0; i < 16; i++) { float x = fabsf(g_nxr_cam_cur.reproj[i] - (i % 5 == 0 ? 1.0f : 0.0f)); if (x > mr) mr = x; }
        if (mr < 5e-4f) near_still = 1;
    }
    static uint64_t g_nxr_ao_noise_f; static uint32_t g_nxr_ao_still_n, g_nxr_ao_move_n; static uint64_t g_nxr_ao_nf_at = ~0ull;
    if (temporal) {
        if (g_nxr_ao_nf_at != f) {
            g_nxr_ao_nf_at = f;
            if (!usable) { g_nxr_ao_still_n = 0; g_nxr_ao_move_n = 0; g_nxr_ao_noise_f = f; }
            else if (near_still) {
                g_nxr_ao_move_n = 0;
                if (g_nxr_ao_still_n < (uint32_t)g_nxr_aoc.frames) { g_nxr_ao_still_n++; g_nxr_ao_noise_f = f; }
            } else if (g_nxr_ao_still_n > 0 && ++g_nxr_ao_move_n < 2u) {
                /* Hold frozen noise across a single-frame idle camera micro-jitter spike. */
            } else { g_nxr_ao_still_n = 0; g_nxr_ao_move_n = 0; g_nxr_ao_noise_f = f; }
        }
        plan[NXR_AO_GTAO].noise = nxr_ao_noise(g_nxr_ao_noise_f);
    }
    for (int i = 0; i < NXR_AO_PASSES; i++) {
        __strong id<MTLBuffer> ab; arena_at at = arena_take(sizeof plan[i], &ab); memcpy(at.cpu, &plan[i], sizeof plan[i]);
        id<MTL4ComputeCommandEncoder> e = dispatch_enc();   // behind a barrier: each dispatch reads what the one before wrote
        at_addr(g_ct, at.gpu, 0, "half-resolution AO table slot", 0); enc_c_pso(e, ps[i]);
        enc_c_dispatch(e, MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1), MTLSizeMake(8, 8, 1));
    }
    g_nxr_ao_rid = g_nxr_ao_t[1].gpuResourceID._impl;
    if (temporal) {   // this frame's result into the history: with last frame's where the camera block says where each texel was
        nxr_ao_targs ta; nxr_ao_tplan(&g_nxr_aoc, w, h, g_nxr_ao_t[1].gpuResourceID._impl, g_nxr_ao_h[g_nxr_ao_hi ^ 1].gpuResourceID._impl, g_nxr_ao_h[g_nxr_ao_hi].gpuResourceID._impl, g_nxr_cam_cur.reproj, usable, still, &ta);
        __strong id<MTLBuffer> ab; arena_at at = arena_take(sizeof ta, &ab); memcpy(at.cpu, &ta, sizeof ta);
        id<MTL4ComputeCommandEncoder> e = dispatch_enc();
        at_addr(g_ct, at.gpu, 0, "half-resolution history table slot", 0); enc_c_pso(e, pst);
        enc_c_dispatch(e, MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1), MTLSizeMake(8, 8, 1));
        g_nxr_ao_rid = g_nxr_ao_h[g_nxr_ao_hi].gpuResourceID._impl;
    }
    g_nxr_ao_stale = 0; g_nxr_ao_valid = 1; g_nxr_ao_runs++; g_nxr_gi_stale = 1;   // the bounce is gathered over this key
    if (g_nxr_ao_runs == 1 || g_nxr_ao_runs == 10 || g_nxr_ao_runs == 100 || g_nxr_ao_runs % 10000 == 0)
        MLOG("DM_HALF_RES_AO: run #%llu (frame %llu, before pass %llu, %ux%u)", (unsigned long long)g_nxr_ao_runs, (unsigned long long)atomic_load(&g_cur_frame), g_stat_pass + 1, w, h);
    return g_nxr_ao_rid;
}
// As a game pass opens (nxr_pass_open, before this pass's own depth can become the scene depth): the occlusion for its draws, or what the slot held
static uint64_t nxr_gi_run(void); static uint64_t g_nxr_gi_rid;
static void nxr_ao_pass(int going_on, uint64_t nc) {
    int want = g_nxr_ao_want; g_nxr_ao_want = 0;
    if (!g_nxr_depth) { nxr_slot_set(4, g_nxr_fb_rid[4]); if (g_nxr_temporal) nxr_slot_set(5, g_nxr_fb_rid[5]); if (g_nxr_gi_on) nxr_slot_set(6, g_nxr_fb_rid[6]); return; }
    int may = g_nxr_aoc.nfs ? want : !going_on && nc && (nc < g_nxr_depth_rank >> 48 || !g_nxr_depth_att);
    if (may && (g_nxr_ao_stale || !g_nxr_ao_valid) && !nxr_ao_run()) g_nxr_ao_valid = 0;
    nxr_slot_set(4, g_nxr_ao_valid ? g_nxr_ao_rid : g_nxr_fb_rid[4]);
    if (g_nxr_temporal) nxr_slot_set(5, g_nxr_ao_valid && g_nxr_ao_prev_ok && g_nxr_ao_h[0] && g_nxr_ao_hframe == atomic_load(&g_cur_frame) ? g_nxr_ao_h[g_nxr_ao_hi ^ 1].gpuResourceID._impl : g_nxr_fb_rid[5]);   // last frame's accumulated result, once this frame's run has made it that
    if (g_nxr_gi_on) {   // the bounce over that key, where a lit scene was found and it or the depth changed since
        if (may && g_nxr_ao_valid && g_nxr_lit && (g_nxr_gi_stale || !g_nxr_gi_valid)) g_nxr_gi_valid = nxr_gi_run() != 0;
        nxr_slot_set(6, g_nxr_gi_valid ? g_nxr_gi_rid : g_nxr_fb_rid[6]);
    }
}
// From draw_, before the draw's pass is opened or drawn into, with DM_HALF_RES_AO_FS: 1 when pr's fragment shader reads the occlusion and the open pass must end for it to
// be computed first. The pass that opens next (this draw's) computes it
static int nxr_ao_draw(NvProg *pr) {
    if (!g_nxr_aoc.nfs) return 0;
    __unsafe_unretained NvShader *fs = pr->sh[1]; if (!fs) return 0;
    if (!fs->nxr_ao) fs->nxr_ao = nxr_ao_fs_match(&g_nxr_aoc, fs->key) ? 2 : 1;
    if (fs->nxr_ao != 2 || !g_nxr_depth) return 0;
    // DM_HALF_RES_SSGI: also while the lit scene was drawn into since the bounce was gathered (the pass before this draw's, ended and not yet taken, or an earlier one)
    int gi = g_nxr_gi_on && ((g_nxr_lit_open && !g_enc) || (g_nxr_lit && (g_nxr_gi_stale || !g_nxr_gi_valid)));
    if (g_nxr_ao_valid && !g_nxr_ao_stale && !(g_enc && nxr_depth_wrote()) && !gi) return 0;
    g_nxr_ao_want = 1;
    return g_enc != nil;
}

// ---------- Half-resolution bounce (DM_HALF_RES_SSGI) ----------
// One bounce of indirect light gathered on screen costs a composite shader 4 to 6 ms at 3840x2160 (nx-remix's ssgi_bounce.metal, estimated there; the same rays for every
// pixel measure 4.5 to 4.9 ms in t_remix_halfres_ssgi). Here the host gathers it at the half size DM_HALF_RES_AO works at, over that pass's key target, right after it:
// two dispatches (dm/gfx/msl/nxr_gi.metal, nvn_remix_gi.h), the rays and then a 3x3 blur with the history, and the shader adds the result with one bilinear tap of
// fragment texture slot NXR_SLOT_HALF_GI (nvn_remix_gi.metal). It runs where the occlusion runs (nxr_ao_pass): with DM_HALF_RES_AO_FS, before the pass a named fragment
// shader draws in, which is the composite; without, before every pass that may read it, again whenever the lit scene or the depth changed since.
//
// What it reads beside the key:
//   - the lit scene. The host does not know which texture the composite reads as its scene, so it takes colour attachment 0 of the latest pass of the frame that has
//     ended, was opened after the scene depth was known, has fewer colour targets than the scene depth's pass (so not a G-buffer pass), is as large as the scene depth,
//     and has a float format (nxr_pf_hdr): the frame's lit colour before tone mapping. The pass that is opening is never the one (it may be the composite itself). This
//     rule is inferred from the shape of a deferred frame, not seen in a run: the log names the texture the first times one is taken, and with none the slot keeps its
//     stand-in. A game whose lit scene is 8-bit has none;
//   - the G-buffer normal, when DM_EXPOSE_SCENE_GBUF is on: world space, in the encoding DM_HALF_RES_SSGI_TUNE's `normal` names, taken to view space by the camera
//     block's rows. With no G-buffer target, or no camera this frame, the normals are rebuilt from the key as the occlusion's are;
//   - the camera block's reproj for the history, as DM_HALF_RES_TEMPORAL does (which need not be on).
// Five private targets of the half size: the rays, the accumulated result twice and the key kept for the next frame twice, each pair written in turn so that a frame
// reads the one before's however many times it runs. The frame's first run swaps them.
static int nxr_pf_hdr(MTLPixelFormat pf) { return pf == MTLPixelFormatRGBA16Float || pf == MTLPixelFormatRG11B10Float || pf == MTLPixelFormatRGB9E5Float || pf == MTLPixelFormatRGBA32Float; }
// As a game pass opens (nxr_pass_open): its colour attachment 0 if it may be the lit scene once the pass has ended, else nil
static id<MTLTexture> nxr_scene_of(MTL4RenderPassDescriptor *pd, uint64_t nc) {
    __unsafe_unretained id<MTLTexture> d = g_nxr_depth; id<MTLTexture> c = pd.colorAttachments[0].texture;
    if (!d || !c || !nc || nc >= g_nxr_depth_rank >> 48 || pd.colorAttachments[0].level || c.textureType != MTLTextureType2D || c.sampleCount > 1 || !(c.usage & MTLTextureUsageShaderRead)) return nil;
    if (c.width != d.width || c.height != d.height || !nxr_pf_hdr(c.pixelFormat)) return nil;
    return c;
}
static id<MTLTexture> g_nxr_gi_t[NXR_GI_TARGETS]; static int g_nxr_gi_cur, g_nxr_gi_prev_ok; static uint64_t g_nxr_gi_frame = ~0ull, g_nxr_gi_runs;   // the targets, which of each pair this frame writes, whether the other holds last frame's, the frame last run in
static uint64_t nxr_gi_run(void) {   // the result's resource ID, 0 when it cannot be made. Called with this frame's occlusion computed (the key target is this depth's)
    static id<MTLComputePipelineState> ps[NXR_GI_PASSES], sm; static id<MTLTexture> st[NXR_GI_SMOOTH]; static int failed; static const void *last_scene;
    if (failed) return 0;
    if (!ps[0]) {
        NSError *e = nil; id<MTLLibrary> lib = host_lib("nxr_gi", &e);
        for (int i = 0; i < NXR_GI_PASSES && lib; i++) { id<MTLFunction> fn = [lib newFunctionWithName:@(nxr_gi_fn[i])]; ps[i] = fn ? dev_cps(fn, &e) : nil; }
        id<MTLFunction> sf = lib && g_nxr_gic.smooth ? [lib newFunctionWithName:@"nxr_gi_smooth"] : nil; sm = sf ? dev_cps(sf, &e) : nil;
        for (int i = 0; i < NXR_GI_PASSES; i++) if (!ps[i] || (g_nxr_gic.smooth && !sm)) { failed = 1; ps[0] = nil; MLOG("[RED] DM_HALF_RES_SSGI: cannot create the kernels: %s; the slot keeps its stand-in", e.localizedDescription.UTF8String); return 0; }
    }
    __unsafe_unretained id<MTLTexture> d = g_nxr_depth, sc = g_nxr_lit, gb = g_nxr_gbuf; uint32_t fw = (uint32_t)d.width, fh = (uint32_t)d.height, w, h; nxr_ao_half(fw, fh, &w, &h);
    if (!g_nxr_gi_t[0] || g_nxr_gi_t[0].width != w || g_nxr_gi_t[0].height != h) {   // another size: no history
        for (int i = 0; i < NXR_GI_TARGETS; i++) if (g_nxr_gi_t[i]) { defer_obj_release(g_nxr_gi_t[i]); g_nxr_gi_t[i] = nil; }
        g_nxr_gi_frame = ~0ull; g_nxr_gi_prev_ok = 0;
        if (nxr_gi_targets(g_dev, fw, fh, g_nxr_gi_t)) { RED_ONCE(223, "DM_HALF_RES_SSGI: cannot create the %ux%u targets", w, h); return 0; }
        for (int i = 0; i < NXR_GI_TARGETS; i++) res_add(g_nxr_gi_t[i]);
        if (sm) {
            for (int i = 0; i < NXR_GI_SMOOTH; i++) if (st[i]) { defer_obj_release(st[i]); st[i] = nil; }
            if (nxr_gi_smooth_targets(g_dev, w, h, st)) { failed = 1; RED_ONCE(223, "DM_HALF_RES_SSGI: cannot create the %ux%u smoothing targets", w, h); return 0; }
            for (int i = 0; i < NXR_GI_SMOOTH; i++) res_add(st[i]);
        }
        MLOG("DM_HALF_RES_SSGI: %ux%u targets for a %ux%u scene depth (three RGBA16Float, two R16Float)", w, h, fw, fh);
    }
    uint64_t f = atomic_load(&g_cur_frame);
    if (g_nxr_gi_frame != f) { g_nxr_gi_prev_ok = g_nxr_gi_frame != ~0ull && g_nxr_gi_frame + 1 == f; g_nxr_gi_cur ^= 1; g_nxr_gi_frame = f; }   // the frame's first run: the other of each pair is written
    int cam = g_nxr_cam_at == f && g_nxr_cam_cur.flags[0] != 0, usable = g_nxr_gi_prev_ok && cam && g_nxr_cam_cur.flags[1] != 0;
    int still = usable && g_nxr_cam_cur.flags[2] != 0;
    int near_still = still;
    if (usable && !near_still) {
        float mr = 0; for (int i = 0; i < 16; i++) { float x = fabsf(g_nxr_cam_cur.reproj[i] - (i % 5 == 0 ? 1.0f : 0.0f)); if (x > mr) mr = x; }
        if (mr < 5e-4f) near_still = 1;
    }
    static uint64_t g_nxr_gi_noise_f; static uint32_t g_nxr_gi_still_n, g_nxr_gi_move_n; static uint64_t g_nxr_gi_nf_at = ~0ull;
    if (g_nxr_gi_nf_at != f) {
        g_nxr_gi_nf_at = f;
        if (!usable) { g_nxr_gi_still_n = 0; g_nxr_gi_move_n = 0; g_nxr_gi_noise_f = f; }
        else if (near_still) {
            g_nxr_gi_move_n = 0;
            if (g_nxr_gi_still_n < (uint32_t)g_nxr_gic.frames) { g_nxr_gi_still_n++; g_nxr_gi_noise_f = f; }
        } else if (g_nxr_gi_still_n > 0 && ++g_nxr_gi_move_n < 2u) {
            /* Hold frozen noise and checker phase across a single-frame idle camera micro-jitter spike. */
        } else { g_nxr_gi_still_n = 0; g_nxr_gi_move_n = 0; g_nxr_gi_noise_f = f; }
    }
    uint64_t t[NXR_GI_TARGETS]; for (int i = 0; i < NXR_GI_TARGETS; i++) t[i] = g_nxr_gi_t[i].gpuResourceID._impl;
    nxr_gi_plan_t plan;
    nxr_gi_plan(&g_nxr_gic, &g_nxr_aoc, fw, fh, w, h, g_nxr_ao_t[0].gpuResourceID._impl, sc.gpuResourceID._impl, gb ? gb.gpuResourceID._impl : 0, t, g_nxr_gi_cur, cam ? (const float (*)[4])g_nxr_cam_cur.wv : NULL, g_nxr_cam_cur.reproj, usable,
                still, g_nxr_gi_noise_f, &plan);
    for (int i = 0; i < NXR_GI_PASSES; i++) {
        size_t n; const void *args = nxr_gi_plan_at(&plan, i, &n);
        __strong id<MTLBuffer> ab; arena_at at = arena_take(n, &ab); memcpy(at.cpu, args, n);
        id<MTL4ComputeCommandEncoder> e = dispatch_enc();   // behind a barrier: the rays read what the pass before drew and the occlusion's key, the second dispatch the rays
        at_addr(g_ct, at.gpu, 0, "half-resolution bounce table slot", 0); enc_c_pso(e, ps[i]);
        enc_c_dispatch(e, MTLSizeMake((nxr_gi_grid_w(&g_nxr_gic, i, w) + 7) / 8, (h + 7) / 8, 1), MTLSizeMake(8, 8, 1));
    }
    g_nxr_gi_rid = t[1 + g_nxr_gi_cur];
    if (sm) {
        uint64_t s[NXR_GI_SMOOTH]; for (int i = 0; i < NXR_GI_SMOOTH; i++) s[i] = st[i].gpuResourceID._impl;
        for (int i = 0; i < NXR_GI_SMOOTH; i++) {
            nxr_gi_sargs a = nxr_gi_smooth_plan(&g_nxr_gic, i, w, h, g_nxr_ao_t[0].gpuResourceID._impl, t[1 + g_nxr_gi_cur], s);
            __strong id<MTLBuffer> ab; arena_at at = arena_take(sizeof a, &ab); memcpy(at.cpu, &a, sizeof a);
            id<MTL4ComputeCommandEncoder> e = dispatch_enc();
            at_addr(g_ct, at.gpu, 0, "half-resolution bounce table slot", 0); enc_c_pso(e, sm);
            enc_c_dispatch(e, MTLSizeMake((w + 7) / 8, (h + 7) / 8, 1), MTLSizeMake(8, 8, 1));
        }
        g_nxr_gi_rid = s[NXR_GI_SMOOTH - 1];
    }
    g_nxr_gi_stale = 0; g_nxr_gi_runs++;
    if ((__bridge const void *)sc != last_scene) { static int nl; last_scene = (__bridge const void *)sc;
        if (nl++ < 8) MLOG("DM_HALF_RES_SSGI: the lit scene is %lux%lu Metal format %lu mtl=%p (frame %llu, taken before pass %llu); normals from %s", (unsigned long)sc.width, (unsigned long)sc.height, (unsigned long)sc.pixelFormat, (__bridge void *)sc, (unsigned long long)f, g_stat_pass + 1,
                           gb && g_nxr_gic.normal ? (cam ? "the G-buffer target" : "the depth (no camera this frame)") : "the depth"); }
    if (g_nxr_gi_runs == 1 || g_nxr_gi_runs == 10 || g_nxr_gi_runs == 100 || g_nxr_gi_runs % 10000 == 0)
        MLOG("DM_HALF_RES_SSGI: run #%llu (frame %llu, before pass %llu, %ux%u, history %s)", (unsigned long long)g_nxr_gi_runs, (unsigned long long)f, g_stat_pass + 1, w, h, usable ? "usable" : "not usable");
    return g_nxr_gi_rid;
}

// ---------- The camera block (DM_CAMERA_BLOCK) ----------
// A shader edited outside the chain that needs the camera (world-space normals, where a pixel was last frame) has none in the passes it runs in, and no shader of the game
// knows last frame's. The game does bind this frame's world-to-clip matrix, in a uniform block of the vertex shaders that draw its scene. A table (DM_CAMERA_BLOCK_TABLE,
// or camera_uniforms.tsv in DM_TEX_OVERRIDE_DIR; nvn_remix_cam.h has its form) says which shaders, which block and at which byte: the first draw of a frame whose vertex
// shader it names is where the host copies the 64 bytes, from memory as the draw's deferred uniform updates leave it (ubd_read). From them and last frame's it makes the
// block (nxr_cam_block: reproj in double, the view rows, the eye, the flags) and binds it at fragment buffer NXR_BUF_CAMERA for every draw from there to the end of the
// frame; a frame's draws before the capture, and a frame with none (a 2D screen, a movie), find a block of zeros there (flags.x = 0). The block lives in a ring of
// NXR_CAM_RING slots of one buffer, so the GPU may still read a frame's while the next is written.
// The table's other rows (mP2W, vEye, of fragment shaders drawn later in the frame) are only read to check the host against the game: the product with the game's own
// inverse and the distance of its eye from the derived one are logged for the first frames, which tells a wrong offset in the table at once.
#define NXR_CAM_RING 16
static nxr_cam_table g_nxr_camt; static nxr_cam_state g_nxr_cams; static nxr_cam_rule g_nxr_camr;
static id<MTLBuffer> g_nxr_cam_buf; static uint64_t g_nxr_cam_n, g_nxr_cam_chk_n; static unsigned g_nxr_cam_chk;   // the ring ([0] stays zero), blocks made, checks logged, and this frame's checks done (a bit a kind)
static void nxr_cam_start(void) {
    const char *e = getenv("DM_CAMERA_BLOCK"); if (!e || !atoi(e)) return;
    if (!g_nxr_depth_on) { MLOG("DM_CAMERA_BLOCK=%s: ignored (it needs DM_EXPOSE_SCENE_DEPTH=1)", e); return; }
    char path[1100]; const char *t = getenv("DM_CAMERA_BLOCK_TABLE");
    if (t && *t) strlcpy(path, t, sizeof path); else if (g_nxr_ovr_dir) snprintf(path, sizeof path, "%s/camera_uniforms.tsv", g_nxr_ovr_dir); else path[0] = 0;
    NSData *data = path[0] ? [NSData dataWithContentsOfFile:@(path)] : nil;
    if (!data) { MLOG("[RED] DM_CAMERA_BLOCK: no table (%s cannot be read; DM_CAMERA_BLOCK_TABLE=<file>, or camera_uniforms.tsv in DM_TEX_OVERRIDE_DIR); no camera block", path[0] ? path : "none named"); return; }
    NSMutableData *z = [data mutableCopy]; [z appendBytes:"" length:1];
    int line = 0, bad = nxr_cam_table_parse(z.bytes, &g_nxr_camt, &line), nk[NXR_CAM_KINDS] = {0};
    for (int i = 0; i < g_nxr_camt.n; i++) nk[g_nxr_camt.row[i].kind]++;
    if (bad) MLOG("[RED] DM_CAMERA_BLOCK: %d lines of %s are not rows this host knows (the first: line %d)", bad, path, line);
    if (!nk[NXR_CAM_W2P]) { MLOG("[RED] DM_CAMERA_BLOCK: %s names no vertex shader's mW2P; no camera block", path); return; }
    g_nxr_camr = nxr_cam_rule_default();
    e = getenv("DM_CAMERA_BLOCK_CUT");
    if (e && *e) { char *end; double u = strtod(e, &end), deg = *end == ',' ? strtod(end + 1, NULL) : 0;
        if (u > 0 && (*end != ',' || (deg > 0 && deg < 180))) { g_nxr_camr.cut_eye = u; if (deg > 0) g_nxr_camr.cut_cos = cos(deg * M_PI / 180); }
        else MLOG("[RED] DM_CAMERA_BLOCK_CUT=%s: ignored (<world units>[,<degrees>])", e); }
    g_nxr_cam_on = 1;
    MLOG("DM_CAMERA_BLOCK: the world-to-clip matrix of %d vertex shaders of %s (%d mP2W and %d vEye rows to check it against), as a 160-byte block in fragment buffer %d from the frame's first such draw on; history is cut past %g world units or %.0f degrees a frame",
         nk[NXR_CAM_W2P], path, nk[NXR_CAM_P2W], nk[NXR_CAM_EYE], NXR_BUF_CAMERA, g_nxr_camr.cut_eye, acos(g_nxr_camr.cut_cos) * 180 / M_PI);
}
static inline void nxr_cam_set(uint64_t gpu) { if ((g_ft_valid >> NXR_BUF_CAMERA & 1) && g_ft_addr[NXR_BUF_CAMERA] == gpu) return; enc_r_args(nil, MTLRenderStageFragment, gpu, NXR_BUF_CAMERA); }
static void nxr_cam_ready(void) {   // with the switch on (nxr_ready): the ring, and the block of zeros bound
    if (!g_nxr_cam_on) return;
    g_nxr_cam_buf = [g_dev newBufferWithLength:(NXR_CAM_RING + 1) * 256 options:MTLResourceStorageModeShared];
    if (!g_nxr_cam_buf) MDIE("cannot create the camera blocks");
    res_add(g_nxr_cam_buf); nxr_cam_set(g_nxr_cam_buf.gpuAddress);
}
static void nxr_cam_frame(void) { if (g_nxr_cam_buf && g_nxr_cam_at != atomic_load(&g_cur_frame)) nxr_cam_set(g_nxr_cam_buf.gpuAddress); }   // a new frame's first pass: no camera yet
// n bytes of the row's uniform block as this draw reads them. 0 when the block is not bound, too short or not readable
static int nxr_cam_read(const nxr_cam_row *r, void *out, size_t n) {
    const p_bind_buf *u = &S.ubo[r->stage][r->block];
    if (!u->addr || u->size < (uint64_t)r->off + n || !nvn_host_readable(u->addr + r->off, n)) return 0;
    memcpy(out, (const void *)(uintptr_t)(u->addr + r->off), n); if (g_nubd) ubd_read(u->addr + r->off, n, out);
    return 1;
}
static const nxr_cam_row *nxr_cam_row_of(NvShader *sh, int stage, int kind) {
    if (!(sh->nxr_cam_seen >> kind & 1)) { sh->nxr_cam_seen |= (uint8_t)(1u << kind); sh->nxr_cam[kind] = nxr_cam_find(&g_nxr_camt, sh->key, stage, kind); }
    return sh->nxr_cam[kind];
}
// From draw_, before the draw's pass is opened or drawn into
static void nxr_cam_draw(NvProg *pr) {
    uint64_t f = atomic_load(&g_cur_frame); __unsafe_unretained NvShader *vs = pr->sh[0], *fs = pr->sh[1]; const nxr_cam_row *r;
    if (!g_nxr_ready) nxr_ready();   // the run's first draw comes before its first pass has opened
    if (g_nxr_cam_at != f && vs && g_nxr_cam_buf && (r = nxr_cam_row_of(vs, 0, NXR_CAM_W2P))) {
        float m[16];
        if (!nxr_cam_read(r, m, sizeof m)) { RED_ONCE(221, "DM_CAMERA_BLOCK: uniform block %d of vertex shader %s is not bound or has no 64 bytes at %u; no camera from this draw", r->block, vs->key, r->off); return; }
        g_nxr_cam_at = f; g_nxr_cam_chk = 0;
        if (nxr_cam_block(&g_nxr_cams, m, f, &g_nxr_camr, &g_nxr_cam_cur)) { RED_ONCE(222, "DM_CAMERA_BLOCK: the 64 bytes at %u of block %d of vertex shader %s are not a camera's matrix; no camera this frame", r->off, r->block, vs->key); nxr_cam_set(g_nxr_cam_buf.gpuAddress); return; }
        size_t at = (size_t)(1 + g_nxr_cam_n++ % NXR_CAM_RING) * 256;
        memcpy((uint8_t *)g_nxr_cam_buf.contents + at, &g_nxr_cam_cur, sizeof g_nxr_cam_cur); nxr_cam_set(g_nxr_cam_buf.gpuAddress + at);
        if (g_nxr_cam_n <= 2 || !(g_nxr_cam_n & (g_nxr_cam_n - 1)))
            MLOG("DM_CAMERA_BLOCK: block #%llu (frame %llu, pass %llu, vertex shader %s): eye %.1f %.1f %.1f, history %s", (unsigned long long)g_nxr_cam_n, (unsigned long long)f, g_stat_pass + !g_enc, vs->key,
                 g_nxr_cam_cur.eye[0], g_nxr_cam_cur.eye[1], g_nxr_cam_cur.eye[2], g_nxr_cam_cur.flags[2] != 0 ? "usable, the camera did not move" : g_nxr_cam_cur.flags[1] != 0 ? "usable" : "not usable (the first frame with a camera, a frame without one before, or a cut)");
    }
    if (g_nxr_cam_at != f || !fs || g_nxr_cam_chk_n >= 6 || g_nxr_cam_cur.flags[0] == 0) return;
    if (!(g_nxr_cam_chk & 1) && (r = nxr_cam_row_of(fs, 1, NXR_CAM_EYE))) {
        float e[3]; g_nxr_cam_chk |= 1;
        if (nxr_cam_read(r, e, sizeof e)) { double d = 0; for (int c = 0; c < 3; c++) d += ((double)e[c] - g_nxr_cams.eye[c]) * ((double)e[c] - g_nxr_cams.eye[c]);
            g_nxr_cam_chk_n++; MLOG("DM_CAMERA_BLOCK check (frame %llu, fragment shader %s): the game's vEye is %.4g world units from the eye derived from mW2P", (unsigned long long)f, fs->key, sqrt(d)); }
    }
    if (!(g_nxr_cam_chk & 2) && (r = nxr_cam_row_of(fs, 1, NXR_CAM_P2W))) {
        float p[16]; g_nxr_cam_chk |= 2;
        if (nxr_cam_read(r, p, sizeof p)) { double a[16], b[16], o[16], worst = 0; for (int i = 0; i < 16; i++) { a[i] = (double)g_nxr_cams.w2p[i]; b[i] = (double)p[i]; }
            nxr_cam_mul(a, b, o); for (int i = 0; i < 16; i++) { double x = fabs(o[i] - (i % 5 == 0)); if (x > worst) worst = x; }
            g_nxr_cam_chk_n++; MLOG("DM_CAMERA_BLOCK check (frame %llu, fragment shader %s): mW2P times the game's mP2W is within %.3g of the identity", (unsigned long long)f, fs->key, worst); }
    }
}

// ---------- Shell grass (DM_SHELL_GRASS) ----------
// What the host does: a draw that (a) is in a pass with a depth attachment and at least `targets` colour targets, (b) tests and writes depth with an ordering compare,
// (c) is a plain triangle draw (not indirect, not a geometry, tessellation, mesh, wide-line, face-split or slice-merged one), and (d) has, among its fragment shader's 2D
// textures, one whose content hash grass.tsv names, is encoded again `layers` times right after itself, in the same pass, by draw_ itself: the same program, pipeline,
// depth-stencil state, argument blocks and vertex streams. Two things differ in a shell: the viewport is moved a whole number of pixels up the screen (nxr_grass_viewport),
// and fragment buffer NXR_BUF_GRASS holds that layer's nxr_grass_params (nxr_grass_bind). Every other draw of the frame finds constants there whose mode is 0.
//
// What the host does not do: the blades. The vertex function is the game's, compiled offline, so a shell cannot be moved along the surface normal in the vertex stage, and a
// fragment function of the host's own could not be linked to it: Three Houses' 119 G-buffer material shaders each have their own varyings (which one is the albedo's uv differs)
// and their own packing of the four targets. So the game's fragment function draws the shell, and it is the edit made to it outside this repository that reads the constants,
// calls nxr_grass (nvn_remix_grass.metal, the fragment side of this contract) at its albedo uv, discards where no blade is and darkens towards the root. A shader without that
// edit would draw the ground again, moved: grass.tsv's `fs` rows name the fragment shaders that have it, and a draw of any other gets no shells.
//
// Why moving the viewport is enough: for a surface seen from its eye side, a point at height h above it appears h * sin(view angle) further up the screen than its root, in
// units the fragment can measure (nvn_remix_grass.metal: the singular values of d(uv)/d(pixel) give the scale and the angle). So a shell s pixels up is, at each fragment, the
// layer at height s / (the blade's length on screen there): near the camera a low layer, far away a high one or none. The fragment carries the root's uv and every
// other varying unchanged, because a whole-pixel viewport move rasterizes the same samples.
//
// A shell's depth is not the root's. The root's depth is nearer than anything the ground plane passes under, so a shell with it is drawn over whatever covers its ground:
// Fire Emblem: Three Houses' Officers Academy has a lawn mesh that runs on under the paving by the bulletin board, never seen and baked unlit, and its shells stood on that
// paving as a black carpet. A shell gets a slope-scaled depth bias of its move instead (nxr_grass_bias, nvn_remix_grass.h nxr_grass_slope): the depth its ground has, or
// would have, at the pixel it covers, less `stand` of the move. It is then seen exactly where its ground would be seen, whatever is drawn before or after it, the lighting
// passes find the ground's position under a blade, and the shells order among themselves (a root nearer the eye in front). What is lost: a blade no longer stands in
// front of something that rises from the ground behind its root (a wall's foot, a character's feet). `stand 1` in grass.tsv is the root's depth again.
//
// grass.tsv, in DM_TEX_OVERRIDE_DIR, read once at start. One row a line, fields separated by blanks or tabs, `#` starts a comment:
//   <16 hex digits> [height [density]]   a texture, by the content hash the dump names it by; its own height and density, or the file's
//   height <uv>      a blade's length, in units of the texture's width (default 0.03)
//   density <n>      blade cells across one texture width (default 160)
//   reach <f>        the furthest a shell moves, as a fraction of the target's height (default 0.03): the longest a blade gets on screen
//   wind <f>         sway of the tip, as a fraction of the blade's length (default 0.12; 0 for none)
//   ao <f>           how much darker the root is than the tip, 0 to 1 (default 0.45)
//   stand <f>        how much of a shell's move its depth stays in front of the ground, 0 to 1 (default 0.1; 1: the root's depth, drawn over whatever covers the ground)
//   targets <n>      the fewest colour targets a pass has for its draws to get shells (default 3)
//   flip 1           move the shells down the target instead (a game whose scene is drawn upside down)
//   fs <key prefix>  a fragment shader that calls nxr_grass. With no such row every fragment shader is taken to
//   lod <near> <far> [<keep> [<slope>]]   DM_SHELL_GRASS_CULL: the view depths, in the game's world units, between which the fragment shader's blades fade and past which
//                    it draws none, and how its tallest blade shortens between them (nvn_remix_grass.h; default keep 1, slope 0: only the far distance)
static struct { int layers, targets, flip, nfs; float height, density, reach, wind, ao, stand; char fs[512][20]; } g_nxr_gc = {10, 3, 0, 0, 0.03f, 160, 0.03f, 0.12f, 0.45f, 0.1f, {{0}}};
static uint64_t g_nxr_goff, g_nxr_gblk, g_nxr_gblk_pass;   // the GPU address of the constants that say none, and of the block of the draw whose shells are being drawn ([0] the draw's own, [j] shell j's), in the frame arena of the pass it was made in
static nxr_grass_params g_nxr_gpar[NXR_GRASS_MAX_LAYERS + 1];   // that block's content
static int g_nxr_gok;                                   // the shell draw_ was asked for got as far as its constants
static __unsafe_unretained NxrGrass *g_nxr_ghit;        // the draw draw_ just encoded gets shells: its texture's entry (set by nxr_grass_bind, taken by nxr_grass_draw)
static int g_nxr_gshell, g_nxr_gshift[NXR_GRASS_MAX_LAYERS + 1], g_nxr_gn;   // the shell being drawn (0: none), each shell's move in pixels ([0] is 0), and how many this draw has
static float g_nxr_gup = -1;                            // which way along the target's y the screen's up is, for the draw being encoded
static uint64_t g_nxr_gdraws, g_nxr_gshells;
static int g_nxr_gcull, g_nxr_gkeep; static nxr_grass_lod g_nxr_glod; static uint64_t g_nxr_gcut, g_nxr_gcut_draws, g_nxr_gmeasured;   // DM_SHELL_GRASS_CULL; how many of this draw's g_nxr_gn shells are drawn; grass.tsv's lod row; shells not drawn, the draws they were of, and draws measured

static void nxr_grass_start(void) {
    const char *e = getenv("DM_SHELL_GRASS"); if (!e || !atoi(e)) return;
    if (!g_nxr_ovr_on) { MLOG("[RED] DM_SHELL_GRASS: DM_TEX_OVERRIDE_DIR is not set, so there is no grass.tsv to read; no shells"); return; }
    char path[1100]; snprintf(path, sizeof path, "%s/grass.tsv", g_nxr_ovr_dir);
    FILE *f = fopen(path, "r"); if (!f) { MLOG("[RED] DM_SHELL_GRASS: %s cannot be read; no shells", path); return; }
    g_nxr_grass = [NSMutableDictionary dictionary];
    char line[512]; int ln = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        ln++; char *c = strchr(line, '#'); if (c) *c = 0;
        char k[64] = "", a[64] = "", b[64] = ""; int n = sscanf(line, "%63s %63s %63s", k, a, b); if (n < 1) continue;
        float v = n > 1 ? strtof(a, NULL) : 0;
        if (strlen(k) == 16 && strspn(k, "0123456789abcdefABCDEF") == 16) { NxrGrass *g = [NxrGrass new]; g->height = n > 1 ? v : 0; g->density = n > 2 ? strtof(b, NULL) : 0; g_nxr_grass[@(strtoull(k, NULL, 16))] = g; }
        else if (n > 1 && !strcmp(k, "height")) g_nxr_gc.height = v;
        else if (n > 1 && !strcmp(k, "density")) g_nxr_gc.density = v;
        else if (n > 1 && !strcmp(k, "reach")) g_nxr_gc.reach = v;
        else if (n > 1 && !strcmp(k, "wind")) g_nxr_gc.wind = v;
        else if (n > 1 && !strcmp(k, "ao")) g_nxr_gc.ao = v < 0 ? 0 : v > 1 ? 1 : v;
        else if (n > 1 && !strcmp(k, "stand")) g_nxr_gc.stand = v < 0 ? 0 : v > 1 ? 1 : v;
        else if (n > 1 && !strcmp(k, "targets")) g_nxr_gc.targets = atoi(a);
        else if (n > 1 && !strcmp(k, "flip")) g_nxr_gc.flip = atoi(a) != 0;
        else if (n > 1 && !strcmp(k, "lod")) { nxr_grass_lod l = {0, 0, 1, 0}; int m = sscanf(line, "%*s %f %f %f %f", &l.near, &l.far, &l.keep, &l.slope);
            if (m >= 2 && l.near >= 0 && l.far > l.near && l.keep >= 0 && l.slope >= 0) g_nxr_glod = l; else if (bad++ < 4) MLOG("[RED] DM_SHELL_GRASS: %s line %d: lod <near> <far> [<keep> [<slope>]] with 0 <= near < far; no rule", path, ln); }
        else if (n > 1 && !strcmp(k, "fs")) { if (g_nxr_gc.nfs < (int)(sizeof g_nxr_gc.fs / sizeof g_nxr_gc.fs[0])) strlcpy(g_nxr_gc.fs[g_nxr_gc.nfs++], a, sizeof g_nxr_gc.fs[0]); else if (bad++ < 4) MLOG("[RED] DM_SHELL_GRASS: %s line %d: more fs rows than the %d this host keeps; draws of %s get no shells", path, ln, (int)(sizeof g_nxr_gc.fs / sizeof g_nxr_gc.fs[0]), a); }
        else if (bad++ < 4) MLOG("[RED] DM_SHELL_GRASS: %s line %d is not a row this host knows (%s)", path, ln, k);
    }
    fclose(f);
    e = getenv("DM_SHELL_GRASS_LAYERS"); if (e && *e) g_nxr_gc.layers = atoi(e);
    if (g_nxr_gc.layers < 1) g_nxr_gc.layers = 1; if (g_nxr_gc.layers > NXR_GRASS_MAX_LAYERS) g_nxr_gc.layers = NXR_GRASS_MAX_LAYERS;
    if (!g_nxr_grass.count || !(g_nxr_gc.height > 0) || !(g_nxr_gc.density > 0) || !(g_nxr_gc.reach > 0)) { MLOG("[RED] DM_SHELL_GRASS: %s names %lu textures, height %g, density %g, reach %g; no shells", path, (unsigned long)g_nxr_grass.count, g_nxr_gc.height, g_nxr_gc.density, g_nxr_gc.reach); g_nxr_grass = nil; return; }
    g_nxr_grass_on = 1;
    MLOG("DM_SHELL_GRASS: %d shells for the G-buffer draws (%d colour targets or more) that bind one of %lu textures of %s; height %g, density %g, reach %g, wind %g, ao %g, stand %g%s; %d fragment shaders named%s; constants in fragment buffer %d",
         g_nxr_gc.layers, g_nxr_gc.targets, (unsigned long)g_nxr_grass.count, path, g_nxr_gc.height, g_nxr_gc.density, g_nxr_gc.reach, g_nxr_gc.wind, g_nxr_gc.ao, g_nxr_gc.stand, g_nxr_gc.flip ? ", flipped" : "", g_nxr_gc.nfs, g_nxr_gc.nfs ? "" : " (every one is taken to call nxr_grass)", NXR_BUF_GRASS);
}
static inline void nxr_grass_set(uint64_t gpu) { if ((g_ft_valid >> NXR_BUF_GRASS & 1) && g_ft_addr[NXR_BUF_GRASS] == gpu) return; enc_r_args(nil, MTLRenderStageFragment, gpu, NXR_BUF_GRASS); }
// With any hook on (nxr_ready): the constants that say none, bound for good, so a fragment shader that reads buffer NXR_BUF_GRASS runs as stock on a host started without DM_SHELL_GRASS
static void nxr_grass_ready(void) {
    id<MTLBuffer> b = [g_dev newBufferWithLength:256 options:MTLResourceStorageModeShared];   // zeros: mode 0
    if (!b) MDIE("cannot create the grass constants that say none");
    res_add(b); g_nxr_goff = b.gpuAddress; nxr_grass_set(g_nxr_goff);
}
// The entry of the draw being encoded, if it gets shells
static NxrGrass *nxr_grass_of(NvShader *fs, const p_draw *dw, const p_draw_idx *di) {
    __unsafe_unretained NxrGrass *g = (__bridge NxrGrass *)(void *)(uintptr_t)fs->nxr_pbr[2]; if (!g) return nil;
    int prim = dw ? dw->prim : di->prim;
    if ((prim != 4 && prim != 5) || (dw ? dw->ind || dw->mdi_cnt : di->ind || di->mdi_cnt) || g_geo_program || g_wl.on || g_mtk.on || g_geo_mesh.on || g_rp.fsp_pass || g_rp.sm_pass || S.rast_discard || S.tf_on) return nil;
    if (!g_pass.hd || !S.ds.dt || !S.ds.dw || (S.ds.df != NVN_DEPTH_FUNC_LESS && S.ds.df != NVN_DEPTH_FUNC_LEQUAL && S.ds.df != NVN_DEPTH_FUNC_GREATER && S.ds.df != NVN_DEPTH_FUNC_GEQUAL)) return nil;
    int nc = 0; for (int i = 0; i < 8; i++) nc += g_pass.cfmt[i] != 0;
    if (nc < g_nxr_gc.targets) return nil;
    if (g_nxr_gc.nfs) { int ok = 0; for (int i = 0; i < g_nxr_gc.nfs && !ok; i++) ok = !strncmp(fs->key, g_nxr_gc.fs[i], strlen(g_nxr_gc.fs[i])); if (!ok) return nil; }
    return g;
}
// From draw_, where it has the draw's viewport: a shell's is moved up the screen by its whole pixels. Up is where clip-space +y goes: towards y 0 of the target under a
// viewport of positive height, away from it under a flipped one
static void nxr_grass_viewport(MTLViewport *v) {
    g_nxr_gup = (v->height < 0) != (g_nxr_gc.flip != 0) ? 1 : -1;
    if (g_nxr_gshell) v->originY += (double)g_nxr_gup * g_nxr_gshift[g_nxr_gshell];
}
// From draw_, where it has the draw's depth bias (units, slope scale, clamp): a shell's depth is its ground's at the pixel it covers (above, and nvn_remix_grass.h).
// Added to the game's own polygon offset, away from the eye: towards larger depth under a LESS compare, smaller under a GREATER one
static void nxr_grass_bias(float bi[3]) {
    if (!g_nxr_gshell) return;
    float s = nxr_grass_slope(g_nxr_gshift[g_nxr_gshell], g_nxr_gc.stand);
    bi[1] += S.ds.df == NVN_DEPTH_FUNC_GREATER || S.ds.df == NVN_DEPTH_FUNC_GEQUAL ? -s : s;
    bi[2] = 0;   // the game's clamp is for its own offset: it would cut the shell's short
}
// ---------- Fewer shells far away (DM_SHELL_GRASS_CULL) ----------
// The rule and its arithmetic are nvn_remix_grass.h's. What the host adds is the draw's nearest view depth, measured before its shells are drawn, from what the draw
// itself binds and the camera table (nvn_remix_cam.h) says about its vertex shader:
//   - `<key> vs <location> 0 aPos` (or aPosW): which vertex attribute is the position. Three 32-bit or 16-bit floats in a per-vertex stream; anything else is not measured;
//   - `<key> vs <block> <offset> mL2W`: the shader's local-to-world matrix, for aPos. A shader that picks its matrix per vertex (a palette, skinning) has no such
//     single matrix: it gets no aPos row and its draws are not measured;
//   - the mW2P row DM_CAMERA_BLOCK reads.
// The box around the vertices the draw reads is taken once per mesh (the stream, the indices, the counts) and kept, with three of its vertices hashed to notice another
// mesh at the same place; its least clip w under mW2P * mL2W is the nearest view depth any fragment of the draw can have (clip w is the view depth of a perspective
// camera, the distance 1 / gl_FragCoord.w a fragment module tests). Read from memory as the draw's deferred updates leave it, and only where no write is pending on the
// GPU or in this submission. Every doubt keeps all the shells: no row, an instanced or indirect draw, another format, memory that cannot be read now. The log says why
// the first time each reason is met, and names the first draws that lose shells.
// Not seen in a run. What a run has to show first: the `measured` share in the DM_SHELL_GRASS lines, and that no lawn near the camera loses its blades.
static struct { uint64_t va, ia, check; uint32_t stride, count, kind; int32_t first; float lo[3], hi[3]; uint8_t have; } g_nxr_gbox[512];
static int nxr_mem_now(uint64_t a, uint64_t n) {   // n bytes at a hold, to the CPU, what a draw encoded now reads
    uint64_t end = a + n; if (!n || end < a || nvn_sparse_gen() || !nvn_host_readable(a, n)) return 0;
    return !(pend_hits(a, n) || g_sbw_over || sbw_hits(a, end) || hw_sub_hits(a, end) || gw_live(a, end));
}
static void nxr_grass_cull_start(void) {
    const char *e = getenv("DM_SHELL_GRASS_CULL"); if (!e || !atoi(e)) return;
    int nk[NXR_CAM_KINDS] = {0}; for (int i = 0; i < g_nxr_camt.n; i++) nk[g_nxr_camt.row[i].kind]++;
    if (!g_nxr_grass_on || !g_nxr_cam_on) { MLOG("DM_SHELL_GRASS_CULL=%s: ignored (it needs DM_SHELL_GRASS=1 with its grass.tsv and DM_CAMERA_BLOCK=1 with its table)", e); return; }
    if (!(g_nxr_glod.far > 0)) { MLOG("[RED] DM_SHELL_GRASS_CULL: grass.tsv has no `lod <near> <far>` row, so there is no distance to cut at; every shell is drawn"); return; }
    if (!nk[NXR_CAM_APOS] && !nk[NXR_CAM_APOSW]) { MLOG("[RED] DM_SHELL_GRASS_CULL: the camera table names no vertex shader's position attribute (aPos or aPosW rows), so no draw can be measured; every shell is drawn"); return; }
    g_nxr_gcull = 1;
    MLOG("DM_SHELL_GRASS_CULL: a grass draw whose nearest view depth is %g world units or more gets no shells, and from %g on only those whose lower move is under reach * (%g + %g * nearness); measured for the %d vertex shaders with an aPos row (%d mL2W rows) and the %d with an aPosW row",
         g_nxr_glod.far, g_nxr_glod.near, g_nxr_glod.keep, g_nxr_glod.slope, nk[NXR_CAM_APOS], nk[NXR_CAM_L2W], nk[NXR_CAM_APOSW]);
}
// The nearest view depth of the draw being encoded. 1, or 0 with *why saying why it is not known
static int nxr_grass_zmin(NvShader *vs, const p_draw *dw, const p_draw_idx *di, double *z, const char **why) {
    const nxr_cam_row *rp = nxr_cam_row_of(vs, 0, NXR_CAM_APOS), *rw = rp ? NULL : nxr_cam_row_of(vs, 0, NXR_CAM_APOSW), *rm = nxr_cam_row_of(vs, 0, NXR_CAM_W2P), *rl = rp ? nxr_cam_row_of(vs, 0, NXR_CAM_L2W) : NULL;
    if (!rp && !rw) { *why = "its vertex shader has no aPos or aPosW row in the camera table"; return 0; }
    if (!rm || (rp && !rl)) { *why = rm ? "its vertex shader has an aPos row and no mL2W row" : "its vertex shader has no mW2P row"; return 0; }
    if ((dw ? dw->instances : di->instances) > 1) { *why = "it is instanced"; return 0; }
    int a = (rp ? rp : rw)->block; if (a >= S.nattr || a >= 32) { *why = "the position attribute is not bound"; return 0; }
    int f = S.attr[a].fmt, st = S.attr[a].stream, cls = f >= 0x01 && f <= 0x30 ? (f - 1) % 12 : -1, comps = cls < 0 ? 0 : (f - 1) / 12 + 1;
    if ((cls != 9 && cls != 4) || comps < 3 || st >= 16 || !S.stream[st].stride || S.stream[st].divisor) { *why = "its position is not three 32-bit or 16-bit floats in a per-vertex stream"; return 0; }
    uint64_t va = S.vbuf[st].address + S.attr[a].offset, vsz = S.vbuf[st].size > S.attr[a].offset ? S.vbuf[st].size - S.attr[a].offset : 0; uint32_t stride = S.stream[st].stride, count = (uint32_t)(dw ? dw->count : di->count);
    int isz = di ? 1 << di->itype : 0, eb = cls == 4 ? 6 : 12; uint64_t ia = di ? di->ibuf : 0; int64_t first = dw ? dw->first : di->base_vertex;
    if (!S.vbuf[st].address || !count || count > (1u << 22) || (di && ((unsigned)di->itype > 2 || !ia || (ia & (uint64_t)(isz - 1))))) { *why = "it has no vertices the host can read, or more than 4 million"; return 0; }
    if (di && !nxr_mem_now(ia, (uint64_t)count * (uint64_t)isz)) { *why = "its indices cannot be read now (a write to them is pending)"; return 0; }
    nxr_grass_vsrc v = {(const uint8_t *)(uintptr_t)va, vsz, stride, cls == 4};
    const void *idx = di ? (const void *)(uintptr_t)ia : NULL;
    // three of its vertices: the first, the middle and the last it reads
    uint8_t smp[36] = {0}; uint32_t at[3] = {0, count / 2, count - 1};
    for (int k = 0; k < 3; k++) { int64_t i = first + (idx ? nxr_grass_index(idx, isz, at[k]) : (int64_t)at[k]);
        if (idx && i < first) continue;   // a restart index
        uint64_t off = (uint64_t)i * stride; if (i < 0 || off + (uint64_t)eb > vsz || !nxr_mem_now(va + off, (uint64_t)eb)) { *why = "its vertices cannot be read now (outside the bound range, or a write to them is pending)"; return 0; }
        memcpy(smp + 12 * k, v.base + off, (size_t)eb); }
    uint64_t check = nxr_xxh64(smp, sizeof smp, 0); uint32_t kind = (uint32_t)f | (uint32_t)isz << 8;
    uint64_t hk[5] = {va, ia, (uint64_t)stride << 32 | count, (uint64_t)kind << 32 | (uint32_t)first, vsz}; __typeof__(&g_nxr_gbox[0]) b = &g_nxr_gbox[nxr_xxh64((const uint8_t *)hk, sizeof hk, 0) & 511];
    if (!(b->have && b->va == va && b->ia == ia && b->check == check && b->stride == stride && b->count == count && b->kind == kind && b->first == (int32_t)first)) {
        float lo[3], hi[3]; int64_t vlo = 0, vhi = 0;
        if (nxr_grass_bounds(&v, idx, isz, count, first, lo, hi, &vlo, &vhi)) { *why = "a vertex it reads lies outside the bound range, or its position is not finite"; return 0; }
        if (!nxr_mem_now(va + (uint64_t)vlo * stride, (uint64_t)(vhi - vlo) * stride + (uint64_t)eb)) { *why = "its vertices cannot be read now (outside the bound range, or a write to them is pending)"; return 0; }
        b->have = 1; b->va = va; b->ia = ia; b->check = check; b->stride = stride; b->count = count; b->kind = kind; b->first = (int32_t)first; memcpy(b->lo, lo, sizeof lo); memcpy(b->hi, hi, sizeof hi);
    }
    float m[16], l[12];
    if (!nxr_cam_read(rm, m, sizeof m) || (rl && !nxr_cam_read(rl, l, sizeof l))) { *why = "its mW2P or mL2W is not bound where the camera table says"; return 0; }
    *z = nxr_grass_box_w(m, rl ? l : NULL, b->lo, b->hi);
    if (!(*z == *z)) { *why = "its matrices are not finite"; return 0; }
    return 1;
}
// From nxr_grass_bind, for a draw that gets g_nxr_gn shells: how many of them are drawn
static void nxr_grass_cull(const p_draw *dw, const p_draw_idx *di) {
    __unsafe_unretained NvShader *vs = S.prog ? prog_get(S.prog)->sh[0] : nil; double z = 0; const char *why = "it has no vertex shader";
    if (!vs || !nxr_grass_zmin(vs, dw, di, &z, &why)) {
        static const char *seen[12]; static int ns; int i = 0; while (i < ns && seen[i] != why) i++;
        if (i == ns && ns < 12) { seen[ns++] = why; MLOG("DM_SHELL_GRASS_CULL: a grass draw is not measured and keeps every shell: %s (vertex shader %s; the first such draw, frame %llu)", why, vs ? vs->key : "-", (unsigned long long)atomic_load(&g_cur_frame)); }
        return;
    }
    g_nxr_gmeasured++;
    int keep = nxr_grass_keep(g_nxr_gn, g_nxr_gshift, g_nxr_gpar[0].reach, z, &g_nxr_glod);
    if (keep < g_nxr_gn) { g_nxr_gcut += (uint64_t)(g_nxr_gn - keep); g_nxr_gcut_draws++;
        if (!(g_nxr_gcut_draws & (g_nxr_gcut_draws - 1))) MLOG("DM_SHELL_GRASS_CULL: draw #%llu with fewer shells (frame %llu, vertex shader %s): nearest view depth %.1f, %d of %d shells drawn; %llu shells not drawn in this run, %llu draws measured",
            (unsigned long long)g_nxr_gcut_draws, (unsigned long long)atomic_load(&g_cur_frame), vs->key, z, keep, g_nxr_gn, (unsigned long long)g_nxr_gcut, (unsigned long long)g_nxr_gmeasured); }
    g_nxr_gkeep = keep;
}
static void nxr_grass_block(void) {
    __strong id<MTLBuffer> ab; arena_at at = arena_take((size_t)(g_nxr_gn + 1) * sizeof(nxr_grass_params), &ab);
    memcpy(at.cpu, g_nxr_gpar, (size_t)(g_nxr_gn + 1) * sizeof(nxr_grass_params)); g_nxr_gblk = at.gpu; g_nxr_gblk_pass = g_pass.serial;
}
// From draw_, after the fragment shader's arguments: the constants of this draw. A draw that gets shells has a block in the frame arena, its own constants (mode 1) and
// then each shell's (mode 2), which the shells that follow bind in turn
static void nxr_grass_bind(id en, NvShader *fs, const p_draw *dw, const p_draw_idx *di) {
    (void)en;
    if (g_nxr_gshell) {
        if (g_nxr_gblk_pass != g_pass.serial) nxr_grass_block();   // the shell opened another pass (a pass split): the block again, in an arena that pass's submission keeps
        nxr_grass_set(g_nxr_gblk + (uint64_t)g_nxr_gshell * sizeof(nxr_grass_params)); g_nxr_gok = 1; return;
    }
    __unsafe_unretained NxrGrass *g = nxr_grass_of(fs, dw, di);
    if (!g) { nxr_grass_set(g_nxr_goff); return; }
    float reach = g_nxr_gc.reach * (float)g_pass.th; if (reach < 1) reach = 1;
    int n = g_nxr_gn = nxr_grass_shifts(g_nxr_gc.layers, reach, g_nxr_gshift);
    for (int j = 0; j <= n; j++) g_nxr_gpar[j] = (nxr_grass_params){.mode = j ? 2 : 1, .shift_hi = (float)g_nxr_gshift[j], .shift_lo = j ? (float)g_nxr_gshift[j - 1] : 0, .up_y = g_nxr_gup,
        .height = g->height > 0 ? g->height : g_nxr_gc.height, .density = g->density > 0 ? g->density : g_nxr_gc.density, .reach = reach,
        .frame = (float)(atomic_load(&g_cur_frame) & 0xfffff), .wind = g_nxr_gc.wind, .ao = g_nxr_gc.ao, .layer = (float)j / (float)(n ? n : 1), .tex = (uint32_t)fs->nxr_pbr[3]};
    g_nxr_gkeep = n; if (__builtin_expect(g_nxr_gcull, 0) && n) nxr_grass_cull(dw, di);   // DM_SHELL_GRASS_CULL: fewer of them for a draw far away
    nxr_grass_block(); g_nxr_ghit = g;
    nxr_grass_set(g_nxr_gblk);
}
// A draw, and its shells if it turned out to be one that gets them (draw, in place of draw_). The shells go through draw_ whole, so each binds what the draw bound and
// finds the pass, the pipeline and the argument blocks the draw left; a shell that draw_ gives up on before its constants are bound ends the run
static void nxr_grass_draw(const p_draw *dw, const p_draw_idx *di) {
    if (g_nxr_gshell) { draw_(dw, di); return; }   // a shell that draw_ encodes again (a texture upgrade ended its pass)
    g_nxr_ghit = nil;
    draw_(dw, di);
    __unsafe_unretained NxrGrass *g = g_nxr_ghit; g_nxr_ghit = nil;
    if (!g || !g_enc || !g_nxr_gn) { if (g) nxr_grass_set(g_nxr_goff); return; }
    int n = g_nxr_gkeep < g_nxr_gn ? g_nxr_gkeep : g_nxr_gn; uint64_t pass0 = g_stat_pass;   // all of them, or the first ones of a draw far away (nxr_grass_cull)
    for (int j = 1; j <= n; j++) {
        g_nxr_gshell = j; g_nxr_gok = 0;
        draw_(dw, di);
        if (!g_nxr_gok) break;
        g_nxr_gshells++;
    }
    g_nxr_gshell = 0; g_nxr_ghit = nil;
    nxr_grass_set(g_nxr_goff);   // nothing drawn after this, by whatever path, reads a shell's constants
    g_nxr_gdraws++;
    if (!(g_nxr_gdraws & (g_nxr_gdraws - 1)))   // the 1st, 2nd, 4th, 8th ...
        MLOG("DM_SHELL_GRASS: draw #%llu with shells (frame %llu, pass %llu%s, fragment shader %s, tagged textures in registers %#x): %d shells up to %d pixels, target %lux%lu; %llu shells in this run", (unsigned long long)g_nxr_gdraws, (unsigned long long)atomic_load(&g_cur_frame),
             (unsigned long long)pass0, pass0 != g_stat_pass ? " and the next" : "", S.prog && prog_get(S.prog)->sh[1] ? prog_get(S.prog)->sh[1]->key : "-", (unsigned)g_nxr_gpar[0].tex, n, g_nxr_gshift[g_nxr_gn], (unsigned long)g_pass.tw, (unsigned long)g_pass.th, (unsigned long long)g_nxr_gshells);
}
