# GPU renderer: design, state and how to continue

Written 2026-10-22, updated at the end of the second GPU session (same day), for whoever picks it up. Read
`docs/PLAN.md` first (status, priorities, decisions); this file is the technical detail of the renderer. The work is
on `release/v0.1.0` (merged) and `perf/special-stage` (3D scenes on the GPU, masked inks: not merged yet).

## Goal

Everything that makes sense on the GPU goes to the GPU (owner, 2026-10-22), because the owner also wants a graphical
bottom screen (done: `BottomUi`) and stereoscopic 3D (needs the layers as separate GPU draws). Target hardware: the
owner's Old 2DS (`192.168.1.141` at the time of writing; the IP is DHCP, ping first). The game logic is not the problem
(3-7 ms); drawing is.

## What the numbers say (Old 2DS, 80 MB mode)

Per **drawn** frame in Green Hill 1 (no frame skip): update ~4 ms, tile layers ~10 ms (the cost is overdraw: 4-7
full-screen parallax layers), sprites < 1 ms, volcado/flip ~4-7 ms. ~22 ms total = ~44 fps at best, 25-35 in practice
with the bottom screen UI (~2.5 ms). **The earlier "58 fps" figures counted logic passes, not presented frames** (with
frame skip the logic ran at 60 and the picture at ~30). Special Stage: `Draw3DScene` 12-84 ms + `DrawFace` 6-42 ms, 7-28 fps.

Draw order of a frame (`SITE ORDER`; L layer, S sprite, F face, R rotozoom, P shape, 3 = 3D scene), very regular:

| Zone | Order |
|---|---|
| Green Hill 1 | `L4 S6 L1 S22` |
| Chemical Plant 1 | `L6 S2 L1 S9 L1 S22 F6 S3 F2 S18` |
| Studiopolis 1 / Hydrocity 1 | `L7 P1 F4 S1 F2 S15 R2` |
| Press Garden 1 | `L6 S17 L1 S14 F6 S3 F2 S16` |
| Oil Ocean 1 | `L7 S6 L1 S14` |
| Special Stage | `L8` then ~800 faces and the 3D scene |

In `ProcessObjectDrawLists` each draw group draws its **entities first, then its layers**.

## Architecture (what exists)

`RSDKv5/RSDK/Graphics/CTR/`:

- `C3DPresent.cpp/.hpp`: citro3d + citro2d core (`InitCore`), the top-screen render target (RGB565, 240x400 tilted),
  and the *present path*: the software picture is copied into a 512x256 **linear** staging buffer, tiled into a VRAM
  texture by `C3D_SyncDisplayTransfer`, drawn as one quad (`present.v.pica`). Used when the frame is not drawn by the GPU
  renderer. Menu/`SET gpu 1` (default on).
- `GpuFrame.cpp/.hpp` + `GpuFrameCmd.hpp` + `GpuFrameHazard.hpp`: **record-and-execute**. Inside
  `ProcessObjectDrawLists` (`GpuFrame::Begin/End` in `Scene/Object.cpp`) every framebuffer-writing function
  (`FillScreen, DrawLine, DrawRectangle, DrawCircle, DrawCircleOutline, DrawFace, DrawBlendedFace, DrawSpriteFlipped,
  DrawSpriteRotozoom` in `Graphics/Drawing.cpp`; `DrawLayerBasic/HScroll/VScroll/Rotozoom` in `Scene/Scene.cpp`) calls
  `GPUFRAME_REC(Rec...)` first and returns if it was recorded. At `FlipScreen` (`CTRRenderDevice.cpp`) `GpuFrame::Present`
  tries the GPU executor; if it refuses (or is off) the list is **replayed through the same software functions in order**
  (`Flush`), so an unsupported frame looks exactly as before. Each command stores the clip bounds and screen position of
  its call; `gfxLineBuffer` changes are recorded as `CMD_LINEBUF`; layer commands carry a copy of the `scanlines` table.
  **Hazards** (`GPUFRAME_HAZARD/PALETTE_HAZARD`): `DrawDeformedSprite`, `DrawDevString`, `DrawAniTile` (only when called
  while drawing; outside it marks tiles changed, see below) and every palette mutator (`LoadPalette`, `BlendColors`, `SetPaletteFade`, the inline `SetPaletteEntry/Mask`,
  `CopyPalette`, `RotatePalette`) flush what is pending (replay with the pre-change state) and the rest of the frame is
  drawn immediately. `paletteVersion` is bumped by every palette change; `contentVersion` by every scene load
  (`GpuFrame::InvalidateContent` in `RetroEngine.cpp`).
- `GpuRender.cpp/.hpp` + `gpu.v.pica`/`gpu_shbin.h`: the executor. Walks the stream and builds, on the CPU, quads
  (int16 x,y in quarter pixels, int16 u,v texels, RGBA bytes: 12 B/vertex; the shader's `uvscale` per texture
  normalises; 8192 quads, two vertex buffers + a static index buffer in linear memory) for tile layers (BASIC, HSCROLL),
  sprites (4 flips; inks NONE/BLEND/ALPHA/ADD/SUB/MASKED/UNMASKED; big ones in chunks cut to the frame), rotozoom sprites
  (free quads), rectangles, `FillScreen` (per-channel alpha via the constant-colour blend factor), faces and blended
  faces (fans; runs of faces are one command), circles and rings (polygons), 3D scenes (`GpuScene3D`, below) and
  "software layers": a layer the GPU cannot draw (rotozoom, vscroll, split by the water line) is drawn by the engine
  into `screens[1]` and uploaded as a texture by the transfer engine.
  Anything else, or an ink/size/atlas problem, returns false with a `Reason` (`SITE STATE` shows `reason`/`cmd`).
  Textures: a **tile atlas** (512x512 RGBA5551, 1024 cells of 16x16, keyed by (bank, tile id incl. flip bits)) and a
  **sprite atlas** (1024x512 RGBA5551, shelf packer in 8-pixel units, keyed by (sheet, bank, sprX, sprY, w, h); a solid
  white 8x8 block at the origin serves rectangles/fills). Both live in **linear memory** and are written by the CPU in
  the PICA 8x8 Morton layout, then cache-flushed (the CPU cannot write VRAM from an installed title). Conversion is lazy,
  queued during the build and done after `C3D_FrameBegin(0)` (it waits for the previous GPU frame; no SYNCDRAW). Palette
  changes are tracked per group of 8 colours, animated tiles by hash (sections below). A full sprite atlas is emptied and
  the frame rebuilt once. TEV = texture * vertex colour; blending per batch. Texture V: the PICA samples memory row 0 at
  v = 1 (the shader's `uvscale` = (1/W, -1/H) plus 1).
- `GpuScene3D.cpp/.hpp` + `scene3d.v.pica`: the engine's 3D scenes as model instances (section below).
- `BottomUi.cpp` (in `Dev/CTR/`): the citro2d bottom screen (fps, stage bar, buttons, modal install dialog).
- `DevTools.cpp`: FTP server, perf CSV, remote control (see CLAUDE.md), `StageScope` timers, `SITE ORDER`.

Build wiring: `Makefile` source list + `CMakeLists.txt` + `makefiles/3DS.cfg` (`-lcitro2d -lcitro3d`). Shaders are
assembled with `tools/gen-shader.sh x.v.pica` (picasso) into a committed `x_shbin.h`.

## State at the end of the second session (2026-10-22)

- The renderer works and is the default way to look at the game: `SITE GPU 1` / the RENDERER button (saved). Checked by
  the owner on the 2DS: Green Hill 1 (60 fps, flip ~4-5 ms, ~6.7 ms idle; the waterfall area 60 since the conversion
  speed-up), the title screen, the main menu (diorama with masked inks, 50-55 fps, all GPU), the Special Stage.
- `SITE SHOT` works in GPU mode (it reads the framebuffer the GPU wrote); the old "blind" note no longer applies.
- **Special Stage**: with `SITE SET gpu3d 1` (off at boot until merged) the 3D scenes are GPU instances and the floor
  (a rotozoom layer) is drawn as tile runs (see "Rotozoom layers as tile runs"): ~17 -> ~40 -> **48-60 fps** on the 2DS
  (60 looking down the track, 48-55 turning over the big green field). Every frame is a GPU frame.
- Known CPU-frame reasons still possible: `INK TINT` (tables other than grey, since feat/gpu-ink-tint), `LINE` (the Special Stage's wireframe item boxes),
  `DEFORMED SPRITE`, `ANI TILE` during the draw lists, `DEV TEXT`, a clip smaller than the screen under a rotated sprite,
  a face or a 3D scene. Water zones (Hydrocity, Chemical Plant...) have not been visited in GPU mode yet: a sprite
  crossing the water line still refuses the frame (`WATER LINE`); layers crossing it go through the software layer path.

## Palette tracking in the atlases (2026-10-22)

- Before: every cached tile/sprite was stamped with the global `paletteVersion`, so any palette write (Green Hill's water
  cycle, every frame) reconverted everything on screen and, because a cell in use was rewritten, started the frame with
  `C3D_FRAME_SYNCDRAW` (a vblank wait): 25 fps, flip 30 ms.
- Now `TrackPalette` compares `fullPalette` with a copy at every GPU frame (catches every writer) and stamps the changed
  groups of 8 colours with the frame's generation; a tile/sprite keeps the groups its pixels use and its conversion's
  generation, and is reconverted only when one of its groups changed since. No `SYNCDRAW` (FrameBegin already waits for
  the previous GPU frame). Green Hill 1: 60 fps, flip 5.6-7.7 ms, all frames on the GPU after the title card.
- A refused frame drops its queued conversions: their stamps go back to 0 (unconverted), or the cells keep stale content
  (seen: white/blue blocks where the title card's `FACE` frames had been refused).
- Still ~80 tiles a frame are reconverted in Green Hill (a group changing every frame): per-colour tracking would cut it.
- Animated tiles: `DrawAniTile` copies new frames into `tilesetPixels` (Green Hill's flowers) outside the draw lists, so no
  hazard sees it: it now marks the tiles (`GpuFrame::TilesChanged`) and the executor drops their copies at the next frame.
  Before, the flowers showed a stale animation frame next to fresh tiles (pieces missing).
- Sprite cache key: sprX and sprY overlapped in `SprKey` (sprites drawn from the wrong part of the sheet). Fixed.
- `SITE CMDS` writes the next recorded frame's command list to `debug/cmds.txt` (type, clip, screen position, params).

## Special Stage (2026-10-22)

- `Draw3DScene` is not a hazard: its faces are recorded through DrawFace/DrawBlendedFace, appended to run commands
  (`CMD_FACES`, `CMD_BLENDED_FACES`: arena = per face n, colour(s), vertices) so ~4000 faces take a handful of commands.
  Its insertion sort became a stable merge sort.
- Vertices are 12 bytes (int16 quarter pixels / texels; `uvscale` uniform per texture): 8192 quads fit in the linear heap.
- The floor is a rotozoom layer drawn by the software into a texture (soft layer), uploaded by the transfer engine.
- Circles and rings are polygons. A whole run, exit included, is GPU-only.
- Cost per drawn frame (2DS): logic ~5, Draw3DScene ~15, face emission ~8, floor ~7 ms: the CPU is the limit.

## Rotozoom layers as tile runs (perf/special-stage, 2026-10-22)

- The Special Stage floor and the title's island are LAYER_ROTOZOOM: per line the software walks the layer from
  `scanlines[y].position` by `.deform` a pixel (16.16), with the line's palette bank (the Special Stage fogs the floor
  with banks 1-7 by distance). `EmitLayerRotozoom` cuts each line into the runs of pixels that stay in one tile and
  draws each as a 1-pixel-high quad of that tile from the tile atlas with affine texel coordinates in 1/32 texel
  (`TEX_TILE_FINE`: the tile atlas with uvscale / 32). A run's ends are its first and last samples kept 2/32 inside
  the tile, pushed half a pixel step out, so the interpolation never reads the next atlas cell.
- The run ends come from an exact integer DDA per axis (`RotoAxis`: 4 divisions a line, none a run; checked against
  the brute force walk). Empty tiles (0xFFFF, 81 % of the Special Stage map) are walked but not drawn.
- Costs on the 2DS, frozen Special Stage frame with 2678 quads: walk 1.6 ms, + cells and coordinates 3.0 ms, + vertex
  writes 3.5 ms. Lessons: the vertex buffer must be written in whole words (the `Vtx` initialisers compiled to 32 byte
  and halfword stores a quad: 10-18 ms), and counters must be locals (stores through the vertex pointer alias the
  globals). A small per-layer memo (bank, tile) -> cell origin avoids EnsureTile's 200 KB of tables.
- More than 6000 quads (ROTO_MAX_QUADS) or 16384 runs: the layer goes back to the software (soft layer).
- The tile atlas (1024 cells) no longer refuses the frame when full: `EvictTiles` gives back every (bank, tile) not
  used in the current frame (`tile evictions` in `SITE STATE`; about one a second while turning in the Special Stage).
- Debug: `SITE SET depthmode 256` draws rotozoom layers in software again (compare); `SITE FREEZE 1` stops the objects
  and keeps drawing, so both renderers can be compared on one picture; `SITE LAYERS` writes `debug/layers.bin` (layer
  layouts, palettes, the first rotozoom layer's scanlines, tileset) for offline analysis; `SITE STATE` shows
  `roto N us M quads` (last frame).
- Still costing: the walk's cache misses in the 512 KB layout (1.6 ms), the GPU (pframe 1-3 ms turning: 4000+ thin
  quads), the logic (4-6 ms). Ideas: a coarse bitmap of empty 8x8 tile blocks to skip the far lines' empties; or a
  window texture of the floor rendered by the GPU and sampled with one quad a line (needs a window per fog bank or a
  combiner lerp between banks 0 and 7, and VRAM).

## Session 3 (2026-10-22, evening): stereo, lines, palettes, atlas, bottom screen

- **Stereoscopic 3D** (slider, or DEBUG FORCE 3D to measure it on a 2DS): every batch carries a depth (`Batch::depth`,
  pixels of disparity at the full slider); `CmdDepth`: tile layers by parallax (factor 1.0 on the screen plane, far
  backgrounds up to 6 px behind), draw groups 12+ (HUD) 2 px in front. The frame is drawn per eye into the left and
  right targets (`C3DPresent::TargetRight`, `SetStereo` -> `gfxSet3D`), the projection shifted by +-depth/2 per batch.
  2DS: Green Hill 60 with FORCE 3D, Special Stage 39-43 (GPU-bound: models and the floor twice).
- **GPU command buffer 256 KB**: one eye of the Special Stage takes ~26-46 %; with two eyes 128 KB overflowed and froze
  the 2DS (libctru panic, reproduced in Azahar). `SITE STATE` shows `cmdbuf N%` (peak); the right eye is skipped
  (`eyes dropped`) rather than overflow.
- **LINE** (`EmitLine`): the software's clipping and Bresenham steps, pixels gathered into horizontal / vertical runs.
- **PALETTE**: a palette write while recording (a boss flashing, Super Sonic, `Decoration` additive) no longer sends
  the frame to the CPU. `PaletteWillChange` (the hazard macro, called before the write) keeps the palette the frame
  started with; the next recorded command is preceded by `CMD_PALETTE` (a 4 KB snapshot). The executor tracks the
  real banks from the base palette and maps a bank that differs in a snapshot to a virtual bank 8..15
  (`BANKS = 16`, `sBankMap`, `ApplySnapshot`), handed out in order of appearance so frames reuse their atlas copies.
  The software replay applies the snapshots too. `SetPaletteMask` keeps the old hazard (`GPUFRAME_MASK_HAZARD`).
  Sprite key: bank bits 53-56, sheet 57-62 (ConvertSprite reads the sheet from the key: keep both in step).
- **Sprite atlas packing**: a sprite only went to a shelf of its own height (+8); the title's many heights filled the
  atlas with half-empty shelves (ATLAS FULL several times a second). With no room for a new shelf, any taller shelf
  with room is used. Title retries 85 -> 9 in Azahar, no CPU frames.
- **Out of quads**: a frame that runs out of quads with rotozoom tile runs is retried once with those layers in software
  (`quad retries`). `gpu3d` is on by default and saved (off, the Special Stage's faces overflowed: 6 fps).
- **Exit from HOME hung** in "closing" (C3D_Fini waiting for a frame HOME never acknowledged). As in sm-3ds: an APT hook
  drains the queue with an empty frame on suspend/sleep, and the teardown runs on a thread with a 1 s timeout.
- **CIA install "out of memory"** in big stages (the heap is ~51.8 MB used and a 128 KB malloc failed): the installer
  uses a static 32 KB buffer. `SITE STATE` shows heap used and linear free.
- **Bottom screen** (`BottomUi.cpp`): tabs GAME (run info via `GameInfo.c`, compiled as game code), OPTIONS (FRAMES
  AUTO / LOCK 30 / NO SKIP, SHOW FPS corner with a mini-screen icon, TOP HUD shown / auto / hidden, RENDERER), DEBUG
  (the old view + 3D SCENES, FORCE 3D). FPS counter on the top screen in the 5x7 font of the other ports (`UiFont.hpp`),
  drawn by citro2d in GPU frames and into the software picture in CPU frames. TOP HUD AUTO skips the HUD class's draw
  while the GAME tab is open (`DevTools::HideEntityClass`). The engine's debug-mode touch toggled the libctru console
  (consoleClear wiped the bottom screen on every tap): off while the graphical screen is up.
- **Loading box**: boot and every stage load draw a box on the bottom screen from inside the loaders (step, file, bar,
  seconds; `BottomUi::LoadBegin/Phase/Item/Detail/End`). The render device now starts before `InitEngine` (as the mod
  loader's path does) so the boot shows it.
- Tools: `SITE FREEZE 0|1`, `SITE LAYERS`, `SITE GOTO <Object> [dx]` (moves the player; the camera bounds kill him far
  away: not useful yet), `SITE SET tab|fps|hud|lock30|force3d`, `tools/shot.sh right`.
- Still CPU: INK TINT (the pause menu's grey: needs a copy of the frame into a texture), WATER LINE / HSCROLL LAYER split
  by the water line (seen by the owner in a later stage).

## Session 3, later (2026-10-23): water line, scissor, stereo depth in the Special Stage

- **Water line**: a sprite, a big (chunked) sprite or an HScroll layer whose lines use more than one palette bank is
  emitted once per run of lines with one bank (`PerBankRun`, the command's clip cut to the run). A rotated sprite
  across it is scissored per run.
- **Scissor**: batches carry a scissor rectangle (`Batch::scissor`, table `sScissors`, `ScissorFor`); rotated
  sprites and 3D scenes under a clip smaller than the screen are scissored instead of refused. The target is turned:
  screen (x0, y0, x1, y1) -> `C3D_SetScissor(240 - y1, 400 - x1, 240 - y0, 400 - x0)` (both axes backwards; checked
  with `SITE SET depthmode 1024`, which scissors everything to the top-left quarter).
- **3D scenes**: MAX_DRAW3D 64 -> 256 (the second Special Stage draws up to ~60 scenes a frame; over 64 the frame
  went to the CPU as "3D SCENE"); MAX_BATCHES 512. `SITE REFUSED` prints the last refused command (the STATE line is
  cut by the FTP line limit) and how often rotozoom layers went to the software.
- **Stereo depth in the Special Stage** (scene folder UFO*): 3D models shift per vertex in `scene3d.v.pica`
  (uniform `eye`: shift * clamp(1 - Zc / Z, -0.5, 1), Zc = 41000, the player's Z); the floor gets a depth band per line
  from the walk's step (the lines at y 200 on the screen plane, the horizon the farthest; a batch per band); the sky
  layers are the farthest; the track's scaled sprites (rings, spheres) take Z = 0x1000000 / scale (same projection as
  the models); an item box's wireframe cage (lines) takes the depth of its contents sprite, which is scaled
  0x2000000 / Z (`UfoDepths`, a pass over the frame's commands). 2D batches shift by whole pixels per eye: a fraction
  moved the 1-pixel floor runs' samples onto the next atlas cell (stray texels only in 3D).
- **Soft-layer texture in VRAM**: in linear memory (240 KB free once the command buffer is 256 KB) it failed to
  allocate and every rotozoom layer sent to the software was refused (ROTOZOOM LAYER, New 3DS). The second Special
  Stage's floor goes over 6000 quads often and takes that path (issue #7).
- Installs: the New 3DS (192.168.1.133) runs the dev build too; `./build_3ds.sh --install 192.168.1.133` works there
  (it rewrites `.3ds_ftp_ip`: set it back to the 2DS).

## Session 4 hand-off (2026-10-23, end): reliable runs, the command buffer

- **Recorded runs are reliable now.** A run starts from a full load of its scene (`forceHardReset`) in the recording
  and in the playback, with the RNG seeded: a reload of the scene being played keeps the objects' statics, a load from
  another scene makes them anew. The earlier fix (copying the statics) also copied what the load assigns (sprite
  sheet and sound IDs, storage pointers): garbage and a crash on the 2DS; removed. Recorded keys include the circle
  pad (Azahar's arrow keys). `tools/runs/ss2-owner-30s.bin` (see its README) replays on the 2DS to the recording's
  picture, also the first playback after boot.
- `SITE SET ufonofall 1`: the Special Stage's holes read as ground (`GetTile` returns tile 0 for an empty playfield
  tile, Special Stages only); with `ufotime 1`, for blind test routes. Keep both the same when recording and playing.
- **The owner's run on the 2DS with FORCE 3D: 29.5-30.0 fps** (18.4 before the rotozoom textures); floor windows on
  31.3-31.4.
- **Right eyes dropped**: the left eye may use at most ~47 % of the 256 KB command buffer, or the right eye is skipped
  (16 per run of the owner's route). At the run's last frame the left eye used 90 KB, 76 KB of them in the 3D scenes.
  Caching the vertex buffer / attribute set-up between model instances changed nothing (reverted; it may also have
  caused glitches on the chased UFO the owner saw). In Azahar a frame with 10 models in 9 scenes took 12 KB: ~1.3 KB
  a scene, so the cost is per scene, not per model. Suspect: `C3D_BindProgram` switching between the 2D and the 3D
  shader for every scene (citro3d uploads the shader code on a program change), plus the scene's uniforms and state.
  **Next:** keep the 3D program bound across consecutive 3D batches / put both shaders in one DVLB (same code, two
  entry points) so a switch uploads nothing; or a larger command buffer (`C3D_Init(0x40000)` in C3DPresent.cpp; linear
  free in play ~496 KB). Check with `SITE TIMES` (`eye N KB 3d N KB (M models in S scenes) dropped D`).
- Debug added: `SITE TIMES` (GPU drawing time, command buffer use), `SITE EMIT` (pcopy per command type),
  `SITE SET gpuskip` (the 2DS hung once with it), `SITE SET floorwin`, `ufotime`, `ufonofall`; the DEBUG tab shows
  update / draw / flip / idle in their bar colours.
- Open: Special Stage loads took ~30 s late in the session (11 s in the morning); the chased UFO's glitches (check
  with the caching reverted); lines as one quad not measured on their own.

## Measuring with recorded runs; the floor windows again (2026-10-23, late)

- **FRAME SKIP is on by default** and makes `SITE STATE`'s fps count logic passes: the "59 fps" figures of the
  sections below were measured with it on and are wrong. Real figures come from `RUNPLAY` (drawn frames a second).
- Recorded runs (`RUNREC N` / `RUNPLAY N F`): the keys of each logic pass (buttons and circle pad) from a scene's
  reload, the RNG seeded, and the objects' statics copied at the start of the recording and put back at the start of
  the playback (a reload resets only what StageLoad sets), except words that point into the engine's data storage
  (restoring those drifted the 2DS's replay and crashed the next scene load in DefragmentAndGarbageCollectStorage).
  A 30 s run of the owner's, recorded in Azahar, replays on the 2DS to the same picture. The first playback after
  the game starts ended on a black screen once; Special Stage loads took ~30 s in the late session (11 s earlier): to
  look at.
- The owner's Special Stage 2 run on the 2DS with FORCE 3D: 18.4 fps as tile runs (before the rotozoom textures),
  29.7-30.0 fps now; with the floor windows 31.3-31.4.
- Floor windows rewritten: two 512x512 levels (full and half resolution, steps up to 1 and 2), each kept in bank 0
  and in bank 7; a line is two quads (bank 0 times 1 - f, then bank 7 times f added) instead of a pass per fog group.
  The copies are synchronous again: queued copies (GX_TextureCopy from a ring) corrupted textures on the 2DS when a
  frame was refused or the scene changed before the queue ran them (garbage on the floor until a restart), and
  `C3D_TexBind(1, NULL)` (to use a second texture unit) crashes in citro3d 1.7.1.
- Same frozen frame, windows off / on: pcopy 13.5 / 9.7 ms, GPU drawing 12.0 / 12.8 ms, frame 28 / 25.5 ms,
  quads 6062 / 3487. The GPU (two eyes) is the limit now, and the command buffer peaks at 93 %: 213 right eyes
  dropped in a few runs (judder in 3D).
- Lines (`EmitLine`) are one parallelogram a pixel thick instead of a quad per run of pixels.

## Rotozoom textures per palette bank; Special Stage 2 at 59 fps (perf/special-floor, 2026-10-23)

- What Special Stage 2 spent on the 2DS was its small 3D floor (a 16x16-tile grid, 256x256 px, `UFO_Setup_Scanline_3DFloor`
  picks a fog bank per line): `RotoTex` needed one bank, so it was tile runs, often over the quad limit and drawn in
  software (CPU frames "ROTOZOOM LAYER").
- `RotoTex` now keeps a copy per palette bank its lines use (`RotoBank`, 128 KB each here; up to ROTO_BANK_BUDGET, 1 MB,
  for several banks), each line drawn from its bank's copy: no extra passes. Hot colours stay shared (the mask), their
  pass colour taken from the line's bank. Far lines of a small repeating layer span thousands of texels: their texel
  unit grows (`Batch::uvk`, 1/16 << k) instead of refusing the layer. Bugs found on the way: a non-zero bank's batch
  was rebound to the sprite atlas by the generic bind (`curTex` holds a key for roto textures now); the "too big"
  status of the big floor hid the small layer's in `SITE REFUSED`.
- 2DS, same frozen frame (both all-GPU): pcopy 13.7 -> 6.7 ms and 13.7 -> 4.7 ms at two spots. Playing (turning):
  **50.0 -> 58.7 fps**, 59.3 with FORCE 3D. Sweep of the Special Stages with textures: 1, 3, 5, 6 at 58-60 fps with
  and without 3D (4 and 7 ended or loaded during the sample). With 3D, stages 5 and 6 peaked the command buffer at
  93 % and dropped 4-8 right eyes: the next thing to look at for 3D.
- `VRAM_RESERVE` (800 KB for the 3D models) applies to every Special Stage texture.

## Special Stage floor from two map windows (perf/special-floor, 2026-10-23)

- The floor (512x512 tiles, 8192 px) cannot be one texture. From a `SITE LAYERS` dump of Special Stage 1: ~2330 tile
  runs a frame, 909 on lines with a step under 1 texel a pixel, 987 between 1 and 2, 431 between 2 and 4, none beyond;
  the lines up to a step of 2 fit a 1024 px box of the map, those up to 4 a 2048 px one.
- `FloorWin`: two windows in repeating VRAM textures where a map pixel lives at its position modulo the window, so a
  move writes only the cells entering it (a column with one strided `C3D_SyncTextureCopy`, a row with a plain one):
  level 0 1024x1024 texels at full resolution (cells of a tile) for steps up to 2; level 1 512x512 at a quarter (each
  texel the map pixel in the middle of its 4x4; cells of one 8x8 block, 2x2 tiles) for steps 1.5-4. A window moves
  when its lines' box leaves it. Each line is one quad from the finest window holding it whole; the rest stay tile
  runs (`sLineDone`). VRAM: 3.75 MB (both windows and masks); ~185 KB left in the Special Stage.
- **Fog**: UFO_Setup makes banks 1-6 as `SetPaletteFade(k, 0, 7, 36k)` over indices 160-255 and picks the bank per
  line by distance; bank 7 holds a fog colour per ramp of 8 (green, blue, grey, red...: 6 distinct in stage 1). The
  windows hold bank 0, an A4 mask holds each pixel's fog group (g + 1, the distinct bank 7 colours of the indices
  it uses), and per line and group a pass blends the group colour in by f_k (`BLEND_FOG`: alpha test EQUAL, constant
  colour, blend constant alpha). `FloorFog` fits f_k per bank from the palette and refuses (tile runs) when a bank is
  not such a fade within a step and a half.
- Rebuilt when the colours the floor uses (any bank), the layout or its tiles change, once held two frames.
  `sTileEpoch` now moves only when an animated tile's picture really changes (DrawAniTile rewrites tiles every frame,
  mostly the same).
- Results in Azahar (frozen frames, turning; quad counts only): stage 1 floor 2780-5020 quads as runs -> 720-1580; stage 2 frame
  ~6950 -> 2500-3300 quads (it no longer goes over the 6000-quad limit). Against the CPU renderer the windows differ as
  much as the runs did (stage 2: 466 vs 507 pixels); the level-1 lines (rows ~140-160) differ a few hundred pixels more
  from the reduced resolution, hardly visible (fogged). With FORCE 3D cmdbuf peaked at 37 %.
- **Measured on the 2DS (2026-10-23): slower than the tile runs, so off by default** (`SITE SET floorwin 1`, not
  saved). Turning in stage 1: windows 55.1 fps (pcopy 6.5 ms, pframe 3.1) vs runs 59.9 (5.4, 1.5); with FORCE 3D 45.5
  (22 right eyes dropped) vs 58.6. Stage 2: 43.9 vs 48.6. Frozen (no window moves) both cost the same (pcopy 12.7 vs
  13.2 in stage 2). Causes: a window move's copies are `C3D_SyncTextureCopy`, which waits for the GPU's queue; the fog
  passes (one per group, full lines, twice in 3D) add GPU fill. The first try also took the VRAM the 3D models
  needed (every 3D frame to the CPU): masks are A4 now and each window keeps FLOOR_RESERVE (800 KB) free.
- What stage 2 really spends (~12 ms of pcopy) is its small 3D floor drawn in software every frame: the next target.
  To revive the windows: queue the copies (GX_TextureCopy into the frame's queue, a staging area per copy) and fog
  without per-group passes.
- Still: stage 2's small 3D floor (16x16 tiles, fog banks per line) is tile runs and sometimes a software layer
  (`RotoTex` needs one bank: the same fog passes would do); `SITE SET depthmode 256` (rotozoom layers in software,
  debug) draws that layer black, the CPU renderer draws it: a bug of the debug mode.
- Debug: `SITE REFUSED` `floor A+B/C+D lines` (lines drawn from level 0 + level 1 / candidates), or why not (`few
  lines`, `changing`, `fog`, `no vram`); `depthmode 512` turns the windows off too. `SITE SET ufotime 1` keeps the
  Special Stage's countdown (UFO_Setup->rings) at 50 or more, not saved.

## Rotozoom layers from a texture of their own (perf/roto-texture, 2026-10-23)

- The title's island (64x64 tiles, 1024x1024 px) and clouds (16x16) were ~3500 one-pixel tile-run quads of the ~4000
  a frame: the same cost as the Special Stage floor. A rotozoom layer up to 1024x1024 px is now drawn whole into a
  VRAM texture (`RotoTex`, RGBA5551, GPU_REPEAT as the layer wraps; per tile four Morton blocks through the staging
  buffer and the copy engine) and each screen line is one quad with affine texel coordinates in 1/16 texel (from the
  line's start reduced into the texture; the ends half a step outside the first and last samples). Title: ~4060 ->
  ~950 quads (480 of them the layers), checked against the software on frozen frames in Azahar (215 pixels differ,
  the tile runs 294). Stereo: a depth per line as before.
- Rebuilt when what it depends on changes and has then held for two frames (the tile runs draw it meanwhile): the
  colours its pixels use (`used`, from its distinct tiles), the layout, the tileset epoch (animated tiles).
- **Hot colours**: the title rotates indices 140-143 (the water) every 6 frames, which rebuilt it ~10 times a second.
  When only a few used colours change (at most 4), they become hot: the texture stays, an A8 mask (1 MB for the island)
  holds (k + 1) * 32 where a pixel uses hot colour k, and each frame every hot colour is painted over from the mask
  (`BLEND_HOT`: alpha test EQUAL, constant colour, opaque) with the same line quads. Two builds per visit, none after.
- Slots: two; freed on a scene change (with the 3D models, which held VRAM until the next 3D scene: after a Special
  Stage the island found no VRAM), or when not drawn for a second and a slot is needed. A layer whose texture cannot
  be allocated is drawn with tile runs until the next scene. VRAM free in the title: ~1.4 MB.
- Debug: `SITE SET depthmode 512` draws them as tile runs again; `SITE REFUSED` ends with `roto texture <why>` (`-`
  drawn from it; `too big`, `no vram`, `banks` lines in several palette banks, `changing`, `quads`, `range`) and the
  VRAM free; `SITE STATE` `roto N us M quads tex B` (B: builds since boot).
- Measured on the 2DS (2026-10-23): roto build 3.9 -> 0.9 ms, pcopy 5.3 -> 1.3 ms, 55.0 -> 58.5 fps; with FORCE 3D
  56.2 -> 57.2 fps, the GPU slower (pframe 4.0 -> 7.7 ms: the hot passes, and sampling a big texture at steps of up to
  2.5 texels).
- Next: the Special Stage floor (~512x512 tiles) does not fit: a window texture around the player for near lines plus
  a reduced copy of the whole map for far ones, fog by distance in the combiner (issue #7).

## Stereo depth by layer band (feat/layer-depth, 2026-10-23)

- `layer->parallaxFactor` is the **vertical** factor of an HSCROLL / BASIC layer (horizontal only for VSCROLL and
  rotozoom); the horizontal parallax lives in `scrollInfo[i].parallaxFactor`, one per band of lines
  (`layer->lineScroll[row]` -> index). The old depth used the vertical factor, so most backgrounds came out flat.
- `ParallaxDepth(f)`: disparity = (1 - f/0x100) * `stereoFar` (0x100 on the screen plane, 0 the farthest); factors
  over 0x100 (foregrounds faster than the camera) in front, at most half the scale. `EmitLayerHScroll` splits bands
  where the depth changes and gives each its own; other layer kinds take their nearest scroll info.
- Sprites drawn after a background layer and before the frame's last playfield layer (depth 0) take that background
  layer's nearest band (`sBehind`, `sPlayfieldEnd` from a pass over the commands): background objects sit in the
  background, not on Sonic's plane. Only behind depths propagate (a foreground layer does not pull sprites out).
- The title screen (scene folder `Title`) has its own table (`TitleDepth`, the camera never moves): clouds far,
  island and its 3D trees halfway, mountains / reflection (group 1) far, logo + Sonic + menu text (group 4) out at
  -2/3 of the scale.
- Title island and clouds (rotozoom layers 3 and 2): a depth per line as the Special Stage floor, against the
  island's nearest line (screen line 239 on the screen plane, the horizon ~5/6 of the scale). The island's trees
  (`Title3DSprite`, group 2, unscaled frames picked by distance) take the depth of the island line at their foot
  (line 152 + i, depth 1 - i / 87; scaled ones from scale / 9.6).
- **DEPTH TINT** (DEBUG tab button, `SITE SET depthtint 1`, not saved): every 2D batch one flat blue by its depth, as in
  `../zelda-tmc-3ds` (dark far behind, bright in front; the playfield mid blue), with the slider down too (depths are
  worked out whenever it is on). Fills and rectangles keep their colours; 3D models are not tinted.
- `SITE HIDE <ObjectName>` (e.g. `HIDE TitleLogo`): one class not drawn, to see what it covers; `SITE HIDE` undoes it.
- `SITE SET stereofar N` (0-16, default 6, saved; also scales the Special Stage). `SITE DEPTHS`: the last 3D frame's
  layer depth ranges and sprites put behind; also writes `debug/depths.txt` with every layer's type, group and factors.
- Green Hill on the New 3DS: clouds 6 px of disparity, mountains and water 4, the playfield 0; 60 fps, cmdbuf 14-17 %.
- A crash in `_free_r` while loading Mania Mode scene 12 during a sweep (scene requests over FTP back to back, New 3DS);
  not reproduced in Azahar, no sign it involves this change (it only reads layer data). Watch for it.

## 3D scenes as GPU model instances (perf/special-stage, 2026-10-22: works, off by default until merged)

- Why: in the Special Stage the CPU spends ~30 ms a frame on the engine's 3D (vertex transforms in AddModelToScene,
  lighting and the face sort in Draw3DScene, face emission). legend-of-doom and sm-3ds got their Old 3DS speed by
  cutting CPU work, not with core 1 (core 1 only does audio there; 80 % of core 1 slowed Doom and froze the 2DS).
- Design (`GpuScene3D.cpp`, `GpuRender.cpp` "3D scenes", `scene3d.v.pica`): AddModelToScene / AddMeshFrameToScene in
  S3D_SOLIDCOLOR_SCREEN and S3D_SOLIDCOLOR_SHADED_BLENDED_SCREEN store an instance (model, frames A/B and timer,
  matrices, colour); Draw3DScene records one CMD_SCENE3D. The executor keeps each model in VRAM (all frames, int16
  position + normal / 4, triangle indices, colours; ~850 KB for the Special Stage, which does not fit the linear heap)
  and the shader interpolates, transforms, projects (X * 2^projX / Z + centre, homogeneous w = Z) and lights as the
  software does. Depth buffer (GPU_RB_DEPTH16 on the top target) instead of the sort; each scene its own 1/64 of the
  depth range. A refused frame replays the same engine calls (GpuScene3D::Replay).
- First try on the 2DS froze the console. Reproduced in Azahar (see below): libctru panicked in `GPUCMD_AddInternal`,
  the GPU command buffer (`C3D_Init(0x8000)`, 32 KB) overflowed with the per-instance uniforms. Now 128 KB.
- Depth: 1/Z inside a scene's band left a model's near and far sides a few 16-bit steps apart (Sonic seen from the
  front). Now z/w linear in min(Z, 65536) inside the band, and a 24-bit depth buffer. `depthmode 0` (default) is right
  (checked in Azahar: Sonic's back, as the software draws him); `SITE SET depthmode 0..7` stays for experiments.
- Checked in Azahar: the Special Stage draws its 3D scenes from instances (`faces 0`, `3d 0.0` ms), every frame on the
  GPU, matching the software picture. Still **off by default** until seen on the 2DS: `SITE SET gpu3d 1`.

## Masked inks (INK_MASKED / INK_UNMASKED) with the stencil (2026-10-22)

- A masked pixel is drawn only where the screen already holds `maskColor`. In a frame that uses masked inks the depth
  test is on (GPU_ALWAYS) and the alpha test drops transparent texels; every batch clears the stencil under it, then a
  colourless second pass sets it to 1 where the fragment equals the mask colour. The comparison runs in the combiner:
  frag (0), frag again with its alpha kept in the combiner buffer (1), ADD_SIGNED colour + (1 - mask) - 0.5 (2),
  DOT3_RGBA x4 (3), alpha = **red** of the result + (1 - frag alpha) (4); alpha test LESS 3.
- Learned on the 2DS: DOT3_RGBA does **not** put its result in the alpha (take it from red with GPU_TEVOP_A_SRC_R).
  Azahar does not reproduce the stencil here (nothing is ever marked): check masked inks on the console only.
- Masked batches are drawn quad by quad (draw where 1, raise to 2, second pass lowers to 1 where the colour drawn is the
  mask colour): within one draw call a later quad saw the stencil an earlier one had raised and drew nothing (the menu's
  diorama: a masked rectangle first, the scene's sprites after it). A 2 means "drawn over".
- Only what may draw the mask colour gets the second pass (2026-12-28, `SplitMaskBatches`): each sprite slot knows whether
  one of its pixels has that colour, so batches are cut into those that may and "clean" ones. Clean masked quads go in one
  draw; the stencil is off before the first batch that may mark and after the last masked one. Old 2DS, one eye: main menu
  5.6 -> 4.0 ms of GPU, the autosave notice 7.2 -> 4.6. The menus have depth since then (`MenuDepth`): with 3D the main
  menu takes ~6.5-7.5 ms and holds 60.
- Debug: `SITE SET depthmode` bit 3 paints the comparison (unblended), bit 7 its alpha as grey, bit 4 draws masked inks
  as plain sprites, bit 5 adds a red masked rectangle over the screen (shows where the stencil ends at 1), bit 6 tries
  the reverse alpha test.
- Big sprites are chunked on a 128 grid but each chunk is cut to the sprite's frame (a 512x32 strip takes 128x32 chunks):
  the menu's diorama no longer fills the sprite atlas (ATLAS FULL, 7 CPU frames a second -> none).

## Testing in Azahar (when the console is not at hand)

- `tools/azahar.sh` copies the build and (re)starts the emulator, waiting for the dev tools; `--stop` stops it.
- The build runs in the owner's Azahar (Flatpak): `Data.rsdk` and `RSDKv5U.3dsx` in the emulator's
  `sdmc/3ds/Sonic Mania 3DS/`; the dev tools' FTP server listens on the host's port 5000, so `tools/site.sh -i 127.0.0.1`
  and `tools/shot.sh -i 127.0.0.1` work as with the console. Timings mean nothing there; crashes, hangs and pictures do.
- OpenGL fails when Azahar is started from a non-interactive shell ("shared contexts not supported"): its renderer was
  switched to Vulkan in `qt-config.ini` (backup `qt-config.ini.claude-backup` next to it; restore it afterwards).
- A panic shows in Azahar's log (`~/.var/app/org.azahar_emu.Azahar/data/azahar-emu/log/azahar_log.txt`) with PC/LR:
  resolve them with addr2line against `bin/3DS/CTR/RSDKv5U.elf`.
- `SITE MODELS` lists the loaded models (vertices x frames, flags, position and normal ranges).

## Renderer mode and frame accounting (2026-10-22)

- One switch, **RENDERER GPU/CPU** (bottom screen, text console cell, `SITE GPU 0|1`), saved as `gpumode` in
  `dev-settings.ini` (the old `gpu` key is ignored). GPU = `gpu` + `record` + `gpurender` on; CPU = all three off, i.e.
  the software renderer and the CPU copy to the screen, as the port started. CPU is the default. `SET gpu|record|gpurender`
  still flip the parts one by one (the button then shows CPU unless all three are on).
- Every frame shown is counted as GPU or CPU (`DevTools::NoteFrame` from `FlipScreen`). A CPU frame carries a reason
  (`GpuFrame::LastWhy`): `CPU MODE`; a hazard (`PALETTE`, `3D SCENE`, `DEFORMED SPRITE`, `ANI TILE`, `DEV TEXT`,
  `COMMAND LIMIT`); `NOT RECORDED`, `EMPTY FRAME`; or the executor's refusal (`GpuRender::ReasonName`: the unsupported
  command such as `FACE`, `ROTOZOOM LAYER`, an ink such as `INK TINT`, `WATER LINE`, `ATLAS FULL`...).
- Where to read it: the bottom screen (mode, who drew the last frame and why, GPU/CPU frames in the last second and since
  the switch, the three most frequent reasons); `SITE STATE` (`renderer ... frames gpu N cpu N (last second g/c) why X`);
  the perf CSV (`gpu_frames,cpu_frames` per second); `log.txt` every 5 s in GPU mode when a CPU frame happened
  (`render (5 s, scene N): gpu N cpu N | why: FACE 120, PALETTE 3`).
- The fps number counts loop passes and is capped at 60 by the clock pacing: compare renderers by the ms, not the fps.

## The audio off core 0; the hidden costs (perf/audio-core1, 2026-10-23)

- **The audio thread took ~20-24 % of core 0** (SITE C3D: `mix N% ogg N%`), most of it stb_vorbis decoding the Ogg
  music. It runs at a higher priority than the game, so its time hid inside every stage (pframe looked 2-5 ms
  longer than its parts). Mixing alone is ~4 %: a lower mixing rate would gain little.
- **The music is decoded on core 1** by a thread of its own into a ring (~0.37 s) at the end of the stream's
  stb_vorbis buffer (music storage); the mixer stays on core 0 and copies from it (CTRAudioDevice.cpp). The first
  half of the ring is decoded by LoadStream itself. Gaps are counted (`music gaps` in the RUN result, `starved` in
  SITE C3D). GetChannelPos subtracts what the ring holds.
- **Core 1 share: 30 %, no more.** At 80 % (MaxCpu 0xD0) the system services there starved: a Special Stage load took
  70-87 s instead of 28 and the GPU's replies (FrameBegin/End, cache flushes) slowed, fewer fps than at 30 %. The
  whole audio thread on core 1 at 30 % gave the most fps (47.0 / 37.8 with 3D) but crackled: it did not keep up.
  The exheader keeps MaxCpu 0x9E (30 %) and AffinityMask 3 (threads on core 1).
- **The heap has no room for statics:** a 64 KB static ring left zlib no heap to inflate the scene layouts, and the
  Special Stage loaded with every layout tile 0 (CPU renderer too). Uncompress failures are logged now; every load
  logs the storage pools (`storage: STG used/limit KB e<entries> d<defrags> f<refused>`).
- The owner's Special Stage 2 run on the 2DS (quiet: no FTP polling during the run, which costs ~2 fps):
  before 36.9 fps / 29.0 with FORCE 3D; now **43.4 / 35.2**, no music gaps, the owner heard it clean. With the floor
  windows (`SET floorwin 1`) **46.1 / 36.5**: with the CPU freed they now win (they were off as slower).
- Where a 3D frame goes now (ms): logic ~3.5, recording ~2.5-3, floor geometry (pcopy, ~5000 quads as tile runs)
  9-13, citro3d submit ~3 an eye (`SITE C3D`: begin, eye, overlay, end), GPU 10-12 in parallel.
- Debug added: `SITE C3D` (pframe split, audio shares), `SET audioprio`, the **CAPTURE** button (DEBUG tab: freezes
  and saves debug/capture-NNN-* with both eyes, the frame before, the command list and the renderer state; tapped
  again, carries on; `tools/capture.sh [N]` fetches and converts them), `load: <scene> in N ms` in the log.

## The floor in five levels, faded in one pass (perf/floor-lod, 2026-10-23)

- The floor windows are **on by default** (`SET floorwin 0` for the tile runs) and the floor is drawn from five levels:
  512-texel windows at full and half resolution (steps up to 1 and 2), 256-texel windows at an eighth and a sixteenth
  (2048 and 4096 px, steps up to 4 and 8) and the whole map at a thirty-second (it never moves and takes every line
  left, up to the horizon). No floor line is left to the tile runs: the last ones kept the game's exact fog and showed
  as an unfaded strip at the end of the track (seen by the owner).
- **One texture a level, one quad a line:** the window holds the map in bank 0 only and the combiner fades each line
  towards a colour by the line's fade (vertex alpha = 1 - f, `GPU_INTERPOLATE`). The exact fog (a bank 7 copy and a
  second additive quad a line) took twice the VRAM and the fill. The colour is black at 60 % of the game's fade (the
  owner: the far floor just darker, not bluer, and not hidden); `SET floorfog N` (0-100) and `SET floorfogavg 1`
  (bank 7's average over the floor's pixels: navy in stage 2) to compare; neither saved.
- VramReserve() is now what the scene's models not yet in VRAM will take plus 32 KB (it was a fixed 800 KB, which left
  no room for a third level); a level that does not fit is tried again on later frames. VRAM free in stage 2 with the
  five levels: ~1 MB (374 KB with the old two levels and their fog copies).
- The owner's Special Stage 2 run on the 2DS: **56.0 fps** (tile runs 43.6), **45.1 with FORCE 3D** (35.3). This
  morning, before the audio work: 36.9 / 29.0.

## Runs of 3D scenes without the 2D state between them (perf/stereo-submit, 2026-10-23)

- Special Stage 2 records up to ~75 3D scenes a frame, one model each, mostly **in a row** (57 in a row in a capture).
  After every scene the draw loop put the whole 2D state back (program, attributes, buffers, combiner, depth,
  projection) and the next scene put the 3D one back: ~1.4 KB of commands and ~50 us of CPU a scene, twice in 3D.
- Now the 2D state comes back only before a 2D batch, and a scene that follows another sets only its own uniforms
  (screen centre, depth band, lighting). Both shaders are one binary (`renderer_shbin.h` from gpu.v.pica and
  scene3d.v.pica, DVLE 0 and 1; `tools/gen-shader.sh renderer a.v.pica b.v.pica`): citro3d uploads no shader code
  when the two programs share it.
- 2DS, the same frozen frame: command buffer 84-93 % -> 42 %, no eyes dropped. The owner's Special Stage 2 run:
  **49.5 fps with FORCE 3D** (45.1), **57.7** without (56.0).

## Session 5 hand-off (2026-10-23, evening): the Special Stage tour

Branches, stacked, each committed and pushed, none merged (the owner played Special Stage 2 on the 2DS and found it
good): `perf/floor-lerp` -> `perf/audio-core1` -> `perf/floor-lod` -> `perf/stereo-submit`. Merging the last brings
them all. Special Stage 2 run on the 2DS: 36.9 / 29.0 fps (3D) at the start of the session, **57.7 / 49.5** now.

A tour of the 14 Special Stage list entries on the 2DS (category 3: 0-6 the stages, 7-13 the Special Stage+ ones; fps
without FORCE 3D, sampled 15 s after the load, `tools/site.sh STATE`):

| Entry | fps | Seen by the owner | Issue |
|---|---|---|---|
| 1 (3 0) | fine | | |
| 2 (3 1) | ~58 | blue floor lines through the track now and then | #10 |
| 3 (3 2) | 42 | fine | |
| 4 (3 3) | 10-13 | very slow | #12 |
| 5 (3 4) | 37 | 3D models in the wrong depth order (looked like broken polygons) | #13 |
| 6 (3 5) | 37 | ramps: the floor through the arrow, the arrow seen from behind | #13 |
| 7 (3 6) | ~20 | every frame on the CPU: DEFORMED SPRITE | #11 |
| 1+ (3 7) | ~18 | every frame on the CPU: DEFORMED SPRITE | #11 |
| 2+ (3 8) | ~60 | | |
| 3+ (3 9) | ~58 | fine | |
| 4+ (3 10) | slow | as 4 | #12 |
| 5+, 6+ (3 11, 3 12) | 54 | 3D depth order; floor through the track | #13, #10 |
| 7+ (3 13) | 54 | palm trees in the wrong depth order | #13 |

- **#11** `DrawDeformedSprite` has no GPU command: the frame hazards to the CPU whole (layers, sprites, 3D, faces in
  software). The owner's chosen next step.
- **#12** Special Stage 4's floor colours change every frame (`floor changing`, `roto texture changing` in
  `SITE REFUSED`): the windows and the rotozoom textures never hold, the atlas reconverts each frame, ~36 ms of
  geometry.
- **#13** every 3D scene has its own slice of the depth range, later nearer (`Draw3DSceneGpu`, uniform `band`), so a
  model drawn later wins whatever its depth; coplanar faces (a ramp's arrow) fight in the depth test.
- **#10** the floor levels' one-pixel-per-texel sampling (or a line changing level) lets a floor line win over the
  track at some camera angles. Minor (the owner).
- Tools of this session: the DEBUG tab's CAPTURE button (`tools/capture.sh`), `SITE C3D` (pframe split, audio
  shares, music gaps), `load:` and `storage:` lines in the log, `SET floorwin/floorfog/floorfogavg/audioprio`.
- Measuring: `RUNPLAY` with no FTP polling during the run (each poll costs fps); `SITE RUN` gives the result with
  `music gaps`. The 30 s tour script lives in the session's scratchpad: per entry `SITE SCENE 3 N`, wait for the
  load (STATE answers with the old scene while the main thread loads: wait for the `load:` line or the new scene
  number), play, `tools/shot.sh`.
- Debug switches left on the console: `frameskip 0`, `force3d` as last set, `ufotime 1` (not saved); `ufonofall` off.

## INK_TINT on the GPU (feat/gpu-ink-tint, 2026-10-23, #5)

- The pause menu's grey (a full-screen `DrawRect` with `INK_TINT`) made every paused frame a CPU frame. The ink reads
  the screen, so a `BLEND_TINT` batch splits the GPU frame there (`C3D_FrameSplit`), queues a `GX_TextureCopy` of the eye's
  target (tiled RGB565, 240 x 400) into `sGrabTex` (256 x 512, same tile rows: 16-byte gap per tile row) and redraws its
  quads from it, opaque, through four combiner stages: `k*r`, `+ k*g`, `+ k*b` (`GPU_TEVOP_RGB_SRC_R/G/B`,
  `MULTIPLY_ADD`), `+ c`. Each stage clamps at 1, as the table caps at 255.
- Texel coordinates are the target's own: memory row = screen x, column = 240 - screen y (`uvscale` 1/256, -1/512). Tint
  quads are never shifted per eye (depth 0): they must read the place they cover.
- `TintModel` fits the table as grey `min(255, k*(r+g+b) + c)` and checks 256 samples (1.5 5-bit steps of slack); the
  Plus pause table is k = 256/680, c = 0; the engine's default is k = 1/3, c = 48. FXRuby's inversion is a
  blend of its own (`BLEND_INVERT`, below). Other tables (the pre-Plus pause menu's HSL) are refused (`INK TINT`, a CPU frame as before). `DrawRect` and `DrawCircle(Outline)` take
  it; faces and lines do not.
- `sGrabTex` (256 KB, VRAM, else the linear heap) is made at the first tint of a scene and freed with the scene.
- Checked in Azahar (Green Hill paused, frozen): GPU and CPU pictures match except a few greys one 5-bit step lighter on
  the GPU (combiner rounding); the GPU/CPU gap is the same as without the pause (parallax differences between shots).
- 2DS, Green Hill 1 paused: CPU 43.5 fps (frame 23.9 ms, draw 16.1) -> GPU **59.8 fps** (draw 0.6, flip 2.9, GPU drawing
  3.4 ms); FORCE 3D 59.8 fps (GPU drawing 7.0 ms), both eyes grey (`tools/shot.sh right`).
- Side effect: after a split, `cmdEyeKB` and the right-eye overflow guard count only the commands after it (an
  underestimate on pause frames, which are light).

## Layers waved line by line (perf/deformed-layers, 2026-12-22, #35)

- Lava Reef 1 in Encore Mode (`LRZ1Setup_StageLoad`) gives its two playfield layers and its two backgrounds a
  deformation table, so nearly every line has an x of its own. As tile runs: ~4500 quads a background, ~2000 a playfield
  layer, over `MAX_QUADS`: every frame went to the CPU (`QUAD LIMIT`). Mania Mode's Lava Reef 1 has no table (~1500 quads),
  nor have Encore's acts 2 and 3. The scene sweeps before this looked at loads and memory, not at the renderer's fallback.
- `EmitWave`: such a layer is drawn straight into a 512x256 VRAM texture (`Wave`, 256 KB, up to 4, made when first needed,
  freed with the scene) before the frame (`DrawWaves`, once for both eyes), then each band of lines with one x is a quad
  of it moved by whole pixels. Used from 1500 quads as tile runs, when it at least halves them, for lines within 8 pixels
  of their run's first one; no VRAM or slot: tile runs as before. Hydrocity 2 under water takes it too.
- Azahar: ~2100 quads for the whole frame, the picture identical to the software's (0 pixels of 3 frozen frames).
- Old 2DS, frame skip off, running right: 27-29 fps -> 56-60 (frame 36 ms -> 17-18), the picture identical there too. The
  other 26 Encore scenes, three samples each near their start: 55-60 fps, no CPU frame.
- Debug: `SITE REFUSED` says `waved layers N`; `SITE SET depthmode 2048` draws them as tile runs again.
- Parallax backgrounds take it too (2026-12-28, #44): Green Hill 1's water moves every line at its own speed, ~2400 quads and
  4.6 ms of an Old 3DS. The third way (`FIT`) cuts the runs where their lines no longer fit the 512 texture, and each run draws
  only the columns it needs. Moving frames of Green Hill 1 go from ~2900 quads to 1000-1500, Green Hill 2 from 2110 to 1184; the
  picture is identical to the tile runs' in both eyes. Old 2DS, 3D forced, one route right and jumping for 25 s (immortal):
  131-164 repeated pictures before, 25-29 now. (A recording that stood still at the spikes had said 8: look at the route.)

## The Phantom Ruby's effects (2026-12-23, #41)

- Green Hill 2's outro (and every cutscene with FXRuby) fell to the CPU twice over: its circle is `INK_TINT` with a table
  that inverts the colours (`INK TINT`), and its warp moves the lines of every layer up to ~160 pixels, past
  `WAVE_SPAN` (`QUAD LIMIT`).
- `BLEND_INVERT` (`TintInverts` checks the table): white quads blended with `ONE_MINUS_DST_COLOR`, `ZERO`. No copy of the
  screen, unlike `BLEND_TINT`; at depth 0, as it must cover the place it inverts.
- `EmitWave` tries a second time with a 1024x256 texture (512 KB) and lines up to 280 pixels from the run's first, for
  layers over 4000 quads as tile runs. The four layers of Green Hill's cave take 2 MB; 1.1 MB of VRAM is left, 0.6 with 3D.
- Azahar, `SCENE 7 3`: 1900-3000 quads (4200 with FORCE 3D), no CPU frame; Angel Island, the SSZ time warp and Egg Reverie
  neither. Frozen frames against the CPU's: the waved layers are identical. What differs: the circle's rim (64 sides),
  rotated sprites (as before) and the ruby's flash, whose first frames lie outside their 256x128 sheet (the CPU reads
  what follows it in memory, the GPU draws nothing).
- Old 2DS, `SCENE 7 3`: the inversion and the warp went from 22-27 pictures a second (126 CPU frames in the scene) to 47-56
  (none); Chemical Plant 1's start too (32 a second, 73 CPU frames, now none). The other eight scenes of the Cutscenes category run
  at 57-60 with no CPU frame. The scene sweeps before this did not include that category.

## DrawDeformedSprite on the GPU (feat/gpu-deformed-sprite, 2026-10-23, #11)

- UFO_Plasma (Special Stages 7 and 1+; also OOZ's smog) draws its sky with `DrawDeformedSprite(..., INK_MASKED)`:
  every row of the clip samples a 128x128 sheet along the game's scanlines, wrapping, across the whole screen, only
  where the screen holds the mask colour (index 0xDB, green in every bank). It was a hazard: every frame to the CPU.
- `CMD_DEFORMED` records the sheet, ink, alpha and the clip rows' scanlines (as a layer); the software replay puts them
  back. The GPU draws it like a rotozoom layer from a texture: RotoTex takes a sheet as its source too (`RotoSrc`, a
  copy per palette bank its lines use, no hot colours), one quad a line, in the command's ink (`EmitDeformed`).
- Masked inks drew quad by quad (a later quad would see the stencil an earlier one changed). Batches of one quad a line
  (`Batch::disjoint`, every RotoTex batch) go in one draw: the plasma's 240 lines one by one took ~10 ms of submit
  and 95 % of the command buffer.
- The mask's second pass judged the floor windows' lines by texture times vertex colour, and their vertex alpha is now
  the fade (1 - f): no fogged floor line counted as the mask colour and the plasma showed nowhere on the floor. The
  compare takes the texel alone for the floor batches (`SetCompareTexEnv(mask, texOnly)`).
- 2DS: Special Stage 7 ~18 -> ~60 fps, 1+ ~19 -> ~60 (all frames on the GPU, the picture as the CPU's). With FORCE 3D
  7 runs ~31 fps: the GPU is the limit (~21 ms for two eyes of a mask frame).

## Special Stage 4: animated tiles and one faded copy (perf/ss4-palette, 2026-10-23, #12)

- Not the palette (two dumps a frame apart: no entry changed): UFO_Water rewrites tiles 712-775 every frame
  (`DrawAniTiles`), used only by the small rotozoom layer (the water ceiling, 16x16 tiles). The tileset's epoch
  (`sTileEpoch`) is global, so the floor windows, which never use those tiles, were rebuilt every frame and never drawn
  (`floor changing`), and the water's texture never held (`roto texture changing`): tile runs, ~13 fps.
- The floor windows keep the base tiles their map uses (`FloorWin::tileUsed`) and count only those
  (`sTileChanged`, the tiles whose pixels changed this frame): `tileGen` replaces the epoch in their hash.
- A RotoTex up to 256x256 is rebuilt at once, every frame if need be (bigger ones still wait for a change to hold).
- In a Special Stage whose banks are fades (the floor's check, `FloorFadeReady`), a rotozoom layer keeps a bank 0 copy
  only and its lines fade like the floor windows' (`Batch::fade`: the floor's combiner): one copy rebuilt a frame
  instead of six. Stage 2's small floor goes the same way (its fog now the floor's, black at 60 %).
- 2DS: Special Stage 4 ~13 -> ~58 fps, the picture as the CPU's. Special Stage 2 run unchanged (57.9 / 50.0 with 3D).

## 3D scenes' depth bands span their own depth (fix/3d-depth-bands, 2026-10-23, #13)

- Each 3D scene has its own band of the depth range (later scenes nearer: the software draws a scene over the earlier
  ones, and the game orders them back to front). Inside the band z / w was linear in min(Z, 65536): every face of a
  model farther than Z 65536 (the player is at ~41000) got the same depth and the last triangle drawn won: columns,
  plants, palm trees and ramps showed their back faces (seen by the owner in 5, 5+, 6, 7+).
- Now the band spans the scene's own depth: its instances' Z (`world[11]`) +- their models' reach (`GModel::radius`, the
  farthest vertex in any frame, times the matrix's Z row length). Same shader: the uniform's base and slope map
  [zmin, zmax] onto the band. Bands are 1 / the frame's scene count (not MAX_DRAW3D): the shader's 24-bit floats left
  only a few hundred steps in a band of 1/256.
- Checked on the 2DS on frozen frames of 5, 6 and 7+: the GPU's models as the software's (`SET gpu3d 0`). The
  Special Stage 2 run with FORCE 3D unchanged (49.8 fps). Not yet seen by the owner; ramps' arrows (coplanar faces)
  not caught on a frame yet.

## Tour after the fixes; a hang to look at (2026-10-23, late)

- All 14 Special Stage entries at ~60 fps on the 2DS without 3D (sampled 15 s after each load, the player standing):
  this morning 4 / 4+ ran at ~13 fps and 7 / 1+ at ~18-20.
- Special Stage 7 with FORCE 3D: ~31 fps, `gpu draw` ~21 ms. The `gpuskip` kinds and `depthmode 16` (no mask passes)
  did not move that number on a frozen frame, so it may be stale or not in the batches: to measure again (`SITE C3D`,
  `SITE TIMES`, frames GPU/CPU in `SITE STATE`).
- **The 2DS hung** (ping answers, the game's FTP does not) right after, on a frozen Special Stage 7 with FORCE 3D:
  `SET gpuskip 16/4/8/2/1/0`, then `SET depthmode 16` (answered), then `SET depthmode 0`, `FREEZE 0`, `INPUT 0` (no
  answer). The same sequence in Azahar did not hang. Suspect a libctru panic (the GPU command buffer, as in session 3)
  or the mask frame with 3D on the console. After the owner's power cycle: `debug/log-prev.txt`'s last lines,
  `/luma/dumps/arm11/` (PC/LR with addr2line), then repeat the sequence step by step.
- **Follow-up (evening, no power cycle):** the 2DS answered FTP again by itself hours later, still in Special Stage 7,
  in CPU mode at ~20 fps (`why CPU MODE`). `debug/log.txt` has no gap longer than a minute up to its last line (the
  switch to CPU mode), and no new crash dump: the game never stopped. What hung was the remote control, not the game
  (the FTP thread starved, or a command waiting on the frozen frame), and something in that sequence turned the
  renderer to CPU mode. Copies in `debug/hang-2026-10-23/` (gitignored). To try: the same sequence with `SITE STATE`
  between steps, watching which one stops the answers.

## Session 6 (2026-10-23/24): production builds, the updater, memory, a heap overflow

Released as betas `v0.1.0`, `v0.1.1`, `v0.1.2` (GitHub releases, `.github/workflows/build-release.yml`).

- **Production builds** (`DEV_TOOLS=0`) drew everything on the CPU (the `DEV_SW_*` macros were constants: GPU off) and
  had no bottom screen. `RSDK/Dev/CTR/Port.{hpp,cpp}` holds the player's options in every build (frames, renderer,
  fps, hud, tab, auto update, betas; `port-settings.ini`, the dev switches in the same file; the game's own
  `Settings.ini` stays apart, and the SD ignores case: `settings.ini` would have overwritten it), a frame counter, the
  TOP HUD option, the restart after an update and the shared network (`NetAcquire`). `BottomUi` draws GAME, OPTIONS,
  UPDATES in every build and DEBUG with the dev tools. The dev builds start in GPU mode too.
- **Version from git** (`tools/version.sh`, as ../zelda-tmc-3ds): `PortVersion.h` generated by `build_3ds.sh`, in the
  CIA (major/minor/micro) and the SMDH; the script drops the objects that include it when it changes.
- **The updater** (`Updater.cpp`, `UpdateManifest.cpp`, from ../zelda-tmc-3ds): GitHub's release list over HTTPS (curl
  8.4, mbedTLS 2.28, jansson from the portlibs), the CA set built in (`3ds/update-ca.pem` trimmed to the roots GitHub
  chains to: USERTrust ECC for api.github.com, ISRG Root X1 for the downloads; 14 KB instead of 184), the CIA's SHA-256
  checked, installed over the running title, restart in 10 s. 32 KB buffers (curl ran out of memory with 128 KB on the
  2DS: `curl=27`). The check starts after the engine and the GPU recorder hold their memory. Checked on the 2DS:
  3.0 MB at 108 KB/s, installed, restarted into v0.1.1.
- **Network**: 256 KB socket buffer on the Old 3DS (1 MB on the New 3DS), as ../legend-of-doom-3ds; with 1 MB the 2DS
  had no network ("NO NETWORK SERVICE"). DEBUG has an FTP switch (on, off, retry). `tools/fbi-install.py` sends a CIA to
  FBI's remote install when the game's FTP is down; or upload to `/cias/` with ftpd.
- **v0.1.0 drew every frame on the CPU**: the recorder asked for its buffers at the first frame, while the updater's
  check held curl's memory, and gave up for good. Now `GpuFrame::Reserve()` at boot (after the FTP server) and a failure
  is retried 5 s later.
- **Memory**: the engine is built as revision 2 (Mania Plus) instead of v5U: the Legacy engine's arrays (Sonic 1/2/CD:
  graphicData 4 MB, layouts, scripts, object lists) were 12 MB of bss Mania never uses. The storage pools are sized on a
  sweep of 86 scenes on the 2DS: STG 20 MB (most 16.4), MUS 7 (6.0), SFX 13 (11.4), TMP 7 (5.5), STR 512 KB (250). The
  old sizes overflowed (STG in a Special Stage, MUS in Press Garden: a refused allocation is a NULL the engine does not
  check; the music load now checks and logs). The v5U engine no longer fits with these pools (the game quits at boot).
- **Stardust Speedway 2 (the Metal Sonic race) crashed** every time, since the original 3DS port: the scanline table
  had 240 entries, but vertical-scroll layers and their callbacks index it by column; `SSZ2Setup_Scanline_BGTower` wrote
  past the end over the next heap chunk, and whichever thread freed memory next crashed (`_free_r`, in the FTP thread's
  `poll` or the music). Now max(width, height) entries, as the PC render devices; the recorder and the software layers
  copy a vertical-scroll layer's entries by column. Found with `SET heapcheck 1`: the heap's chunks walked every frame
  and at every loading step, the first broken one logged with the one before (here 3848 bytes = 240 x 16, with
  scanline-shaped words past it).
- Tools: `SET heapcheck 1`, `SET music 0`, the DEBUG FTP switch; `tools/scene-sweep.sh` (load every scene, log
  each load's pools; stops if the game stops answering), `tools/ss-tour.sh` (the Special Stages, fps and the floor's
  reason every 5 s).
- The title at 33 fps on the 2DS was FORCE 3D left on (saved) by an earlier test: 59.9 with it off.

## onScreen with recorded draws, stereo edges (2026-10-28, #19, #21)

- **`validDraw` / `onScreen` under the GPU renderer.** A recorded draw call returns before the software drawing that sets
  `validDraw` (which becomes the entity's `onScreen`), so every entity's `onScreen` was 0. EncoreIntro's
  `AIZEncore` step waits for `ruby->onScreen` and hung (#19; with `SET gpu 0` it went on). `GPUFRAME_REC_V` now sets it for
  recorded sprites, rectangles and rotozoom sprites when the software would have drawn them (visible ink, box inside the
  clip). **Not covered:** lines, circles, circle outlines, faces and deformed sprites still never set it. Nothing known
  depends on them; if an object that "never leaves" or "never appears" turns up with the GPU renderer, look here first.
- **Stereo edges (#21).** A layer shifted by its depth leaves bare columns: the basic and horizontal-scroll emitters draw
  `EdgeMargin()` pixels past each edge now; full-screen fills and rectangles keep depth 0. Rotozoom, vertical-scroll, soft
  layers, Special Stages and the title are not covered.
- **Draw groups in stereo.** Group 12 is the players' high group (`Zone->playerDrawGroup[1]`, used by cutscenes): it stays
  on the playfield; groups 13 and up (HUD) come forward.

## Rotozoom planes as perspective quads (perf/title-roto, 2026-10-28)

- The title with 3D on ran at 30-35 fps on the console (24-32 ms a frame): the GPU took 18-23 ms, almost all of it the
  rotozoom layers' line quads (clouds 120 lines, island 72, the island's four hot-colour passes: ~950 quads of 400 x 1
  for both eyes, ~20 us each whatever their height; `SET depthmode 32768` vs merged: 949 -> 745 quads, 22.7 -> 18.2 ms).
- A first attempt merged up to 16 lines whose ends lay on a straight line into one affine quad. It cost 4 ms of CPU
  (int64 divisions) and **sheared the island's near rows**: lines whose texel step changes make a trapezoid in texture
  space, and the quad's two triangles map it differently on each side of the diagonal.
- Now: a plane seen at an angle maps screen line y to texels (A + B x) / q(y) with q linear in y (q = 1 / the line's
  texel step). A run of lines shares one quad while every line between the first and the last stays within 1/4 texel of
  that projective interpolation; each vertex carries w = 1 / q and the PICA interpolates the texture coordinates with
  perspective, exactly. The stereo disparity (RotoLineDepth, linear in q) is per vertex too. Program `roto.v.pica`
  (DVLE 2 of renderer_shbin.h; vertex colour bytes = w high, w low, disparity * 8 + 128), `Batch::proj`. Runs end at a
  palette-bank change, a texel-unit change or where the layer wraps; the longest run is found by doubling and halving.
  `SITE REFUSED` ends with `roto WxH N lines M quads` per texture.
- Title, console, FORCE 3D, FRAME SKIP off: island 72 lines -> 1 quad, clouds 120 -> 7; GPU 18.2 -> 12.5 ms, roto
  emission 5.0 -> 1.7 ms; 30-35 -> 57-60 fps (2D stays 60). Frozen frame against the CPU: fewer differing pixels than
  one quad a line. Debug: `SET depthmode 32768` one quad a line, `2048` no hot-colour passes.
- Only layers (not sheets, not the Special Stage's faded lines) take this path.

## The sound mixer's bursts (perf/cpu-bursts, 2026-12-28, #44)

- The mixer's thread runs over the game on its core, and it filled a buffer of 60 ms at a time with float loops: with five sounds
  at once it kept the core for 9-11 ms, every 60 ms. In `SITE SLOW` it showed as 9 ms more in whichever stage it fell on.
- Now: the same 180 ms queued as nine buffers of 20 ms, and integer loops (`Audio/CTR/CTRMix.hpp`; `tools/mixer-test/run.sh`
  compares them with the float ones on the PC: at most 3 of 32767 apart). At most 1.1 ms in one go.
- Old 2DS, Green Hill 1, the same route, passes over 25 ms in ~22 s: 28 -> 2; repeated pictures 8 -> 2-4, with 3D forced 37 -> 5.
- `SITE PACE` says the mixer's longest burst, `SITE SLOW` its time in each pass and the sounds playing. Measure with `SET csv 0`.

## Next steps (suggested order)

Pending work is tracked in the GitHub issues (tinaut1986/RSDKv5-Decompilation); in short:

0. Special Stages: the GPU time of a mask frame with 3D (Special Stage 7: ~21 ms for two eyes), #13 the 3D
   scenes' depth order (merged in v0.1.2, the owner's look pending), #10 the floor through the track; Special Stage 4
   at 12-14 fps once after the merge, not repeated (`SITE REFUSED` says what changes in the floor if it comes back). What is left of a 3D frame (~20 ms on the 2DS: logic ~3.5, recording ~2.5, geometry ~5, the two
   eyes' submit ~5).
1. #1 Save states tab (the owner wants it to reach spots quickly; `SITE GOTO` kills the player far away: the camera
   bounds do not follow).
2. (#5 INK_TINT: done, session 6.)
3. #7 Special Stage: 60 fps turning and with 3D; the second stage's floor over 6000 quads goes to the software
   (~9 ms); 1/32-texel floor coordinates leave a few wrong pixels (1/64 with an offset).
4. #3 language, #4 bottom-screen themes (#2 the updater and #8 production builds: done, session 6). A stable release
   (merge into `main`, tag there).
5. Sweep every zone in GPU mode (Azahar for pictures and `SITE REFUSED`, the 2DS for timings) and fix by frequency.
6. Sprite atlas: evict least used entries instead of emptying it (retries are rare since the shelf fallback).
7. Stereo elsewhere: per-band depths done (feat/layer-depth); tune `stereofar` with the owner on the New 3DS
   (6 px) with the owner on the New 3DS.

## Lessons (read before touching this)

- **Loads: open the data pack once** (2026-10-26, `Reader.cpp` `LoadPackFileWhole`). Opening the 200 MB `Data.rsdk`
  anew for every file and seeking into it cost ~90 ms a file (the card reads ~9 MB/s, `SITE READTEST`); the engine's
  1-2 million byte-sized reads and byte-by-byte decrypting did the rest. One FS handle, each file read whole and
  decrypted once: Green Hill 1 18 s -> 4 s. The `load phases` log line says where a load's time goes.
- **`C3D_SyncTextureCopy` / `C3D_SyncDisplayTransfer` are not synchronous** outside a frame: they end in
  `gspWaitForEvent(PPF, false)`, which returns at once when an earlier PPF (the last frame's display transfer) was never
  waited for. Before the CPU writes the staging buffer again, `C3DPresent::StagingWait()` (2026-10-26, #10): without it
  a model's triangles got its colours, Special Stage 4's fish became spikes, floor lines went missing, now and then and
  never in Azahar. Found with `SITE MODELCHECK` (VRAM against what was uploaded) on a loop of scene reloads.
- **Linear memory is the scarcest thing** (240 KB free with the 256 KB GPU command buffer): new GPU buffers go to VRAM
  when only the GPU and the transfer engine touch them (the soft-layer texture moved there). The heap is ~51.8 MB used
  in a stage: avoid big mallocs at run time (the CIA installer now uses a static buffer).
- **`make` misses included .cpp files** (CTRRenderDevice.cpp is included by Drawing.cpp, CTRInputDevice.cpp by Input.cpp,
  CTRAudioDevice.cpp by Audio.cpp): after changing them, touch the includer or `rm -rf bin`. Headers are not tracked
  either.
- **A heap crash in `_free_r` is rarely where it shows**: the thread that frees next pays. `SET heapcheck 1` finds the
  chunk written past its end. Buffers indexed by screen position need max(width, height) entries (vertical-scroll
  layers use columns).
- **Memory is the budget for every new feature** (80 MB mode, ~52 MB of heap in use): the network buffer, curl's buffers
  and the GPU recorder fought for the last megabyte. Reserve the renderer's buffers at boot; size buffers for the 2DS
  (Old 3DS) first.
- **A scene request sent while the title screen reloads is lost** (`SITE SCENE` from the title): scripts must check
  that the load happened and send it again.
- **Long scripted Azahar runs froze the owner's PC**: keep Azahar runs short; long sweeps on the 2DS over FTP.
- **FORCE 3D and other switches are saved**: turn measurement switches off afterwards.
- **Stereo**: 2D batches must shift by whole pixels (fractions move 1-pixel quads' samples onto the next atlas cell).
- **The GPU command buffer** overflowing panics libctru (a frozen console): watch `cmdbuf N%` in `SITE STATE` after
  anything that adds per-draw uniforms (the second Special Stage with 3D reaches ~90 %; the right eye is dropped rather
  than overflow).
- **`currentScreen` has already moved on** when `FlipScreen` runs (the draw loop does `currentScreen++`). Replays must
  set `currentScreen = &screens[0]` (they do now); anything reading screen state after the draw loop must use `screens[0]`.
- **Do not change `SCREEN_XMAX`** (tried 1280 -> 400 to free linear memory): the top screen came out garbled/blank even
  after a clean build. Reason not found. It is reverted. Free memory another way.
- `make` does not rebuild objects when a `-D` changes; `build_3ds.sh` wipes `bin/` when `DEFINES` change (stamp
  `bin/.defines`). After switching branches also run `rm -rf bin`.
- **CPU writes to VRAM crash an installed title** (data abort in `memcpy`). VRAM is for render targets/textures filled by
  the GPU or the transfer engine only. Atlases are therefore in linear memory.
- citro3d state is sticky across frames: the present path turns blending off and sets its own program/attributes each
  frame; citro2d (`BottomUi`) calls `C2D_Prepare()` and sets alpha blending itself. Re-apply state after anyone else's frame.
- citro2d text needs a higher z than the rectangles it sits on (modal dialog bug).
- `C3D_FrameBegin(C3D_FRAME_SYNCDRAW)` waits for a vblank (up to 16 ms): never use it. `C3D_FrameBegin(0)` already waits
  for the previous GPU frame, so atlas cells can be rewritten after it.
- The GPU command buffer (`C3D_Init`) overflowing makes libctru panic in `GPUCMD_AddInternal` (svcBreak): on the console
  a frozen 2DS. 128 KB now; per-instance uniforms of the 3D scenes filled 32 KB.
- On the 2DS, `GPU_DOT3_RGBA` writes its result to RGB only, not to the alpha (read it with `GPU_TEVOP_A_SRC_R`).
- Azahar does not reproduce the stencil here: masked inks can only be checked on the console. Everything else (pictures,
  crashes, panics with PC/LR in its log) can be checked in Azahar (`tools/azahar.sh`).
- A refused frame must undo what it queued (atlas stamps), or cells keep stale content; a cache keyed by packed fields
  must give each field enough bits (sprY needed 16: sheet 0 is the whole tileset as one column).
- The bottom screen is the citro2d UI now; the libctru text console is only a fallback and must never print past row 29
  or the 40th column (it scrolls).
- Linear memory is the scarce pool. `__ctru_linear_heap_size` is 5 MB now (`main.cpp`), heap size 0 (automatic: the
  Old 3DS cannot give a fixed 52 MB). Atlases (1.5 MB) + two vertex buffers (0.65 MB) + staging 0.25 MB + C3D buffers.
- The engine's fps counter in the dev tools counts passes of the loop, not drawn frames; `skipped` says how many passes
  skipped drawing.
- Old 3DS vs "2DS": the owner's `.141` console is an Old 2DS (Old 3DS CPU). New 3DS numbers would differ a lot.
