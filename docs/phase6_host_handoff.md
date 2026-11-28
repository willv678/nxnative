# Phase 6 host handoff (branch `worktree-nxremix-p6-host`)

For the lead of the remix track. Everything here was built and tested offline; no game was launched. The full description is [nxremix_hooks_proposal.md](nxremix_hooks_proposal.md); this page is what is needed to plug the host in.

## The host

```
make -C dm/host GAME=010055D009F78000 dmhost
/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-p6-host/dm/host/gen/010055D009F78000/dmhost
```

Built from this branch's head, on top of `nxremix-gbuf` (`5ec33c0e`), with the same chain pin for the installed Fire Emblem: Three Houses app (`ac039319bdb1`). It is a drop-in for the `nxremix-gbuf` host: with none of the new switches set, the only change a run sees is the input fix below.

```
~/dev/nx-remix/tools/nxr.py start --host /Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-p6-host/dm/host/gen/010055D009F78000/dmhost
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
| **5** | `texture2d<float> nxr_half_ao [[texture(5)]]` | **The half-size occlusion: `RG16Float`, `ceil(W/2) x ceil(H/2)`. R: visibility (1 open, 0 closed), blurred. G: the texel's depth key (the raw depth of depth texel (2i, 2j) for a reversed depth buffer)** | 1x1 `RG16Float` (1, 0) | `DM_HALF_RES_AO=1` |

Fragment buffer 27 (`nxr_grass_params`) is unchanged. No sampler slot is reserved. `get_width() > 1` tells a real texture from a stand-in in every slot. A shader that declares `[[texture(5)]]` must run only on a host started with `DM_HALF_RES_AO=1`: the argument table has six texture slots only then.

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
- Not executed anywhere yet: the host's own encoding of the dispatches (Metal 4 compute encoder, argument table) and the pass rules. The test runs the same kernels with the same constants through the plain Metal API.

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

Not explained, and not verified live: why one 0.08 s tap moved three rows (that takes a hold of 17 updates in the game's counters). If `Down~p1` still moves more than one row, the cause is in the menu, not in how long the press is held; please record the log lines of two presses and the shots.

One more thing read from the code and worth a look in a run: the game's limiter wants 16.683 ms per update, and `DM_DETCLOCK=16666667` moves the clock 16.667 ms per present, so the game would run one update per two presents, at half speed. Two `frame` lines a few seconds apart give polls per frame. If it is 0.5, `DM_DETCLOCK=16683400` should give 1.

## Tests

```
make -C dm/gfx/tests GAME=010055D009F78000 check_t_remix_halfres_ao check_t_remix_ktx2 check_t_remix_ktx2_mtl check_t_remix_grass
make -C dm/host/tests GAME=010055D009F78000
python3 dm/tools/tests/test_docs.py
```

| Check | Result |
|---|---|
| `dmhost` for `010055D009F78000` | Builds and links, `--check-tables` passes |
| Compiler warnings | None in the files and lines of this branch or the `nxremix` branches under it. The full build prints 60, all in upstream code (`nvn_mtl.m` 45, `nvn_geometry.inc` 9, `nvn_tess.inc` 3, `nvn_feedback.inc` 2, `hle_sdk16.c` 1), as before |
| `t_remix_halfres_ao`, Metal validation on | 51 checks pass |
| `t_remix_ktx2`, `t_remix_ktx2_mtl`, `t_remix_grass` | 3,831, 682 and 18 checks pass |
| `dm/host/tests` (`make run`) | All pass; `t_hid` 677 checks (602 before), also under the thread sanitizer |
| `test_docs`, `test_env_switches`, `test_gfx_tests_makefile`, `test_lint_c`, `test_architecture`, `test_dmsh_abi`, `test_host_msl`, `test_player_env`, `test_nsp_env_checks` | Pass |
| `test_nsp_chain` | 4 header tests fail, as on `nxremix-gbuf`: the chain pin |
| A run of the game; `scripts/regress.py check --games` | Not done: this track launches nothing |

## Before any of this goes upstream

Reviewed: the diff from `6c3f27a1` (the upstream commit the `nxremix` branches start from; the local `main` branch is 129 commits older) to this branch's head, 29 files.

- **Drop the chain pin** (`dm/gfx/nvn/dmsh_chain.h`, `dmsh_abi.h`): it is for the installed app only, and it is what fails `test_nsp_chain` and `t_rop_round`.
- **Run `scripts/regress.py check --games`.** The input change is the one piece that is not behind a switch: every game's `GetNpadState` goes through it. With one reading place per update it reads as before (the existing 602 `t_hid` checks are unchanged); games that read from several call sites per update now see a latched tap at each of them.
- The hooks have been run in a game only up to `DM_EXPOSE_SCENE_GBUF`; `DM_HALF_RES_AO` and `~p<n>` have not.
- iOS is not built for any of it.
- As the proposal says: if the hooks are adopted, the mechanism belongs in `docs/reference/rendering.md` and the switches in `04-graphics.md`'s table; this page and the proposal would then go.
