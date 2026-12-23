#include "RSDK/Core/RetroEngine.hpp"
#define PAD_ART_DATA
#include "PadArt.h"
#include "PadArt.hpp"

void RSDK::Port::PatchPadArt(const char *sheet, unsigned char *pixels, int width, int height)
{
    if (!pixels || strcmp(sheet, "UI/Controllers.gif") != 0 || width < PAD_ART_X + PAD_ART_W || height < PAD_ART_Y + PAD_ART_H)
        return;
    int x = 0, y = 0;
    for (unsigned i = 0; i + 1 < sizeof(padArt); i += 2) {
        for (int n = padArt[i]; n > 0 && y < PAD_ART_H; --n) {
            pixels[(PAD_ART_Y + y) * width + PAD_ART_X + x] = padArt[i + 1];
            if (++x == PAD_ART_W) {
                x = 0;
                ++y;
            }
        }
    }
}
