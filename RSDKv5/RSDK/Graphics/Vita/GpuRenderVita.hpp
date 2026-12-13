#ifndef GPU_RENDER_VITA_HPP
#define GPU_RENDER_VITA_HPP

// The Vita's GPU renderer (GpuRender.cpp in this folder): GpuRender::Render (CTR/GpuRender.hpp) draws a recorded frame
// into a picture of the game's size with SceGxm; the render device then scales that picture to the screen.
//
// The GPU keeps the game's 8-bit data and its palette: sprite sheets, the tileset and every layer's tile map are
// textures of indices, and the fragment programs look each index up in the palette of its screen line (the line
// buffer's bank), so a palette change costs one small texture, not a new copy of the art. Layers are drawn as one quad
// a run of lines (a line where the scanlines deform), whose fragments walk the tile map: the same per-line positions
// and steps the software renderer uses, rotozoom and the Special Stage's floor included.

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/gxm.h>

namespace RSDK
{
namespace GpuRender
{

bool VitaInit(); // the programs and the picture; false (logged) when the programs are missing
bool VitaReady();
// The picture the last Render drew (RGBA): the game's size times Port::pictureScale (VitaPictureSize).
SceGxmTexture *VitaPicture();
void VitaPictureSize(int32 *w, int32 *h);
// The UI layer the last Render drew (424x240 RGBA, transparent around what is on it; PIXEL PERFECT's pause menu), or NULL.
SceGxmTexture *VitaUiPicture();
// What the screen fills among the UI layer's commands do to it (the pause menu's fade out): colour * keep + add.
void VitaUiFade(float keep[3], float add[3]);
// The picture as RGB565 (after Gxm::Finish), `pitch` pixels a row: the dev screenshot.
void VitaReadPicture(uint16 *out, int32 pitch);

} // namespace GpuRender
} // namespace RSDK

#endif

#endif
