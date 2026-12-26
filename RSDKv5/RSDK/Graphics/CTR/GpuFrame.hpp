#ifndef GPU_FRAME_CTR_HPP
#define GPU_FRAME_CTR_HPP

// Record-and-execute drawing for the 3DS port.
//
// While the engine runs the draw lists of a frame (ProcessObjectDrawLists) every function that writes the
// framebuffer (sprites, tile layers, rectangles, faces...) is recorded as a command instead of drawing. At
// Present (RenderDevice::FlipScreen) the list is executed: by the GPU when every command in it is
// supported, otherwise replayed through the very same software functions, in order, so a frame the GPU
// cannot do looks exactly as it always did. Anything that would make a replay differ from the immediate
// result (a palette change, the 3D scene, text drawn by the dev menu) is a *hazard*: the commands recorded
// so far are replayed at once and the rest of the frame is drawn immediately.

#include "RSDK/Core/RetroEngine.hpp"

#if RETRO_GPUFRAME

namespace RSDK
{
namespace GpuFrame
{

extern bool active;  // inside the draw lists: calls are recorded
extern bool pending; // commands waiting for Present
// The draw lists run only for what they do to the objects (netplay: the other player's split screen, a skipped picture):
// nothing is recorded nor drawn.
extern bool muted;
// Set by the recorded sprites and rectangles whose place is on screen, whichever way they are drawn: the validDraw of a
// netplay match, where both consoles must give an object the same onScreen (one may skip a picture, or fall back to the CPU).
extern bool onScreen;

// Vita, PIXEL PERFECT: the pause menu and its dialog draw as on a 424x240 screen (Object.cpp swaps screen 0 for them).
// Their commands are marked `ui`: the GPU draws them on a layer of that size, scaled over the stage as the menus are.
// A full-screen tint or fill among them (the pause menu's grey, its fade out) belongs to the stage: it is recorded with the
// stage's screen, uiMain (screen 0 as it was before the swap).
extern bool uiLayer;
struct UiMain {
    Vector2 position, size;
    int32 clip[4];
};
extern UiMain uiMain;

// Takes the command buffers now (they are taken at the first recorded frame otherwise): at boot, before the network
// and the updater's check take their share of a heap the engine leaves nearly full.
void Reserve();
void Begin();
void End();
void Flush();   // replay the pending commands through the software renderer now
void Hazard(const char *why); // Flush, and draw immediately for the rest of the frame; `why` is a static name ("PALETTE")
// FlipScreen: execute what is pending. True when the GPU drew the frame and presented it (the caller must not
// present the software framebuffer), false when it was replayed into the software framebuffer.
bool Present();
// Why the frame Present just handled was not drawn by the GPU ("CPU MODE", "PALETTE", "FACE"...); NULL when it
// was. A static string.
const char *LastWhy();
// The pass Present just handled drew nothing (the one that asks for a scene load, and the load's own): the screen keeps
// its picture, the software frame buffer's is an older one.
bool NothingDrawn();
// SITE CMDS: the next frame's command list is written to `path` before it is executed (one line per command).
extern volatile bool dumpRequest;
extern const char *dumpPath;
void InvalidateContent(); // a scene (tileset, sprite sheets) was loaded: textures made from the old ones are stale
// DrawAniTile rewrote tiles [first, first + count) of the tileset (all four flip variants): the GPU's copies are stale.
void TilesChanged(unsigned first, unsigned count);
extern uint32 tileDirty[TILE_COUNT / 32]; // bit per base tile, cleared by GpuRender when it drops its copies
extern bool tileDirtyAny;

// Recording entry points: true when the call was taken (the caller returns).
bool RecFill(uint32 color, int32 alphaR, int32 alphaG, int32 alphaB);
bool RecLine(int32 x1, int32 y1, int32 x2, int32 y2, uint32 color, int32 alpha, int32 ink, bool32 screenRelative);
bool RecRect(int32 x, int32 y, int32 w, int32 h, uint32 color, int32 alpha, int32 ink, bool32 screenRelative);
bool RecCircle(int32 x, int32 y, int32 radius, uint32 color, int32 alpha, int32 ink, bool32 screenRelative);
bool RecCircleOutline(int32 x, int32 y, int32 innerRadius, int32 outerRadius, uint32 color, int32 alpha, int32 ink, bool32 screenRelative);
bool RecFace(Vector2 *vertices, int32 vertCount, int32 r, int32 g, int32 b, int32 alpha, int32 ink);
bool RecBlendedFace(Vector2 *vertices, uint32 *colors, int32 vertCount, int32 alpha, int32 ink);
bool RecSprite(int32 x, int32 y, int32 width, int32 height, int32 sprX, int32 sprY, int32 direction, int32 ink, int32 alpha, int32 sheetID);
bool RecRoto(int32 x, int32 y, int32 pivotX, int32 pivotY, int32 width, int32 height, int32 sprX, int32 sprY, int32 scaleX, int32 scaleY,
             int32 direction, int16 rotation, int32 ink, int32 alpha, int32 sheetID);
bool RecLayer(TileLayer *layer, int kind);
bool RecDeformed(uint16 sheetID, int32 ink, int32 alpha);
// A CMD_SCENE3D with `bytes` of arena (GpuScene3D fills it); NULL when the buffers are full.
uint8 *RecScene3D(uint32 bytes);

// Statistics for the dev tools (commands of the last frame, how it was executed).
struct Stats {
    unsigned commands;
    unsigned replayed; // frames executed through the software renderer
    unsigned gpuFrames; // frames drawn by the GPU
    unsigned lastReason; // why the last frame fell back (GpuRender::Reason)
};
const Stats &GetStats();

} // namespace GpuFrame
} // namespace RSDK

// At the top of a framebuffer-writing function: record the call, or flush pending commands first when the
// call is an immediate one that must land after them. `rec` is the Rec* call.
#define GPUFRAME_REC(rec)                                                                                                                            \
    do {                                                                                                                                             \
        if (RSDK::GpuFrame::muted)                                                                                                                   \
            return;                                                                                                                                  \
        if (RSDK::GpuFrame::active) {                                                                                                                \
            if (RSDK::GpuFrame::rec)                                                                                                                 \
                return;                                                                                                                              \
        }                                                                                                                                            \
        else if (RSDK::GpuFrame::pending)                                                                                                            \
            RSDK::GpuFrame::Flush();                                                                                                                 \
    } while (0)

// The same, for the functions that tell the game something was drawn on screen (validDraw, which becomes the entity's
// onScreen): recorded, they never reach the software drawing that sets it, so `visible` (the test that drawing would
// have passed) sets it here. A cutscene waiting for a sprite to be on screen (EncoreIntro's ruby) hung without it.
#define GPUFRAME_REC_V(rec, visible)                                                                                                                 \
    do {                                                                                                                                             \
        const bool shown_ = (visible);                                                                                                               \
        RSDK::GpuFrame::onScreen |= shown_;                                                                                                          \
        if (RSDK::GpuFrame::muted)                                                                                                                   \
            return;                                                                                                                                  \
        if (RSDK::GpuFrame::active) {                                                                                                                \
            if (RSDK::GpuFrame::rec) {                                                                                                               \
                if (shown_)                                                                                                                          \
                    validDraw = true;                                                                                                                \
                return;                                                                                                                              \
            }                                                                                                                                        \
        }                                                                                                                                            \
        else if (RSDK::GpuFrame::pending)                                                                                                            \
            RSDK::GpuFrame::Flush();                                                                                                                 \
    } while (0)

// A draw recorded for nothing is dropped before it is recorded: `outside` is true when it would draw nothing (an invisible
// ink, or a box well outside the clip). The credits draw every letter of their text each frame, ~5000 sprites, most
// off screen: recording and emitting them cost ~30 ms on the 2DS.
#define GPUFRAME_CULL(outside)                                                                                                                       \
    do {                                                                                                                                             \
        if ((RSDK::GpuFrame::active || RSDK::GpuFrame::muted) && (outside))                                                                                                     \
            return;                                                                                                                                  \
    } while (0)

// For functions that cannot be deferred (palette changes, the 3D scene, dev text). `why` names it in the dev tools.
#define GPUFRAME_HAZARD(why)                                                                                                                         \
    do {                                                                                                                                             \
        if (RSDK::GpuFrame::active || RSDK::GpuFrame::pending)                                                                                       \
            RSDK::GpuFrame::Hazard(why);                                                                                                             \
    } while (0)

#else

#define GPUFRAME_REC(rec)
#define GPUFRAME_REC_V(rec, visible)
#define GPUFRAME_CULL(outside)
#define GPUFRAME_HAZARD(why)

#endif

#endif
