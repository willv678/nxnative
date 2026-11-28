# Phase 6 host handoff (branch `worktree-nxremix-p6-host`)

For the lead of the remix track. Everything here was built and tested offline; no game was launched. The full description is [nxremix_hooks_proposal.md](nxremix_hooks_proposal.md); this page is what is needed to plug the host in.

## The host

```
make -C dm/host GAME=010055D009F78000 CHAIN_PIN=ac039319bdb1:2 dmhost
/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-p6-host/dm/host/gen/010055D009F78000/dmhost-ac039319bdb1
```

**The path has a new last part.** The chain pin for the installed Fire Emblem: Three Houses app (`ac039319bdb1`, with that chain's 2-bit rounding word) used to be written into `dmsh_chain.h` and `dmsh_abi.h` by hand on the `nxremix` branches; it is a build option now (`CHAIN_PIN`, `dm/gfx/nvn/dmsh_pin.h`), so the committed tree has upstream's chain and its tests pass. The pinned host is built and is at the path above. `make -C dm/host GAME=010055D009F78000 dmhost` without `CHAIN_PIN` builds `gen/010055D009F78000/dmhost`, the tree's own chain (`3ed4ea8baaaa`), which does **not** load the installed app's libraries (it says so in one red line): do not point the runner at that one.

Built from this branch's head, on top of `nxremix-gbuf` (`5ec33c0e`). It is a drop-in for the `nxremix-gbuf` host: with none of the new switches set, the only change a run sees is the input fix below. Sections 4 and 5 (Phase 7) are the newest: the half-size bounce in slot 7 and fewer grass shells far away, both opt-in and both rebuilt into the two hosts above.

```
~/dev/nx-remix/tools/nxr.py start --host /Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-p6-host/dm/host/gen/010055D009F78000/dmhost-ac039319bdb1
```

## 1. Half-resolution ambient occlusion

Add to the run's environment (it needs `DM_EXPOSE_SCENE_DEPTH=1`, which the Phase 5 runs already set):

```
DM_HALF_RES_AO=1
DM_HALF_RES_AO_FS=<key of the composite fragment shader the recipe edits>
```

### Slot contract

| Fragment texture index | Declaration on the entry point | Holds | Stand-in | Needs |
|---|---|---|---|---|
| 1 | `depth2d<float> nxr_scene_depth [[texture(1)]]` | The scene depth, or its copy in a pass that attaches it | 1x1 `Depth32Float`, 1.0 | `DM_EXPOSE_SCENE_DEPTH=1` |
| 2 | `texture2d<float> nxr_normal [[texture(2)]]` | The draw's override normal map | 1x1 RGBA8 (128, 128, 255, 0) | any hook switch |
| 3 | `texture2d<float> nxr_rough [[texture(3)]]` | The draw's override roughness map | 1x1 RGBA8 (255, 255, 255, 0) | any hook switch |
| 4 | `texture2d<float> nxr_scene_gbuf [[texture(4)]]` | Colour attachment `<n>` of the scene depth's pass | 1x1 RGBA8, 0 | `DM_EXPOSE_SCENE_GBUF=<n>`; with `DM_HALF_RES_AO` alone the slot holds the stand-in |
| 6 | `texture2d<float> nxr_half_prev [[texture(6)]]` | Last frame's accumulated occlusion: `RGBA16Float`, R visibility, G last frame's depth key at the half size, B frames accumulated | 1x1 `RGBA16Float` (1, 0, 0, 0) | `DM_HALF_RES_TEMPORAL=1`; slot 5 is then `RGBA16Float` too, B the frames accumulated |
| 7 | `texture2d<float> nxr_half_gi [[texture(7)]]` | The half-size bounce (section 4): `RGBA16Float`, RGB the gathered radiance, A the frames accumulated | 1x1 `RGBA16Float` (0, 0, 0, 0) | `DM_HALF_RES_SSGI=1`; slot 6 then exists too and holds its stand-in unless `DM_HALF_RES_TEMPORAL=1` |
| **5** | `texture2d<float> nxr_half_ao [[texture(5)]]` | **The half-size occlusion: `RG16Float`, `ceil(W/2) x ceil(H/2)`. R: visibility (1 open, 0 closed), blurred. G: the texel's depth key (the raw depth of depth texel (2i, 2j) for a reversed depth buffer)** | 1x1 `RG16Float` (1, 0) | `DM_HALF_RES_AO=1` |

Fragment buffer 26 is the camera block with `DM_CAMERA_BLOCK=1` (section 3). Fragment buffer 27 (`nxr_grass_params`) is unchanged. No sampler slot is reserved. `get_width() > 1` tells a real texture from a stand-in in every slot. A shader that declares `[[texture(5)]]` must run only on a host started with `DM_HALF_RES_AO=1`: the argument table has six texture slots only then (eight with `DM_HALF_RES_SSGI=1`, which a shader that declares `[[texture(7)]]` needs).

### The edit to the composite

Take in `dm/gfx/nvn/nvn_remix_ao.metal` (in this repository; copy it into the recipe's `core/shaders` as the other modules) and replace the `nxr_gtao_once` call:

```
float vis = nxr_half_ao_has(nxr_half_ao) ? nxr_half_ao_read(nxr_half_ao, nxr_scene_depth, gl_FragCoord.xy) : 1.0;
hdr = nxr_gtao_shade(hdr, vis);
```

`gl_FragCoord` is the `[[position]]` input; the composite is as large as the scene depth, so its pixel is the depth's texel. The read is 9 texel fetches with no march, so it does not need the quad sharing or the top-level placement `NXR_GTAO_QUAD` needs. The occlusion is the same integral as `gtao.metal` at `NXR_GTAO_QUAD 0` with the same defaults (radius 0.06, falloff 0.6, power 1.4, 2 slices of 4 steps, tan(fov/2) 0.4142); change them with `DM_HALF_RES_AO_TUNE=fov=...,radius=...` ([the table](nxremix_hooks_proposal.md#settings-dm_half_res_ao_tune)), not in the shader. Strength and bright protection stay in `nxr_gtao_shade`.

Contact shadows and SSR stay in the recipe's shader: the host has neither the sun's direction nor the G-buffer's encoding.

### What to expect, and what to check first

- Measured in the test on this M2 Pro at 3840x2160, on a synthetic depth: the occlusion at full size 5.1 ms; at half size 1.6 ms for the host's four dispatches plus 0.4 ms for the full-size read (2.6 times faster on an idle GPU, 2.0 times with another process drawing). About 3 ms back per frame if the composite's own occlusion was the 5 ms Phase 5 measured. Not measured in the game.
- **Set `DM_HALF_RES_AO_FS`.** Without it the host computes the occlusion before every pass that could read it and again after each pass that writes depth, which may be several times a frame in this game (not measured). The log's `DM_HALF_RES_AO: run #10` and `run #100` lines carry frame numbers: with the key set they should be 9 and 90 frames apart from run #1.
- First run with stock shaders and the switch on: the picture must not change. A red line `DM_HALF_RES_AO: cannot create the kernels` would mean the host's shader library lacks them (a stale build).
- Executed offline, in `t_remix_ao_host`: the host itself (`nvn_mtl.m`, the switch on) on synthetic frames, under Metal validation: the pass hook, the four dispatches in the Metal 4 copy encoder, the targets, the slot 5 binding, the result read back. Not executed anywhere: a pass with draws, so the reopened pass after a `DM_HALF_RES_AO_FS` split and a shader reading slot 5 inside the host. That is the first thing a run shows.

## 2. The Save List and `DM_CTL`

What was found, by reading the game's code ([the game note](../dm/games/010055D009F78000/README.md#services)):

- The game reads the controller in each update of its main thread, from two places; its buttons come from the second. The host gave a short press (one that began and ended between two updates) to the first place only. Fixed for every kind of press; no switch.
- The game's menus count updates, not presented frames or seconds: a trigger on the press, repeats from the 12th update of a hold and then every 5th.

Use the new line in menus:

```
Down~p1
Down~p1
A~p1
```

`<keys>~p<n>` holds the press for exactly n updates of the game (n rounds of its input reads), lets go, and returns when the game has read it let go. Each `Down~p1` is one trigger and no repeat, whatever the frame rate, `DM_DETCLOCK` or a stall does. Keep n under 12. The log line `DM_CTL: press 0x8000 read in 1 polls (...)` confirms each one; `frame` now also logs the polls so far.

Why one 0.08 s tap moved three rows there, and not on the fast-travel map: `DM_DETCLOCK`. The guest clock stands still between two presents, and the game's limiter lets an update through at once when no time has passed, so the main thread runs updates back to back through every other present's interval. A 3D scene's update fills the interval (about one update); the Save List's does not (tens). 0.08 s is then a hold of 17 updates or more: a trigger and two repeats. This is read from the game's limiter and the host's clock; the run evidence is in the Phase 5 logs (main thread 400 to 620 ms of CPU a second with `DM_DETCLOCK` from the title on, about 100 in the two runs without it), and `t_hid`'s `t_detclock_model` has both as a model: three moves or more on a light menu, one in a 3D scene. `~p<n>` is exact under it: one poll is one update however fast they come.

To measure it: `frame` twice, a few seconds apart, on the Save List and in a 3D scene; polls per frame is the game's updates per present. Game speed in menus under `DM_DETCLOCK` follows from the same thing (menu animations run fast), which does not matter to a capture but does to anything timed in frames there.

Not explained: frame-counted presses that "did nothing". If `Down~p1` still misbehaves, please keep the log lines of two presses and the shots.

## 3. The camera block and the half-size history (Phase 6.5)

Hooks H1 and H2 of the FX Lab's `docs/temporal_pipeline_spec.md`, on top of the half-size pass. Add to the run's environment:

```
DM_CAMERA_BLOCK=1
DM_CAMERA_BLOCK_TABLE=/Users/willvarner/dev/nx-remix-fx-lab/recipes/fire-emblem-three-houses/camera_uniforms.tsv
DM_HALF_RES_TEMPORAL=1
```

(`DM_CAMERA_BLOCK_TABLE` may be left out when the file is `camera_uniforms.tsv` in `DM_TEX_OVERRIDE_DIR`.)

### Buffer contract

| Fragment buffer index | Declaration | Holds | Before the capture, and in a frame with none | Needs |
|---|---|---|---|---|
| **26** | `constant nxr_camera& nxr_cam [[buffer(26)]]` | **The 160-byte block of `core/shaders/nxr_camera.metal`: `reproj` at 0 (this frame's ndc to last frame's clip, multiplied out in double), `wv[3]` at 64, `eye` at 112, `jitter` at 128 (0), `flags` at 144 (x a camera this frame, y `reproj` usable, z the camera did not move, w blocks made so far)** | 160 zero bytes | `DM_CAMERA_BLOCK=1` and its table |
| 27 | `constant nxr_grass_params& nxr_grass_c [[buffer(27)]]` | The grass block | `mode` 0 | any hook switch |

The block is this frame's from the first G-buffer draw on (the first draw of a vertex shader the table names), in every pass after it: the deferred lighting, the composite, the UI. `ssgi.apply(..., camera_buffer=26)` and `nxr_tr_prev` read it as they are.

Three differences from the spec's proposal, all in names or in where a value comes from:

- The switch is `DM_CAMERA_BLOCK=1` with `DM_CAMERA_BLOCK_TABLE=<file>`, not `DM_NXR_CAMERA=<file>`.
- `mP2W` and `vEye` are not captured for the block. The lighting shaders that have them draw after the half-size pass has run, so the block is made from `mW2P` alone at the G-buffer draw, as the spec's section 3 has it: the inverse in double on the host, the eye and view rows read off the matrix. Add `mP2W` and `vEye` rows of the two lighting shaders to the table and the host checks itself against the game in the log each run (`DM_CAMERA_BLOCK check ...`): on the two dumped frames the derived eye is 0.004 cm from the game's and `mW2P * mP2W` within 7e-5 of the identity.
- `flags.w` counts blocks made, not presented frames.

### The history

With `DM_HALF_RES_TEMPORAL=1` the host's occlusion is accumulated over up to 16 frames by a fifth dispatch that uses the block's `reproj`, a depth test against last frame's half-size depth and a 3x3 variance clip. Nothing changes in the composite's read: slot 5 still has the visibility in R and the key in G (`nxr_half_ao_read` as before), now accumulated, with the frames accumulated in B. Slot 6 is last frame's accumulated result with last frame's half-size depth key in G, for a signal the composite wants to accumulate itself with `temporal_reproject.metal`.

What it is not: the spec's general kernel hook (a kernel of the recipe's own with the G-buffer normal and the lit scene bound). The history is the host's own occlusion's; SSR and the bounce still have no host pass. Last frame's full-size depth is not kept: slot 6's G is the half-size one.

### What to check first

- The log's `DM_CAMERA_BLOCK: block #1 (frame F, pass P, vertex shader K): eye x y z, history ...` line: the eye should be where the camera is, in centimetres. `block #2` should say `usable`.
- With the two check rows in the table: the two `DM_CAMERA_BLOCK check` lines. Anything but a few thousandths of a unit and 1e-4 means a wrong offset.
- A cut that is not caught shows as one frame of smeared occlusion after a scene change: `DM_CAMERA_BLOCK_CUT=<units>,<degrees>` tightens the rule (300, 25 now, the spec's guess).
- Battle maps and cutscenes may use other shaders or offsets (the spec's open question 4): the log's block lines stop there if they do, and buffer 26 holds zeros (`flags.x` 0), which every reader has to handle anyway.

## 4. The half-size bounce (Phase 7)

The FX Lab's `ssgi_bounce` gather, moved into the host's half-size pass with the history it was waiting for. Add to the run's environment, on top of sections 1 and 3 (`DM_HALF_RES_TEMPORAL` is not needed for it):

```
DM_HALF_RES_SSGI=1
DM_HALF_RES_SSGI_TUNE=zoff=0.0001667
DM_HALF_RES_AO_TUNE=fov=0.36397
DM_EXPOSE_SCENE_GBUF=1
```

`zoff` is the offset of this game's depth (`d = 25.004 / (raw + 0.0001667)`), which keeps the rays' geometry right at distance; `fov` is the exploration camera's `tan` (it also shapes the occlusion's normals: section 1's default is 0.4142). `DM_EXPOSE_SCENE_GBUF=1` gives the rays the G-buffer's normals; without it they are rebuilt from the depth.

### Slot contract

| Fragment texture index | Declaration on the entry point | Holds | Stand-in | Needs |
|---|---|---|---|---|
| **7** | `texture2d<float> nxr_half_gi [[texture(7)]]` | **The half-size bounce: `RGBA16Float`, `ceil(W/2) x ceil(H/2)`, texel (i, j) for depth texel (2i, 2j). RGB: the mean radiance the texel's rays gathered, in the lit scene's own units (times `exposure` of `DM_HALF_RES_SSGI_TUNE`, 1), blurred over 3x3 within depth edges and accumulated over up to 16 frames. A: frames accumulated, 0 on the far plane** | 1x1 `RGBA16Float` (0, 0, 0, 0) | `DM_HALF_RES_SSGI=1`, with `DM_HALF_RES_AO=1` and `DM_CAMERA_BLOCK=1` |

Slots 1 to 6 and buffers 26 and 27 are as above. `get_width() > 1` tells the real texture.

### The edit to the composite

Take in `dm/gfx/nvn/nvn_remix_gi.metal` (copy it into the recipe's `core/shaders`) and replace `ssgi_bounce`'s gather with one tap:

```
// on the entry point
texture2d<float> nxr_half_gi [[texture(7)]]
// in place of nxr_ssgi_gather(...): the receiver's side stays as it is
float3 gathered = nxr_half_gi_read(nxr_half_gi, gl_FragCoord.xy);
hdr += nxr_ssgi_apply(hdr, gathered, nxr_gi_z(nxr_scene_depth.sample(nxr_gi_pt, uv, level(0))), sky);
```

or, with no module of the recipe's at all, `hdr += albedo * nxr_half_gi_read(nxr_half_gi, gl_FragCoord.xy);`. `gl_FragCoord` is the `[[position]]` input; the read is one bilinear tap. `albedo * RGB` is what a Lambert surface of that albedo reflects of what was gathered, per channel never more than `albedo` times the brightest radiance a ray found, so `NXR_SSGI_STRENGTH <= 1` keeps its meaning. The quad sharing and its top-level placement are not needed any more.

One difference from the composite version: the host reads the lit scene's own values, not `smplScene * exposure` (it does not know the adapted exposure). The source thresholds (`src` 0.30 to `srcfull` 0.75) are therefore in the scene texture's units times the constant `exposure`; if the composite multiplies by an exposure far from 1, set `exposure` to a typical value of it, and multiply the gathered value by `adapted / exposure` in the shader if the bounce should follow the adaptation.

### What to expect, and what to check first

- Measured in the test on this M2 Pro, idle (the occlusion's four dispatches at their known 1.6 ms beside it), on synthetic frames: **1.26 to 1.33 ms at 3840x2160** for the two dispatches (rays 0.59 to 0.67 ms, blur and history 0.48 ms) and the composite's full-size read (0.17 to 0.19 ms); 0.80 to 0.86 ms at 3200x1800; 0.49 to 0.52 ms at 2560x1440. The same rays for every pixel at full size, which is what the composite pays today: 4.5 to 4.9 ms at 3840x2160. Not measured in the game.
- **Keep `DM_HALF_RES_AO_FS` set** to the composite's fragment shader. The bounce then runs once a frame, right before the composite, when the lit scene is complete. Without it, it runs before every pass that may read it, again whenever the lit scene was drawn into.
- **The first log line to read:** `DM_HALF_RES_SSGI: the lit scene is 3840x2160 Metal format 115 mtl=... (frame F, taken before pass P); normals from the G-buffer target`. The host does not know which texture is `smplScene`: it takes the frame's latest float colour target of the scene depth's size that is not a G-buffer. Check the pass number against a `DM_NVN_PASSDUMP`. If it names another texture, or no line appears (slot 7 then keeps its stand-in), that rule is what has to change: say what the frame's passes are.
- `DM_HALF_RES_SSGI: run #10` and `run #100` should be 9 and 90 frames after `run #1`.
- With stock shaders and the switch on, the picture must not change.
- Expect, in a debug view of slot 7 alone: a warm band at the foot of shaded walls beside sunlit ground, nothing on the ground itself. All of the frame glowing: raise `src`. Nothing: lower `src` or raise `exposure`. Grain or trails: `checker=0` (rays for every texel: twice the rays' time, so about 0.6 ms more at 4K by the figures above; not timed on its own), then `floor` and `gamma` ([the settings](nxremix_hooks_proposal.md#settings-dm_half_res_ssgi_tune)).
- Executed offline: the kernels' arithmetic (`t_remix_halfres_ssgi`, 63 checks), and the host's side on synthetic frames with draws (`t_remix_ao_host ssgi`, 24 checks: which texture is taken, when it runs, the targets, slot 7 read by a draw). Not executed anywhere: the pick of the lit scene in a real frame, and a real composite reading slot 7.

## 5. Fewer grass shells far away (Phase 7)

Foliage V2 discards every shell fragment past 25 m and shortens its blades from 12 m; the host still drew all the shells. Add to the run's environment:

```
DM_SHELL_GRASS_CULL=1
```

and to the set's `grass.tsv` (`game.json`'s `grass.params`), in centimetres:

```
lod  1200 2500 0.55 0.60
```

which is Foliage V2's own rule (`NXR_FOL_LOD_NEAR` 12, `NXR_FOL_LOD_FAR` 25, `tall *= 0.40 + 0.60 * near_k`, the `+ 0.15` of its shell test): if those defines change, the row changes with them (`<near> <far> <0.40 + 0.15> <0.60>`). For Phase 3's `shell_grass.metal`, which has no distance fade, leave the switch off.

It also needs three kinds of row in `camera_uniforms.tsv`, for the vertex shaders of the grass draws, which `camera_layout.py`'s reflection already has:

```
<vs key>  vs  <location of ktglPosition0>  0             aPos     # only for a shader with ONE mL2W (the 25 with it at byte 128)
<vs key>  vs  0                            <its offset>  mL2W
<vs key>  vs  <location of ktglPosition0>  0             aPosW    # instead of both, for a shader whose positions are in world space
```

Do **not** write an `aPos` row for the 21 shaders whose `mL2W` is an array picked by `ktglBlendindices0`: the host would take the first matrix for all of the mesh. With no row a draw keeps every shell. Whether the 21 shaders with no `mL2W` at all hold world positions is for one of the constant-buffer dumps to say.

What the host does with them: before a grass draw's shells, it takes the box around the vertices the draw reads (once per mesh), the least clip w of that box under `mW2P * mL2W` (the nearest view depth any fragment of the draw can have), and draws only the shells Foliage V2 would not discard everywhere at that depth: all of them under 12 m, fewer up to 25 m, none past it. `t_remix_grass` shows the picture is the same byte for byte under such a shader.

What to check first:

- The start line `DM_SHELL_GRASS_CULL: a grass draw whose nearest view depth is 2500 world units or more gets no shells, ... measured for the N vertex shaders with an aPos row ...`.
- `DM_SHELL_GRASS_CULL: a grass draw is not measured and keeps every shell: <why>` lines: each reason once. "no aPos or aPosW row" names the vertex shader key to add.
- `DM_SHELL_GRASS_CULL: draw #N with fewer shells (...): nearest view depth 1985.2, 9 of 10 shells drawn; S shells not drawn in this run, M draws measured`: the depth should be plausible in centimetres for that lawn.
- **No lawn near the camera may lose blades.** If one does, a table row is wrong (a palette shader given an `aPos` row, a wrong location): the box is then somewhere else.
- It only pays where the grass is in several draws: a lawn that is one mesh from the camera's feet to the horizon has its nearest point at the feet. `DM_NVN_GPUPROF=every:300` with and without the switch gives the gain.
- Executed offline: the rule, the box and the pictures (`t_remix_grass`, 35 checks), and the host's own shell loop on draws with vertex streams (`t_remix_ao_host grass`, 15 checks: 10 shells at 6 m, 9 at 20 m, 7 at 23 m, none at 26 m). Not executed anywhere: a game's vertex data and matrices.

## Tests

```
make -C dm/gfx/tests GAME=010055D009F78000 check_t_remix_halfres_ao check_t_remix_halfres_ssgi check_t_remix_ao_host check_t_remix_ktx2 check_t_remix_ktx2_mtl check_t_remix_grass
make -C dm/host/tests GAME=010055D009F78000
python3 dm/tools/tests/test_docs.py
```

| Check | Result |
|---|---|
| `dmhost` for `010055D009F78000`, with `CHAIN_PIN=ac039319bdb1:2` and without | Both build and link, `--check-tables` passes; the pinned one holds `ac039319bdb1` and not the tree's chain |
| Compiler warnings | None: a full rebuild prints no warning. The 60 it printed before, all in code these branches did not write, are fixed by declarations alone (`nvn_mtl.m`, `nvn_geometry.inc`, `nvn_wline.inc`, `nvn_remix.inc`'s `nxr_grass_bind`, `hle_sdk16.c`) |
| `t_remix_halfres_ao`, Metal validation on | 85 checks pass: the 51 of the occlusion, and the camera block's arithmetic (reprojection within 0.0004 pixel at 3840x2160 of the game's own matrices, 0.086 of the exact camera; 0.46 in single precision) and the history kernel under a drifting camera |
| `t_remix_ao_host`, Metal validation on: the host's own pass hook and dispatches on synthetic frames | 17 checks pass |
| `t_remix_ao_host temporal`, Metal validation on: the host with the camera block and the history on, eleven frames with draws (capture from a draw's uniform block, buffer 26 byte for byte, a shader reading it, the targets written in turn, a still camera, a cut, another size, no camera) | 20 checks pass |
| `t_remix_halfres_ssgi`, Metal validation on (Phase 7) | 63 checks pass: energy (no texel over the brightest radiance in the scene, half the light half the bounce, no source no bounce), no NaN or infinity from inputs that hold them, the history under a drifting camera (0.053 mean error after 16 frames against 0.309 for one frame's rays), five sizes one after the other, and the times of section 4 |
| `t_remix_ao_host ssgi`, Metal validation on: the host with `DM_HALF_RES_SSGI`, twelve frames with draws | 24 checks pass |
| `t_remix_ao_host grass`, Metal validation on: the host with `DM_SHELL_GRASS_CULL`, draws with vertex streams through `draw_` | 15 checks pass: 10, 9, 7 and 0 shells at 6, 20, 23 and 26 m; all 10 for what cannot be measured and with the switch off |
| `t_remix_ktx2`, `t_remix_ktx2_mtl`, `t_remix_grass` | 3,831, 682 and 35 checks pass (`t_remix_grass`: 18 before, 17 for the shell rule, the vertex box and the byte-for-byte pictures) |
| `dm/host/tests` (`make run`) | All pass; `t_hid` 682 checks (602 before), also under the thread sanitizer |
| `test_docs`, `test_env_switches`, `test_gfx_tests_makefile`, `test_lint_c`, `test_architecture`, `test_dmsh_abi`, `test_host_msl`, `test_player_env`, `test_nsp_env_checks` | Pass |
| `test_nsp_chain`, `t_rop_round` | Pass (they failed on the branches below this one: the hand-written pin) |
| All of `dm/tools/tests`, each file on its own as CI runs them (174 files, with `capstone`, `lz4` and `zstandard` in a scratch environment: the system Python has none) | 172 pass. The other two did not run for want of their setup, and touch nothing here: `test_make_shared_fonts` needs `fontTools`, `test_uepak_v8` needs `DM_GAME` set. `test_residency_naming` failed on the upstream base too (a start-up probe's command buffer, PR #3348); fixed here in one line |
| All of `dm/gfx/tests` (`make -k run`: 236 tests and its 4 Python checks) at this branch's head (Phase 7) | All pass (exit 0). Seven did not on `e88ab50c`, the commit below the Phase 7 ones, for reasons outside the Phase 7 code, and their tests are corrected in commits of their own: `t_rt_recycle`, `t_pool_chunks` and `t_logic` checked what the host or the chain had since changed on purpose (PR #1696, the copy-on-write pool tables, PR #2397); `t_pkg_evict` did not wait for the feedback queue and failed in half its runs; `t_nvn_accel` and `t_nvn_accel_sbt` need hardware ray tracing, which an M2 Pro has not, and now say so and skip; `t_gl_imports` met a system whose Metal ignores a sampler's `lodBias` (macOS 27.3 on this GPU, shown with a plain Metal program) and now checks the picture only where Metal applies one. Open from those: the host has no check for Metal 4 ray tracing either, and `GL_TEXTURE_LOD_BIAS` has no effect in a game on such a system |
| All of `dm/tools/tests` at this branch's head, each file on its own (174 files) | All pass, run again at the head after the test commits, as was `dm/host/tests` (exit 0, `t_hid` 682 checks): 116 with the system Python, the other 58 in a scratch environment with `lz4`, `capstone`, `zstandard` and `fontTools` (`test_uepak_v8` with `DM_GAME` set) |
| The times in `t_remix_halfres_ssgi` | Judged only on samples in which `DM_HALF_RES_AO`'s four dispatches, measured on both sides of the judged passes, read their idle time for the size (under 1.75 ms at 3840x2160); printed as not judged otherwise. In the run of all of `dm/gfx/tests` above every scene was judged: 1.22 ms (corner) and 1.32 ms (worst case) at 3840x2160 with the composite's read, medians of 11, the fastest 1.18 and 1.30; 0.80 and 0.86 ms at 3200x1800; 0.48 and 0.51 ms at 2560x1440; 0.27 of the same rays for every pixel at full size at each size. Over 60 more runs of its `time` mode, with other sessions drawing on this GPU for most of them, no check failed, and the 1.5 ms budget was judged in 11 and read 1.18 to 1.32 ms in each |
| `scripts/regress.py`, what of it launches nothing (Phase 7) | `chain --baseline e88ab50c --candidate worktree` (static) on the two games this Mac has builds of, Fire Emblem: Three Houses and Xenoblade Chronicles: PASS for both, 1,372 and 16,971 shaders built by both revisions, none newly failing, no MSL changed, no interface problem (the Phase 7 commits change no chain file). `impact e88ab50c..HEAD`: of the profiles with a usage manifest, Breath of the Wild, Tears of the Kingdom and Pokémon Scarlet use NVN entry points the change reaches through `nvn_mtl.m`, and Hades through a broad rule; none of them is on this Mac |
| A run of a game; the runtime half of `scripts/regress.py check --games` | Not done: this track launches nothing, and neither local game has a smoke route (`dm/games/<id>/smoke.tsv`), so `check` has no run it could make here. Owed on a Mac with the four games above before any of this goes upstream |

## Before any of this goes upstream

Reviewed: the diff from `6c3f27a1` (the upstream commit the `nxremix` branches start from; the local `main` branch is 129 commits older) to this branch's head.

- The chain pin is out of the tree's headers (a build option now). Whether `CHAIN_PIN` itself belongs upstream is a question for the PR: it is small, off by default, and only useful to someone running a checkout against an older install.
- **Run `scripts/regress.py check --games`.** The input change is the one piece that is not behind a switch: every game's `GetNpadState` goes through it. With one reading place per update it reads as before (the existing 602 `t_hid` checks are unchanged); games that read from several call sites per update now see a latched tap at each of them.
- The hooks have been run in a game only up to `DM_EXPOSE_SCENE_GBUF`; `DM_HALF_RES_AO`, `~p<n>`, `DM_HALF_RES_SSGI` and `DM_SHELL_GRASS_CULL` have not. Two things in the last two are rules about a game's frame that only a run can confirm: which texture is the lit scene, and the vertex layouts the grass cull reads.
- iOS is not built for any of it.
- As the proposal says: if the hooks are adopted, the mechanism belongs in `docs/reference/rendering.md` and the switches in `04-graphics.md`'s table; this page and the proposal would then go.
