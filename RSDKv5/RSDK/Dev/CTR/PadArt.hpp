#pragma once

namespace RSDK
{
namespace Port
{
// Called with each sprite sheet just decoded: puts our console into UI/Controllers.gif, and START and
// SELECT into the two sheets of button prompts (PadArt.h).
void PatchPadArt(const char *sheet, unsigned char *pixels, int width, int height);
} // namespace Port
} // namespace RSDK
