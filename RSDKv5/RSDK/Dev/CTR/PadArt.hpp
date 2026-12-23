#pragma once

namespace RSDK
{
namespace Port
{
// Called with each sprite sheet just decoded: puts our console into UI/Controllers.gif (PadArt.h).
void PatchPadArt(const char *sheet, unsigned char *pixels, int width, int height);
} // namespace Port
} // namespace RSDK
