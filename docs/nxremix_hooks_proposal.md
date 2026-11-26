# NXRemix hooks in the NVN layer (proposal)

Two opt-in hooks in the NVN-on-Metal layer for shader and texture replacement work that lives outside this repository: the scene depth in a fixed fragment texture slot, and textures dumped and replaced by content hash. Both are off unless their environment switch is set. This branch (`worktree-nxremix-hooks`) holds them as a proposal: they compile, the hash is checked against reference values, and nothing here has been run in a game yet (see [What is and is not checked](#what-is-and-is-not-checked)).

The code is `dm/gfx/nvn/nvn_remix.inc`, included at the end of `nvn_mtl.m`, plus the call sites listed under [Boundaries touched](#boundaries-touched).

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
| `DM_EXPOSE_SCENE_DEPTH=1` | The frame's scene depth texture in fragment texture slot 1 of every game render pass that does not attach it |
| `DM_TEX_DUMP_DIR=<dir>` | Each 2D texture uploaded from the game's storage, once per content hash, as `<dir>/<hash>.png`, with a row in `<dir>/manifest.tsv`. The host makes the folder |
| `DM_TEX_OVERRIDE_DIR=<dir>` | `<dir>/<hash>_albedo.ktx2` drawn in place of the texture with that hash; `<hash>_normal.ktx2` and `<hash>_rough.ktx2` in fragment texture slots 2 and 3 of the draws that bind it |

All three are read once, when the Metal device is made. Setting them later through `DM_CTL`'s `env` does nothing.

## Metal binding slots

The translated shaders read every texture through their argument block (a buffer of resource IDs), so the fragment stage's argument table (`g_ft`) has no texture bound by the game's draws. The hooks use that table's direct texture slots:

| Fragment texture index | Constant | Holds | MSL declaration on the fragment entry point |
|---|---|---|---|
| 0 | none | Nothing, as before | none |
| 1 | `NXR_SLOT_SCENE_DEPTH` | The scene depth, or a 1x1 `Depth32Float` of 1.0 | `depth2d<float> nxr_scene_depth [[texture(1)]]` |
| 2 | `NXR_SLOT_NORMAL` | The normal map of the draw's override, or 1x1 RGBA8 (128, 128, 255, 0) | `texture2d<float> nxr_normal [[texture(2)]]` |
| 3 | `NXR_SLOT_ROUGH` | The roughness map of the draw's override, or 1x1 RGBA8 (255, 255, 255, 0) | `texture2d<float> nxr_rough [[texture(3)]]` |

Rules for a shader that uses them:

- With no hook switch set, the table has one texture slot (index 0), as on `main`. A shader that declares `[[texture(1)]]` to `[[texture(3)]]` must run only on a host started with at least one of the three switches: any one of them makes the table four slots wide and fills all three with stand-ins from the first render pass on.
- No sampler slot is reserved. Declare the sampler in the shader: `constexpr sampler s(filter::linear, mip_filter::linear, address::repeat);`.
- A slot always holds a texture. `get_width() > 1` tells a real one from the stand-in; the two colour stand-ins also have alpha 0.
- Vertex, compute and mesh stages get nothing.
- The depth value is what the game's pass wrote, in Metal's range (0 near, 1 far for a game that keeps NVN's GL depth mode, after the vertex shaders' `z' = z/2 + w/2`; see [04-graphics.md, Depth convention](agents/04-graphics.md#5-depth-convention)). Turning it into view-space distance needs the game's projection constants, which the host does not know.

## Scene depth: which texture, in which passes

Decided as each game render pass opens (`nxr_pass_open`), with the pass before it ended:

1. The frame's scene depth is the depth attachment of the largest pass so far in the frame that has both a colour target and a depth attachment (the latest among equals). A shadow pass has no colour target, so its depth map is never taken, whatever its size. Only level 0 of a single-sampled 2D depth texture (`Depth16Unorm`, `Depth32Float`, `Depth32Float_Stencil8`) that has shader-read usage qualifies.
2. The pass being opened gets that texture in slot 1, unless it attaches the same texture as its own depth or stencil. Then it gets the stand-in: a pass cannot sample the depth it is writing.
3. The choice starts again at each frame. Passes before the frame's first colour-and-depth pass see the stand-in.

The log names each new choice (the first eight): `scene depth: 3840x2160 Metal format 260 mtl=0x… from pass N of frame F`. `DM_NVN_PASSDUMP`'s `P` lines carry the same `mtl=` pointer, so the pass that produced it can be found.

Open:

- A multisampled scene depth is not exposed (it would need `depth2d_ms`). Fire Emblem: Three Houses' depth targets have not been checked for this.
- With `DM_NVN_BARRIER=game` the host orders a pass only after the previous pass's fragment stage. The default (`full`) orders every pass after all earlier work, which is what the hook relies on.
- The hook keeps the chosen texture alive for the frame but does not stop the host's render-target recycling (`DM_NVN_RT_RECYCLE`) from giving its heap to another texture if the game releases the target in the same frame. Not seen, not excluded.

## Texture dump

At each upload of a texture from the game's storage (`tex_mtl_`'s first upload and its re-uploads, on the submit thread):

- **Which textures.** `NVN_TEXTURE_TARGET_2D`, single-sampled, with a float-class Metal format (normalized, float or block-compressed; no integer, depth or stencil formats), outside sparse pools. Arrays, cube maps, 3D textures, buffer textures and textures that read guest memory in place are skipped. A storage uploaded more than 8 times is left alone from then on: the CPU is rewriting it (a movie frame, a streamed atlas).
- **The hash.** XXH64, seed 0, over level 0, layer 0: the bytes deswizzled into rows (`nvn_deswizzle`), in the texture's own format, whole blocks for compressed formats, `ceil(width / block width) x block bytes` per row and `ceil(height / block height)` rows. Written as 16 lowercase hex digits. Mip levels, the NVN format and the size are not part of it.
- **The file.** `<dir>/<hash>.png`: level 0, 8-bit RGBA with straight alpha, drawn by the GPU from the uploaded texture and read back. The values are the stored ones: an sRGB texture is drawn into an sRGB target, so the PNG holds its sRGB-encoded bytes (within one step of rounding), and a linear texture's values go in unchanged. No channel swizzle of any view is applied. BC4 and BC5 come out as red and red-green; float formats are clamped to 0..1. "Linear" in the directive is read as "deswizzled": no gamma conversion is done.
- **When.** The file is written at the first render pass of the next frame, after waiting for the GPU (a stall per frame that has new textures: this is a capture mode). Written as `<hash>.png.part` and renamed, so a reader never sees half a file. A hash whose file exists is not written again, in this run or a later one. Textures uploaded in the last frame before the host exits are not saved.
- **The manifest.** `<dir>/manifest.tsv`, appended: `hash`, `width`, `height`, `levels`, `nvn_format` (hex), `metal_format` (`MTLPixelFormat`, decimal), `srgb` (0 or 1).

## Texture overrides

`DM_TEX_OVERRIDE_DIR` is listed once at start. A file counts when its name is 16 lowercase hex digits followed by `_albedo.ktx2`, `_normal.ktx2` or `_rough.ktx2`.

- **File format.** KTX2, one 2D image with its mip chain (`levelCount` 1 up to the full chain), `supercompressionScheme` 0, `faceCount` 1, no array layers, at most 16384 in each direction. `vkFormat`: RGBA8 (37, 43), BC1 (131 to 134), BC2 (135, 136), BC3 (137, 138), BC4 unorm (139), BC5 unorm (141), BC7 (145, 146), ASTC LDR 4x4 to 12x12 (157 to 184). Anything else is refused with one `[RED] texture override …` line and the game's texture is drawn. Zstandard, Basis and BC6H are not read.
- **Size.** Any. The override need not match the original's size or format. A game shader that reads the texture's size or fetches texels by integer coordinate will see the override's size.
- **Albedo.** At upload the texture's hash is looked up; a match loads the files (once per hash, kept for the run) and ties them to that Metal texture. When a fragment shader's binding resolves to a 2D view of it that starts at level 0, the override's resource ID goes into the argument block instead. The override is read with the game view's channel swizzle and with sRGB decoding when the game's view decodes sRGB, whatever the file's `vkFormat` says (so an albedo may be written as UNORM or SRGB; a format with no sRGB twin, BC4 or BC5, is read as it is).
- **Normal and roughness.** For each draw, the first fragment texture binding (in the shader's binding order) whose texture has a normal map puts it in slot 2; the same for roughness and slot 3. Draws whose textures have none get the stand-ins. They are bound as the file says, with no swizzle. A hash may have a normal or roughness map and no albedo.
- **Not covered.** Vertex-stage texture reads, textures sampled as part of an array or cube, views that start below level 0 (the game's own texture is drawn), textures the game renders into, and the cases the dump skips.

Memory: overrides stay loaded until the host exits. Each is a shared-storage texture in the residency set.

## Boundaries touched

| Boundary | Change | With no switch set |
|---|---|---|
| `nvn_mtl.m`, device start (`g_ft` creation) | The fragment argument table's `maxTextureBindCount` is `nxr_ft_textures()`: 1, or 4 with a hook on | 1, as before |
| `nvn_mtl.m` `tex_mtl_`, first upload and re-upload | `nxr_uploaded()`: hash, dump request, override lookup | One untaken branch on `g_nxr_tex_on` |
| `nvn_mtl.m` `encode_args_full`, fragment texture bindings | `nxr_bind()` replaces the resource ID and notes the maps; the three exits set slots 2 and 3 | One untaken branch on `g_nxr_ovr_on` each |
| `nvn_mtl.m`, game render pass open (after `ms_note`) | `nxr_pass_open()`: stand-ins made once, pending dumps flushed, slot 1 set | One untaken branch on `g_nxr_any` |
| `NvPkg`, `NvShader` | One `uint8_t` upload count; two `uint64_t` map resource IDs | Unused fields |
| `g_red_once` | 179 to 180 (one new red line) | Unused entry |
| `docs/env_switches.tsv` | Three rows | Documentation |

Nothing in the shader translation chain changed (`dmsh_chain.h` is untouched), so no shader library needs rebuilding.

## Build and test path

```
make -C dm/host GAME=010055D009F78000 dmhost
```

in this worktree (`/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks`) writes the host to

```
/Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks/dm/host/gen/010055D009F78000/dmhost
```

Track 1 (the only track that may launch the game) points its runner at it and sets the switches in the run's environment, with the dump and override folders in the game's work folder, never in a repository:

```
DM_EXPOSE_SCENE_DEPTH=1 \
DM_TEX_DUMP_DIR=<scratch>/nxremix/texdump \
DM_TEX_OVERRIDE_DIR=<scratch>/nxremix/texoverride \
~/dev/nx-remix/tools/nxr.py start --host /Users/willvarner/dev/nxnative/.claude/worktrees/nxremix-hooks/dm/host/gen/010055D009F78000/dmhost
```

Suggested first checks, in order:

1. No switch set: a stock run with this host, compared with `main`'s (the picture must be identical; `scripts/regress.py check --games`).
2. `DM_EXPOSE_SCENE_DEPTH=1` alone with stock shaders: the picture must again be identical (nothing reads slot 1), and the log's `scene depth:` line must name the 3D scene's depth target at the internal resolution. Then a pass dump of one 3D frame to confirm which passes follow it.
3. `DM_TEX_DUMP_DIR` alone: PNGs and `manifest.tsv` appear; the picture is unchanged.
4. `DM_TEX_OVERRIDE_DIR` with one hand-made `<hash>_albedo.ktx2` (a flat colour) for a hash from step 3: that texture, and only it, changes on screen.

## What is and is not checked

| Check | Result |
|---|---|
| `make -C dm/host GAME=010055D009F78000 dmhost` | Builds and links; the host's own `--check-tables` step passes. `nvn_mtl.m` compiles with 59 warnings, none of which names `nvn_remix.inc` or a line of the new code (the count on `main` was not taken for comparison) |
| XXH64 | The host's function, compiled alone, gives the published values for the empty input (`ef46db3751d8e999`) and `abc` (`44bc2cf5ad770999`) and matches an independent implementation at 11 lengths from 1 to 1000 bytes |
| `python3 dm/tools/env_switches.py --check`, `dm/tools/tests/test_env_switches.py`, `test_docs.py` | Pass |
| Any run of a game with this host | Not done. This track does not launch games |
| The hooks with a switch set | Not run: no dump, no override and no depth binding has been seen working. The KTX2 reader has not read a real file |
| `scripts/regress.py check --games` (AGENTS.md asks for it on a host change) | Not run, for the same reason. Owed before this goes anywhere near `main` |
| iOS | Not built |

If the hooks are adopted, the mechanism belongs in [reference/rendering.md](reference/rendering.md) as an entry and the switches in [04-graphics.md](agents/04-graphics.md)'s table; this page is the proposal, not the reference.
