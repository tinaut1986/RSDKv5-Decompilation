# PS Vita port

Started 2026-12-06 on `feat/vita` (cut from `release/v0.4.14`). Goal: one engine for both consoles, so the 3DS work
(GPU renderer, 3D scenes on the GPU) carries over, and a VPK next to the CIA in the same releases. The existing Vita
port (SonicMastr's, 2022-2023) draws everything on the CPU and its Special Stages run at 5-20 fps; its author said in
its release thread that the renderer could not be improved. Its Vita platform code was the reference for this first
step (credit it in the README when the port ships).

## State

- **Step 1 (done, Vita3K only):** the stock software renderer, game logic linked in, engine revision 2 (Mania Plus's
  own, as on the 3DS). Title screen, Green Hill and Special Stage 1 run in Vita3K. Nothing measured on the console yet.
- **Step 2 (written, not run on a GPU yet):** the Vita's own render device on raw SceGxm (`Graphics/Vita/`), with the
  3DS's recorded frame (`GpuFrame`, now built where `RETRO_GPUFRAME` is set: 3DS and Vita) and a GPU renderer of its
  own (`Graphics/Vita/GpuRender.cpp`). SDL2 is only audio, input and events now.
- **Next:** run it on the Vita; ship the compiled shader programs in the VPK; then the inks the GPU path refuses
  (TINT, MASKED, UNMASKED), lines and circles, the 3D scenes as GPU instances, video YUV in a shader.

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
- **Inks**: NONE, BLEND, ALPHA, ADD, SUB as fixed blending; FillScreen as a multiply pass plus an add pass. A frame
  with TINT / MASKED / UNMASKED, lines, circles or a 3D scene as instances (`gpu3d`, off on the Vita) is refused and
  the software replays it (`debug/gpu-log.txt` says why).
- Picture: 424x240 RGBA8, scaled to 960x544 with a sharp-bilinear shader.
- Dev switches: `debug/gpu.txt` with lines `gpu|record|gpu3d 0|1` (read and deleted).

## Testing without the compiler

Vita3K has no `libshacccg.suprx` (it runs the CPU fallback: `render device: CPU (no shader programs)` in the log). To
test the GPU path in it, copy `ur0:data/libshacccg.suprx` from the console into Vita3K's `fs/ur0/data/` (untested
whether Vita3K runs it), or run the build once on the console and copy `ux0:data/SonicMania/shaders/` back.

## Build

```sh
./build_vita.sh                 # build/vita/SonicMania.vpk; on Windows it runs itself in WSL (VitaSDK in ~/vitasdk)
JOBS=8 ./build_vita.sh          # default 4 jobs, to keep the PC usable
```

VitaSDK packages: `vdpm sdl2 libogg libvorbis libtheora`. The build directory is in WSL's own file system
(`~/.cache/mania-vita/<checkout>`): `/mnt` is slow. `platforms/Vita.cmake` drops every `/CTR/` source but the recorded frame (`GpuFrame.cpp`, `GpuScene3D.cpp`).

Title ID `SMNA00001`, data folder `ux0:data/SonicMania/` (`Data.rsdk`, `Settings.ini`, `log.txt`, `debug/`).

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
| `debug/gpu.txt` | `gpu 0` / `record 0` / `gpu3d 1`: switch the renderer paths |
| `debug/input.txt` | hex `KEYMASK_*` held while the file exists (`tools/vita-input.sh DATA MASK [SECONDS]`) |

## Lessons

- The 3DS fork had moved the seek to a file's offset inside its pack under `USE_SETVBUF` (3DS only): elsewhere every
  pack file was read from the pack's start (GameConfig's signature wrong, no scene list, black screen). Fixed for all.
- `RETRO_REVISION` must be 2, as `build_3ds.sh` builds: the top CMakeLists defaults to 3 (v5U).
