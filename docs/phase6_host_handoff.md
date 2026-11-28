# Phase 6 host handoff (branch `worktree-nxremix-p6-host`)

For the lead of the remix track. Everything here was built and tested offline; no game was launched. The full description is [nxremix_hooks_proposal.md](nxremix_hooks_proposal.md); this page is what is needed to plug the host in.

## The host

```
make -C dm/host GAME=010055D009F78000 CHAIN_PIN=ac039319bdb1:2 dmhost
/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-p6-host/dm/host/gen/010055D009F78000/dmhost-ac039319bdb1
```

**The path has a new last part.** The chain pin for the installed Fire Emblem: Three Houses app (`ac039319bdb1`, with that chain's 2-bit rounding word) used to be written into `dmsh_chain.h` and `dmsh_abi.h` by hand on the `nxremix` branches; it is a build option now (`CHAIN_PIN`, `dm/gfx/nvn/dmsh_pin.h`), so the committed tree has upstream's chain and its tests pass. The pinned host is built and is at the path above. `make -C dm/host GAME=010055D009F78000 dmhost` without `CHAIN_PIN` builds `gen/010055D009F78000/dmhost`, the tree's own chain (`3ed4ea8baaaa`), which does **not** load the installed app's libraries (it says so in one red line): do not point the runner at that one.

Built from this branch's head, on top of `nxremix-gbuf` (`5ec33c0e`). It is a drop-in for the `nxremix-gbuf` host: with none of the new switches set, the only change a run sees is the input fix below.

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
| **5** | `texture2d<float> nxr_half_ao [[texture(5)]]` | **The half-size occlusion: `RG16Float`, `ceil(W/2) x ceil(H/2)`. R: visibility (1 open, 0 closed), blurred. G: the texel's depth key (the raw depth of depth texel (2i, 2j) for a reversed depth buffer)** | 1x1 `RG16Float` (1, 0) | `DM_HALF_RES_AO=1` |

Fragment buffer 26 is the camera block with `DM_CAMERA_BLOCK=1` (section 3). Fragment buffer 27 (`nxr_grass_params`) is unchanged. No sampler slot is reserved. `get_width() > 1` tells a real texture from a stand-in in every slot. A shader that declares `[[texture(5)]]` must run only on a host started with `DM_HALF_RES_AO=1`: the argument table has six texture slots only then.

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

## Tests

```
make -C dm/gfx/tests GAME=010055D009F78000 check_t_remix_halfres_ao check_t_remix_ao_host check_t_remix_ktx2 check_t_remix_ktx2_mtl check_t_remix_grass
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
| `t_remix_ktx2`, `t_remix_ktx2_mtl`, `t_remix_grass` | 3,831, 682 and 18 checks pass |
| `dm/host/tests` (`make run`) | All pass; `t_hid` 682 checks (602 before), also under the thread sanitizer |
| `test_docs`, `test_env_switches`, `test_gfx_tests_makefile`, `test_lint_c`, `test_architecture`, `test_dmsh_abi`, `test_host_msl`, `test_player_env`, `test_nsp_env_checks` | Pass |
| `test_nsp_chain`, `t_rop_round` | Pass (they failed on the branches below this one: the hand-written pin) |
| All of `dm/tools/tests`, each file on its own as CI runs them (174 files, with `capstone`, `lz4` and `zstandard` in a scratch environment: the system Python has none) | 172 pass. The other two did not run for want of their setup, and touch nothing here: `test_make_shared_fonts` needs `fontTools`, `test_uepak_v8` needs `DM_GAME` set. `test_residency_naming` failed on the upstream base too (a start-up probe's command buffer, PR #3348); fixed here in one line |
| A run of the game; `scripts/regress.py check --games` | Not done: this track launches nothing |

## Before any of this goes upstream

Reviewed: the diff from `6c3f27a1` (the upstream commit the `nxremix` branches start from; the local `main` branch is 129 commits older) to this branch's head.

- The chain pin is out of the tree's headers (a build option now). Whether `CHAIN_PIN` itself belongs upstream is a question for the PR: it is small, off by default, and only useful to someone running a checkout against an older install.
- **Run `scripts/regress.py check --games`.** The input change is the one piece that is not behind a switch: every game's `GetNpadState` goes through it. With one reading place per update it reads as before (the existing 602 `t_hid` checks are unchanged); games that read from several call sites per update now see a latched tap at each of them.
- The hooks have been run in a game only up to `DM_EXPOSE_SCENE_GBUF`; `DM_HALF_RES_AO` and `~p<n>` have not.
- iOS is not built for any of it.
- As the proposal says: if the hooks are adopted, the mechanism belongs in `docs/reference/rendering.md` and the switches in `04-graphics.md`'s table; this page and the proposal would then go.
