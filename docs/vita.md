# PS Vita port

Started 2026-12-06 on `feat/vita` (cut from `release/v0.4.14`). Goal: one engine for both consoles, so the 3DS work
(GPU renderer, 3D scenes on the GPU) carries over, and a VPK next to the CIA in the same releases. The existing Vita
port (SonicMastr's, 2022-2023) draws everything on the CPU and its Special Stages run at 5-20 fps; its author said in
its release thread that the renderer could not be improved. Its Vita platform code was the reference for this first
step (credit it in the README when the port ships).

## State

- **Step 1 (done, Vita3K only):** the stock software renderer shown through SDL2 (render, audio, input), game logic
  linked in, engine revision 2 (Mania Plus's own, as on the 3DS). Title screen, Green Hill and Special Stage 1 run in
  Vita3K. Nothing measured on the console yet.
- **Next:** test on the Vita (VSA installs the VPK); measure Green Hill and the Special Stages with the CPU renderer;
  then a GPU renderer (GXM or vitaGL) on the lines of `docs/gpu-renderer.md`.

## Build

```sh
./build_vita.sh                 # build/vita/SonicMania.vpk; on Windows it runs itself in WSL (VitaSDK in ~/vitasdk)
JOBS=8 ./build_vita.sh          # default 4 jobs, to keep the PC usable
```

VitaSDK packages: `vdpm sdl2 libogg libvorbis libtheora`. The build directory is in WSL's own file system
(`~/.cache/mania-vita/<checkout>`): `/mnt` is slow. `platforms/Vita.cmake` drops every `/CTR/` source.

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
| `debug/input.txt` | hex `KEYMASK_*` held while the file exists (`tools/vita-input.sh DATA MASK [SECONDS]`) |

## Lessons

- The 3DS fork had moved the seek to a file's offset inside its pack under `USE_SETVBUF` (3DS only): elsewhere every
  pack file was read from the pack's start (GameConfig's signature wrong, no scene list, black screen). Fixed for all.
- `RETRO_REVISION` must be 2, as `build_3ds.sh` builds: the top CMakeLists defaults to 3 (v5U).
