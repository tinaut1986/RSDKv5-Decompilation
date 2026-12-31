# PS Vita port

Started 2026-12-06 on `feat/vita` (cut from `release/v0.4.14`). Goal: one engine for both consoles, so the 3DS work
(GPU renderer, 3D scenes on the GPU) carries over, and a VPK next to the CIA in the same releases. The existing Vita
port (SonicMastr's, 2022-2023) draws everything on the CPU and its Special Stages run at 5-20 fps; its author said in
its release thread that the renderer could not be improved. Its Vita platform code was the reference for this first
step (credit it in the README when the port ships).

## State

- **Step 1 (done, Vita3K only):** the stock software renderer, game logic linked in, engine revision 2 (Mania Plus's
  own, as on the 3DS). Title screen, Green Hill and Special Stage 1 run in Vita3K. Nothing measured on the console yet.
- **Step 2 (done, on the console 2026-12-06):** the Vita's own render device on raw SceGxm (`Graphics/Vita/`), with
  the 3DS's recorded frame (`GpuFrame`, built where `RETRO_GPUFRAME` is set: 3DS and Vita) and a GPU renderer of its
  own (`Graphics/Vita/GpuRender.cpp`). SDL2 is only audio, input and events. Clocks raised to 444/222/222/166 MHz
  (CPU, bus, GPU, crossbar). On the PCH-1000: Green Hill 1 at 60 fps, Special Stage 1 at 56-60 fps (SonicMastr's CPU
  port: 5-20), every frame drawn by the GPU; the renderer's CPU part costs ~0.3 ms (Green Hill) to ~2.5 ms (Special
  Stage) a frame, the GPU waits ~0.1 ms.
- **Next:** the inks the GPU path refuses (TINT, MASKED, UNMASKED), lines and circles (a Special Stage frame with a
  CIRCLE OUTLINE goes to the software), the 3D scenes as GPU instances, video YUV in a shader; every zone checked;
  the CPU fallback shows a black screen on the console (fine in Vita3K): only matters without shaders, which the VPK
  now ships.

## The GPU renderer

Why raw SceGxm and not vitaGL: vitaGL builds its fixed-function shaders at run time with the system's Cg compiler
(`ur0:data/libshacccg.suprx`) as well, so it saves nothing on that front, and VitaWaker's GXM code is already proven on
the owner's console with less overhead.

- **Shader programs**: Cg sources in the code, compiled on the console by `libshacccg.suprx` (thread with a 1 MiB
  stack) the first time, and cached by the source's hash: `app0:shaders/<hash>.gxp` (shipped in the VPK), then
  `ux0:data/SonicMania/shaders/<hash>.gxp`. Plan: run once on a console that has the compiler, copy that folder into
  the VPK, and players need no compiler. Without programs the device falls back to the CPU: the software framebuffer
  scaled to the screen (nearest) with `sceDisplaySetFrameBuf`.
- **Data stays 8-bit**: sprite sheets (U8 per surface), the tileset (one 1024x1024 U8 texture: 4096 tiles of 16x16,
  the four flips included) and every layer's tile map (U8U8, entries 0xFFFF empty) are index textures; the palette (8
  banks, 256x8 RGBA a frame) and the line banks (256x1, `gfxLineBuffer`) are small per-frame textures, so the water
  line and palette flashes cost nothing.
- **One primitive**: an "affine box", a screen rectangle whose fragments read source position `a0 + dx*x + dy*y`,
  discarded outside a source rectangle (sprites) or wrapped (layers, deformed sprites). Horizontal-scroll layers are a
  quad per run of lines that continue each other, vertical-scroll ones per run of columns, rotozoom layers (the
  Special Stage floor) per run of lines with the same deform, rotozoom sprites one box from DrawSpriteRotozoom's own
  arithmetic, faces a fan clipped on the CPU.
- **Inks**: NONE, BLEND, ALPHA, ADD, SUB as fixed blending; FillScreen as a multiply pass plus an add pass; MASKED /
  UNMASKED with the stencil (the scene closed to compare the picture with the mask colour); TINT in rects and circles
  (the pause menu's grey, the Phantom Ruby's inversion in Lava Reef 3 and Egg Reverie): the scene is closed and the
  covered pixels read the picture, rounded to RGB565, through the game's 65536-colour table (a 256x256 RGB565 texture
  copied once a frame). Paused in Lava Reef 3, PIXEL PERFECT: 20.1 ms of GPU time against 15.8 playing. A frame the
  GPU path cannot draw (a tinted line, a rotozoom flipped in Y) is refused and the software replays it
  (`debug/gpu-log.txt` says why): on the console that frame shows black, so every refusal is a bug to fix. Lava Reef 3
  was black until TINT (the Ruby's circle, radius 0, is drawn in every frame).
- Picture: 424x240 RGBA8, scaled to 960x544 with a sharp-bilinear shader.
- Precision: colours are `half` (FP16) in the programs, positions and texel addresses `float` (they need FP32).
- GPU time (`gputime 1`, 2026-12-07, FP32, the player standing at the start): Green Hill 1 5.6 ms a frame at 424x240,
  22.1 ms in PIXEL PERFECT (960x544: the GPU is that mode's limit, ~34 fps without frame skip), Special Stage 1 6.4 and
  26.5 ms; the display pass 5.3 ms (with the FPS counter's overlay on). Twice that at 111 MHz. FP16 colours: -2-3% on
  the picture, -7% on the display pass; FX10 +15%. Runs repeat within 1%.
- The display pass in PIXEL PERFECT: the sharp-bilinear program cost 3.6 ms at 960x544 (its arithmetic: point
  sampling changed nothing); at 1:1 and 2:1 a plain copy program draws it in ~0.6 ms (4.47 -> 1.39 ms with the scene's
  own 0.8). The FPS counter's overlay pass adds 0.5 ms (the whole 480x272 canvas, blended).
- Where PIXEL PERFECT's GPU time goes (Green Hill 1, 21.7 ms): the tile layers 20.3 ms, the sprites 0.3 ms. Each
  layer is a screen-wide box whose every pixel reads the layout, the tile, the line's bank and the palette, and is
  discarded where the layer is empty; the 3DS draws a quad per non-empty tile from palette-applied cells instead.
  Since then HSCROLL and BASIC layers are drawn only over their non-empty tiles (`LayerSpans`: a box per run of
  non-empty tiles in each tile row; `layerspans 0` for the old boxes): Green Hill 1 21.7 -> 17.6 ms, Chemical Plant 1
  21.0 -> 16.7 ms (PIXEL PERFECT, 222 MHz). What is left is overdraw of non-empty tiles at four reads a pixel.
- Depth frames (`Render`): every command gets a depth by its place in the frame (later nearer). The HSCROLL and BASIC
  layers' fully opaque tiles (no index-0 pixel, `sTileOpaque`, kept with the tileset) are drawn first, by a layer
  program without `discard` and with depth writes; then the frame in its order with the depth test (no writes) and the
  layers' other tiles. The GPU's hidden-surface removal shades only the nearest opaque tile and drops the farther
  layers and sprites under it. Blends stay right: whatever a blended draw lands on was drawn before it, or is an opaque
  tile nearer than it, which hides it anyway. Only the commands before the first masked ink (it closes the scene to
  read the picture) or 3D scene take part; the rest draw as before. The commands' depths sit at 0.998 .. 1, above the
  3D scenes' slices, which turn the depth test off. Green Hill 1 17.6 -> 13.5 ms, Chemical Plant 1 16.7 -> 11.7 ms,
  Studiopolis 1 36.0 -> 23.6 ms (its screens come after its layers), Special Stage 1 26.9 -> 23.6 ms (the sky and
  clouds before the floor), Chemical Plant 2 20.7 -> 16.4 ms, Stardust Speedway 2 (Metal) 25.7 -> 21.4 ms (PIXEL
  PERFECT, 222 MHz). `layerdepth 0` to compare, `skiplayers N` to leave out the
  layers of the kinds with their bit set (HSCROLL 1, VSCROLL 2, ROTOZOOM 4, BASIC 8).
- What the layers cost is the program's chain of reads, not memory speed: the tileset, tile maps and sheets in CDRAM
  instead of LPDDR changed nothing (Special Stage 1 23.59 ms both, 2026-12-08). `gxm:` lines in the log say when a
  block went to the other pool because its own was full.
- Waved layers (`EmitWave`, 2026-12-22, issue #35): Lava Reef 1 in Encore Mode gives every line of its four layers an x
  of its own (`LRZ1Setup`), and each went line by line through `LayerSpans`. Such a layer (48 bands of lines or more, and
  twice what its tile rows make) is now read from its flat window, one box for the lines that follow one another, each
  line's x in a texture (`kWaveF`). On the console, standing: wide view 46-47 -> 59.9 fps, PIXEL PERFECT 39 -> 59.9 (7640
  quads -> 50); while moving 58-59.7 and 59.9: what is left in the wide view are single stalls of 20-40 ms outside the
  renderer, cause not found. `layerwaves 0` for the old way. The old way also read some of those lines one texel to the
  left (a box one line high is too thin to interpolate exactly): the layer program's source now points at the middle of
  the texel, and both ways match the CPU's picture. Drawing the layer straight into a texture first (as the 3DS does)
  reached only 50 fps in PIXEL PERFECT.
- The debug files (`debug/*.txt`, `*.req`) are looked for by a thread (`WatchFiles`): the main loop opened them all two to
  four times a second, in the released builds too, and lost a refresh now and then for it (wide view, standing: 59.7 ->
  59.9; Green Hill 2 Encore, moving: 48-57 -> 58-59, single runs).
- BASIC layers (2026-12-22, issue #30): each tile row takes its x from its first line on screen, and rows wrap at the
  layer's height, as the software and the 3DS do. The whole layer used the top line's x: Press Garden 1's far background
  (three bands with their own speed) jumped sideways as the camera went up or down.
- Tile quads (`LayerSpans`, 2026-12-08): the HSCROLL and BASIC layers' non-empty tiles are drawn as a quad each whose
  source coordinate is already the tile's pixel in the tileset (`kTileF`: the tileset, the line's bank and the
  palette; the layer program also read the layout and worked out the wrap and the place in the tile). Only for tile
  rows that a run of lines with one scroll covers at least `tilequads` lines high (4 by default): a layer scrolled line
  by line keeps the boxes, or it would be a quad per tile and line. Up to ~2000 quads a screen-filling layer at
  960x544: the frame's vertex memory went from 24000 to 64000 vertices. PIXEL PERFECT, 222 MHz, GPU time a frame
  (`tilequads 0` -> 4): Green Hill 1 13.5 -> 6.2 ms, Chemical Plant (`1 3`) 16.4 -> 9.8, Studiopolis 1 23.6 -> 14.8,
  Mirage Saloon 1 12.9 -> 6.7, Special Stage 1 23.6 -> 17.7; the game's CPU time unchanged (Studiopolis 1.6 ms both).
  Without `gputime`: Green Hill 1 59.5 fps, Chemical Plant 59.8, Studiopolis 1 59.9, Special Stage 1 53.1 (frame skip
  off). Pictures checked against `tilequads 0` on the console.
- Flat windows (`FlatWin`, 2026-12-08): the rotozoom layers (the Special Stage floors, the title's island) were the
  rest: Special Stage 1's floor 11.3 of its 17.7 ms (`skiplayers 4`). Each one now has its pixels written once from
  its map and the tileset into an 8-bit repeating texture, the whole map when it fits (the island, Special Stage 2's
  small floor) or a 2048x2048 window of it (the 512x512-tile floors; map pixel (x, y) at (x, y) modulo 2048, so a move
  writes only the cells that enter), and a line reads one texel, its bank and the palette (`kFlatF`). The window takes
  the runs of lines from the narrowest (near) up while their union stays 512 px smaller than it, and moves, centred on
  it, when one of them leaves; the others keep the layer program. Two copies, as the layouts; cells rewritten when
  their map row or tile changes. Up to 2 layers (16 MB at most). PIXEL PERFECT, GPU time (`flatroto 0` -> 1): Special
  Stage 1 17.7 -> 11.7 ms, Special Stage 2 26.1 -> 14.4; the game's CPU time unchanged (2.1 ms). Without `gputime`:
  Special Stage 1 59.9 fps, Special Stage 2 59.8.
- Rotozoom layers in the depth frames (`rotodepth`, 2026-12-10): Special Stage 4's sky (an HSCROLL layer of the whole
  screen) cost 9.5 of its 20.6 ms of GPU time though the ceiling and the floor hide most of it. The rotozoom layers
  before the frame's first 3D scene now go into the depth frame's first pass, ahead of the other layers' opaque tiles:
  a layer with no transparent tile (`RotoOpaque`, counted per map row) without discard, the others with it, and the
  pixels they cover are not shaded (in the first pass the discards settle before the tiles behind arrive; in the
  frame's order the ceiling did not help). PIXEL PERFECT, GPU time (`rotodepth 0` -> 1), same pictures: Special Stage 4
  19.2 -> 14.9 ms, Special Stage 1 11.6 -> 10.1, Special Stage 2 14.4 -> 12.7. With the overlay drawn over its own
  rows only (`VitaUi::OverlayRows`: the whole canvas blended over the screen cost 1 ms with just the FPS counter),
  Special Stage 4 plays at 59-60 fps (48 before); its CPU side is then the limit (game 6 ms, present 10.5 ms, half
  of it the layers' quads: `EmitLayer`, `LayerSpans`, `Box`).
- Special Stage 4+ (2026-12-10), the owner's worst spots (45-54 fps; the floor mostly void, the sky under it):
  - CPU: the flat window sorted the rotozoom runs (a line each on a perspective floor) by an insertion sort over the
    84-byte runs, ~4 ms a frame; now a sort of keys (present 13.3 -> ~7 ms).
  - Discard is what costs the GPU, not the pixels: a full-picture colour box costs 0.34 ms blended (`testfill`), and the
    sky's cost did not move when its single-colour tiles became colour boxes. Drawing the floor without discard
    (`forceopaque 8`, wrong picture) took the GPU 17.0 -> 11.0 ms; blending its transparent pixels away instead of
    discarding them gave 1.6 ms, drawing the sky before the rotozoom layers made it worse.
  - `RotoLineSpans`: a rotozoom line (a run of one line) is split by the tiles it reads: stretches over opaque tiles
    without discard, over clear ones (the void: empty entries) not drawn, the rest with discard; a quarter-pixel guard
    with discard where the kind changes. The walk goes over 8x8-tile blocks (`RotoBlocks`: opaque / clear / mixed, worked
    out when a line reads them, unknown again when the engine rewrites their rows or a tile changes) and only a mixed one
    tile by tile; a layer with few lines split rests 30 frames (the ceiling has holes everywhere). Opaque stretches are
    batched first. `rotospans 0` to compare; limits `spantiles` (1024) and `spanparts` (64). At the owner's spot GPU
    17.0 -> ~12 ms; the picture differs in a few pixels at tile edges far away (rounding of the split boxes).
  - `solidtiles`: tile quads of one colour drawn as colour boxes, runs of a colour one box (the sky: 84% such tiles;
    quads 3516 -> 1469, GPU about the same). The palette and line bank data now travel with their textures
    (`sPalData`, `sLineData`).
  - Result: 59+ fps all through the stage (owner's check). `cmdstats` also logs quads and batches after each layer.
- Deformed sprites in one box (`EmitDeformed`, 2026-12-08): the plasma of the Special Stages+ (`UFO_Plasma`, a
  128x128 sheet through the floor's mask colour, every line its own position and step) was drawn as a 960x1 box a
  line: 544 thin boxes cost the GPU 9.5 ms even with no pixel getting through the stencil. Now one box, the lines'
  numbers in a 1024x4 float texture (`kDeformF`), and a sheet with no transparent pixel (`SheetTex::solid`) is drawn
  without `discard` (`kDeformSolidF`): with a discard the GPU ran the program before the stencil test, on the whole
  screen (5.3 ms), without one only where the mask lets it through (0.8 ms). Special Stage+ 1 frozen on one picture
  (PIXEL PERFECT, 222 MHz, `freeze 1`): 24.2 -> 15.8 ms of GPU; playing it 40 -> 58-60 fps. The picture differs from the
  box-a-line one in scattered single pixels (rounding at the pattern's edges), a little nearer the software's.
- Dev switches: `debug/gpu.txt` with lines `gpu|record|gpu3d 0|1` (read and deleted).

## Backgrounds on a tall screen

Touch (`Dev/Vita/VitaUi.cpp`, `GameTouch`): the front screen's fingers go to the engine's `touchInfo` (0..1 over the display, which the picture always fills), so the game's menus answer them as on the phones (SonicMastr's port does the same through SDL). Not while SELECT's menu is open, nor until the finger that closed it is lifted. A tap in the bottom left corner opens SELECT's menu (the top corners are the menus' BACK and CONFIRM prompts). RSDK's own dev menu stays closed (`Settings.ini` `devMenu`, no way to open it): our menu covers what works on the Vita. Opened in the game's menus SELECT's menu leaves the music playing (only the sound effects pause); opened while playing everything pauses, as with the game's own pause. It plays the game's MenuBleep, MenuAccept and MenuWoosh. The CLASSIC theme's redraw (150 ms, four divisions a blended pixel) is down to ~28 ms. In a stage the pause menu's UIControl is a UI layer class too, so its touch checks see the 424x240 screen its buttons are on.

The UI layer (PIXEL PERFECT and X2, issue #27): the pause menu, its buttons and dialogs, the title card, the act's results and the game over were made for 424x240 and place themselves from the screen's size and centre, so on a 960x544 stage they came out small and off centre. `Scene/Object.cpp` (`UiView`) gives them screen 0 as a 424x240 screen with the same centre while they are made, update and draw (ActClear only while it draws: its states move the players by the real screen's edges); their recorded commands carry `ui` and `GpuRender` draws them into a 424x240 target that `VitaRenderDevice::PresentUi` scales over the stage with the menus' sharp-bilinear filter. Full-screen tints and fills among them (the pause grey, the fade out) go to the stage, and the fills also fade the layer (`VitaUiFade`). `uilayer 0` in `debug/gpu.txt` turns it off. Drawn by the software renderer they keep the stage's screen.

OPTIONS > WIDE VIEW (issue #27): ON (the default only for settings saved before the option with a PIXEL PERFECT scaling; OFF otherwise) lets a stage see more: with the PIXEL PERFECT scalings it takes the screen at that scale (960x544 at 1x, 480x272 at 2x, as before), with SHARP, SMOOTH and PIXEL it is 640x362 scaled 1.5x. OFF keeps every scene at 424x240; with the PIXEL PERFECT scalings it is shown at whole pixels in the middle, black around it (1x, or 848x480 for X2). `Port::WholeScale` and `Port::PictureRect` say where the picture goes; the presentation draws that box with the sharp-bilinear program at nearest (the plain copy has no black around it, and a new program would have to be compiled on the console), the game's touch maps to the box, and the loading icon sits in its corner. `view 0|1` in `debug/gpu.txt` switches it.

PIXEL PERFECT draws a stage 544 lines tall. Some backgrounds are a band made for 240 lines and wrapped past their end:
Green Hill 1 showed its sky again under the lake, behind the player. `tallLayerFills` in `Scene.cpp` (2026-12-09) lists,
per zone folder and layer (size and number of scroll infos), the rows that go on above the art and below it, and for
water a sideways speed that keeps growing a line at a time (the perspective). Those layers are placed so the player,
in the middle of the screen, has the same row behind him as on 240 lines, or (`low`, Flying Battery) at the bottom
of the screen with more sky above. Done: Green Hill 1 and 2, Mirage Saloon (both acts and Knuckles' act 1), Flying
Battery, Oil Ocean 1 (its sunset sky wrapped below the oil, with empty rows between). The other zones' backgrounds are
tall enough. Open: where no layer covers a line, the CPU renderer leaves it black but the GPU renderer draws streaks
(Oil Ocean 1 with `tallbg 0`, along the player's line); a black clear at the frame's start did not remove them. ParallaxSprite (Mirage Saloon's cacti, Flying Battery's
clouds) is drawn by `Tall_ParallaxSprite_Draw` (Dev/Vita/TallScreen.c), moved down as much as its layer
(`Port_TallBackgroundAnchor`). Each copy of the top band is moved sideways by its own (hashed) amount, so the
repeated clouds do not stand in columns. Found from `cmdstats` dumps of every act.

## Shaders in the VPK

`vita/shaders/*.gxp` are the six programs compiled on the owner's Vita; `platforms/Vita.cmake` puts them in the VPK as
`app0:shaders/`. A change to any Cg source in `Graphics/Vita/` changes its hash: the game then compiles it on a console
with `ur0:data/libshacccg.suprx` (or finds none and falls back to the CPU). After such a change: run the build once on
the console, delete the old files here, and copy `ux0:data/SonicMania/shaders/` back to `vita/shaders/`
(`gxm: <name> compiled -> <hash>.gxp` lines in `debug/gpu-log.txt` name them). `tools/vita/shader-hashes.py
RSDKv5/RSDK/Graphics/Vita/*.cpp` prints every program's hash from the sources: the files `vita/shaders/` must hold.

Vita3K runs the shipped programs (the GPU path at 60 fps), but the game's own screenshot of the GPU picture comes out
black there: Vita3K draws on the PC's GPU and does not write the picture back to the emulated memory.

## Icon and LiveArea

`vita/sce_sys/` holds the icon (`icon0.png`, Sonic's face), the picture shown while the game starts (`pic0.png`, the
title screen) and the LiveArea (`livearea/contents/`: style a5, the title screen on the left of `bg0.png`, the gate on
the right shows `startup.png`, the SONIC MANIA ribbon). All are made from the title screen's sprites by
`tools/vita/make-livearea.py Data.rsdk OUTDIR` (Pillow), on the yellow and orange rays of the 3DS icon; the system wants
8-bit palette PNGs. The system copies them to `ur0:appmeta/SMNA00001/` only at a fresh install: an install over the
game (VSA's, VitaShell's, the in-game updater's) refreshes the icon at most; `scePromoterUtilityUpdateLiveArea` wants a
package of its own format (a folder gives 0x80010015, a PNG 0x80871017, a zip 0x80871003); copying the pictures into
`ur0:appmeta` by hand is not shown, even after a restart; and the game cannot uninstall or install itself while it runs
(delete 0x80AF5041, promote 0x80101114).

So the VPK carries the pictures twice: in `sce_sys/` and as plain files in `livearea/`, which every update brings (the
v0.5.0 updater too). At boot (`VitaUpdater.cpp`, `RefreshLiveArea`), when `livearea/` is not the system's copy, the
game installs its helper (Sonic Mania Updater, `SMNU00001`, `Dev/Vita/Helper/main.c`, shipped as `app0:helper/`; the
package code is VSA's, `Dev/Vita/Pkg/`), opens it and closes. The helper puts the pictures in the game's `sce_sys/`,
moves `ux0:app/SMNA00001` to `ux0:temp/app`, deletes the game from the system, installs the folder again (a fresh
install: the LiveArea is copied) and opens the game, which removes the helper at its next start. Saves and settings are
in `ux0:data/SonicMania/`, which an uninstall leaves alone. Once per version (`livearea-tried.txt`): a failure does not
loop. The helper's log: `ux0:data/SonicMania/livearea-log.txt`. Measured on the PCH-1000 (2026-12-08): the helper's
install 7.5 s, the game's uninstall 3.8 s, its install 14 s, about 30 s in all, once.

## Trophies

The game's 18 achievements are trophies 1-18 (achievement `idPS4` + 1) of the set `SMNA00001_00`, with a platinum
(trophy 0); grades and icons are the PS4 version's (`tools/achievements/icons/`). `tools/achievements/make-trp.py`
builds the pack, `vita/sce_sys/trophy/SMNA00001_00/TROPHY.TRP` (TRP version 2, not signed: the script's docstring has
the format), which the VPK carries in `sce_sys/`. The system takes a pack and a game that are not signed only with
Rinnegatamante's NoTrpDrm plugin (it turns off both checks in SceShell); the comm id must look like Sony's (4 capitals
and 5 digits).

`Dev/Vita/VitaTrophies.cpp`, at boot after `VitaUi::Init` (the saves' achievements are read by then): the NpTrophy
module, a context with a dummy signature (fails without the plugin: see below),
the system's setup dialog (it installs the set; drawn over black frames of ours, `Gxm::DialogFrame`, which hands the
back buffer to `sceCommonDialogUpdate`), the unlock state, then every achievement already unlocked becomes its trophy.
After that `DummyAchievements::TryUnlockAchievement` passes each unlock on; a thread of its own calls
`sceNpTrophyUnlockTrophy` (it blocks while the system shows its notice). The game's own notice and tab stay as they
are. In Vita3K (which has trophies of its own, no plugin needed) the set installs and the unlocks show in its log
("Trophy unlocked"); `debug/ach.txt` unlocks one (below). SonicMastr's port has trophies the same way, with its own
set (`MNIA00001`): both can be installed.

The VPK carries the plugin (`vita/plugins/`, LGPL-3.0, unchanged v1.1) as `app0:plugins/NoTrpDrm.suprx`. When the
context fails the game asks once (INSTALL / NOT NOW; `trophynote=` in port-settings.ini: 1 answered, 2 installed and
waiting for a restart). INSTALL copies the plugin to `ur0:tai/`, then edits taiHEN's config (`ux0:tai/config.txt` when
there is one, else `ur0:tai/config.txt`): a copy as `config_pre_notrpdrm.txt` (kept from the first time), the plugin's
line right under `*main` (a `*main` section at the end when there is none; the file's own line endings), written to a
new file and read back before it replaces the old one; then it offers to restart (`scePowerRequestColdReset`). A
config that already lists it while the context fails gets one notice instead (restart, or a firmware it does not
know: it hooks SceShell by offset, 3.60 to 3.68, and on others it does not start).

## On the console

VSA's dev plugin (`Repos/VSA/tools/vsadev.py 192.168.1.137 ...`): `put build/vita/eboot.bin
ux0:app/SMNA00001/eboot.bin` while the game is closed is the quick update (a whole VPK through VSA's web:
`PUT /api/fs/put`, then `POST /api/app/install`); `launch` / `kill SMNA00001`; `screen out.png`; `get` the log
`ux0:data/SonicMania/debug/gpu-log.txt` (a `perf:` line every 5 s: fps, frames on the GPU, last refusal, ms of game,
renderer and GPU wait). The Wi-Fi can hang after a while with the game in front: airplane mode on and off brings it
back.

## The updater

`Dev/Vita/VitaUpdater.cpp` has the 3DS updater's interface (`Dev/CTR/Updater.hpp`) and shares its release-list parsing
(`Dev/CTR/UpdateManifest.cpp`): it takes the `vX.Y.Z` and `vita-vX.Y.Z` releases (docs/release-notes/README.md) and
their `sonic-mania-vita-vX.Y.Z.vpk` asset, checked against the release's SHA-256 digest. curl over OpenSSL, jansson.

- The pause menu's **UPDATES** tab (SELECT, between OPTIONS and EXTRAS): VERSION (cross checks), UPDATE (state;
  cross downloads an available one, or cancels a download), BETAS, AUTO CHECK, the cell's help and the notes of the
  releases between this build and the newest. AUTO CHECK (on by default) looks at boot and shows a notice for 6 s;
  nothing installs by itself. `autoupdate` and `betas` in `port-settings.ini`.
- Install: the VPK goes to `ux0:data/SonicMania/update/` (`update.part`, then unpacked to `pkg/` by its own zip
  reader on miniz) and must hold `eboot.bin` and a `sce_sys/param.sfo` naming `SMNA00001`. The running game cannot
  replace its own `eboot.bin` (`sceIoRename` gives 0x8001000D on the console; Vita3K allows it): the v0.5.0 and
  v0.5.1 updaters, which moved the files over `ux0:app/SMNA00001/`, fail there (INSTALLATION FAILED, nothing changed),
  and their players install v0.5.2 by hand. Since v0.5.2 the package stays in `pkg/`, `update/install.txt` is
  written and the helper (the new package's `helper/`, else `app0:helper/`) is installed; RESTART saves the options
  and opens the helper (`Updater_Restart`), which makes the package's `head.bin` from the installed game's, moves the
  old game to `ux0:temp/app`, deletes it from the system, installs `pkg/` from scratch (its LiveArea and the title's
  version too) and opens the new game; on a failure it installs the old one again from `ux0:temp/app`. The game
  removes the helper at its next start. Measured 2026-12-08 on the PCH-1000: download 2 s, helper 7 s, the helper's
  work 15 s (uninstall 2.5 s, install 9 s).
- **Test from the PC** (not in release builds): `ux0:data/SonicMania/debug/update-list.txt` holds a URL of a release
  list in GitHub's format (http allowed); the asset is fetched from that URL's folder, by its name. Build a VPK with a
  higher version (`MANIA3DS_VERSION=0.4.99 MANIA3DS_CHANNEL=release ./build_vita.sh` in WSL), write a `releases.json`
  with its size and `sha256:` digest (and the usual GitHub download URL, which the parser requires), serve the folder
  (`python -m http.server 8765`, with the python the firewall lets through) and put the URL in that file. The 3DS
  dev-tools builds read the same file in `sdmc:/3ds/Sonic Mania 3DS/debug/`. A general tag's list can hold both assets.
  The pause menu reads the buttons itself (`debug/input.txt` reaches only the game): `debug/ui-keys.txt` holds
  SCE_CTRL masks in hex, pressed one every 15 frames (`1 200 200 200 20 4000`: SELECT, R three times, RIGHT, CROSS:
  UPDATES > UPDATE). Every state change is in `debug/gpu-log.txt` (`updater: state N ...`).
- Checked 2026-12-08 on the console, from 0.5.1 to a 0.5.9 served from the PC: list, download, SHA-256, the helper,
  the new version open, nothing left behind (`update/`, `ux0:temp/app` and the helper gone).
- Checked 2026-12-07: in Vita3K the whole update ran (list, download, SHA-256, install, `sceAppMgrLoadExec` into the
  new eboot, nothing left behind); the 3DS in Azahar up to the install, which Azahar cannot do
  (`AM_StartCiaInstallOverwrite` is not implemented: it stops). Vita3K cannot check GitHub itself: its
  `sceNetInetPton` returns an error instead of 0 for a host name, so curl takes `api.github.com` for an address and
  refuses the certificate (curl=60); check that one on the console.

## Build

```sh
./build_vita.sh                 # build/vita/SonicMania.vpk; on Windows it runs itself in WSL (VitaSDK in ~/vitasdk)
JOBS=8 ./build_vita.sh          # default 4 jobs, to keep the PC usable
```

VitaSDK packages: `vdpm sdl2 libogg libvorbis libtheora curl openssl zstd zlib`. Built from source into `.deps/vita`
(gitignored), in WSL: `tools/vita/build-libtheora.sh` (the decoder with its NEON code; optional) and
`tools/vita/build-jansson.sh` (required: VitaSDK's jansson is built with `-fPIC`, and vita-elf-create refuses its GOT
relocations, "Invalid relocation type 25"). The release workflow does the same in the `vitasdk/vitasdk` image. The build directory is in WSL's own file system
(`~/.cache/mania-vita/<checkout>`): `/mnt` is slow. `platforms/Vita.cmake` drops every `/CTR/` source but the recorded frame (`GpuFrame.cpp`, `GpuScene3D.cpp`).

Title ID `SMNA00001`, data folder `ux0:data/SonicMania/` (`Data.rsdk`, `Settings.ini`, `log.txt`, `debug/`).
SonicMastr's earlier port is `MANIA0001` with `ux0:data/Mania/`: as on the 3DS with SaturnSH2x2's
(`Dev/CTR/Upstream.cpp`, built for both), its `Data.rsdk` is read in place when ours is missing, and its saves
(`*.bin`) are offered once at boot when ours has no `SaveData.bin` (answer in `save-import.txt`). Checked 2026-12-07
on the PCH-1000 with its 1.1: the same `SaveData.bin` loads in both, and the import copied it.

## Without the console: Vita3K

`tools/vita3k.sh` installs and starts the VPK. Vita3K lives in `D:\Users\Tinaut1986\Apps\Vita3K` with
`pref-path` pointed at its own `fs/` (not AppData, which apps started from Claude see virtualized); Sony's firmware
(`PSVUPDAT.PUP`, `PSP2UPDAT.PUP`, in `Apps\Vita3K-firmware`) is installed there. Screen captures of its window come
out white (Vulkan, or the desktop locked): use the game's own screenshot instead.

Dev hooks of the Vita build (polled twice a second, files in the data folder; they work on the console over FTP too):

| File | Effect |
|---|---|
| `debug/shot.req` | next frame to `debug/shot.raw` (u16 w, u16 h, RGB565) and the scene/state to `debug/state.txt`; `tools/vita-shot.py DATA out.png` does it all |
| `debug/scene.txt` | `category index`: load that scene (1 0 Green Hill 1, 3 0 Special Stage 1) |
| `debug/net.txt` | netplay over the same Wi-Fi ([netplay.md](netplay.md)), a command a line, deleted once read: `host`, `join`, `choose N` (of the games found), `char N`, `pick MODE ZONE ACT ITEMS`, `start`, `leavematch`, `leave`, `state`; how the link stands goes to `debug/net-state.txt` |
| `debug/ach.txt` | an achievement's id (`ACH_GHZ`): unlocked as the game does (notice, tab, trophy; it stays), as the 3DS's `SITE ACH` |
| `debug/char.txt` | EXTRAS > CHARACTER (0 default, 1 Sonic, 2 Tails, 3 Knuckles, 4 Mighty, 5 Ray), EXTRAS on with it; not saved. `debug/state.txt` has the mode and player 1's character |
| `debug/spawn.txt` | an object class (`ActClear`), optionally a slot and `1` to freeze the engine (`GameOver 16 1`: the game over as a death with no lives left): made at player 1 as the game makes it; a class the scene has not loaded is logged |
| `debug/look.txt` | `x y`, a place of the stage in pixels: the camera leaves the player and stays there until the stage loads again |
| `debug/loadhold.txt` | a number of ms: every loading screen stays that much longer (Vita3K loads too fast to see it); delete it to stop |
| `debug/uishot.req` | what is laid over the game (the SELECT menu, the loading screen; not in `shot.raw`) to `debug/uishot.raw` (u16 w, u16 h, RGBA rows), while the menu is open or during a `loadhold.txt` wait |
| `debug/gpu.txt` | `gpu 0` / `record 0` / `gpu3d 1`: switch the renderer paths; `uilayer 0`: no UI layer (the in-stage menus drawn at the stage's size, as before) |
| `debug/cmds.req` | the next recorded frame's command list to `debug/cmds.txt` |
| `debug/input.txt` | hex `KEYMASK_*` held while the file exists (`tools/vita-input.sh DATA MASK [SECONDS]`) |

`debug/gpu.txt` also takes `gputime 1` (the CPU waits for the GPU after every scene, so the perf line's `gpu X + show
Y` is the GPU's own drawing time: the picture's scenes and the display pass; slows the game, measurement only),
`gpuclock MHz` (222 by default; 111 to see a lower clock), `scale N` (OPTIONS > SCALING, 3 = PIXEL PERFECT) and
`frameskip 0|1`, `fps N` (the counter), `showpic 0` / `showui 0` (the display pass without the picture / the overlay)
and `layers 0` / `sprites 0` (the GPU renderer leaves them out), `layerspans 0` / `layerdepth 0` (the layers'
boxes and depth frames off), `tilequads N` (0: the layer boxes instead of tile quads; N: the shortest run of lines
drawn as tile quads), `flatroto 0` (rotozoom layers without their flat windows), `rotodepth 0` (rotozoom layers in the frame's order, not in the depth frames' first pass), `skiplayer N` (tile layer l not drawn where bit l is set), `ufonofall 1` / `ufotime 1` (a Special Stage's holes and edge are ground / its countdown stays at 50 or more; not saved), `freeze 1` (the objects stop, the
same picture is drawn every frame: GPU timings that do not drift as the stage moves), `cmdstats 1` (the next frame's
commands by type, ink and layer kind, its stencils and tint breaks, to the log), `skipcmds N` (the commands of the
types whose bit is set are not drawn, `GpuFrame::CmdType`: 128 sprites, 256 rotozoom sprites, 512 layers, 8192 3D
scenes, 32768 deformed sprites; bit 30 draws the deformed sprites a box a line, bit 31 makes no stencil; `cmdstats` also writes `debug/layers.bin`, every tile layer with the palettes and tileset,
which `tools/vita/layers.py layers.bin prefix` draws whole), `tallbg 0` (backgrounds on a tall screen as the game draws
them, without the zone fills below). Measure with
frame skip off and read the last `perf:` line after ~10 s.

## Lessons

- The 3DS fork had moved the seek to a file's offset inside its pack under `USE_SETVBUF` (3DS only): elsewhere every
  pack file was read from the pack's start (GameConfig's signature wrong, no scene list, black screen). Fixed for all.
- `RETRO_REVISION` must be 2, as `build_3ds.sh` builds: the top CMakeLists defaults to 3 (v5U).
- GXM names a texture format's swizzle from A to R (as in `U8U8U8U8_ABGR`): a one-byte index texture is `U8_111R`;
  `U8_R111` puts the byte in alpha and reads 1.0 in `.x` (every index 255: one flat colour).
- `row` is a reserved word in the console's Cg compiler.
- Comparing a 512x512 tile map every frame to notice changes cost ~6 ms on the console: the engine now notes the rows
  it writes (`LayoutRowsChanged` in `Scene.hpp`; the game never writes the maps itself).
- A fresh install has no `debug/` folder: the dev log creates it.

OPTIONS > ACCEPT BUTTON (asked on r/VitaPiracy): AUTO (the default) reads the console's SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, CROSS and CIRCLE force one. `Port::ApplyAccept` hands it to the game as `engine.confirmFlip` (the API's SYSTEM_CONFIRM_FLIP, as the 3DS uses for A/B): UIControl swaps confirm and back and UIButtonPrompt / HUD swap the cross and circle icons. The SELECT menu swaps the two bits in `ReadPad` (its code keeps SCE_CTRL_CROSS = accept) and draws BTN_OK / BTN_BACK swapped; the option's values are the game's own icons inline in the text (TXT_CROSS / TXT_CIRCLE).

## The menu's language

The SELECT menu, the loading box, the notices and the questions at boot follow the game's language (`Port::Tr`): first
`Dev/Vita/VitaText.cpp` (the Vita's own texts), then the 3DS's table (`Dev/CTR/PortText.cpp`). Call sites keep the English
text; a text with no row stays in English (the DEBUG tab, the achievements' names). `VitaUi.cpp` caches ASCII and Latin-1
letters at boot. Any other character (Japanese) comes from the console's Japanese font (ScePvf), opened the first time the
language needs it and read from its file, and is rendered once a size; it is that font with FONT: GAME too. If the font does
not open the menu stays in English. Japanese lines break between characters (`CanBreak`). The game's own letters lack most accented capitals: the accent is drawn over the plain
one. A text too wide for its place goes down a size at a time before it is cut.
