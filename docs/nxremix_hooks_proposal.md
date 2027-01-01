# NXRemix hooks in the NVN layer (proposal)

Two opt-in hooks in the NVN-on-Metal layer for shader and texture replacement work that lives outside this repository: the scene depth in a fixed fragment texture slot, and textures dumped and replaced by content hash. Both are off unless their environment switch is set. This branch (`worktree-nxremix-hooks`) holds them as a proposal: they compile, the override file reader is tested against the asset factory's own files, and nothing here has been run in a game yet (see [What is and is not checked](#what-is-and-is-not-checked)).

The code is `dm/gfx/nvn/nvn_remix.inc`, included at the end of `nvn_mtl.m`, the KTX2 reader `dm/gfx/nvn/nvn_remix_ktx2.h`, and the call sites listed under [Boundaries touched](#boundaries-touched).

## What was already there

Checked in `nvn_mtl.m`, [env_switches.tsv](env_switches.tsv) and [04-graphics.md](agents/04-graphics.md) before adding anything:

| Need | Already in the host | Used here |
|---|---|---|
| 16x anisotropic filtering | `DM_NVN_ANISO=<2..16>` (`nvn_aniso.h`), a floor on the anisotropy of surface samplers | As it is. Nothing added |
| Render targets as images | `DM_NVN_TEXDUMP`, `DM_NVN_TEXSNAP`, `DM_NVN_TEXRAW`, `DM_CTL` `texdump` / `texraw` | Not the same thing: they save render targets or one texture by serial, per frame. No dump of the game's own textures by content |
| Pass and binding listing | `DM_NVN_PASSDUMP` (`P` lines with `mtl=`), `DM_NVN_CBDUMP` | Use them to confirm which pass got which depth texture (below) |
| The depth a draw's own pass writes | `DM_NVN_FB_DEPTH` (a snapshot for a game shader that samples its own pass's depth) | A different case: it serves reads the game itself makes. No switch exposes depth to a shader the game did not write |
| Texture replacement | `DM_ROMFS_OVERLAY` replaces files of the RomFS | File level only. Nothing replaces a texture at upload |

So: anisotropy is not rebuilt, and the two hooks below are new.

## The switches

| Switch | Effect |
|---|---|
| `DM_EXPOSE_SCENE_DEPTH=1` | The frame's scene depth in fragment texture slot 1 of every game render pass: the texture itself, or a copy in the passes that attach it |
| `DM_EXPOSE_SCENE_GBUF=<n>` | With `DM_EXPOSE_SCENE_DEPTH=1`: colour attachment `<n>` (1 to 7) of the scene depth's pass in fragment texture slot 4 of every game render pass that does not attach it ([below](#scene-g-buffer-target-dm_expose_scene_gbuf); branch `nxremix-gbuf`) |
| `DM_HALF_RES_AO=1` | With `DM_EXPOSE_SCENE_DEPTH=1`: ambient occlusion computed by the host at half the scene depth's size, blurred within depth edges, in fragment texture slot 5 of the passes that may read it ([below](#half-resolution-ambient-occlusion-dm_half_res_ao); branch `worktree-nxremix-p6-host`) |
| `DM_HALF_RES_AO_FS=<key>[,<key>...]` | With `DM_HALF_RES_AO`: the fragment shaders that read slot 5; the occlusion is computed only before the passes they draw in |
| `DM_HALF_RES_AO_TUNE=<name>=<value>[,...]` | With `DM_HALF_RES_AO`: the field of view, radius, steps and blur ([Settings](#settings-dm_half_res_ao_tune)) |
| `DM_HALF_RES_TEMPORAL=1` | With `DM_HALF_RES_AO=1` and `DM_CAMERA_BLOCK=1`: that occlusion accumulated over frames; slot 5 holds the accumulated result, slot 6 last frame's ([below](#history-for-the-half-size-pass-dm_half_res_temporal)) |
| `DM_HALF_RES_SSGI=1` | With `DM_HALF_RES_AO=1` and `DM_CAMERA_BLOCK=1`: one bounce of indirect light gathered from the frame's lit scene at the same half size, accumulated over frames, in fragment texture slot 7 ([below](#half-resolution-bounce-dm_half_res_ssgi)) |
| `DM_HALF_RES_SSGI_TUNE=<name>=<value>[,...]` | With `DM_HALF_RES_SSGI`: the rays, the sources and the history ([Settings](#settings-dm_half_res_ssgi_tune)) |
| `DM_CAMERA_BLOCK=1` | With `DM_EXPOSE_SCENE_DEPTH=1` and a table: a 160-byte camera block (reprojection to last frame, view rows, eye) in fragment buffer 26 ([below](#the-camera-block-dm_camera_block)) |
| `DM_CAMERA_BLOCK_TABLE=<file>` | With `DM_CAMERA_BLOCK`: where the game keeps its world-to-clip matrix. Default `camera_uniforms.tsv` in `DM_TEX_OVERRIDE_DIR` |
| `DM_CAMERA_BLOCK_CUT=<units>[,<degrees>]` | With `DM_CAMERA_BLOCK`: the move in one frame past which history is not usable (300, 25) |
| `DM_TEX_DUMP_DIR=<dir>` | Each 2D texture uploaded from the game's storage, once per content hash, as `<dir>/<hash>.png`, with a row in `<dir>/manifest.tsv`. The host makes the folder |
| `DM_TEX_DUMP_MIN_DIM=<px>` | With `DM_TEX_DUMP_DIR`: only textures whose width and height are both at least `<px>` (512 leaves out interface pieces and icons). The others are not hashed either, unless `DM_TEX_OVERRIDE_DIR` is set |
| `DM_TEX_DUMP_SCENE=1` | With `DM_TEX_DUMP_DIR`: nothing is dumped at upload. Each `DM_CTL` `texdump_scene` line (Mac) dumps the 2D textures fragment shaders bind in the next frame ([below](#one-frames-textures-texdump_scene)) |
| `DM_TEX_OVERRIDE_DIR=<dir>` | `<dir>/<hash>_albedo.ktx2` drawn in place of the texture with that hash; `<hash>_normal.ktx2` and `<hash>_rough.ktx2` in fragment texture slots 2 and 3 of the draws that bind it |

| `DM_SHELL_GRASS=1` | With `DM_TEX_OVERRIDE_DIR` and its `grass.tsv`: a G-buffer draw that binds a texture the file names is drawn again as shells, each a few pixels further up the screen, with the layer's constants in fragment buffer 27 ([Shell grass](#shell-grass); branch `nxremix-grass`) |
| `DM_SHELL_GRASS_LAYERS=<n>` | With `DM_SHELL_GRASS`: the shells after each grass draw, 1 to 32 (default 10) |
| `DM_SHELL_GRASS_CULL=1` | With `DM_SHELL_GRASS`, `DM_CAMERA_BLOCK` and a `lod` row in `grass.tsv`: fewer shells for a grass draw that is far away, none past the far distance ([below](#fewer-shells-far-away-dm_shell_grass_cull)) |
| `DM_APP_POOL_MB=<MB>` | An application pool of that size instead of the profile's `app_pool`, for a run patched to render above the console's resolution ([below](#application-pool-for-a-higher-render-resolution)). Not a graphics hook: `hle_svc.c` |

All of them are read once at start (the graphics ones when the Metal device is made). Setting them later through `DM_CTL`'s `env` does nothing.

## Metal binding slots

The translated shaders read every texture through their argument block (a buffer of resource IDs), so the fragment stage's argument table (`g_ft`) has no texture bound by the game's draws. The hooks use that table's direct texture slots:

| Fragment texture index | Constant | Holds | MSL declaration on the fragment entry point |
|---|---|---|---|
| 0 | none | Nothing, as before | none |
| 1 | `NXR_SLOT_SCENE_DEPTH` | The scene depth or its copy, or a 1x1 `Depth32Float` of 1.0 | `depth2d<float> nxr_scene_depth [[texture(1)]]` |
| 2 | `NXR_SLOT_NORMAL` | The normal map of the draw's override, or 1x1 RGBA8 (128, 128, 255, 0) | `texture2d<float> nxr_normal [[texture(2)]]` |
| 3 | `NXR_SLOT_ROUGH` | The roughness map of the draw's override, or 1x1 RGBA8 (255, 255, 255, 0) | `texture2d<float> nxr_rough [[texture(3)]]` |
| 4 | `NXR_SLOT_SCENE_GBUF` | Only with `DM_EXPOSE_SCENE_GBUF`: that colour attachment of the scene depth's pass, or 1x1 RGBA8 (0, 0, 0, 0). With `DM_HALF_RES_AO` alone the slot exists and holds that stand-in | `texture2d<float> nxr_scene_gbuf [[texture(4)]]` |
| 5 | `NXR_SLOT_HALF_AO` | Only with `DM_HALF_RES_AO`: the half-size occlusion, `RG16Float` (R visibility, 1 open; G the texel's depth key), or 1x1 `RG16Float` (1, 0) | `texture2d<float> nxr_half_ao [[texture(5)]]` |
| 6 | `NXR_SLOT_HALF_PREV` | Only with `DM_HALF_RES_TEMPORAL`: last frame's accumulated occlusion, `RGBA16Float` (R visibility, G last frame's depth key, B frames accumulated), or 1x1 `RGBA16Float` (1, 0, 0, 0). With it slot 5 is `RGBA16Float` too, with the frames accumulated in B. With `DM_HALF_RES_SSGI` alone the slot exists and holds that stand-in | `texture2d<float> nxr_half_prev [[texture(6)]]` |
| 7 | `NXR_SLOT_HALF_GI` | Only with `DM_HALF_RES_SSGI`: the half-size bounce, `RGBA16Float` (RGB the gathered radiance, A the frames accumulated, 0 on the far plane), or 1x1 `RGBA16Float` (0, 0, 0, 0) | `texture2d<float> nxr_half_gi [[texture(7)]]` |

One fragment buffer beside the textures (27 is the grass block, below):

| Fragment buffer index | Constant | Holds | MSL declaration |
|---|---|---|---|
| 26 | `NXR_BUF_CAMERA` | Only with `DM_CAMERA_BLOCK`: this frame's 160-byte camera block from the frame's first draw of a named vertex shader on; 160 zero bytes before it and in a frame with none | `constant nxr_camera& nxr_cam [[buffer(26)]]` |

Rules for a shader that uses them:

- With no hook switch set, the table has one texture slot (index 0), as on `main`. A shader that declares `[[texture(1)]]` to `[[texture(3)]]` must run only on a host started with at least one of the three switches: any one of them makes the table four slots wide and fills all three with stand-ins from the first render pass on. Index 4 exists only on a host started with `DM_EXPOSE_SCENE_GBUF` (and `DM_EXPOSE_SCENE_DEPTH=1`): a shader that declares `[[texture(4)]]` must run only there, or on a host started with `DM_HALF_RES_AO`. Index 5 exists only on a host started with `DM_HALF_RES_AO=1` (and `DM_EXPOSE_SCENE_DEPTH=1`), which makes the table six slots wide: a shader that declares `[[texture(5)]]` must run only there. Index 6 exists only with `DM_HALF_RES_TEMPORAL=1` (seven slots) or `DM_HALF_RES_SSGI=1`, index 7 only with `DM_HALF_RES_SSGI=1` (eight slots), and fragment buffer 26 is bound only with `DM_CAMERA_BLOCK=1`: a shader that declares one of them must run only on a host started with that switch.
- No sampler slot is reserved. Declare the sampler in the shader: `constexpr sampler s(filter::linear, mip_filter::linear, address::repeat);`.
- A slot always holds a texture. `get_width() > 1` tells a real one from the stand-in; the two colour stand-ins also have alpha 0.
- Vertex, compute and mesh stages get nothing.
- The depth value is what the game's pass wrote, in Metal's range (0 near, 1 far for a game that keeps NVN's GL depth mode, after the vertex shaders' `z' = z/2 + w/2`; see [04-graphics.md, Depth convention](agents/04-graphics.md#5-depth-convention)). Turning it into view-space distance needs the game's projection constants, which the host does not know.
- Roughness is read from the red channel: the roughness file may be one channel (R8, BC4) or carry the value in R, G and B.

## Scene depth: which texture, in which passes

Decided as each game render pass opens (`nxr_pass_open`), with the pass before it ended:

1. **Which texture.** Among the passes so far in the frame that draw both colour and depth, the scene depth is the depth attachment of the one with the most colour targets, then the largest, then the latest. Only level 0 of a single-sampled 2D depth texture (`Depth16Unorm`, `Depth32Float`, `Depth32Float_Stencil8`) that has shader-read usage qualifies. The choice starts again at each frame; passes before the frame's first qualifying pass see the stand-in.
2. **A pass that does not attach it** gets the texture itself in slot 1. No copy, no cost.
3. **A pass that attaches it** (as depth or as stencil) cannot sample it, and gets a copy: a private texture of the same format and size, filled by one texture copy as that pass opens. The copy is taken again only when both of these hold:
   - **Depth was written since the copy**, by a pass that had the scene depth attached: a depth clear, or a draw with the depth test and depth writes both on. A pass that only tests against it (the interface, decals, the tone mapping pass) never makes the copy stale, however many of them follow each other.
   - **The opening pass is not the previous one going on.** The host ends and reopens a long pass on the same targets (after 256 draws, around a compute dispatch or a copy). NVN has no passes, only the targets the game set, so the reopened part keeps the copy the first part opened with, as its draws would have had unsplit.

The log names each new choice (the first eight), `scene depth: 1920x1080 Metal format 260 mtl=0x… from pass N of frame F (4 colour targets)`, and the copies at the 1st, 10th and 100th: `scene depth: copy #10 for a pass that attaches it (frame F, pass N, 1920x1080)`, from which the copies per frame can be read. `DM_NVN_PASSDUMP`'s `P` lines carry the same `mtl=` pointer.

### Fire Emblem: Three Houses: the depth buffer is single-sampled

Checked offline. The profile's own files do not say: `pso_manifest.tsv` in `dm/games/010055D009F78000` is the empty seed list (no pipeline recorded), `shader_facts.tsv` holds only compute work-group sizes, and the game note does not mention multisampling. The evidence is in the game's work folder, read without running anything:

- **Recorded pipelines.** The `pso_user.tsv` of ten earlier runs (1080p and 4K) and of the installed app: 2,095 render pipeline rows, decoded with `pso_skey`'s layout. Every row has sample count 1. 1,548 use depth-stencil format 260 (`Depth32Float_Stencil8`), 71 use 252 (`Depth32Float`), 476 no depth.
- **A pass dump of one 3D frame** (`runs/scene1/passdump.txt`, frame 7641, the map view, 44 passes): every attachment line reads `ms1`. The scene's depth is one `Depth32Float_Stencil8` texture at the render resolution (serial 6, 1920x1080 in that run), attached by the four-target G-buffer pass and by 17 later passes.

So no multisample resolve is needed for this game, and none was added. A game with a multisampled scene depth still gets the stand-in (it would need `depth2d_ms` in the shader or a resolve in the host); that stays open.

The same pass dump changed two rules of the first version of this hook:

- **The tone mapping and interface passes keep the scene depth attached.** Passes 241207 to 241217 of that frame (the pass that samples the HDR target, then the interface on the window texture) all attach serial 6. Under the first rule ("only passes that do not attach it") they would have read the stand-in, which is exactly where an ambient occlusion or tone mapping edit wants the depth. Rule 3 above is for them. The passes after the scene that do not attach it are small ones: the 16 exposure and bloom passes and four others.
- **The shadow pass has a colour target.** Pass 241175 draws a 1024x1024 `Depth32Float` beside an `R32Float` target. "A shadow pass has no colour target" does not hold, and "the largest pass" alone would pick a 4096x4096 shadow map over a 3840x2160 scene. The colour target count comes first for that reason: the G-buffer pass has four.

Expected copies in a frame like that one: one when the first pass after the G-buffer opens, and one more after each later pass that writes depth; none for the seven tone mapping and interface passes at the end unless one of them writes depth. How many that is has not been measured; the log lines above give it, with the number of reopened passes that kept their copy.

Open:

- The copy is the whole depth-stencil texture (5 bytes a pixel for format 260: 41 MB at 3840x2160). A depth-only or dirty-rectangle copy, as `DM_NVN_FB_DEPTH_RECT` does for the game's own reads, would be cheaper.
- "Wrote depth" is read from the record the host keeps for its own same-pass depth reads (`g_fb_dwrote`, set by `fb_prepare` from each draw's depth state and by depth clears). It is the game's depth state, not the attachment's store action: the host stores a written depth attachment anyway. A write that reaches the texture another way (a texture copy into it, an image store) does not mark the copy stale until the next frame. With `DM_NVN_FB_SNAP=0` the host keeps no such record, and every pass that attached the scene depth then counts as having written it (more copies, never a stale one).
- With `DM_NVN_BARRIER=game` the host orders a pass only after the previous pass's fragment stage. The default (`full`) orders every pass after all earlier work, which is what the hook relies on.
- The hook keeps the chosen texture alive for the frame but does not stop the host's render-target recycling (`DM_NVN_RT_RECYCLE`) from giving its heap to another texture if the game releases the target in the same frame. Not seen, not excluded.

## Scene G-buffer target: DM_EXPOSE_SCENE_GBUF

`DM_EXPOSE_SCENE_GBUF=<n>` (1 to 7), together with `DM_EXPOSE_SCENE_DEPTH=1`, exposes one colour target of the pass the scene depth comes from: whenever a pass passes the scene depth's rank test (most colour targets, then largest, then latest), its `colorAttachments[n]` is remembered beside the depth, as the root texture, and forgotten with it at the next frame. It must be a single-sampled 2D texture with shader-read usage; otherwise, or when the pass has no attachment `n`, nothing is exposed while that pass is the scene depth's. For Fire Emblem: Three Houses `n` is 1, the G-buffer target that holds the normal's xy and the gloss in z ([its note](../dm/games/010055D009F78000/README.md)).

Every game render pass that opens afterwards in the frame and does not attach that texture (any of its eight colour attachments, compared by root) has it in fragment texture slot 4, `texture2d<float> nxr_scene_gbuf [[texture(4)]]`. No copy is made, unlike the depth: a pass that attaches it, the G-buffer pass itself and any decal pass that blends into it, reads the stand-in, a 1x1 `RGBA8Unorm` of 0, as do the passes before the frame's first qualifying pass. `get_width() > 1` tells the real one. The values are the game's own encoding in the target's own format; the host does not decode them.

With the switch on, the fragment argument table has five texture slots; unset or 0, it keeps four (or one with no hook) and nothing else changes. Without `DM_EXPOSE_SCENE_DEPTH=1`, or with `<n>` outside 1 to 7, the switch is ignored with one log line. The log names the switch at start and each newly exposed texture (the first eight): `scene G-buffer: colour attachment 1, 1920x1080 Metal format 70 mtl=0x… from pass N of frame F`. The same limits as the depth hold for barriers and render-target recycling (above). Not run in a game yet: the host builds with it.

## Half-resolution ambient occlusion: DM_HALF_RES_AO

`DM_HALF_RES_AO=1`, together with `DM_EXPOSE_SCENE_DEPTH=1`, on the branch `worktree-nxremix-p6-host` (from `nxremix-gbuf`). Off by default; without `DM_EXPOSE_SCENE_DEPTH=1` it is ignored with one log line.

Why: the remix composite computes ambient occlusion in its own fragment shader, 16 and more scene depth taps a pixel, up to 300 pixels away. At 3840x2160 that was about 5 ms of a 10 ms composite on an M2 Pro (the recipe's Phase 5 report), mostly cache misses in a 33 MB depth texture. The host computes the same occlusion once at half the scene depth's size and the shader reads the result.

### What the host does

As a game render pass opens (`nxr_pass_open`, the pass before it ended), four compute dispatches over a `ceil(W/2) x ceil(H/2)` grid, in the copy encoder the host's other dispatches use, each behind a barrier (`nvn_remix.inc` `nxr_ao_run`; the kernels are `dm/gfx/msl/nxr_ao.metal`, built into the host with its other shaders):

| Dispatch | Reads | Writes | What |
|---|---|---|---|
| `nxr_ao_key` | The scene depth | `R32Float` key | One depth texel of each 2x2 block (texel (i, j) is depth texel (2i, 2j)) as its key, k = d for a reversed depth buffer, 1 - d for a forward one |
| `nxr_ao_gtao` | The key | `RG16Float` | The horizon-based occlusion of Jimenez et al. (as XeGTAO has it, and as the recipe's `gtao.metal`): 2 slices of 4 steps each way by default, normals rebuilt from the key. R is the visibility, G the key |
| `nxr_ao_blur`, x | That | A second `RG16Float` | A Gaussian (2 taps a side by default) whose taps count by how close their distance is to the centre's, and not at all past 1/33 of it |
| `nxr_ao_blur`, y | That | The first `RG16Float` | The same along y. This is the texture in slot 5 |

The three targets are private textures made at the first run and made again when the scene depth's size changes (12 bytes a half-size texel: 25 MB at 3840x2160). With the switch unset none is made, no kernel is loaded, the table keeps its slot count and the call sites are untaken branches.

What it does not do:

- **Contact shadows.** They march towards the sun, and the sun's direction is in the game's own constants, which the host does not read. The second channel holds the depth key instead, which is what makes the read below cheap. The recipe's contact shadow march stays in its shader.
- **The game's own normals.** `DM_EXPOSE_SCENE_GBUF` exposes the G-buffer target, but its encoding is the game's (Three Houses: octahedral world normals in an `RGB10A2`), and a host kernel that decoded it would be a rule for one game. Normals come from the depth, as in the recipe's module.
- **The projection.** The host does not know it. As in the recipe's module, view distance is taken as 1 / k up to a constant (a reversed depth buffer with the far plane at infinity; near enough for a finite far plane), the radius is a fraction of each pixel's own distance, and only tan(fov / 2) is needed, for the shape of the normals.

### Which passes get it

The host does not know which shader reads slot 5. By default the occlusion is computed for every pass that may: one that opens after the frame's scene depth is known, is not the pass before it going on (a long pass the host ended and reopened), draws colour, and either has fewer colour targets than the scene depth's pass or does not attach the scene depth. A G-buffer pass and its continuations have as many targets and are still writing the depth, so they get none. It is computed again only when depth was written since (the same record the depth copy uses), so a run of passes that only test depth share one result. In every other pass the slot holds what it held: the frame's last result, or the stand-in before the first.

How many runs a frame that is in Three Houses has not been measured (the log gives it: `DM_HALF_RES_AO: run #N (frame F, before pass P, 1920x1080)` at the 1st, 10th and 100th). Each costs about 1.6 ms at 3840x2160, so more than one or two a frame gives the gain back. `DM_HALF_RES_AO_FS=<key>[,<key>...]` is for that: it names the fragment shaders that read slot 5 (keys or their beginnings, as `grass.tsv`'s `fs` rows; up to 32). Then the occlusion is computed only before a pass in which one of them draws: a draw of one in an open pass that has no current result (none yet, or depth written since, by an earlier pass or by this one) ends that pass first, as a draw that samples an attachment of a continued pass does, and the pass reopens with the result. One run a frame for one composite draw. For the recipe: the key of the composite shader it edits.

### The read in a fragment shader

`dm/gfx/nvn/nvn_remix_ao.metal` is the fragment side, written and tested here, not compiled into the host:

```
// on the fragment entry point
depth2d<float> nxr_scene_depth [[texture(1)]], texture2d<float> nxr_half_ao [[texture(5)]]
// in place of the occlusion taps; gl_FragCoord is the [[position]] input of a pass as large as the scene depth
float vis = nxr_half_ao_read(nxr_half_ao, nxr_scene_depth, gl_FragCoord.xy);
```

It reads the pixel's own depth once and gathers the four half-size texels around it twice (visibility and key): 9 texel reads in place of 16 and more depth taps, 8 of them in a texture a quarter the size. The four are weighted bilinearly and by how close their distance is to the pixel's (none past 1 / `NXR_AO_SHARP` of it, 1/33 as the blur), so a pixel on the near side of a depth edge takes nothing from the far side; where none of the four is close (a thin object between them) the nearest in depth is used. `nxr_half_ao_has(nxr_half_ao)` (`get_width() > 1`) tells the real texture from the stand-in, for a shader that keeps its own occlusion as the fallback; `nxr_half_ao_read` returns 1 for the stand-in. With `forward=1` in the settings, define `NXR_AO_FORWARD_Z` in the shader too.

The values are comparable with the recipe's `nxr_gtao` at `NXR_GTAO_QUAD 0` (the same integral, radius, falloff and power; the noise differs, and the blur replaces the quad sharing). `nxr_gtao_shade` applies as before.

### Settings: DM_HALF_RES_AO_TUNE

`DM_HALF_RES_AO_TUNE=<name>=<value>[,<name>=<value>...]`, read once at start. A name the host does not know or a value out of range is left out with one red line and the rest is kept.

| Name | Default | Range | What |
|---|---|---|---|
| `fov` | 0.4142 | 0.01 to 10 | tan of half the vertical field of view (0.4142: 45 degrees), the recipe's `NXR_TAN_HALF_FOV_Y` |
| `radius` | 0.06 | above 0, to 1 | The search radius as a fraction of the pixel's distance (`NXR_GTAO_RADIUS`) |
| `falloff` | 0.6 | 0 to under 1 | Occluders begin to fade at this fraction of the radius |
| `power` | 1.4 | above 0, to 8 | Contrast of the result |
| `slices` | 2 | 1 to 8 | Directions per pixel |
| `steps` | 4 | 1 to 16 | Steps each way per direction |
| `taps` | 2 | 1 to 4 | The blur's taps each side |
| `sharp` | 33 | 1 to 1000 | A blur tap counts within 1 / sharp of the centre's distance. The shader's `NXR_AO_SHARP` should match |
| `forward` | 0 | 0 or 1 | 1: a depth buffer with 0 near |

### What was checked, and what a run has to show

Two tests, both with Metal validation on; [the table below](#what-is-and-is-not-checked) has their results. `t_remix_halfres_ao` runs the host's kernels, compiled from the same file, with the host's own constants and targets (`nvn_remix_ao.h`: `nxr_ao_plan`, `nxr_ao_targets`, shared with `nxr_ao_run`) through the plain Metal API, and draws `nxr_half_ao_read` at full size. `t_remix_ao_host` runs the host itself: `nvn_mtl.m` with the switch on, given synthetic command records as a game's submissions give them (a two-target pass that clears colour and depth, then one-target passes), so `nxr_pass_open`, `nxr_ao_run`'s four dispatches in the Metal 4 copy encoder, the compute argument table, the residency set and the slot 5 binding all execute, and the result is read back. What no test runs: a pass with draws (they need a game's shader libraries), so a depth write by a draw between two reading passes, the split a `DM_HALF_RES_AO_FS` draw makes of an open pass (its decision is tested, the reopened pass is not), and a shader reading slot 5 inside the host.

For the first run with a game:

1. `DM_EXPOSE_SCENE_DEPTH=1 DM_HALF_RES_AO=1` with stock shaders: the picture must be identical to a run without (nothing reads slot 5). The log names the switch at start, the targets once (`DM_HALF_RES_AO: 1920x1080 targets for a 3840x2160 scene depth`) and the runs. Compare the frame's GPU time with the run without: the difference is the runs' cost.
2. Count the runs a frame from `run #10` and `run #100`'s frame numbers. More than one: set `DM_HALF_RES_AO_FS` to the composite shader's key.
3. With a composite that reads slot 5: the occlusion against the recipe's own at the same settings. A frame around the picture or halos at silhouettes would be this hook's; the test finds neither.

Open:

- A draw of a named shader that itself writes depth in a pass with the scene depth attached ends the pass at every such draw. A composite does not write depth; not guarded.
- The occlusion is of the depth as it is when the pass opens. A pass that writes depth and reads the occlusion sees its own later writes only through `DM_HALF_RES_AO_FS`' split.
- The same limits as the depth hold for barriers (`DM_NVN_BARRIER=game`) and render-target recycling.
- iOS: not built.

## The camera block: DM_CAMERA_BLOCK

`DM_CAMERA_BLOCK=1`, with `DM_EXPOSE_SCENE_DEPTH=1` and a table. Hook H1 of the remix track's `docs/temporal_pipeline_spec.md` (its FX Lab worktree), which has the reasons and the game's conventions; this section is what the host does. Off by default.

A shader edited outside the chain that needs the camera has none in the passes it runs in (Three Houses' composite has no matrix), and no shader of the game knows last frame's. The game does bind this frame's world-to-clip matrix, in a uniform block of the vertex shaders that draw its scene.

### What the host does

1. **Capture.** At the first draw of a frame whose vertex shader the table names (`nvn_mtl.m` `draw_` → `nxr_cam_draw`), the host copies 64 bytes from that draw's bound uniform block at the table's offset: from guest memory, with the draw's deferred uniform updates laid over it. One capture a frame; later draws cost one comparison.
2. **The block** (`dm/gfx/nvn/nvn_remix_cam.h` `nxr_cam_block`, plain C, shared with the tests). In double: `reproj = last frame's matrix * inverse(this frame's)`; when the 64 bytes equal last frame's, the identity itself. From this frame's matrix alone: the view rows (its rows 0 and 1 brought to unit length, its row 3 negated) and the eye. No projection constant is assumed beyond that shape: a perspective camera whose clip w is minus the view's z.
3. **Binding.** The 160 bytes go into the next slot of a ring of 16 in one shared buffer, and its address into fragment buffer 26, from that draw to the end of the frame, for every pass. At a frame's first pass the binding goes back to 160 zero bytes until the capture; a frame with no named draw (a 2D screen, a movie) keeps the zeros.
4. **History.** `flags.y` is 1 when last frame (the presented frame right before) had a camera and the move from it is not a cut: the eye no more than 300 world units further and the view direction turned no more than 25 degrees (`DM_CAMERA_BLOCK_CUT=<units>[,<degrees>]`; the spec's rule, to be tuned in a run).

```
struct nxr_camera            // the remix track's core/shaders/nxr_camera.metal; nvn_remix_cam.h has the same bytes in C
{
    float4x4 reproj;   //   0  this frame's ndc -> last frame's clip; the identity when flags.y is 0
    float4 wv[3];      //  64  this frame's world-to-view rows: view x right, y up, z towards the viewer
    float4 eye;        // 112  camera position in the world, w = 1
    float4 jitter;     // 128  0: the host does not jitter
    float4 flags;      // 144  x: a camera this frame (else every byte is 0); y: reproj usable; z: the camera did not move; w: blocks made so far, modulo 2^24
};
```

`ndc = (2u - 1, 1 - 2v, 2 raw - 1)` with uv from the top left and `raw` the depth buffer's value, as the game's projection has it; `nxr_tr_prev` of the remix track's `temporal_reproject.metal` is the reader.

### The table

`DM_CAMERA_BLOCK_TABLE=<file>`, or `camera_uniforms.tsv` in `DM_TEX_OVERRIDE_DIR`: the remix recipe's file as it is. One row a line, fields separated by tabs or blanks, `#` a comment:

```
# shader key        stage  uniform block  byte offset  uniform
00a49b8c9ac64535    vs     0              16           mW2P
f54830a75e07e14a    ps     0              944          mP2W
f54830a75e07e14a    ps     0              96           vEye
```

`mW2P` rows of vertex shaders are what the block is made of. `mP2W` (the game's own inverse) and `vEye` rows of fragment shaders are not used for it: the shaders that have them draw after the half-size pass has run, and the inverse the host forms in double is the better one. Where such a shader draws later in the frame the host reads them and logs, for the first six, how far the game's eye is from the derived one and how far `mW2P * mP2W` is from the identity (`DM_CAMERA_BLOCK check ...`): a wrong offset in the table shows there at once. A line that is not a row gets one red line with its number; with no `mW2P` row the switch is off.

Three more kinds of row, of vertex shaders, are read only by [`DM_SHELL_GRASS_CULL`](#fewer-shells-far-away-dm_shell_grass_cull):

```
# shader key        stage  location or block  byte offset  what
00a49b8c9ac64535    vs     1                  0            aPos     # vertex attribute 1 is the position, in local space
00a49b8c9ac64535    vs     0                  128          mL2W     # its local-to-world matrix: 48 bytes, three rows of a 3x4
015a0f937d383bd3    vs     3                  0            aPosW    # vertex attribute 3 is the position, in world space already
```

The game's values stay in the recipe's file, not in the host: the host knows the form of the table and of a perspective matrix, nothing of Three Houses.

### What was checked

- The arithmetic, in `t_remix_halfres_ao` (`t_camera`): over 60 frames of a drifting camera 3e4 from the world's origin, with matrices rounded to floats as the game holds them, `reproj` applied in floats lands within 0.0004 pixel at 3840x2160 of last frame's own matrix and within 0.086 pixel of last frame's exact camera (points 1 m to 200 m away); the same product multiplied out in single precision is off by 0.46 pixel. The still camera, the cut rules, a frame gap, 64 bytes that are no camera's, the table's parser, and Metal's layout of the struct (a kernel returns every field) are checked there too.
- On the game's own bytes, read from the remix track's constant-buffer dumps (two exploration frames, 8550 and 8642), with this header: the eye derived from the dumped `mW2P` (block 0, byte 0 of vertex shader `63fa4780c099d9cb`) is 0.004 cm from the dumped `vEye`, and `mW2P` times the dumped `mP2W` is within 7e-5 of the identity (character deferred light, block 0, bytes 80 and 2000). Not a test in this repository: the dumps are the game's.
- In the host, in `t_remix_ao_host temporal` (below): the capture from a draw's uniform block, the binding, a fragment shader reading buffer 26.

Not run in the game. Open: whether battle maps and cutscenes use the same shaders and offsets (the table has every G-buffer vertex shader of the shader map; only exploration frames were dumped), and the cut rule's numbers.

## History for the half-size pass: DM_HALF_RES_TEMPORAL

`DM_HALF_RES_TEMPORAL=1`, with `DM_HALF_RES_AO=1` and `DM_CAMERA_BLOCK=1` (without either it is ignored with one log line). Hook H2 of the same spec, for the pass the host already has. Off by default: nothing is allocated, the kernel is not loaded.

With it the half-size pass has a fifth dispatch (`nxr_ao_temporal` in `dm/gfx/msl/nxr_ao.metal`) and two more targets, `RGBA16Float` at the half size, written in turn: each frame reads the one the frame before wrote.

| Step | What |
|---|---|
| Noise | The occlusion's per-texel noise gets another phase each frame (the same sequence in every run), so the frames do not all make the same error |
| Where the point was | Each texel's surface point is taken to last frame's screen by the camera block's `reproj` (not at all under a still camera: the same texel) |
| Is it the same surface | Of the four texels around that place, those count whose depth key last frame is within `depthtol` (3%) of the depth the point had, widened by how much the surface's distance changes from one texel to the next here (the smaller side on each axis, so a floor at a low angle keeps its history and a silhouette beside the texel does not widen it) |
| Clip | Last frame's value is pulled into mean +- `gamma` (1.25) deviations of this frame's 3x3; moved a whole box width, it loses `forget` (0.5) of its frames |
| Mean | A running mean: the new frame weighs 1 / (frames + 1), never less than 1 / (`frames` + 1) with `frames` 16 |

Slot 5 then holds this frame's accumulated result: R the visibility and G this frame's key as before, so `nxr_half_ao_read` reads it unchanged, and B the frames accumulated. Slot 6 holds last frame's result (R, its key in G: last frame's half-size depth, B), for a shader that accumulates something of its own with `temporal_reproject.metal`; it is the stand-in until a frame has one before it. A frame restarts at one frame, everywhere, when there is no usable history: the first frame, the scene depth's size changed (the targets are made again), no camera this frame, or the block says a cut. The four settings are `DM_HALF_RES_AO_TUNE`'s `frames`, `gamma`, `depthtol`, `forget`.

Checked, all with Metal validation on ([the table below](#what-is-and-is-not-checked)): the kernel alone on a ground under a drifting camera with a noisy signal fixed to the ground, where 14 frames leave 12% of one frame's noise and the same frames with no reprojection are six times further off; depth changes and cuts restart it; and in the host itself, on frames with draws.

Not done: the general kernel hook of the spec (`DM_NXR_HALF_KERNEL`, a kernel of the recipe's own with the G-buffer normal and the lit scene as inputs). The history here is the host's own occlusion's. Last frame's full-size depth is not kept either: slot 6's G channel is last frame's depth at the half size, which is what a half-size history is tested against.

## Half-resolution bounce: DM_HALF_RES_SSGI

`DM_HALF_RES_SSGI=1`, with `DM_HALF_RES_AO=1` and `DM_CAMERA_BLOCK=1` (without either it is ignored with one log line; `DM_HALF_RES_TEMPORAL` need not be on). Off by default: nothing is allocated, the kernels are not loaded, the fragment argument table keeps its slots.

Why: one bounce of indirect light gathered in the composite (nx-remix's `ssgi_bounce.metal`) was estimated there at 4 to 6 ms at 3840x2160, a whole tier of the frame budget; the same rays for every pixel measure 4.5 to 4.9 ms here. The half-size pass, the history and the camera block it needs already exist in the host.

### The two dispatches

Right after the occlusion's dispatches, over the same half-size grid and the occlusion's key target, two more (`dm/gfx/msl/nxr_gi.metal`, constants and targets in `dm/gfx/nvn/nvn_remix_gi.h`):

| Dispatch | Reads | Writes |
|---|---|---|
| `nxr_gi_trace` | The key, the lit scene, the G-buffer normal | The rays' mean radiance, `RGBA16Float` (A the key); the key again, `R16Float`, kept for the next frame |
| `nxr_gi_temporal` | The rays' 3x3, last frame's key, last frame's result | The result, `RGBA16Float`: RGB accumulated, A the frames accumulated |

- **The rays.** As `ssgi_bounce.metal`: for each ray a direction drawn with density cos / pi about the normal, marched in view space over the key in `steps` (4) quadratic steps up to `reach` (0.6) of the pixel's own distance, one bisection of the step that crosses; the scene point there is a hit if it lies within `cone` (0.9) of the ray, and brings the lit scene's colour there times `exposure`, gated by a source threshold on luminance (`src` 0.30 to `srcfull` 0.75), the end of the reach, the picture's edge and, with G-buffer normals, by facing the receiver. A miss counts as 0 in the mean. View space is the occlusion's: distance 1 / (key + `zoff`) up to a constant, so only `DM_HALF_RES_AO_TUNE`'s `fov` is needed.
- **Half the texels a frame.** With `checker` (the default) the `rays` (2) rays are marched for the texels with (x + y + frame) even, the other half the next frame; the dispatch's grid is half as wide, so no thread idles. `checker=0` marches them for every texel, at about twice the rays' cost.
- **The blur is in the history's dispatch.** This frame's value for a texel is the mean of the rays in its 3x3 (itself and its four diagonal neighbours, or the four beside it for a texel with none of its own), each counting by how close its distance is to the texel's and not at all past 1 / `sharp` (33) of it. That goes into the history; the history itself is never blurred again.
- **The history.** As `DM_HALF_RES_TEMPORAL`'s: the texel's surface point is taken to last frame's screen by the camera block's `reproj`, last frame's result is read there where last frame's key says it was that surface (`depthtol` 3%, widened by the surface's slope), pulled into mean +- `gamma` (1.5) deviations of this frame's 3x3, and averaged in over up to `frames` (16). One difference: the box is never narrower than `floor` (0.9) of the larger of the two values. A few texels' rays that all missed say little about a bounce that one ray in ten finds, and without the floor they pull a good history towards 0 each time (measured under the drifting camera of the test: a mean error of 0.117 with `floor=0` against 0.053). With it only a history several times off is pulled, which is what a source that is gone looks like: half of such a bounce is left after 4 frames (0.78 by averaging alone), under 2% after 24.

Five private targets of the half size: the rays, and the result and the kept key twice each, written in turn. The frame's first run swaps them; a frame restarts at one frame, everywhere, on the first frame, after a frame with no run, at another size, with no camera, or on a cut.

### What it reads

| Input | Where the host takes it | With none |
|---|---|---|
| The lit scene | Colour attachment 0 of the latest pass of the frame that has ended, was opened after the scene depth was known, has fewer colour targets than the scene depth's pass, is as large as the scene depth and has a float format (`RGBA16Float`, `RG11B10Float`, `RGB9E5Float`, `RGBA32Float`). The pass that is opening is never taken | No run: slot 7 keeps its stand-in |
| The normal | Slot 4's target (`DM_EXPOSE_SCENE_GBUF`), a world normal in the encoding `normal` names (`1` octahedral in xy, Three Houses'; `2` xyz * 2 - 1), taken to view space by the camera block's rows | Rebuilt from the key, as the occlusion's (also in a frame with no camera, and with `normal=0`) |
| Where a point was | The camera block's `reproj` | No history that frame |

**The lit scene's rule is inferred, not seen.** The host does not know which texture the composite reads as its scene (`smplScene` in Three Houses), so it takes the frame's last full-size float target that is not a G-buffer. A bloom chain is smaller, an 8-bit target is not lit colour before tone mapping; a full-size float target drawn after the lit scene and before the composite would be taken in its place. The log names the texture the first times one is taken (`DM_HALF_RES_SSGI: the lit scene is 3840x2160 Metal format 115 ...`): its size, format and pass number against a `DM_NVN_PASSDUMP` of the frame say whether it is the right one. A game whose lit scene is 8-bit gets none.

It runs where the occlusion runs. With `DM_HALF_RES_AO_FS` naming the composite's fragment shader that is once a frame, right before the composite's pass: the lit scene is then complete. Without it the bounce is gathered before every pass that may read it, again each time the lit scene was drawn into since, which in a frame with several lighting passes is several times: set `DM_HALF_RES_AO_FS`.

### Adding it in a fragment shader

`dm/gfx/nvn/nvn_remix_gi.metal`, taken in as the other modules:

```
// on the entry point
texture2d<float> nxr_half_gi [[texture(7)]]
// where the lit colour is known, before tone mapping
hdr += albedo * nxr_half_gi_read(nxr_half_gi, gl_FragCoord.xy);
```

One bilinear tap (`gl_FragCoord` is the `[[position]]` input of a pass as large as the scene depth). RGB is the mean radiance the rays found, in the lit scene's units times `exposure`: the mean over that density is the Lambert integral over pi, so `albedo * RGB` is what a surface of that albedo reflects of it, per channel never more than `albedo` times the brightest radiance a ray found. Whatever else the recipe's module does on the receiver's side (its albedo guess from the pixel's hue, the fade on bright receivers, the sky gate, the cap, the debug view) stays in the shader: `nxr_ssgi_apply(hdr, nxr_half_gi_read(...), z, sky)` of `ssgi_bounce.metal` takes the gathered value as it is. The stand-in reads as no bounce (`nxr_half_gi_has`).

The host reads the scene's own values. The recipe's module multiplies the scene by the composite's adapted exposure before the source threshold; the host does not know that number, so `exposure` is a constant of the run and the thresholds are in the lit scene's units times it. Unknown in the game: the first run shows whether the defaults find the sunlit ground.

### Settings: DM_HALF_RES_SSGI_TUNE

`DM_HALF_RES_SSGI_TUNE=rays=3,exposure=0.5,...`: names and values separated by commas or blanks. A name the host does not know, or a value out of range, gets one red line and is left out.

| Name | Default | What |
|---|---|---|
| `rays`, `steps` | 2, 4 | Rays a texel (1 to 8) and steps a ray (1 to 16) |
| `checker` | 1 | Rays for half the texels a frame; 0: for every texel |
| `reach`, `cone`, `bias` | 0.6, 0.9, 0.004 | A ray's length as a fraction of the pixel's distance; the cosine a hit lies within of its ray; how far off the surface a ray starts |
| `exposure` | 1 | What the lit scene is multiplied by |
| `src`, `srcfull`, `clamp` | 0.30, 0.75, 3 | The luminance at which a surface begins to be a source and is one fully; the most one ray brings |
| `edge` | 0.04 | The uv margin a hit fades over at the picture's edge |
| `zoff`, `kmin` | 0, 0 | Added to the key before 1 / key (Three Houses: 0.0001667, its projection's far plane); no bounce at keys at or under `kmin` |
| `normal` | 1 | The G-buffer normal's encoding: 1 octahedral in xy, 2 xyz * 2 - 1, 0 not used |
| `sharp` | 33 | A neighbour counts in the 3x3 within 1 / 33 of the distance |
| `smooth` | 1 | Two 5x5 passes over the result, along the same surface only (by the depth key's slope): without them single rays leave pale squares on dark cloth. 0.4 ms at 1920x1080; the history is not smoothed. 0: off |
| `frames`, `gamma`, `depthtol`, `forget`, `floor` | 16, 1.5, 0.03, 0.5, 0.9 | The history: its length, the box's half-width in deviations, the depth tolerance, the share of a history's frames dropped when the box moved it a whole width, the least half-width as a fraction of the value |

### The bounce: what was checked, and what a run has to show

Checked with Metal validation on ([the table below](#what-is-and-is-not-checked)): the kernels with the host's constants and targets (`t_remix_halfres_ssgi`), and the host itself on synthetic frames (`t_remix_ao_host ssgi`).

GPU time on this M2 Pro, median of 11, four repeats a command buffer, in a run where `DM_HALF_RES_AO`'s four dispatches measured their known idle time beside it:

| Render size | Rays | Blur and history | The composite's read | In all | The same rays for every pixel at full size | `DM_HALF_RES_AO`'s four dispatches |
|---|---|---|---|---|---|---|
| 2560x1440 | 0.22 to 0.25 ms | 0.21 ms | 0.06 ms | 0.49 to 0.52 ms | 1.6 to 1.8 ms | 0.64 to 0.66 ms |
| 3200x1800 | 0.36 to 0.42 ms | 0.34 ms | 0.10 ms | 0.80 to 0.86 ms | 2.8 to 3.2 ms | 1.02 to 1.09 ms |
| 3840x2160 | 0.59 to 0.67 ms | 0.48 ms | 0.17 to 0.19 ms | 1.26 to 1.33 ms | 4.5 to 4.9 ms | 1.56 to 1.59 ms |

The lower figure is a floor and a wall with a sunlit floor, the higher one a frame in which every ray that stays in the picture ends in a hit. Synthetic depth and colour; the game's frame has not been timed. With another process drawing the same test reads two to three times these (the occlusion's four dispatches then read 3 ms and more), which is why every timing check of the test is taken only from the samples in which they read under their idle time for the size (1.75 ms at 3840x2160), measured on both sides of the judged passes, and is printed as not judged otherwise.

What a run has to show first:

- The `DM_HALF_RES_SSGI: the lit scene is ...` line names the composite's scene texture.
- `run #10` and `run #100` are 9 and 90 frames after `run #1` (one run a frame, with `DM_HALF_RES_AO_FS` set).
- With the recipe's `NXR_SSGI_DEBUG`-style view of slot 7 alone: a warm band at the foot of shaded walls beside sunlit ground and nothing on the ground itself. A frame that glows all over: raise `src`. Nothing at all: lower `src`, or raise `exposure`.
- Grain that does not settle, or trails behind a character: `checker=0`, then `floor` and `gamma`.

Not done: the bounce reads this frame's lit scene, not last frame's reprojected, so it has no second bounce; the receiver's albedo is still the shader's guess; nothing moves on its own in the history (characters rely on the depth test and the clamp, as in `DM_HALF_RES_TEMPORAL`).

## DM_CTL presses held in polls

`<keys>~p<n>` (Mac `DM_CTL`, player 1): the press is read by exactly n rounds of the game's own input reads, then let go, and the line returns once a round has read it let go. Two such lines are two presses with at least one round between them, whatever the wall clock, the frame rate and the deterministic clock do.

Why it exists: on Three Houses' Save List, presses held in seconds moved several rows or none, and frame-counted presses did nothing (the recipe's Phase 5 report). Read from the game's code ([its note](../dm/games/010055D009F78000/README.md#services), and the reference entry [A press that only the first of a game's two reads saw](reference/services.md#a-press-that-only-the-first-of-a-games-two-reads-saw)):

- KTGL reads the controller in each update of its main thread, twice (two call sites), and counts holds in updates: a trigger on the press, a repeat when a hold passes 11 updates and then every 5th, a click when a hold of 1 to 3 updates ends. Updates are not presented frames: the render thread presents on its own.
- The host handed a press that began and ended between two updates to the first of the two reads only, and the game's buttons come from the second. That is fixed for every kind of press (`round_begin`): each reading place sees each latched press once.
- A hold in seconds or in presented frames covers a number of updates that depends on the run, and under `DM_DETCLOCK` on the screen: the guest tick stands still between two presents, and the game's limiter lets an update through at once when no time has passed (`main+0x5be47c`), so the main thread runs updates back to back through every other present's interval. A 3D scene gets about one, the Save List tens: 0.08 s there is a hold of 17 updates or more, which is a trigger and two repeats, the three rows of the report. The fast-travel map, over its 3D scene, took the same taps one by one. `~p<n>` counts what the game counts.

A poll is one round: one pass of the game over the places it reads player 1's controller from, told by their call sites. For Three Houses that is one update. `Down~p1` is a press of one update: one trigger, one click at the release, no repeat. Up to `~p11` stays under KTGL's repeat. `frame` logs the polls so far beside the frame, which gives a run's updates per presented frame from two such lines.

A line waits for the game to read; if no read comes for 10 s (a loading screen) it lets go with a red line.

Not run against the game: `t_hid` drives it through a model of KTGL's counters and its two reads per update, with the updates as fast as a free-running main thread makes them. The account above is read from the game's and the host's code; the run evidence is in the Phase 5 logs: the main thread at 400 to 620 ms of CPU a second with `DM_DETCLOCK` from the title on (455 on the Save List), about 100 in the two runs without it. Left open: frame-counted presses that "did nothing" ([the game note, Open](../dm/games/010055D009F78000/README.md#open)). `frame`'s poll count, logged twice a few seconds apart on the Save List and in a 3D scene, measures the updates per present.

## Application pool for a higher render resolution

`DM_APP_POOL_MB=<MB>`, off by default. Checked first: no switch set the pool (`DM_ALIAS_SIZE` sizes the alias region's address space, `DM_MEM_CAP_GB` is the host's own watchdog, `DM_UE_TEXTURE_POOL` is Unreal's streaming pool); the pool was the profile's `app_pool` alone.

- **What it changes.** The application pool the host reports and enforces (`GetInfo` `TotalMemorySize`, the `SetHeapSize` and `MapPhysicalMemory` limits) becomes that many MB, and the guest block grows by the difference rounded up to 256 MB, all of it added to the heap region, so the larger heap fits. Nothing else moves: the alias region and the stacks keep their sizes.
- **What it takes.** A whole number of MB above the profile's pool, up to 16384. Anything else (a smaller value, a suffix, a sign) is ignored with one `[RED] [mem] DM_APP_POOL_MB=… ignored` line and the profile's pool is used. It cannot shrink a pool.
- **Why it is a switch and not the profile.** Three Houses' `app_pool` is the console's 3285 MB (`0xCD500000`), which is right for the game as shipped. Track 1 found that its binary patch to 3840x2160 runs out of that pool and needs about 6 GB. That need belongs to the patched run, so it is asked for by the run: `DM_APP_POOL_MB=6144`.
- **Cost.** Address space only until the game maps it. The game is told it has more memory than a console, so it may also keep more loaded; that is the point here and a reason not to set it otherwise. On iOS a block past 6 GB needs the extended virtual addressing entitlement, and the host stops at start without it.

## Texture dump

A texture's level 0 gets its hash in one of three places, all on the submit thread and all over the same bytes, so a texture has one hash whichever way it was filled:

| Where | When | Cost |
|---|---|---|
| `nxr_uploaded` | An upload from the game's storage: `tex_mtl_`'s first upload of a texture the CPU wrote before its first use, its re-uploads, and `tex_init_fill`, which fills a new texture once from storage that holds something | The deswizzle and the hash, on the CPU |
| `nxr_copied` | A buffer-to-texture copy (`copy_b2t`) of the whole of level 0 of a 2D texture: the copy's source rows are hashed as the copy is encoded, before any reordering for Metal | The hash, on the CPU. No GPU wait |
| `nxr_rb_flush` | A fragment shader binds a 2D texture that has no hash: the binding only queues it, and at the first render pass open of the next frame level 0 is read back from the host texture and hashed | One wait on the GPU per 64 MB read back, in a frame that bound new unhashed textures |

The second is for Fire Emblem: Three Houses' model and environment textures (BC1 and BC3 up to 2048x2048, 4096x512). What is known, read offline from Track 1's run `p3_scout` (this host, `tex_init_fill` hooked): `texdump_scene` in the monastery found 1 hashed texture and 1485 bindings without one, the run made 13 CPU uploads in all, and the scene load made about 13,000 host textures in 600 frames. So those textures never went through `nxr_uploaded`. They are in `CPU_NO_ACCESS` pools, which the CPU cannot write, so the game can only fill them on the GPU, and the storage of a new one is zeros, which `tex_init_fill` does not take (`mem_any`). What is inferred and not yet seen in a run: that the fill is one buffer copy of the whole of level 0 (then `nxr_copied` hashes it with no GPU wait). If the game copies level 0 in pieces, the readback below hashes them instead. The `texdump_scene` log line says which happened.

A hash is dropped when level 0 changes afterwards: another upload, a copy of part of level 0, a texture copy or clear into it (the callers of `ua_note_write`), or a render pass that attaches it. That also removes the wrong hash `tex_init_fill` gives a texture made over a freed texture's old bytes just before a copy overwrites them.

The readback is the fallback for what the first two do not see whole (level 0 copied in pieces, a texture copy, a compute pass). Its rules:

- Nothing is read while a render pass is open: `nxr_bind` queues, `nxr_pass_open` reads, the pass before it ended.
- A texture first bound in frame F has its hash, its override and its place in a `texdump_scene` frame from frame F + 1.
- Never a texture a render pass has attached, and at most twice per texture (a GPU write after a readback drops the hash; the third time the texture is left alone).
- Only where the host texture holds the game's own bytes: the Metal format's block has the NVN format's size and no channel order was changed on the way in (the RGB565 family is). `t_remix_ktx2_mtl` checks on the device that BC1, BC3, BC4, BC5, BC7, ASTC, RGBA8 and R8 textures read back to the hash of the rows copied into them, at Three Houses' sizes.
- Under `DM_TEX_DUMP_MIN_DIM` with no override folder, a small texture is not read back.

- **Which textures.** `NVN_TEXTURE_TARGET_2D`, single-sampled, with a float-class Metal format (normalized, float or block-compressed; no integer, depth or stencil formats), outside sparse pools. Arrays, cube maps, 3D textures, buffer textures and textures that read guest memory in place are skipped. A storage uploaded more than 8 times, or a texture filled by more than 8 whole copies, is left alone from then on: it is being rewritten (a movie frame, a streamed atlas).
- **The hash.** XXH64, seed 0, over level 0, layer 0: the bytes in rows (deswizzled from the storage by `nvn_deswizzle`, or a copy's source rows without the padding between them, or the rows read back), in the texture's own format, whole blocks for compressed formats, `ceil(width / block width) x block bytes` per row and `ceil(height / block height)` rows. Written as 16 lowercase hex digits. Mip levels, the NVN format and the size are not part of it. The code is `nxr_xxh64` and `nxr_hash_rows` in `nvn_remix_ktx2.h`, shared with `t_remix_ktx2`, which checks them against values from the asset factory's own `xxhash` (`core/assets/common.py`).
- **The file.** `<dir>/<hash>.png`: level 0, 8-bit RGBA with straight alpha, drawn by the GPU from the uploaded texture and read back. The values are the stored ones: an sRGB texture is drawn into an sRGB target, so the PNG holds its sRGB-encoded bytes (within one step of rounding), and a linear texture's values go in unchanged. No channel swizzle of any view is applied. BC4 and BC5 come out as red and red-green; float formats are clamped to 0..1. "Linear" in the directive is read as "deswizzled": no gamma conversion is done.
- **When.** The file is written at the first render pass of the next frame, after waiting for the GPU (a stall per frame that has new textures: this is a capture mode). Written as `<hash>.png.part` and renamed, so a reader never sees half a file. A hash whose file exists is not written again, in this run or a later one. Textures uploaded in the last frame before the host exits are not saved.
- **The manifest.** `<dir>/manifest.tsv`, appended: `hash`, `width`, `height`, `levels`, `nvn_format` (hex), `metal_format` (`MTLPixelFormat`, decimal), `srgb` (0 or 1: whether the game's texture is an sRGB format).
- **The cost from boot.** With `DM_TEX_DUMP_DIR` alone, every texture a scene load fills is hashed on the submit thread and dumped at the next frame: thousands of GPU waits and PNG encodes (Three Houses' 16,000 into a monastery scene, many at 2048x2048) stall the load. The two switches below are for that.

### Smaller dumps: a size floor and one frame's textures

`DM_TEX_DUMP_MIN_DIM=<px>` skips a texture whose level 0 is narrower or shorter than `<px>` before it is hashed, so it costs neither the deswizzle and hash nor the dump. With `DM_TEX_OVERRIDE_DIR` also set the hash is still taken (an override may name it) but the texture is not dumped.

#### One frame's textures: texdump_scene

`DM_TEX_DUMP_SCENE=1` keeps the upload path to hashing: each hashed texture (at or above the size floor) is tagged with its hash, NVN format and level count, and nothing is queued. On the Mac, a `texdump_scene` line in the `DM_CTL` file asks for the next frame: from the first game render pass of the frame after the one going on, every fragment-stage 2D binding that resolves to a tagged texture (in `encode_args_full`, before any override replaces it) is collected once per hash. At the first pass of the frame after that, the collected hashes not saved before go through the dump above, all at once: one GPU wait, then one PNG each. The log line

```
DM_CTL texdump_scene: frame F bound N hashed 2D textures in fragment shaders (L of them hashed by readback after the frame), M not saved before; K textures had no hash (render targets, DM_TEX_DUMP_MIN_DIM or not hashable); hashed in this run: A from storage, B from whole buffer copies, C by readback
```

gives what was found. A texture bound without a hash is read back when the frame is over and counted in N and L; K counts the textures (not bindings) still without one: the game's render targets, textures under the floor and those the dump skips. A, B and C say which of the three places hashed the run's textures: in Three Houses B should be in the thousands after a scene load. `encode_args_full` encodes each argument block at least once per render pass, so every binding of every pass in the frame is seen; vertex-stage reads, arrays and cubes are not collected, as for overrides. A texture re-uploaded during the frame drops out. Without `DM_TEX_DUMP_SCENE`, `texdump_scene` still works, but the upload path has dumped most of them already. With no `DM_TEX_DUMP_DIR` it logs a red line and does nothing.

For Track 1, entering a 3D scene and then dumping it:

```
DM_TEX_DUMP_DIR=<scratch>/nxremix/texdump DM_TEX_DUMP_SCENE=1 DM_TEX_DUMP_MIN_DIM=512 DM_CTL=<scratch>/nxremix/ctl ...
# in the scene:
echo texdump_scene >> <scratch>/nxremix/ctl
```

## Texture overrides

`DM_TEX_OVERRIDE_DIR` is listed once at start. A file counts when its name is 16 lowercase hex digits followed by `_albedo.ktx2`, `_normal.ktx2` or `_rough.ktx2`.

### File format

KTX2, one 2D image with its mip chain (`levelCount` 1 up to the full chain), `supercompressionScheme` 0, `faceCount` 1, no array layers, at most 16384 in each direction. Each level's `byteLength` must be exactly its size in whole blocks, and its data must lie after the level index and inside the file; the levels may be stored in any order (the specification, and the asset factory, store the smallest first). The data format descriptor and the key/value data are not read.

| `vkFormat` | Metal format |
|---|---|
| 9 `R8_UNORM` | `R8Unorm` |
| 37, 43 `R8G8B8A8_UNORM` / `_SRGB` | `RGBA8Unorm` / `_sRGB` |
| 131 to 134 BC1 | `BC1_RGBA` / `_sRGB` |
| 135 to 138 BC2, BC3 | `BC2_RGBA`, `BC3_RGBA` / `_sRGB` |
| 139 `BC4_UNORM`, 141 `BC5_UNORM` | `BC4_RUnorm`, `BC5_RGUnorm` |
| 145, 146 BC7 | `BC7_RGBAUnorm` / `_sRGB` |
| 157 to 184 ASTC 4x4 to 12x12 | `ASTC_<block>_LDR` / `_sRGB` |

Anything else is refused with one `[RED] texture override <file>: <reason>` line and the game's texture is drawn. Zstandard, Basis and BC6H are not read.

All three of the asset factory's profiles are in the table: `astc` (158 / 157 / 157), `bc7` (146 / 145 / 139) and `rgba8` (43 / 37, with roughness as 37 or as 9: its README names `R8_UNORM` and its `ktx2.py` writes `R8G8B8A8_UNORM`; both load).

### sRGB and linear

The file's own sRGB flag is not what decides decoding:

| File | Made as | Sampled as |
|---|---|---|
| `<hash>_albedo.ktx2` | The format its `vkFormat` declares | With sRGB decoding when the game's view of the original texture decodes sRGB, without when it does not, whichever twin the file declares. The host makes a view of the override in the twin format when the two differ |
| `<hash>_normal.ktx2`, `<hash>_rough.ktx2` | The linear (UNORM) twin, always, also when the file declares an sRGB format | As made: never sRGB-decoded. No view of them is ever created |

So an albedo keeps the original texture's colour pipeline: where the game sampled an sRGB texture, the override's values are decoded the same way, and where the game sampled a UNORM texture holding colour it converts itself, the override's stored values reach the shader unconverted. `manifest.tsv`'s `srgb` column says which of the two a texture is, so the packer can filter its mips in the right space. A format with no sRGB twin (R8, BC4, BC5) is read as it is under either view.

### Binding

- **Size.** Any. The override need not match the original's size or format. A game shader that reads the texture's size or fetches texels by integer coordinate will see the override's size.
- **Albedo.** At upload the texture's hash is looked up; a match loads the files (once per hash, kept for the run) and ties them to that Metal texture. When a fragment shader's binding resolves to a 2D view of it that starts at level 0, the override's resource ID goes into the argument block instead, read with the game view's channel swizzle and decoding.
- **Normal and roughness.** For each draw, the first fragment texture binding (in the shader's binding order) whose texture has a normal map puts it in slot 2; the same for roughness and slot 3. Draws whose textures have none get the stand-ins. A hash may have a normal or roughness map and no albedo.
- **Not covered.** Vertex-stage texture reads, textures sampled as part of an array or cube, views that start below level 0 (the game's own texture is drawn), textures the game renders into, and the cases the dump skips.

Memory: overrides stay loaded until the host exits. Each is a shared-storage texture in the residency set.

### Coverage: ovrstats

The log lists only the first 16 `texture override <hash>:` lines. The counts cover every override:

- `DM_CTL` `ovrstats` (Mac) logs two lines at the next game render pass: the counts since the last `ovrstats` (or the start) and over the run. Each gives how many of the folder's override textures were bound by a fragment shader binding, how many of those have an albedo, normal and roughness file loaded, how many hashes a game texture had (matched at upload, copy or readback, bound or not), and the folder's file counts.
- `ovrstats <path>` also writes `<path>` (through `<path>.part` and a rename): one row per override bound in the run, `hash albedo normal rough first_frame in_window`, where `in_window` is 1 when it was bound since the previous `ovrstats`. A scene's coverage is `ovrstats`, go there and look around, then `ovrstats <path>`: the window counts and the `in_window` rows are that scene's.
- The graceful exit (SIGTERM, `dm_gfx_quit_begin`) logs the run's line once: `exit: texture overrides in this run: <bound> of <folder textures> ...`.

The line's form: `DM_CTL ovrstats: texture overrides since the last ovrstats: <bound> of <folder textures> override textures bound in fragment shaders (albedo <a>, normal map <n>, roughness map <r>), <m> matched a game texture; the folder: <a> albedo, <n> normal, <r> roughness files`.

The counts are atomics written on the submit thread; the request is a flag taken at the next pass open, so the list is read on the thread that writes it.

## Frame-counted DM_CTL lines

Two runs have to reach the same game frame for a stock against candidate comparison, but a heavier run (4K, more effects) draws fewer frames a second, so a press held for 0.15 s and a `shot` some seconds later land on different frames. Under `DM_DETCLOCK=<step> DM_DETCLOCK_PACE=1` the game's progress follows its frame count, so these lines count frames instead (`hle_hid.c` `ctl_main`, `ctl_sync`; `nvn_mtl.m` `dm_gfx_shot_frame`).

Frame F is the frame whose input reads see `dm_guest_frame() == F`; its picture is the present the game queues in it (the NVN frame count at `nvnQueuePresentTexture`, the queue item's `frame`). The ctl thread keeps a count, the frame the next counting line starts from:

| Line | Effect |
|---|---|
| `mark` | The count starts at the next frame (now + 1) |
| `<keys>~f<n>` | Player 1 presses `<keys>` (any `DM_KEYS` key list: buttons, sticks, `T<x>x<y>` touches) in frames count .. count+n-1, applied at the game's reads of those frames, and lets go in frame count+n. The count moves to count+n+1, so a following press is a separate press. `~f0` is a tap: pressed and let go before the first read of the count's frame |
| `waitframes <n>` | The count moves n frames on |
| `untilframe <F>` | The count is set to frame F |
| `shotf <path>` | A PNG of the count's frame (the count does not move) |
| `shotat <F> <path>` | A PNG of frame F |
| `frame` | Logs the frame now and the count |

Example, two runs that must match:

```
mark
A~f2
waitframes 90
shotf /tmp/after_a.png
```

A is read in frames C and C+1 (C = the mark's frame), let go in C+2, and the picture is that of frame C+93 in both runs, whatever their frame rates. Each line's log gives the frames it used.

Rules and limits:

- A counting line returns once the frame `CTL_LEAD` (2) before its count has begun, so the next lines are read before their frame. Lines that act at once (`shot`, `env`, `passdump`, `texdump_scene`, a press in seconds) therefore act about two frames before the count's frame; use `shotf` for an exact picture.
- A line whose count is already past (the ctl thread was late, or the count was set by hand into the past) counts from the next frame with a `[RED] DM_CTL <line>: frame F has begun already ...` line naming how many frames late. The run is then not frame-exact from there on.
- A press whose frames no input read fell in (a loading screen that does not read the controller) is pressed and let go at the first read after, with a red line.
- The display link merges late frames (a frame two behind the newest is dropped). A frame a `shotf` / `shotat` request names is kept: the frames before it are dropped instead. A requested frame dropped another way (a suspend) is taken at the next frame shown, with a red line naming both frames. At most 16 frame screenshots are queued at once.
- The old lines are unchanged: `A`, `A~0.5` hold in seconds, `shot <path>` takes the next host present. Frame holds are player 1's only (`P2 A~f2` is refused with a red line).
- The frame numbering is NVN's (the NVN frame count and `dm_guest_frame()` both advance in `nvnQueuePresentTexture`); a Vulkan or OpenGL game's queue items carry another count, and `shotf` is not checked there.

## Shell grass

`DM_SHELL_GRASS=1`, on the branch `nxremix-grass` (worktree `.claude/worktrees/nxremix-grass`), which starts from this one. Procedural blades of grass on the ground textures a recipe tags, by shell texturing: the surface is drawn again several times, each time a little higher, and each copy keeps only the pixels a blade reaches. Nothing of it has been run in a game; the fragment module is drawn offline by a test (below).

### What the host does, and what it leaves to the shader

Checked first: nothing in the host repeats a draw, and no fragment buffer but 0 (the argument block) and 28 to 30 (the blend, logic and alpha words) is used by a game's draws.

The host repeats the draw. A draw gets shells when all of these hold:

- its fragment shader binds, among its 2D textures, one whose content hash `grass.tsv` names (the hash `DM_TEX_DUMP_DIR` names it by; the first such binding counts);
- its pass has a depth attachment and at least `targets` colour targets (default 3: Three Houses' G-buffer passes have four, its shadow pass one);
- it tests and writes depth with an ordering compare (`LESS`, `LEQUAL`, `GREATER`, `GEQUAL`);
- it is a plain triangle list or strip: not indirect, not a multi-draw, no geometry or tessellation stage, not a mesh, wide-line, face-split or slice-merged draw, no transform feedback;
- `grass.tsv` has no `fs` row, or one that begins its fragment shader's key.

Right after such a draw the host encodes it again `DM_SHELL_GRASS_LAYERS` times through the same function that encoded it (`draw_`), so a shell has the draw's program, pipeline, depth-stencil state, stencil reference, argument blocks, vertex streams and scissor. Three things differ:

1. **The viewport** is moved a whole number of pixels up the screen. The moves grow from shell to shell, closer together at first, and the last one is `reach` of the target's height (65 pixels at 2160 lines with the default 0.03). Whole pixels, so a shell rasterizes exactly the samples the draw did: every varying, the depth and the screen-space derivatives of a shell's fragment are those of the surface point that many pixels below it. A target with fewer lines than moves gets fewer shells.
2. **Fragment buffer 27** (`NXR_BUF_GRASS`) holds that layer's constants, 48 bytes (`nxr_grass_params` in `dm/gfx/nvn/nvn_remix_grass.h`): `mode` 2, the shell's move and the one before it, which way up is, the blades' height, density and reach, the present counter (for the wind), the wind and root-darkening strengths, and `tex`, a bit for each fragment texture register (0 to 31) whose 2D texture `grass.tsv` names. The draw itself has the same constants with `mode` 1; every other draw of the frame finds constants with `mode` 0 there.
3. **The depth bias** (branch `nxremix-grass2`) has the shell's move, less `stand` of it, added to its slope scale (`nxr_grass_slope`; negated under a `GREATER` compare, the game's own polygon offset kept). See [A shell's depth](#a-shells-depth).

The host does not make the blades, and this is the part of the brief that was changed. The reasons:

- **No offset in the vertex stage.** The vertex function is the game's, compiled offline from its Maxwell binary. Moving a shell along the surface normal needs either an edit to each grass draw's vertex shader (which matrix is the view-projection differs by shader, and the chain is pinned) or a wrapper, which Metal cannot make around another library's vertex entry point. A viewport move needs neither, and is enough: see the next section.
- **No host fragment function.** A fragment function of the host's could not be linked to the game's vertex function without knowing its varyings, and could not write the G-buffer without knowing its packing. Three Houses has 119 G-buffer material shaders; which varying carries the albedo's uv differs among them (`in.m_33.xy` in one, `in.m_43.xz` scaled by a uniform in another), and each packs the four targets its own way (normal, gloss, metalness, the stencil-marked material). The recipe's patcher already knows all of this per shader: it is how `env_pbr` finds the albedo sample.

So the shell is drawn by the game's own fragment function, edited outside this repository to call `nxr_grass` (`dm/gfx/nvn/nvn_remix_grass.metal`, the fragment side of the contract, written here and tested here). The G-buffer gets the game's own values in all four targets, with the albedo darkened towards the root, and depth test and depth write stay as the game set them, so the lighting, shadow-receiving and ambient-occlusion passes treat a blade as they treat the ground. No pipeline is built for a shell: it is the draw's own.

A fragment shader without the edit, drawn as a shell, would draw the ground again a few pixels up. Two guards: shells go only to passes with `targets` colour targets, and `grass.tsv` can name the edited fragment shaders (`fs` rows), after which no other shader's draw gets shells. With no `fs` row the recipe vouches that every G-buffer shader that can bind a tagged texture has the edit.

### Why a viewport move is enough

A blade of length L standing on a surface, seen at view angle θ (between the view direction and the surface normal), covers L sin θ on screen, from its root towards the direction the surface tilts away. The fragment shader measures both from the uv's screen derivatives alone, as the recipe's parallax module does (a G-buffer shader has no eye vector and no known projection):

- J = d(uv)/d(pixel) has two singular values. The texture is squeezed along the tilt direction, so the smaller one is the texture's true scale in uv per pixel, and their ratio is cos θ.
- A blade `height` uv long (that is, `height` texture widths) is `height / s_min` pixels long side on, times sin θ as seen.
- The tilt direction is the eigenvector of JᵀJ for the larger value. A shell only moves along the target's y, so the length counts by that direction's y part and fades out below 0.8 of it: the ground under an upright camera gets blades, a wall seen side on does not.
- 1 / depth (`gl_FragCoord.w`) must grow down the screen: the surface faces up. A ceiling gets none.

A shell moved s pixels is then, at each fragment, the layer at height h = s / (that length): a low layer near the camera, a high one further away, none where the blade is shorter than a pixel. The same shells serve every distance.

### A shell's depth

As first written, a shell kept its root's depth, on the reasoning that it is nearer than whatever the shell covers and so orders blades against the ground behind them. The first game run showed what that misses (Fire Emblem: Three Houses, the Officers Academy, 3840x2160, shader set `phase3g` of the recipe): the paving by the bulletin board grew a solid black carpet of blades. The draws were lawn meshes (fragment shader `765f636b8206e97c`, one albedo and no layer blend) that run on under the paving, never seen, with a black baked light, which a blade copies from its root. Their own surface failed the depth test against the paving or was covered by it; their shells, with a depth nearer than anything the ground passes under, did not. The paving between the blades was not darkened as a grass draw's own surface is, which is how the run's picture shows that it was not that surface.

So a shell (branch `nxremix-grass2`) takes the depth of its ground at the pixel it covers. A shell moved s pixels up carries the depth of the point s pixels below; on the ground under an upright camera depth changes along the target's y only, and window depth is linear across a plane, so a slope-scaled depth bias of s pixels of slope is exactly the ground's depth there, or what it would be past the mesh's edge. `stand` of the move is left out (default 0.1): each shell lies a little in front of the ground, a later shell (a root nearer the eye) in front of an earlier one, so the blades order among themselves as before. What follows:

- A shell is seen exactly where its ground would be seen, whatever is drawn before or after it. A floor over a lawn hides the lawn's blades; a lawn that runs under a wall does not grow through it.
- The lighting passes find the ground's position under a blade (shadow lookup, ambient occlusion from depth), not a point floating above it.
- Lost: a blade no longer stands in front of something that rises from the ground behind its root: a wall's foot, a character's feet. It still stands in front of what lies lower or further (the ground past a ledge, the sky).
- A cover closer to the ground than `stand` of a shell's move lets that shell's part of the blade through: at 2160 lines and the defaults, the last shell (65 pixels) tolerates 6.5 pixels of slope, about 5 mm of height at 3 m.
- Metal takes the larger of the two slopes. Where depth changes more along x than along y the shell lands behind its ground and is hidden; the fragment module already draws no blade there.

`stand 1` in `grass.tsv` is the root's depth again, for comparing.

Near the camera the shells are several pixels apart. Each fragment therefore also tries up to four smaller moves between its shell's and the one before, carrying the root's uv along the uv's own y derivative, so 10 draws give blades as continuous as about 40 layers would.

Blades: the uv is cut into cells (`density` across a texture width, turned 31 degrees so rows line up with nothing), each with a blade whose place, length (0.4 to 1) and tint come from an integer hash of the cell, the same on every GPU and in every frame. A blade tapers to a tenth of its root width. Cells double in size, as often as needed, where they would be under 1.5 pixels, instead of turning into noise. The wind moves the lookup by `wind` of the blade's length at the tip, by the square of the height, with a phase from the present counter: with `DM_DETCLOCK` a frame number gives one picture.

### The sidecar: `grass.tsv`

In `DM_TEX_OVERRIDE_DIR`, read once at start. One row a line, fields separated by blanks or tabs, `#` starts a comment:

```
# hash              [height [density]]     a texture; its own values, or the file's
1df9569c7c416e7c
5f88c221fa239746    0.02   220
c2279dca561cd5a8
f9e6564ad942d504
height   0.03       # a blade's length, in texture widths
density  160        # blade cells across one texture width
reach    0.03       # the last shell's move, as a fraction of the target's height
wind     0.12       # sway of the tip, as a fraction of the blade's length; 0 for none
ao       0.45       # how much darker the root is than the tip, 0 to 1
stand    0.1        # how much of a shell's move its depth stays in front of its ground; 1: the root's depth
targets  3          # the fewest colour targets of a pass whose draws get shells
flip     0          # 1: shells move down the target (a scene drawn upside down)
fs       00d7aca292898f19    # a fragment shader that calls nxr_grass (a key or its beginning); up to 512 rows
lod      1200 2500 0.55 0.60 # DM_SHELL_GRASS_CULL: where the fragment shader's blades fade and end (no default: no row, no cut)
```

The values shown are the defaults; only the hash rows are needed. `height` and `density` are in the texture's own units because that is all the fragment shader can measure: a texture that tiles every 4 m with `height 0.03` has 12 cm blades. A row the host does not know gets a red line. With `DM_SHELL_GRASS=1` and no `DM_TEX_OVERRIDE_DIR`, no readable `grass.tsv`, or no hash row in it, one red line says so and nothing is drawn twice.

### The edit to a fragment shader

Three lines, in each G-buffer material shader that can bind a tagged texture (`nvn_remix_grass.metal` has them in its header):

```
// on each fragment entry point (main0, main0_u, ...), passed on to the body
constant nxr_grass_params& nxr_grass_c [[buffer(27)]]
// where the albedo's uv is known, before the parallax march and outside any branch
bool nxr_kill; float nxr_g = nxr_grass(nxr_grass_c, uv, float(tex.get_width()) / float(tex.get_height()), gl_FragCoord, nxr_grass_weight(nxr_grass_c, reg), nxr_kill);
if (nxr_kill) discard_fragment();
// on the albedo the shader writes
albedo.rgb *= nxr_g;
```

The weight (0 to 1, branch `nxremix-grass2`) is how much of the surface is grass at the fragment. The host gives shells to a draw that binds a tagged texture in any of its 2D slots, and says which in the constants' `tex`; `nxr_grass_weight(c, reg)` is 1 when the register the shader reads its albedo from (`reg`: the translator names the member `fp_t_tcb_<8 + 2 * reg, in hex>`) is one of them, else 0. At 0 the draw's own surface is left as it was and every shell fragment is discarded. A shader that blends its albedo with other layers multiplies the blend's weight in: blades thin out as it falls (each blade's cell has its own threshold) and the root darkening fades with it. A shader built against the first contract (five arguments) does not compile against this module, and one built for this contract draws no blade on a host without `tex` (the word was padding, 0).

`uv` is the one the game samples the albedo with, before parallax moves it; `gl_FragCoord` is the `[[position]]` input, which the parallax edit already adds. With `mode` 0 the function returns 1 and never asks for a discard, so the shader computes what it did before.

The same rule as for the texture slots: such a shader must run only on a host started with at least one of `DM_EXPOSE_SCENE_DEPTH`, `DM_TEX_DUMP_DIR`, `DM_TEX_OVERRIDE_DIR`. Any of them makes the host bind the `mode` 0 constants at buffer 27 from the first render pass on, `DM_SHELL_GRASS` or not. With none, buffer 27 is not bound.

### Fewer shells far away: DM_SHELL_GRASS_CULL

`DM_SHELL_GRASS_CULL=1`, with `DM_SHELL_GRASS=1`, `DM_CAMERA_BLOCK=1` (for its table) and a `lod` row in `grass.tsv`. Off by default: one untaken branch in a grass draw, nothing read.

A fragment module that fades its blades with distance (nx-remix's `foliage_v2.metal`: shorter from 12 m, none from 25 m, by `1 / gl_FragCoord.w`) discards every fragment of a far draw's upper shells, and of all its shells past the far distance, after the host has rasterized them. With the switch the host skips those shells:

```
lod  1200 2500 0.55 0.60     # grass.tsv: <near> <far> [<keep> [<slope>]], view depths in the game's world units
```

- A draw whose nearest view depth is `<far>` or more gets no shells (the draw itself is drawn as before, with its constants).
- Nearer, it gets the shells whose lower move is under `reach * (keep + slope * nk)` pixels, `nk = 1 - smoothstep(near, far, depth)` at the draw's nearest depth. `keep 1`, `slope 0` (the default) is no such rule: every shell up to `<far>`.
- The shells kept are the first ones, with the constants they had (`layer` is still their number over the whole count): only the loop is shorter.

The rule is the module's own, applied at the draw's nearest point, where it keeps the most: `foliage_v2.metal` discards a shell fragment where `shift_lo >= len * (tall + 0.15)`, with `len <= reach` and `tall <= 0.40 + 0.60 * nk`, which is the row above in centimetres. A shell that is empty there is empty at every fragment of the draw, so what is skipped is what the module would have discarded, as long as the row says what the module does; the host rounds towards drawing. `t_remix_grass` draws both and compares the pictures byte for byte.

**The draw's nearest view depth** is the least clip w of the box around the vertices it reads, under its own matrices (clip w is the view depth of a perspective camera, the distance the module tests). The host takes them through [the camera table](#the-table): the `aPos` (or `aPosW`) row of the draw's vertex shader says which attribute is the position, its `mL2W` row where the local-to-world matrix is, its `mW2P` row where the camera's is. The box is taken once per mesh and kept, with three of its vertices hashed each draw to notice another mesh in the same place.

Every doubt keeps all the shells, and the log says why the first time each is met (`DM_SHELL_GRASS_CULL: a grass draw is not measured and keeps every shell: ...`): no position row for the vertex shader, an instanced or indirect draw, a position that is not three 32-bit or 16-bit floats in a per-vertex stream, vertices or indices with a write pending.

What this means for Three Houses, from the recipe's reflection of its 67 world G-buffer vertex shaders (read offline): the position attribute is at location 1 or 3; 25 shaders have one `mL2W` at byte 128, and rows for those can be written as they are. 21 have an `mL2W` array of 128 matrices picked per vertex (`ktglBlendindices0`): they have no single matrix, must get no `aPos` row, and their draws keep every shell. The other 21 have no `mL2W`: whether their positions are in world space (`aPosW`) is for a constant-buffer dump to say. Which of the three the lawns draw with is not known.

Not seen in a run. A lawn that is one mesh from the camera's feet to the horizon has its nearest point at the feet and loses nothing: the switch pays where the grass is in several draws. The log's `draw #N with fewer shells (...): nearest view depth 1985.2, 9 of 10 shells drawn; ... shells not drawn in this run, ... draws measured` lines give the share.

### What to look for in a run

- **The log.** `DM_SHELL_GRASS: N shells for the G-buffer draws … that bind one of 4 textures of …/grass.tsv` at start; `DM_SHELL_GRASS: texture <hash> is in use` once per tagged texture the game fills; `DM_SHELL_GRASS: draw #1 with shells (frame, pass, fragment shader <key>): 10 shells up to 65 pixels` at the 1st, 2nd, 4th, 8th such draw and so on, which also gives the fragment shader keys for the `fs` rows. `DM_NVN_PASSDUMP` shows the shells as further draws of the pass.
- **The ground drawn several times, moved up** (a smear, no blades): a fragment shader without the edit got shells. Name the edited ones in `fs` rows. With the depth bias the copies lie in front of the ground and show in full.
- **Blades on a surface that is not grass**, lit like something else (black, in the first run). The draw's ground lies under that surface. With `stand 1` this is expected; otherwise the cover is closer to the ground than `stand` allows: lower `stand`.
- **Blades that are short or missing on a slope to one side, or with the camera rolled.** A shell moves along the target's y only. Expected; not fixable without the vertex stage.
- **Blades too long or too short everywhere.** `height` is in texture widths, and the default is a guess at this game's tiling. A mesh that stretches its uv reads as more tilted than it is and gets longer blades along the stretch.
- **A flat top near the camera.** `reach` caps a blade's length on screen; the module shortens blades to fit, so they stop growing as the camera comes close. Raise `reach` (the shells then stand further apart: raise `DM_SHELL_GRASS_LAYERS` with it).
- **Stair steps along a blade near the camera.** The gap between shells is more than the four smaller moves cover: more layers, or `NXR_GRASS_SUBSTEPS` up to 8 in the module.
- **Grass standing over the bottom edge of an object in front of it.** Should not happen (a shell is hidden wherever its ground is); if it does, the pass's depth compare is not the one assumed.
- **Blades cut off where they would cross a wall's foot or a character's feet.** Expected since `nxremix-grass2`: see [A shell's depth](#a-shells-depth).
- **Blades at the edge of a grass mesh hanging over the neighbouring material by a few pixels.** Expected: a shell is the whole mesh moved, and the smaller moves extend the uv past the edge.
- **Shimmer in the distance when the camera moves.** The cell size steps by powers of two with distance; raise `NXR_GRASS_CELL_PX` or lower `density`.
- **Shadows.** The shadow-map pass has one colour target and gets no shells: blades receive shadows but cast none.
- **Cost.** Each shell rasterizes the grass draw again and runs its fragment shader up to the discard. Put the `nxr_grass` call before the parallax march.

Open:

- Not run in a game. The up direction (`flip`), the default `height` and `density`, and whether the edited shaders' `_bx` / `_bf` variants keep the `buffer(27)` argument are for the first run to show.
- A draw whose shell opens a new pass (the host splits a pass after 256 draws) gets its constants copied again for that pass; a shell in a new submission was not considered further.
- Occlusion queries count a shell's samples as the draw's.
- `DM_SHELL_GRASS_CULL` has not met a game's vertex data: [above](#fewer-shells-far-away-dm_shell_grass_cull).

## Boundaries touched

| Boundary | Change | With no switch set |
|---|---|---|
| `nvn_mtl.m`, device start (`g_ft` creation) | The fragment argument table's `maxTextureBindCount` is `nxr_ft_textures()`: 1, or 4 with a hook on | 1, as before |
| `nvn_mtl.m` `tex_mtl_` (first upload and re-upload) and `tex_init_fill` | `nxr_uploaded()`: hash, dump request, override lookup. In `tex_mtl_` the call now follows `ua_note_write` | One untaken branch on `g_nxr_tex_on` |
| `nvn_mtl.m` `copy_b2t`, after the copy is encoded | `nxr_copied()`: the hash of a whole level-0 copy's source rows (read from the staging buffer before `rb_swap_gpu`); any other level-0 copy drops the texture's hash | One untaken branch on `g_nxr_tex_on`; one pointer kept per copy |
| `nvn_mtl.m` `ua_note_write` (every level-0 GPU write: copies, clears, uploads) | `nxr_gpu_wrote()`: the texture's hash is dropped | One untaken branch on `g_nxr_tex_on` |
| `nvn_mtl.m` `encode_args_full`, fragment texture bindings | `nxr_bind()`, now also given the binding's `tex_t`, queues an unhashed texture for readback (no GPU work here), replaces the resource ID and notes the maps; the three exits set slots 2 and 3. During a `texdump_scene` frame it also collects the binding's texture | One untaken branch on `g_nxr_bind_on` (the binding) and `g_nxr_ovr_on` (the exits) each; outside a `texdump_scene` frame `g_nxr_bind_on` is set for an override folder or a dump from boot (not with `DM_TEX_DUMP_SCENE`) |
| `nvn_mtl.m`, game render pass open (after `ms_note`) | `nxr_pass_open()`: stand-ins made once, the pass's attachments marked as render targets, queued readbacks run (first pass of a frame: blit to a shared buffer on the host's own command buffer, wait, hash), pending dumps flushed, the depth copy taken, slot 1 set | One untaken branch on `g_nxr_any` |
| `nvn_remix.inc` `nxr_pass_open()` with a dump folder | `nxr_cap_step()`: takes a `texdump_scene` request, starts and ends the collected frame and queues its dumps | Not reached |
| `dm/host/hle_hid.c` `ctl_main` (Mac `DM_CTL`), `dm/host/tests/t_hid.c` | `texdump_scene` line calls `dm_gfx_texdump_scene()` (an atomic flag); the test's stub of it | A line nobody writes |
| `dm/host/hle_hid.c` `ctl_main`, `keys_sync` | The frame-counted lines (`mark`, `<keys>~f<n>`, `waitframes`, `untilframe`, `shotf`, `shotat`, `frame`) and `ovrstats`; `keys_sync` calls `ctl_sync()` first, which applies queued frame presses | One untaken branch on `g_ctl_on` per input read |
| `nvn_mtl.m` `present_now`, the display link's frame choice | `dm_gfx_shot_frame()`: a screenshot queue keyed by the game's frame; the link does not drop a frame a request names | One atomic load per present (`g_fshot_min`) |
| `nvn_remix.inc` `nxr_bind`, `nxr_override`, `nxr_pass_open`; `hle_nvn.c` `dm_gfx_quit_begin` | Override coverage counts, the `ovrstats` request and the exit line | Not reached without `DM_TEX_OVERRIDE_DIR` |
| `nvn_mtl.m` `rp_end_at` | `nxr_pass_end()`: whether the ending pass wrote the scene depth | One untaken branch on `g_nxr_any` |
| `NvPkg`, `NvShader` | One `uint8_t` upload count; two `uint64_t` map resource IDs | Unused fields |
| `g_red_once` | 179 to 181 (two new red lines); 185 to 190 on `worktree-nxremix-p6-host` (one new red line, key 185) | Unused entries |
| `nvn_remix.inc` `nxr_pass_open`, `nxr_ao_pass`, `nxr_ao_draw` | `DM_HALF_RES_SSGI`: the pass's colour target noted as a lit scene to be, the bounce gathered after the occlusion (`nxr_gi_run`), slot 7 set; a named shader's draw also asks for a run while the lit scene changed | Not reached without `DM_HALF_RES_AO`; one untaken branch on `g_nxr_gi_on` each with it |
| `nvn_remix.inc` `nxr_grass_bind`, `nxr_grass_draw` | `DM_SHELL_GRASS_CULL`: the draw's nearest view depth measured (`nxr_grass_cull`), the shell loop cut to the shells kept | Not reached without `DM_SHELL_GRASS`; one untaken branch on `g_nxr_gcull` with it |
| `NvShader` | The camera table's rows of a shader: six kinds instead of three | Unused fields |
| `dm/gfx/msl/nxr_gi.metal`, `dm/gfx/nvn/nvn_remix_gi.h`, `nvn_remix_gi.metal` | New: the bounce's kernels (compiled into the host's shader library as the others), its settings and constants, the fragment side | Not loaded |
| `dm/host/hle_svc.c` `APP_POOL`, `RESERVE` | Functions of `DM_APP_POOL_MB` instead of the profile's constants | The profile's values: `app_pool()` returns `DM_GAME_APP_POOL`, and `RESERVE` adds 0 |
| `dm/host/tests/t_heap_size.c` | The switch's rule, and a larger pool applied in a child process | Tests only |
| `dm/gfx/nvn/nvn_remix_ktx2.h` | New: formats, parser, texture, and the content hash (`nxr_xxh64`, `nxr_hash_rows`, `nxr_level0_to_buffer`) | Not called |
| `dm/gfx/tests` | `t_remix_ktx2.c`, `t_remix_ktx2_mtl.m`, `t_remix_ktx2_fixture.h`, two build rules | Tests only |
| `docs/env_switches.tsv` | Five rows | Documentation |

The branch `nxremix-grass` adds, for [Shell grass](#shell-grass):

| Place | What changed | Cost with `DM_SHELL_GRASS` unset |
|---|---|---|
| `nvn_mtl.m` `draw` | Calls `nxr_grass_draw` (the draw, then its shells through `draw_`) in place of `draw_` | One untaken branch on `g_nxr_grass_on` |
| `nvn_mtl.m` `draw_`, the viewport | `nxr_grass_viewport`: a shell's viewport origin moved by its pixels; notes which way up is | One untaken branch |
| `nvn_mtl.m` `draw_`, after the fragment shader's arguments | `nxr_grass_bind`: the draw's constants at fragment buffer 27 (a block in the frame arena for a draw that gets shells, the zero block otherwise) | One untaken branch |
| `nvn_mtl.m` `encode_args_full`, `NvShader` | `nxr_pbr` has a third word: the `grass.tsv` entry of the block's textures | With an override folder: one more word stored per encoded block |
| `nvn_remix.inc` `nxr_bind`, `nxr_hashed`, `nxr_forget` | A hashed texture `grass.tsv` names carries its entry; a binding notes it | Not reached |
| `nvn_remix.inc` `nxr_ready` | Binds 256 zero bytes at fragment buffer 27 once, with any hook on, so an edited shader runs as stock without `DM_SHELL_GRASS` | With a hook on: one buffer and one table write at the first render pass. With none: not reached |
| `dm/gfx/nvn/nvn_remix_grass.h`, `nvn_remix_grass.metal` | New: the constants and the shells' moves (plain C); the fragment module (not compiled into the host) | Not called |
| `dm/gfx/tests` | `t_remix_grass.m` and its build rule | Tests only |
| `docs/env_switches.tsv` | Two rows | Documentation |

The branch `nxremix-grass2` (from `nxremix-overnight`) changes, after the first game run:

| Place | What changed | Cost with `DM_SHELL_GRASS` unset |
|---|---|---|
| `nvn_mtl.m` `draw_`, the depth bias | `nxr_grass_bias`: a shell's slope scale has its move added | One untaken branch |
| `nvn_mtl.m` `encode_args_full`, `NvShader` | `nxr_pbr` has a fourth word, the registers of the block's tagged textures; `nxr_bind` is told the binding's register | With an override folder: one more word stored per encoded block |
| `nvn_remix.inc` | `grass.tsv` `stand`; up to 512 `fs` rows (64 before, the rest dropped without a word); `nxr_grass_params.tex` in place of the padding; the log's draw line names the registers | Not reached |
| `nvn_remix_grass.h`, `nvn_remix_grass.metal` | `nxr_grass_slope`; `nxr_grass` takes a weight, `nxr_grass_weight` reads the register bit | Not called |
| `dm/gfx/tests/t_remix_grass.m` | Draws with the bias; a floor over the ground, a rolled camera, the register bit and the weight | Tests only |

The branch `worktree-nxremix-p6-host` (from `nxremix-gbuf`) adds, for [Half-resolution ambient occlusion](#half-resolution-ambient-occlusion-dm_half_res_ao) and [DM_CTL presses held in polls](#dm_ctl-presses-held-in-polls):

| Place | What changed | Cost with the switches unset |
|---|---|---|
| `nvn_remix.inc` `nxr_ft_textures`, `nxr_ready` | `DM_HALF_RES_AO` and its two switches are read; the table's slot count is `nxr_ft_slots` (6 with it); the slot 4 and slot 5 stand-ins | As before: 1, 4 or 5 slots |
| `nvn_remix.inc` `nxr_pass_open`, `nxr_pass_end` | `nxr_ao_pass`: the occlusion for this pass, or what the slot held; a depth write marks it stale beside the depth copy | One untaken branch on `g_nxr_ao_on` (inside the `DM_EXPOSE_SCENE_DEPTH` path) |
| `nvn_mtl.m` `draw_`, beside the continued-pass split | `nxr_ao_draw`: with `DM_HALF_RES_AO_FS`, a draw of a named fragment shader ends the open pass when it has no current occlusion | One untaken branch on `g_nxr_ao_on` |
| `NvShader` | One byte: whether `DM_HALF_RES_AO_FS` names the shader | An unused field |
| `g_red_once` | 181 (one new red line) | An unused entry |
| `dm/gfx/msl/nxr_ao.metal` | New: the three kernels, built into the host's shader library | Never loaded |
| `dm/gfx/nvn/nvn_remix_ao.h`, `nvn_remix_ao.metal` | New: the settings, targets and constants (plain C, shared with the test); the fragment module (not compiled into the host) | Not called |
| `dm/gfx/tests` | `t_remix_halfres_ao.m`, `t_remix_ao_host.m` and their build rules | Tests only |
| `nvn_mtl.m` `draw_`, before the occlusion's hook | `nxr_cam_draw`: with `DM_CAMERA_BLOCK`, the frame's first draw of a named vertex shader gives the camera; a later draw of a fragment shader with a check row logs it | One untaken branch on `g_nxr_cam_on` |
| `nvn_remix.inc` `nxr_ft_textures`, `nxr_ready`, `nxr_pass_open`, `nxr_ao_run`, `nxr_ao_pass` | The four switches; the ring of camera blocks and the zero block at fragment buffer 26; the history targets, the fifth dispatch, slots 5 and 6 | Untaken branches inside the `DM_EXPOSE_SCENE_DEPTH` and `DM_HALF_RES_AO` paths |
| `NvShader` | One byte and three pointers: the camera table's rows of the shader | Unused fields |
| `g_red_once` | 182 to 184 (three new red lines) | Unused entries |
| `dm/gfx/nvn/nvn_remix_cam.h` | New: the table, the block and its arithmetic (plain C, shared with the tests) | Not called |
| `dm/gfx/msl/nxr_ao.metal`, `nvn_remix_ao.h` | `nxr_ao_temporal` and its constants; the occlusion's noise phase (0 without the history) | Not loaded |
| `hle_nvn.c` `dm_gfx_quit_begin`, `nvn_remix.inc` | The exit's override coverage goes through a pointer (`dm_gfx_quit_hook`) the hooks set, not a weak symbol, which warned in every test that compiles both files as one unit | One null test at exit |
| `dm/host/hle_hid.c` `fill_at`, the `GetNpadState` / `GetNpadStates` take-overs | Reads are grouped into rounds by call site; a latched press edge goes to every read of a round. This one is not behind a switch | One uncontended lock per read; with one reading place per update, the states read are the ones read before |
| `dm/host/hle_hid.c` `ctl_main`, `ctl_poll_step` | `<keys>~p<n>`; `frame` logs the polls | A line nobody writes |
| `dm/host/tests/t_hid.c` | `t_read_rounds`, `t_ctl_polls` | Tests only |
| `docs/env_switches.tsv`, `docs/reference/services.md`, the game note | Three rows and the `DM_CTL` row; one entry; the game's input layer, the deterministic clock's step and one open item | Documentation |

The hooks change nothing in the shader translation chain, and the tree's chain is upstream's (`dmsh_chain.h` and `dmsh_abi.h` are as on `6c3f27a1`). The earlier `nxremix` branches pinned both by hand to the chain of the installed Fire Emblem: Three Houses app's libraries, which failed `test_nsp_chain.py`'s four header tests and `t_rop_round`'s five forced-F16 checks. `worktree-nxremix-p6-host` makes that a build option instead: `make -C dm/host GAME=<id> CHAIN_PIN=ac039319bdb1:2 dmhost` builds `gen/<id>/dmhost-ac039319bdb1` (its objects in `gen/<id>/obj-ac039319bdb1`), a host that loads `b-ac039319bdb1/` and uses that chain's 2 bits per colour output in the rounding word (`dm/gfx/nvn/dmsh_pin.h`; `main` has 3 since PR #3348, and `DMSH_ROUND_F16`, which does not fit 2, is then never sent, which changes nothing on a Mac whose GPU converts 16-bit float targets toward zero). The other ABI difference, `DMSH_MWA_FC`, needs nothing: the host sets it only on a library that declares it. Without `CHAIN_PIN` the build is the tree's own, `gen/<id>/dmhost`, which does not load that app's libraries.

## Build and test path

```
make -C dm/host GAME=010055D009F78000 dmhost
```

in this worktree (`/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks`) writes the host to

```
/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks/dm/host/gen/010055D009F78000/dmhost
```

The newest host, with everything on this page, is the one of `worktree-nxremix-p6-host`, built with `CHAIN_PIN=ac039319bdb1:2` for the installed app; [phase6_host_handoff.md](phase6_host_handoff.md) has its path and the slot contract on one page.

Track 1 (the only track that may launch the game) points its runner at it and sets the switches in the run's environment, with the dump and override folders in the game's work folder, never in a repository:

```
DM_APP_POOL_MB=6144 \
DM_NVN_ANISO=16 \
DM_EXPOSE_SCENE_DEPTH=1 \
DM_TEX_DUMP_DIR=<scratch>/nxremix/texdump \
DM_TEX_OVERRIDE_DIR=<scratch>/nxremix/texoverride \
~/dev/nx-remix/tools/nxr.py start --host /Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks/dm/host/gen/010055D009F78000/dmhost
```

Suggested first checks, in order:

1. No switch set: a stock run with this host, compared with `main`'s (the picture must be identical; `scripts/regress.py check --games`).
2. `DM_EXPOSE_SCENE_DEPTH=1` alone with stock shaders: the picture must again be identical (nothing reads slot 1). The log's `scene depth:` line must name the `Depth32Float_Stencil8` target at the render resolution with 4 colour targets, and the `copy #` lines give the copies per frame; compare the frame time with step 1.
3. `DM_TEX_DUMP_DIR` with `DM_TEX_DUMP_SCENE=1 DM_TEX_DUMP_MIN_DIM=512`: boot and the scene load take as long as in step 1 (no `DM_TEX_DUMP_DIR: N textures saved` line); in a 3D scene, `texdump_scene` gives the log line above and PNGs of the scene's textures with `manifest.tsv` rows; the picture is unchanged. Only after that, `DM_TEX_DUMP_DIR` alone from boot, if the full set is wanted.
4. `DM_APP_POOL_MB=6144` alone at the stock resolution: the log's `[mem] DM_APP_POOL_MB: application pool 6144 MB instead of the profile's 3285 MB` line, then the game's own `[mem] heap` line showing the larger heap. Then with the 4K patch.
5. `DM_TEX_OVERRIDE_DIR` with one hand-made `<hash>_albedo.ktx2` (a flat colour) for a hash from step 3: that texture, and only it, changes on screen.

The override reader's tests need no game and can be run against any folder of the asset factory's output:

```
make -C dm/gfx/tests GAME=010055D009F78000 check_t_remix_ktx2 check_t_remix_ktx2_mtl check_t_remix_halfres_ao check_t_remix_halfres_ssgi check_t_remix_ao_host
dm/gfx/tests/t_remix_ktx2 <folder of .ktx2 files>
```

Both read `/tmp/nxremix_ktx2_interop` when it exists and no folder is given.

Shell grass (branch `nxremix-grass`, built the same way in its own worktree, `.claude/worktrees/nxremix-grass`): add `DM_SHELL_GRASS=1` to the run above, with `grass.tsv` in the override folder and shaders that call `nxr_grass`. Its test draws the module as the host would, with no game, and saves the picture when given a path:

```
make -C dm/gfx/tests GAME=010055D009F78000 check_t_remix_grass
cd dm/gfx/tests && ./t_remix_grass /tmp/grass.png
```

## What is and is not checked

| Check | Result |
|---|---|
| `make -C dm/host GAME=010055D009F78000 dmhost` | Builds and links; the host's own `--check-tables` step passes. No warning in `nvn_remix.inc`, in `nvn_remix_ktx2.h` or on any line this branch added to `nvn_mtl.m`. The build as a whole prints 59 warnings, all in code this branch did not write (`nvn_mtl.m` 45, `nvn_geometry.inc` 9, `nvn_tess.inc` 3, `nvn_feedback.inc` 2) |
| `t_remix_ktx2` (plain C, `-Wall -Wextra -Werror`, address and undefined-behaviour sanitizers) | Passes, 3,813 checks: 15 formats at 7 sizes in the asset factory's layout parse to the right `MTLPixelFormat`, size, level count and level ranges; the decoding rules above; 20 damaged files are each refused with a reason and no read past their end; the 9 files of `/tmp/nxremix_ktx2_interop` (the asset factory's three profiles, 304x176, 9 levels) parse |
| `t_remix_ktx2_mtl` (Metal validation on, Apple M2 Pro) | Passes, 286 checks: the same parser's output made into textures with the function the host calls; format, size and level count as expected, every level reads back as that level's bytes of the file, a map declared sRGB comes out linear, and the twin-format view with a swizzle that an albedo needs can be made. The 9 interop files included |
| `t_heap_size` and the `memory` tests of `dm/host/tests` | Pass. `t_heap_size` now checks `DM_APP_POOL_MB`'s rule (what is taken, what is refused, unset = the profile's pool and block) and, in a child process with the switch set to the profile's pool plus 2859 MB (6144 for this profile), that the reported total, the guest block and the heap region all grow |
| XXH64 | The host's function, compiled alone, gives the published values for the empty input (`ef46db3751d8e999`) and `abc` (`44bc2cf5ad770999`) and matches an independent implementation at 11 lengths from 1 to 1000 bytes |
| `test_docs`, `test_env_switches`, `test_gfx_tests_makefile`, `test_lint_c`, `test_architecture`, `test_dmsh_abi`, `test_host_msl` | Pass |
| FE3H's depth sample count | 1x, from recorded pipelines and a saved pass dump (above). Read from files; no run |
| Any run of a game with this host | Not done. This track does not launch games |
| `t_hid` (the `DM_CTL` reader with the new `texdump_scene` line) | Passes, 593 checks |
| `DM_TEX_DUMP_MIN_DIM`, `DM_TEX_DUMP_SCENE`, `texdump_scene` | Build only. Whether boot and a scene load are as fast as with no switch, and how many textures a monastery frame binds, are Track 1's measurements |
| The hooks with a switch set | Not run: no dump, no override in a draw and no depth binding or depth copy has been seen working in a game. What is tested is the override files' path from bytes to a Metal texture, and the pool switch's arithmetic. Whether 6144 MB is enough for the 4K patch is Track 1's measurement, not checked here |
| `scripts/regress.py check --games` (AGENTS.md asks for it on a host change) | Not run, for the same reason. Owed before this goes anywhere near `main` |
| iOS | Not built |
| Half-resolution occlusion: the host (`worktree-nxremix-p6-host`) | Builds and links, with and without `CHAIN_PIN`, `--check-tables` passes; its pass hook and dispatches run in `t_remix_ao_host` (below). The whole build prints no warning now: the 60 it printed in code these branches did not write (encoder variables and parameters declared with Metal 3's protocols and given Metal 4's encoders, an ownership qualifier on three return types, a deprecated format name, an unused variable, a frame-address builtin) are gone by declarations alone, no code path changed. Not run in a game |
| Half-resolution occlusion: `t_remix_halfres_ao` (Metal validation on, Apple M2 Pro) | Passes (51 checks of its 85 are these). Unset is off, reads nothing else, allocates nothing on the device and leaves the slot count; the targets are exactly half at 1920x1080, 2560x1440, 3200x1800, 3840x2160 and 1281x721 (641x361), made one after the other and run each time; the far plane and a flat wall are open, the crease of a floor and a wall reads 0.54 against 0.94 on the open floor; the half-size result read at full size is within 0.02 of the same kernels at full size on average; across a depth edge that lies between two half-size texels, a side of visibility 0.2 and a side of 1 keep their values through a 4-tap blur and the full-size read to within 0.002, and mix by more than 0.2 when there is no depth edge; the stand-in reads 1 |
| Half-resolution occlusion in the host: `t_remix_ao_host` (Metal validation on, Apple M2 Pro) | Passes, 17 checks. `nvn_mtl.m` itself, with `DM_EXPOSE_SCENE_DEPTH=1 DM_HALF_RES_AO=1`, on synthetic frames: the scene depth is the two-target pass's; the occlusion is computed once a frame, for the first pass after it and not for the next; slot 5 then holds the result and not the stand-in; the targets are 128x72 for a 256x144 depth and 161x91 for 322x182, made again when the depth's size changes; every texel the host's dispatches wrote reads back as an open visibility with that frame's depth key (0.5, 0.25, 0.75); a frame with no scene depth has the stand-in; `DM_HALF_RES_AO_FS`: only a named shader's draw asks, and only without a current result |
| Camera block and history: `t_remix_halfres_ao` (85 checks in all, Metal validation on) | `t_camera` and `t_temporal`, as the two sections above give them: reprojection within 0.0004 pixel at 3840x2160 of the held matrix and 0.086 of the exact camera, 0.46 in single precision; the 160 bytes as Metal lays them out; history targets exactly half at five sizes, none made when unset; 14 frames of a drifting camera leave 0.0088 mean error against 0.0749 for one frame and 0.0534 with no reprojection; counts go up one a frame to 16 up to the horizon; a depth change or a cut restarts them |
| Camera block and history in the host: `t_remix_ao_host temporal` (Metal validation on, Apple M2 Pro) | Passes, 20 checks. `nvn_mtl.m` itself with the four switches on, on eleven synthetic frames with draws: the matrix is read at byte 16 of the scene draw's uniform block; fragment buffer 26 holds, byte for byte, the block `nxr_cam_block` makes of each frame's matrix and the last, in another ring slot each frame; a draw's fragment shader reads its flags and the two textures; the history targets are written in turn and the frames accumulated go 1 to 6 while the camera drifts and stands still; a cut, another scene depth size (targets made again at 161x91) and a frame with no camera each restart it; a frame with no named draw has zeros in buffer 26; the table's `vEye` and `mP2W` rows are read and logged |
| Half-resolution occlusion: GPU time, `t_remix_halfres_ao`, 3840x2160, median of 9, four repeats a command buffer | Occlusion at full size 5.1 ms (6.4 ms with the blur); at half size the key, occlusion and blur 1.6 ms, the full-size read 0.4 ms: 2.0 ms in all, 2.6 times faster than the full-size occlusion alone, on an idle GPU; with another process drawing, 8.4 ms against 4.3 ms (2.0 times). A synthetic depth (a floor, a wall, relief); the game's frame has not been timed |
| Half-resolution bounce: `t_remix_halfres_ssgi` (Metal validation on, Apple M2 Pro) | Passes, 63 checks. Unset is off, reads nothing else, allocates nothing and leaves the slot count; five targets exactly half at 1920x1080, 2560x1440, 3200x1800, 3840x2160 and 1281x721, made one after the other and run for two frames each, every texel finite, the sky's 0, the kept key the depth's. Energy: no texel gathers more than the brightest radiance in the scene, a channel at a time, through the history and the full-size read as well; the mean gathered is under the scene's mean; half the light gives half the bounce in every texel; a scene under the source threshold bounces exactly nothing; the wall's foot beside a sunlit floor takes the floor's colour and the floor none. The checkerboard marches rays for exactly the frame's half, leaves no texel of a surface without a result and gives the same mean as rays for every texel. A scene with NaN, infinity, negative and 60000 patches, a depth with 0, 1, 1e-30 and NaN texels, a G-buffer with zeros and NaN, a reprojection with NaN: no texel of any target or of the read is NaN, infinite or negative. Under a camera drifting 6 half-size texels a frame, against 64 frames' rays: mean error 0.309 for one frame's rays, 0.144 for one frame of the checkerboard blurred, 0.053 accumulated over 16 frames (0.029 with `checker=0`); with no reprojection at 30 texels a frame 0.066 against 0.048. G-buffer normals through the camera block's rows gather what depth-rebuilt normals do. The sun gone: 0.50 of the bounce left after 4 frames, 0.78 with the clamp off, 0.017 after 24. One bilinear tap reads texel (i, j) exactly at pixel (2i, 2j); the stand-in reads as none |
| Half-resolution bounce in the host: `t_remix_ao_host ssgi` (Metal validation on, Apple M2 Pro) | Passes, 24 checks. `nvn_mtl.m` itself with the switches on, on twelve synthetic frames with draws: the lit scene taken is the `RGBA16Float` target of the pass between the scene's and the reader's, not a quarter-size float target or an 8-bit one drawn after it; one run a frame, after the occlusion's, when the reader's pass opens; five targets of half the depth's size; slot 7 holds the result and a draw's fragment shader samples it there; the result and the kept key are written in turn and the frames accumulated go 1 to 6 under a drifting camera; a frame with no lit pass has no run and the stand-in; a missed frame, another size and a frame with no camera restart the history; with `DM_HALF_RES_AO_FS` a named shader's draw asks for a run only while the lit scene changed. The scene is a flat wall, so the bounce itself is 0: its arithmetic is the row above's |
| Half-resolution bounce: GPU time, `t_remix_halfres_ssgi` | [The table above](#the-bounce-what-was-checked-and-what-a-run-has-to-show): 1.26 to 1.33 ms at 3840x2160 with the composite's read, on an idle GPU; not timed in the game |
| Fewer grass shells: `t_remix_grass` (35 checks, Metal validation on) | The 17 new ones. The rule: all shells up to the near distance and for a draw that reaches behind the camera, a count that only falls with the distance, none from the far distance, all with no rule or an unknown distance. The box around a draw's vertices from 32-bit and 16-bit float positions, with 16-bit and 32-bit indices, a base vertex and a restart index, and none for a vertex outside the stream or a position that is not finite; its least clip w is its nearest corner's and no more than any vertex's, the same through a local-to-world matrix. The pictures: under a fragment shader that fades its blades by the same rule, seven strips of ground from 2 to 10.6 units away get 10, 10, 10, 10, 8, 7 and 0 shells, and each is byte for byte the picture with all 10; half the shells the rule keeps is another picture at all six distances that keep any |
| Fewer grass shells in the host: `t_remix_ao_host grass` (Metal validation on, Apple M2 Pro) | Passes, 15 checks. `nvn_mtl.m` itself with `DM_SHELL_GRASS` and `DM_SHELL_GRASS_CULL`, on draws with a position stream, a uniform block and a tagged fragment shader, through `draw_`: 10 shells drawn for a triangle 6 m away, 9 at 20 m, 7 at 23 m, none at 26 m, 10 again back at 6 m; the same from world-space positions, with 16-bit indices and from 16-bit float positions; an instanced draw, a vertex shader with no position row and a two-float position are not measured and keep all 10; with the switch off the draw 26 m away gets all 10 and nothing is measured. The fragment shader is not a grass module (the tag is set by hand): what is counted is the host's loop, not blades |
| Rounds of reads and `~p<n>`: `t_hid` | Passes, 682 checks (602 before), also under the thread sanitizer (`t_hid_tsan`). `t_detclock_model`: the game's limiter and `DM_DETCLOCK`'s clock as a model, a light menu making three moves or more of a 0.08 s press, a 3D scene one, `~p1` one in both. A tap between two updates is read by both reading places of the next update and by neither after; one between an update's two reads is one press of two updates; one reading place reads as before; `~p1` forty times is forty triggers and no repeat in KTGL's counters over 80 updates with no frame presented; `~p3` is one press, `~p20` a trigger and two repeats; a frame-counted press whose frame no update read in reaches the buttons |
| The Save List with this host | Not run. This track does not launch the game |
| Shell grass: the host (`nxremix-grass`) | Builds and links, `--check-tables` passes, no warning on its lines. Not run in a game: no draw has been repeated by this code outside the test below, which draws with the same constants and moves but through the plain Metal API, not through `draw_` |
| Shell grass: the host (`nxremix-grass2`) | Builds and links, `--check-tables` passes, no warning on its lines. Not run in a game: the bias and the register word have been drawn only by the test below |
| Shell grass: `t_remix_grass` on `nxremix-grass2` (Metal validation on, Apple M2 Pro) | Passes, 18 checks. Beside the first ten: with the bias, the same pixels are blades over the ground as with the root's depth, and the same blade in each (0 of 208,922 differ); a floor 5 cm over the ground, drawn first or last, lets no blade through, and with `stand 1` 46,092 blade pixels stand on it; the camera rolled 20 degrees keeps its blades (189,942 both ways); a tagged texture in another register than the albedo's, or weight 0, leaves every pixel the albedo; weight 0.5 leaves 69% of the blade pixels |
| Shell grass: `t_remix_grass` on `nxremix-grass` (Metal validation on) | Passes, 10 checks, on a 640x480 target: `mode` 0 leaves every pixel the albedo; a ground seen 26 degrees from above gets blades over most of it, standing up to 12 rows above its far edge and never past the last shell's 24; none below its near edge; a flipped viewport gives the same picture upside down; a surface seen face on, a ceiling and a side wall get none; 4 and 32 layers reach as far as 10 |
| Shell grass: the module in a game shader | `nvn_remix_grass.metal` and the three-line edit, put by hand into one of the recipe's parallax-edited Three Houses G-buffer shaders (`00d7aca292898f19`, both entry points), compile with the chain's `metal` flags. Not built into libraries, not loaded |

If the hooks are adopted, the mechanism belongs in [reference/rendering.md](reference/rendering.md) as an entry and the switches in [04-graphics.md](agents/04-graphics.md)'s table; this page is the proposal, not the reference.
