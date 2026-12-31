#ifndef VITA_UI_HPP
#define VITA_UI_HPP

// The Vita's own screens over the game, drawn by the CPU into an RGBA canvas as large as the display (960x544, the
// console's own font) that the render device lays over the game (blended): the loading box (the 3DS shows it on its bottom screen), the pause menu that
// SELECT opens (the 3DS bottom screen's tabs: GAME, OPTIONS, ACHIEVEMENTS, EXTRAS, DEBUG), the FPS counter and a
// question at boot (Ask).

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/gxm.h>

namespace RSDK
{
namespace VitaUi
{

void Init(); // after RenderDevice::Init
// After the engine's init: the game's HUD, ring, item box and emerald art copied for the GAME tab (as the 3DS).
void LoadArtAtBoot();

// Once per main-loop pass, before the engine: SELECT opens the menu, the open menu takes the buttons. True while the
// menu is open: the engine is skipped (the game stands still) and FlipScreen shows the last picture under the menu.
bool Frame();
bool Paused(); // open, and the game stands still under it (not in a netplay match, which the other console goes on with)
bool Open();
// Netplay (Net/NetPlay.cpp): a match starts and the menu goes; one ended, and it comes back on its ONLINE tab.
void CloseForMatch();
void OpenOnline();
float Fps(); // pictures in the last second

// From FlipScreen: a pass ended, its picture shown or skipped by FRAME SKIP (the FPS counter), and the 5-second perf line (the DEBUG tab shows it).
// `presentUs`: what making the picture of the recorded commands took (the counter's R line, not in a stable build).
void FrameShown(bool drawn = true, unsigned presentUs = 0);
void SetPerfLine(const char *line);

// The canvas as a texture to lay over the display (brought up to date here), or NULL when nothing is on it. Called
// while the display scene is open; `frame` is the display frame it is drawn in (Gxm::Submitted() + 1).
SceGxmTexture *Overlay(unsigned frame);
// The rows of the canvas that hold something [lo, hi): the rest is clear, and the display pass blends only these (the
// whole canvas over the screen cost 1.5 ms of GPU time a frame with just the FPS counter on it).
void OverlayRows(int *lo, int *hi);

// The loading box (the engine's BottomUi::Load* calls, see Dev/CTR/BottomUi.hpp): while a load runs the main loop
// stands still, so the box is drawn and the display flipped from inside the loaders, at most every 50 ms. Every
// load's time (LoadBegin to LoadEnd) goes to the log ("load: NAME N ms") and the DEBUG tab.
void LoadBegin(const char *title);
void LoadPhase(const char *step, float lo, float hi);
void LoadItem(int i, int n);
void LoadDetail(const char *file);
void LoadEnd();

// The console's Japanese font (opened at the first call, a couple of MB): the port's text can be in Japanese.
bool HasJapanese();

// A question in a box of its own loop (cross: the first button, circle: the second). 1 / 0; -1 without the GPU.
// `no` NULL: a notice with one button (cross); `lines` may be NULL with lineCount 0.
int Ask(const char *title, const char *const *lines, int lineCount, const char *yes, const char *no);

} // namespace VitaUi

// VitaRenderDevice.cpp: one display frame with the last picture (dimmed by `dim`) and the overlay, from outside the
// main loop's flip (the loaders, Ask).
void VitaPresentHold(float dim);

} // namespace RSDK

#endif

#endif
