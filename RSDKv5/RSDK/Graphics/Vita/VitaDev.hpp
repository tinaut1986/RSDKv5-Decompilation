#ifndef VITA_DEV_HPP
#define VITA_DEV_HPP

// The Vita build's developer switches and log. Files in the data folder (ux0:data/SonicMania/), polled twice a second
// by the render device, drive it from a PC over FTP or in Vita3K (see docs/vita.md):
//   debug/gpu.txt     "gpu 0|1", "record 0|1", "gpu3d 0|1", "whole 0|1", "gifcheck 0|1", "vthread 0|1" lines: the renderer switches (the file is deleted once read);
//                     also "gputime 0|1", "gpuclock MHz", "scale N" (OPTIONS > SCALING), "frameskip 0|1"
//   debug/scene.txt   "category index": load that scene
//   debug/shot.req    the next presented picture to debug/shot.raw (u16 w, u16 h, RGB565) and debug/state.txt
// The log is debug/gpu-log.txt (DEV_LOG).

#if RETRO_PLATFORM == RETRO_VITA

namespace RSDK
{
namespace VitaDev
{

extern bool gpu;    // frames drawn by the GPU renderer (GpuRender); off: replayed by the software renderer
extern bool record; // frames recorded at all (GpuFrame); off: the software renderer draws immediately, as before
extern bool gpu3d;  // 3D scenes as model instances (GpuScene3D); off: the engine's own faces (drawn by the GPU anyway)
// A pack's file read whole with one read when it is opened and decrypted there at once (Reader.cpp, as the 3DS); off:
// the engine's way, a FILE read a few bytes at a time and decrypted byte by byte as it is read
extern bool wholeFiles;
extern bool stencilView; // debug: the masked inks' stencil painted red each time it is made ("stencilview 0|1")
extern bool videoThread; // Video.cpp: Theora decoded on a thread of its own (off: one frame a main-loop pass)
// The GPU's own drawing time on the perf line: the CPU waits for the GPU after every scene (Gxm::EndScene,
// EndDisplayScene), so a scene's time is its drawing alone. Slows the game down: a measurement mode, off by default.
extern bool gpuTime;
// debug/input.txt's KEYMASK_* mask, 0 without the file (the watching thread reads it: VitaDev.cpp, WatchFiles)
extern volatile int32 heldKeys;
// Measurement: the display pass's parts drawn or not ("showpic 0": no game picture, "showui 0": no overlay).
extern bool showPicture, showOverlay;
// Measurement: the GPU renderer's tile layers / sprites left out ("layers 0", "sprites 0"), to see what they cost.
extern bool drawLayers, drawSprites;
// Measurement: "skiplayers N" leaves out the tile layers whose kind (LAYER_HSCROLL 0, VSCROLL 1, ROTOZOOM 2, BASIC 3)
// has its bit set in N.
extern int32 skipLayerKinds;
// HSCROLL and BASIC layers drawn only over their non-empty tiles (GpuRender's LayerSpans); "layerspans 0": a
// screen-wide box per run of lines, as before (compare).
extern bool layerSpans;
extern bool layerWaves; // layers waved line by line read from their flat window (GpuRender: EmitWave)
// HSCROLL and BASIC layers' tiles drawn as a quad each from the tileset (GpuRender's tile quads) where a run of lines
// covers at least this many lines of a tile row; "tilequads 0": the layer boxes (compare).
extern int32 tileQuadMin;
// The tile layers' fully opaque tiles drawn first with depth, so the GPU skips what they hide (GpuRender's depth
// frames); "layerdepth 0": everything in the software's order, as before (compare).
extern bool layerDepth;
// Rotozoom layers read a flat window of their pixels (GpuRender's FlatWin) where their lines fit it; "flatroto 0":
// the layer program for every line (compare).
extern bool flatRoto;
// The flat windows read with coordinates made by the vertex program (kFlatV); "flatvert 0": worked out in the fragment
// program, as before (compare).
extern bool flatVert;
// Tile quads of a single colour drawn as colour boxes, runs of them one box (no texture read); "solidtiles 0": as
// the other tiles (compare).
extern bool solidTiles;
// Rotozoom lines split by the tiles they read: opaque stretches without discard, clear ones not drawn (GpuRender's
// RotoLineSpans); "rotospans 0": the whole line with discard (compare).
extern bool rotoSpans;
// Its limits: tiles across a line ("spantiles"), stretches of one kind ("spanparts").
extern int32 spanTiles, spanParts;
// Debug: rotozoom layers (a bit a layer) drawn in the first pass without discard, transparent or not.
extern int32 forceOpaque;
// Debug: full-picture colour boxes over the frame, opaque (low byte) and blended (next byte).
extern int32 testFill;
// Opaque rotozoom layers (no transparent tile) drawn in the depth frames' first pass, so the layers they cover are
// not shaded under them; "rotodepth 0": in the frame's order (compare).
extern bool rotoDepth;
// debug (switch skiplayer N): bit l set, tile layer l is not drawn (either pass)
extern int32 skipLayerIndex;
// debug (switch cmdstats 1): the next drawn frame's commands by type, ink and layer kind, and its scene breaks, to the log
extern bool cmdStats;
// debug (switch skipcmds N): bit t set, the commands of type t (GpuFrame::CmdType) are not drawn
extern int32 skipCmdTypes;
// debug (switch freeze 1): the objects are not updated, the frame keeps being drawn (GPU timings of one picture)
extern bool freeze;
// switch tallbg 0: backgrounds on a screen taller than 240 lines drawn as the game draws them (wrapped past their end),
// without the zone fills of Scene.cpp (tallLayerFills); 1 (default) with them
extern int32 tallBackgrounds;
// `uilayer 0`: PIXEL PERFECT draws the pause menu at the stage's size, as before the UI layer (Object.cpp UiView)
extern int32 uiLayer;

void Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
// Writes debug/layers.bin: palettes, tileset and every tile layer (layout, line scroll, scroll infos), for tools/vita/layers.py.
void DumpLayers();

// Where the engine's time goes (the perf line): microseconds summed since the last line.
// STAGE_GPU: the game's picture scenes on the GPU, STAGE_GPUSHOW: the scene that puts it on the display (gpuTime only).
// STAGE_POLL: reading the debug files (part of the log line's "game").
enum Stage { STAGE_UPDATE, STAGE_DRAW, STAGE_ADDMODEL, STAGE_SCENE3D, STAGE_SORT3D, STAGE_GPU, STAGE_GPUSHOW, STAGE_POLL, STAGE_COUNT };
extern unsigned long long stageUs[STAGE_COUNT];
extern unsigned long long faces3D, scenes3D, modes3D; // faces drawn, Draw3DScene calls, draw modes seen (bit per mode)
unsigned long long NowUs();
struct StageScope {
    Stage stage;
    unsigned long long t0;
    explicit StageScope(Stage s) : stage(s), t0(NowUs()) {}
    ~StageScope() { stageUs[stage] += NowUs() - t0; }
};

// Once a frame (the render device's FlipScreen): every 30 calls the files above are looked at. True when a screenshot
// was asked for: the caller writes it (WriteShot) from what it presents.
bool Poll();
// Every main loop turn: debug/net.txt, the netplay from a PC (docs/vita.md)
void NetPoll();
// The screenshot (RGB565 rows, `pitch` pixels apart) and the state line.
void WriteShot(const uint16 *pixels, int32 width, int32 height, int32 pitch);

} // namespace VitaDev
} // namespace RSDK

#endif

#endif
