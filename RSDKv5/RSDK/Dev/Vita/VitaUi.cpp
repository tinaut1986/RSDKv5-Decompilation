#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include "RSDK/Net/NetLink.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"
#include "RSDK/Graphics/Vita/VitaDev.hpp"
#include "RSDK/Dev/CTR/Updater.hpp"
#include "RSDK/Dev/CTR/PortText.hpp"
#include "VitaVersion.h" // PORT_VERSION_LABEL (platforms/Vita.cmake)

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <psp2/display.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <psp2/pvf.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include <math.h>
#include <unordered_map>

extern uint8 devTextStencil[]; // Dev/DevFont.hpp (in Drawing.cpp): 8x8 glyphs, a byte a pixel, 0x40 bytes a character

using namespace RSDK;

// The Vita's version of the 3DS bottom screen (Dev/CTR/BottomUi.cpp), drawn by the CPU into a canvas as large as the
// display (960x544) that the render device lays over the game. It follows the 3DS screen's MANIA theme: the navy of
// the game's menus with its diagonal stripes, panels with a cut corner and a shadow, each tab and cell in one of the
// game's four colours, the game's own HUD art (TIME / RINGS / SCORE labels and digits, the ring, the lives' heads, the
// item boxes' icons) and the save select's emeralds, copied out of the game's sprite sheets at boot. The text is the
// console's own font (ScePvf, antialiased, at the display's resolution), the buttons are drawn as the console's
// (cross, circle, the d-pad, L / R; accept and back as OPTIONS > ACCEPT BUTTON says), the options are a grid of cells as on the 3DS, and the front touch screen works.

namespace
{

// ---------------------------------------------------------------- the canvas

enum { W = 960, H = 544, M = 24, HEADER_H = 60, FOOTER_Y = 500 };

uint32 sCanvas[W * H]; // RGBA (R in the low byte), straight alpha
bool sReady;

// The GPU's two copies: one may be read by a frame in flight while the other is brought up to date. Each keeps the
// rows it lacks.
struct Copy {
    Gxm::Block block;
    SceGxmTexture tex;
    unsigned lastUse = 0;
    int32 lo = 0, hi = H;
};
Copy sCopy[2];
int32 sCur;
int32 sDrawnLo = H, sDrawnHi = 0; // rows the last redraw put something on (cleared by the next)
bool sDirty    = true;            // the canvas must be redrawn
bool sVisible;                    // something is on it

inline uint32 Rgba(int r, int g, int b, int a = 255) { return (uint32)a << 24 | (uint32)b << 16 | (uint32)g << 8 | (uint32)r; }
inline uint32 Hex(uint32 rgb, int a = 255) { return Rgba(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, a); }
inline int R(uint32 c) { return c & 0xFF; }
inline int G(uint32 c) { return (c >> 8) & 0xFF; }
inline int B(uint32 c) { return (c >> 16) & 0xFF; }
inline int A(uint32 c) { return c >> 24; }
uint32 Mix(uint32 a, uint32 b, float t) // canvas colours, t of the way from a to b (alpha of a)
{
    return Rgba((int)(R(a) + (R(b) - R(a)) * t), (int)(G(a) + (G(b) - G(a)) * t), (int)(B(a) + (B(b) - B(a)) * t), A(a));
}
uint32 WithAlpha(uint32 c, int a) { return (c & 0xFFFFFF) | (uint32)a << 24; }

// The 3DS screen's MANIA theme
const uint32 kNavy     = 0x0A1438;
const uint32 kMania[4] = { 0x2A6CF0, 0xE8333C, 0xF8C820, 0x34B24A }; // blue, red, yellow, green
uint32 CellEdge(int i) { return Hex(kMania[i & 3]); }
uint32 CellFill(int i) { return Mix(Hex(kMania[i & 3]), Hex(kNavy), 0.8f); }
uint32 CellLine(int i) { return Mix(Hex(kMania[i & 3]), Hex(0xFFFFFF), 0.4f); }
const uint32 kBg       = Hex(kNavy);
const uint32 kTabOffE  = Hex(0x2A3C78);
const uint32 kTabOffF  = Hex(0x101C48);
const uint32 kTabIcon  = Hex(0xB4C0E6);
const uint32 kText     = Hex(0xFFFFFF);
const uint32 kLabel    = Hex(0xE6ECFF);
const uint32 kDim      = Hex(0xC8D2F0);
const uint32 kFooter   = Hex(0x8CA0D8);
const uint32 kAccent   = Hex(0xFFE45C);
const uint32 kPopEdge  = Hex(0xF8C820);
const uint32 kPopFill  = Hex(0x12245C);
const uint32 kNoteEdge = Hex(0x2A6CF0);
const uint32 kNoteFill = Hex(0x070E28);
const uint32 kCyan     = Rgba(100, 220, 255);
const uint32 kGreen    = Rgba(110, 220, 130);
const uint32 kRed      = Rgba(240, 100, 100);
const uint32 kGold     = Rgba(255, 215, 0);

void Mark(int32 y, int32 h)
{
    if (h <= 0)
        return;
    if (y < sDrawnLo)
        sDrawnLo = y < 0 ? 0 : y;
    if (y + h > sDrawnHi)
        sDrawnHi = y + h > H ? H : y + h;
}

// ---- the shear of a slanted box's contents (THEME MANIA and PAUSE): what is drawn in a 45-degree box moves right the
// higher it is, so that its lines follow the box's edges. Each element (a run of text, a sprite, a button, a shape)
// moves as one by the shear at its middle, so the letters stay upright. ShearBox / ShearEnd around a box's contents.

struct {
    bool on;
    int32 mid; // the line that does not move
    float k;   // pixels right per pixel up
} sShear;
int32 sShearLock, sShearDx; // inside an element: its move, fixed

inline int32 ShearAt(int32 y) { return sShear.on ? (int32)lroundf((sShear.mid - y) * sShear.k) : 0; }
struct ShearElem {
    explicit ShearElem(int32 cy)
    {
        if (!sShearLock++)
            sShearDx = ShearAt(cy);
    }
    ~ShearElem()
    {
        if (!--sShearLock)
            sShearDx = 0;
    }
};
struct ShearNone { // the boxes themselves: not moved
    int32 lock, dx;
    ShearNone() : lock(sShearLock), dx(sShearDx) { sShearLock = 1, sShearDx = 0; }
    ~ShearNone() { sShearLock = lock, sShearDx = dx; }
};
void ShearBox(int32 y, int32 h, int32 lean)
{
    sShear.on  = lean > 0;
    sShear.mid = y + h / 2;
    sShear.k   = h > 1 ? (float)lean / (h - 1) : 0;
}
void ShearEnd() { sShear.on = false; }

int32 sClipTop = 0, sClipBot = H; // the rows drawn on (THEME MAIN MENU's list: between the tabs and the info label)

// `c` over the canvas pixel (straight alpha)
// x / 255 for 0 <= x < 65536, and x / d as a multiply (the blend below ran four divisions a pixel: the CLASSIC theme's
// translucent panels over its backdrop took 150 ms a redraw)
inline int32 Div255(int32 x) { return (x + 1 + (x >> 8)) >> 8; }
struct Recip {
    uint32 v[256];
    Recip()
    {
        v[0] = 0;
        for (int32 i = 1; i < 256; ++i) v[i] = (65536 + i - 1) / i;
    }
};
const Recip kRecip;
inline void PlotRaw(int32 x, int32 y, uint32 c)
{
    if ((unsigned)x >= W || y < sClipTop || y >= sClipBot)
        return;
    uint32 &d    = sCanvas[y * W + x];
    const int sa = A(c);
    if (sa >= 255 || !A(d)) {
        d = c;
        return;
    }
    if (!sa)
        return;
    const int da = Div255(A(d) * (255 - sa)), oa = sa + da;
    const uint32 r = kRecip.v[oa];
    d = Rgba(((R(c) * sa + R(d) * da) * r) >> 16, ((G(c) * sa + G(d) * da) * r) >> 16, ((B(c) * sa + B(d) * da) * r) >> 16, oa);
}
inline void Plot(int32 x, int32 y, uint32 c) { PlotRaw(x + (sShearLock ? sShearDx : ShearAt(y)), y, c); }

void Fill(int32 x, int32 y, int32 w, int32 h, uint32 c)
{
    ShearElem shear(y + h / 2);
    x += sShearDx;
    if (x < 0)
        w += x, x = 0;
    if (y < sClipTop)
        h -= sClipTop - y, y = sClipTop;
    if (x + w > W)
        w = W - x;
    if (y + h > sClipBot)
        h = sClipBot - y;
    if (w <= 0 || h <= 0)
        return;
    Mark(y, h);
    if (A(c) == 255) { // opaque: written as is
        for (int32 j = 0; j < h; ++j) {
            uint32 *row = sCanvas + (y + j) * W + x;
            for (int32 i = 0; i < w; ++i) row[i] = c;
        }
        return;
    }
    // translucent: PlotRaw's blend with the colour's terms worked out once
    const int32 sa = A(c);
    if (!sa)
        return;
    // (what is under a panel is mostly the backdrop's two colours: the last pixel's result is kept)
    const int32 cr = R(c) * sa, cg = G(c) * sa, cb = B(c) * sa;
    uint32 lastIn = 0, lastOut = c;
    for (int32 j = 0; j < h; ++j) {
        uint32 *row = sCanvas + (y + j) * W + x;
        for (int32 i = 0; i < w; ++i) {
            const uint32 d = row[i];
            if (d == lastIn) {
                row[i] = lastOut;
                continue;
            }
            uint32 out = c;
            if (A(d)) {
                const int32 da = Div255(A(d) * (255 - sa)), oa = sa + da;
                const uint32 r = kRecip.v[oa];
                out = Rgba(((cr + R(d) * da) * r) >> 16, ((cg + G(d) * da) * r) >> 16, ((cb + B(d) * da) * r) >> 16, oa);
            }
            lastIn = d, lastOut = out;
            row[i] = out;
        }
    }
}

// A filled triangle (pixel centres inside the edges)
void Tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32 c)
{
    const int32 minX = (int32)floorf(fminf(x0, fminf(x1, x2))), maxX = (int32)ceilf(fmaxf(x0, fmaxf(x1, x2)));
    const int32 minY = (int32)floorf(fminf(y0, fminf(y1, y2))), maxY = (int32)ceilf(fmaxf(y0, fmaxf(y1, y2)));
    const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0)
        return;
    ShearElem shear((minY + maxY) / 2);
    Mark(minY, maxY - minY + 1);
    for (int32 y = minY; y <= maxY; ++y)
        for (int32 x = minX; x <= maxX; ++x) {
            const float px = x + 0.5f, py = y + 0.5f;
            float e0 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
            float e1 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
            float e2 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
            if (area < 0)
                e0 = -e0, e1 = -e1, e2 = -e2;
            if (e0 >= 0 && e1 >= 0 && e2 >= 0)
                Plot(x, y, c);
        }
}

// A disc or a ring (inner > 0), with a soft edge
void Ring(float cx, float cy, float outer, float inner, uint32 c)
{
    ShearElem shear((int32)cy);
    const int32 x0 = (int32)(cx - outer - 1), x1 = (int32)(cx + outer + 1), y0 = (int32)(cy - outer - 1), y1 = (int32)(cy + outer + 1);
    Mark(y0, y1 - y0 + 1);
    for (int32 y = y0; y <= y1; ++y)
        for (int32 x = x0; x <= x1; ++x) {
            const float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
            float cov     = fminf(1.0f, fmaxf(0.0f, outer + 0.5f - d));
            if (inner > 0)
                cov = fminf(cov, fminf(1.0f, fmaxf(0.0f, d - inner + 0.5f)));
            if (cov > 0)
                Plot(x, y, WithAlpha(c, (int)(A(c) * cov)));
        }
}

// A line `t` pixels thick with soft edges
void Line(float ax, float ay, float bx, float by, float t, uint32 c)
{
    const int32 x0 = (int32)(fminf(ax, bx) - t - 1), x1 = (int32)(fmaxf(ax, bx) + t + 1);
    const int32 y0 = (int32)(fminf(ay, by) - t - 1), y1 = (int32)(fmaxf(ay, by) + t + 1);
    const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
    ShearElem shear((y0 + y1) / 2);
    Mark(y0, y1 - y0 + 1);
    for (int32 y = y0; y <= y1; ++y)
        for (int32 x = x0; x <= x1; ++x) {
            const float px  = x + 0.5f - ax, py = y + 0.5f - ay;
            float k         = len2 > 0 ? (px * dx + py * dy) / len2 : 0;
            k               = fminf(1, fmaxf(0, k));
            const float ex  = px - k * dx, ey = py - k * dy;
            const float cov = fminf(1.0f, fmaxf(0.0f, t / 2 + 0.5f - sqrtf(ex * ex + ey * ey)));
            if (cov > 0)
                Plot(x, y, WithAlpha(c, (int)(A(c) * cov)));
        }
}

// ---- text: the console's font (ScePvf), each size's glyphs rendered once into a cache of coverage bitmaps. Without
// the font (it could not be opened) the 8x8 debug glyphs stand in, scaled to the size.

enum Font { F_SMALL, F_BODY, F_BOLD, F_HEAD, F_TITLE, F_LABEL, F_BANNER, F_INFO, F_COUNT }; // the last three: THEME MANIA's
struct FontSpec {
    float cap; // capital letters' height in pixels
    bool bold;
};
const FontSpec kFontSpec[F_COUNT] = { { 9, false }, { 11, false }, { 11, true }, { 14, true }, { 20, true }, { 30, true }, { 34, true }, { 15, false } };

// The glyphs cached: ASCII, then Latin-1's signs and accented letters (the port's texts in other languages, UTF-8)
enum { GLYPH_FIRST = 32, GLYPH_ASCII = 95, GLYPH_LATIN = 0xA1, GLYPH_COUNT = GLYPH_ASCII + 0x100 - GLYPH_LATIN };
inline uint32 GlyphCode(int32 i) { return i < GLYPH_ASCII ? GLYPH_FIRST + i : GLYPH_LATIN + i - GLYPH_ASCII; }
inline int32 GlyphSlot(uint32 c) // -1: not one of them
{
    return c >= GLYPH_FIRST && c < GLYPH_FIRST + GLYPH_ASCII ? c - GLYPH_FIRST : c >= GLYPH_LATIN && c <= 0xFF ? c - GLYPH_LATIN + GLYPH_ASCII : -1;
}

// An accented letter's plain one (itself for the rest), and its accent
enum Accent { ACC_NONE, ACC_GRAVE, ACC_ACUTE, ACC_CIRCUMFLEX, ACC_TILDE, ACC_DIAERESIS, ACC_CEDILLA };
uint32 BaseLetter(uint32 c, Accent *accent = NULL)
{
    static const char kBase[]   = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy"; // from 0xC0
    static const char kAccent[] = "12345..612351235.412345..12352..12345..612351235.412345..12352.5";
    if (accent)
        *accent = c >= 0xC0 && c <= 0xFF && kAccent[c - 0xC0] != '.' ? (Accent)(kAccent[c - 0xC0] - '0') : ACC_NONE;
    return c == 0xA1 ? '!' : c == 0xBF ? '?' : c >= 0xC0 && c <= 0xFF ? (uint32)(uint8)kBase[c - 0xC0] : c;
}

// The character at s (UTF-8; '?' for four bytes and for a broken one; a no-break space is a space, which Wrapped does not
// break at) and its bytes
uint32 CharAt(const char *s, int32 *bytes)
{
    const uint8 *u = (const uint8 *)s;
    *bytes         = 1;
    if (u[0] < 0x80)
        return u[0];
    while ((u[*bytes] & 0xC0) == 0x80) ++*bytes;
    if (u[0] == 0xC2 && u[1] == 0xA0)
        return ' ';
    if (*bytes == 2 && u[0] >= 0xC2 && u[0] < 0xE0)
        return ((u[0] & 0x1F) << 6) | (u[1] & 0x3F);
    return *bytes == 3 && u[0] >= 0xE0 && u[0] < 0xF0 ? (uint32)(((u[0] & 0xF) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F)) : '?';
}
inline bool Wide(uint32 c) { return c > 0xFF; } // in none of the Latin caches: from the Japanese font
inline bool CharStart(char c) { return ((uint8)c & 0xC0) != 0x80; }

// `s` in capitals (UTF-8: the accented letters too)
void Upper(char *s)
{
    for (uint8 *p = (uint8 *)s; *p; ++p)
        *p = p > (uint8 *)s && p[-1] == 0xC3 && *p >= 0xA0 && *p != 0xB7 && *p != 0xBF ? *p - 0x20 : *p < 0x80 ? (uint8)toupper(*p) : *p;
}

struct Glyph {
    int16 w, h;     // the bitmap
    int16 left, top; // from the pen: the bitmap's left edge, its top above the baseline
    int16 adv;
    uint8 *a; // w x h coverage
};
struct FontCache {
    int16 cap;
    Glyph g[GLYPH_COUNT];
};
FontCache sFont[F_COUNT];
bool sPvf;

ScePvfPointer PvfAlloc(ScePvfPointer, ScePvfU32 size) { return malloc(size); }
ScePvfPointer PvfRealloc(ScePvfPointer, ScePvfPointer p, ScePvfU32 size) { return realloc(p, size); }
void PvfFree(ScePvfPointer, ScePvfPointer p) { free(p); }

void StencilFont(FontCache &f, float cap, bool bold)
{
    // The 8x8 glyphs' capitals are 7 rows high
    const int k = cap / 7 < 1.5f ? 1 : (int)(cap / 7 + 0.5f);
    f.cap       = (int16)(7 * k);
    for (int i = 0; i < GLYPH_COUNT; ++i) {
        const uint32 code = BaseLetter(GlyphCode(i)); // (no accents here)
        const uint8 *src  = devTextStencil + (code < 128 ? code : '?') * 0x40;
        int l = 8, r = -1;
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                if (src[y * 8 + x]) {
                    l = x < l ? x : l;
                    r = x > r ? x : r;
                }
        Glyph &g = f.g[i];
        if (r < 0) {
            g = { 0, 0, 0, 0, (int16)(4 * k), NULL };
            continue;
        }
        const int gw = (r - l + 1) * k + (bold ? 1 : 0);
        g.w = (int16)gw, g.h = (int16)(8 * k), g.left = 0, g.top = (int16)(7 * k), g.adv = (int16)(gw + k);
        g.a = (uint8 *)calloc((size_t)g.w * g.h, 1);
        if (!g.a)
            continue;
        for (int y = 0; y < 8; ++y)
            for (int x = l; x <= r; ++x)
                if (src[y * 8 + x])
                    for (int sy = 0; sy < k; ++sy)
                        for (int sx = 0; sx < k + (bold ? 1 : 0); ++sx) g.a[(y * k + sy) * g.w + (x - l) * k + sx] = 255;
    }
}

// The size that gives the capitals their height in pixels, measured on an H; returns it
float SetCapHeight(ScePvfFontId h, float cap)
{
    ScePvfCharInfo ci;
    float size = 2 * cap;
    scePvfSetCharSize(h, 20, 20);
    if (scePvfGetCharInfo(h, 'H', &ci) >= 0 && ci.glyphMetrics.height64 > 64)
        size = 20.0f * cap * 64 / (float)ci.glyphMetrics.height64;
    scePvfSetCharSize(h, size, size);
    return size;
}

// A character of an open font at its present size; g.adv 0: the font lacks it
void RenderGlyph(ScePvfFontId h, ScePvfCharCode code, Glyph &g)
{
    memset(&g, 0, sizeof(g));
    ScePvfCharInfo ci;
    if (scePvfGetCharInfo(h, code, &ci) < 0)
        return;
    g.adv = (int16)((ci.glyphMetrics.horizontalAdvance64 + 32) >> 6);
    ScePvfIrect rect;
    if (scePvfGetCharImageRect(h, code, &rect) < 0 || !rect.width || !rect.height)
        return;
    // the ink's box from the pen (26.6 fixed point), with a margin in case it goes a pixel past it
    const int32 left = ci.glyphMetrics.horizontalBearingX64 >> 6, top = (ci.glyphMetrics.horizontalBearingY64 + 63) >> 6;
    const int pad = 2, bw = (int)rect.width + 2 * pad + 1, bh = (int)rect.height + 2 * pad + 1;
    g.a = (uint8 *)calloc((size_t)bw * bh, 1);
    if (!g.a)
        return;
    ScePvfUserImageBufferRec img;
    memset(&img, 0, sizeof(img));
    img.pixelFormat  = SCE_PVF_USERIMAGE_DIRECT8;
    img.xPos64       = (pad - left) * 64; // the pen in the buffer
    img.yPos64       = (pad + top) * 64;  // the baseline in the buffer
    img.rect.width   = (ScePvfU16)bw;
    img.rect.height  = (ScePvfU16)bh;
    img.bytesPerLine = (ScePvfU16)bw;
    img.buffer       = g.a;
    if (scePvfGetCharGlyphImage(h, code, &img) < 0) {
        free(g.a);
        g.a = NULL;
        return;
    }
    g.w = (int16)bw, g.h = (int16)bh, g.left = (int16)(left - pad), g.top = (int16)(top + pad);
}

// ---- Japanese: thousands of characters, so the console's font for it is opened at the first one asked for and stays
// open, and each character is rendered the first time a size of the text needs it. Read from its file, not into memory.
// The game's own letters have none: they are in this font there too.
ScePvfFontId sJapFont[2]; // regular, bold
int sJapState;            // 0 not tried, 1 open, -1 cannot
std::unordered_map<uint32, Glyph> sJapGlyph[F_COUNT];

ScePvfLibId NewPvfLib()
{
    sceSysmoduleLoadModule(SCE_SYSMODULE_PGF); // the font library
    ScePvfInitRec rec = { NULL, 4, NULL, NULL, PvfAlloc, PvfRealloc, PvfFree };
    ScePvfError err   = 0;
    ScePvfLibId lib   = scePvfNewLib(&rec, &err);
    if (!lib || err < 0)
        return NULL;
    scePvfSetEM(lib, 72.0f / (10.125f * 128.0f)); // as vita2d: sizes in pixels
    scePvfSetResolution(lib, 72.0f, 72.0f);
    return lib;
}

ScePvfFontId OpenSystemFont(ScePvfLibId lib, ScePvfU16 language, bool bold, ScePvfU32 mode)
{
    ScePvfFontStyleInfo st;
    memset(&st, 0, sizeof(st));
    st.languageCode   = language;
    st.familyCode     = SCE_PVF_FAMILY_SANSERIF;
    st.style          = bold ? SCE_PVF_STYLE_BOLD : SCE_PVF_STYLE_REGULAR;
    ScePvfError err   = 0;
    const int32 index = scePvfFindOptimumFont(lib, &st, &err);
    ScePvfFontId h    = err >= 0 ? scePvfOpen(lib, index, mode, &err) : NULL;
    if (err < 0)
        h = NULL;
    ScePvfFontInfo info;
    if (h && scePvfGetFontInfo(h, &info) >= 0)
        DEV_LOG("vita ui font (language %d, bold %d): %s %s", language, bold, (const char *)info.fontStyleInfo.fontName,
                (const char *)info.fontStyleInfo.styleName);
    return h;
}

bool OpenJapanese()
{
    if (sJapState)
        return sJapState > 0;
    sJapState = -1;
    if (ScePvfLibId lib = NewPvfLib()) {
        for (int b = 0; b < 2; ++b) sJapFont[b] = OpenSystemFont(lib, SCE_PVF_LANGUAGE_J, b, 0); // 0: read from the file
        if (!sJapFont[1])
            sJapFont[1] = sJapFont[0];
        ScePvfCharInfo ci;
        if (sJapFont[0] && scePvfSetCharSize(sJapFont[0], 20, 20) >= 0 && scePvfGetCharInfo(sJapFont[0], 0x3042, &ci) >= 0) // a hiragana A
            sJapState = 1;
    }
    if (sJapState < 0)
        DEV_LOG("vita ui: no Japanese font");
    return sJapState > 0;
}

const Glyph *JapaneseGlyph(int font, uint32 c) // NULL: not to be had
{
    if (!OpenJapanese())
        return NULL;
    const auto it = sJapGlyph[font].find(c);
    if (it != sJapGlyph[font].end())
        return it->second.adv ? &it->second : NULL;
    ScePvfFontId h = sJapFont[kFontSpec[font].bold ? 1 : 0];
    SetCapHeight(h, kFontSpec[font].cap);
    Glyph &g = sJapGlyph[font][c];
    RenderGlyph(h, (ScePvfCharCode)c, g);
    return g.adv ? &g : NULL;
}

void InitFonts()
{
    ScePvfFontId hnd[2] = { NULL, NULL };
    ScePvfLibId lib     = NewPvfLib();
    if (lib)
        for (int b = 0; b < 2; ++b) hnd[b] = OpenSystemFont(lib, SCE_PVF_LANGUAGE_LATIN, b, 1);
    sPvf = hnd[0] && hnd[1];
    if (!sPvf)
        DEV_LOG("vita ui: no system font, the debug glyphs instead");

    for (int f = 0; f < F_COUNT; ++f) {
        FontCache &fc = sFont[f];
        if (!sPvf) {
            StencilFont(fc, kFontSpec[f].cap, kFontSpec[f].bold);
            continue;
        }
        ScePvfFontId h = hnd[kFontSpec[f].bold ? 1 : 0];
        // the size that gives the capitals their height: measured on an H
        const float size = SetCapHeight(h, kFontSpec[f].cap);
        fc.cap = (int16)(kFontSpec[f].cap + 0.5f);
        for (int i = 0; i < GLYPH_COUNT; ++i) {
            Glyph &g = fc.g[i];
            memset(&g, 0, sizeof(g));
            const ScePvfCharCode code = (ScePvfCharCode)GlyphCode(i);
            if (code > 0x7F && code < 0xC0 && code != 0xA1 && code != 0xBF)
                continue; // signs no text has
            RenderGlyph(h, code, g);
        }
        if (f == F_BODY) {
            const Glyph &gh = fc.g['H' - GLYPH_FIRST];
            DEV_LOG("vita ui font: size %.2f, H %dx%d top %d adv %d", size, gh.w, gh.h, gh.top, gh.adv);
        }
    }
    // The glyphs are all cached: the font is not needed any more
    for (int b = 0; b < 2; ++b)
        if (hnd[b])
            scePvfClose(hnd[b]);
    if (lib)
        scePvfDoneLib(lib);
}

inline const Glyph &GlyphOf(int font, uint32 c)
{
    if (Wide(c))
        if (const Glyph *g = JapaneseGlyph(font, c))
            return *g;
    int32 slot = GlyphSlot(c);
    if (slot >= GLYPH_ASCII && !sFont[font].g[slot].adv) // the font lacks it: its plain letter
        slot = GlyphSlot(BaseLetter(c));
    return sFont[font].g[slot < 0 ? '?' - GLYPH_FIRST : slot];
}

// ---- text: the game's own letters (OPTIONS > FONT), copied out of its sprite sheets at boot (LoadArtAtBoot): the small
// font of its menus' info labels (UI/SmallFont.bin, every case), and UI/UIElements.bin's small and medium capitals.
// Drawn as the game draws them, white with their dark edge, the white tinted to the text's colour. Sizes: the small font
// for the small and body text, the small capitals for the bold, the same twice as large for the headings, the medium
// capitals for the titles; a letter one set lacks comes from the next.
enum GameSet { GS_SMALLFONT, GS_LETTERS, GS_MEDIUM, GS_SLIM, GS_COUNT };
struct GameGlyph {
    int16 w, h, px, py;
    uint32 *pix; // w x h RGBA, NULL: not in the set
    bool has;    // the set has it (a space has no pixels)
};
GameGlyph sGame[GS_COUNT][GLYPH_COUNT];
bool sGameFont; // the sets were copied

bool GameText() { return Port::gameFont && sGameFont; }

struct GameRef {
    const GameGlyph *g;
    int32 s, gap;
    bool space;
    Accent accent; // drawn over (or under) the plain letter: the set has no such letter
};
GameRef GameGlyphOf(int font, uint32 c)
{
    int set = GS_SMALLFONT;
    int32 s = 1;
    switch (font) {
        case F_BOLD: set = GS_LETTERS; break;
        case F_HEAD: set = GS_LETTERS, s = 2; break;
        case F_TITLE: set = GS_MEDIUM; break;
        case F_LABEL: set = GS_SLIM, s = 2; break;   // THEME MANIA's options, as the game's OPTIONS menu
        case F_BANNER: set = GS_MEDIUM, s = 2; break; // THEME MANIA's heading
        case F_INFO: s = 2; break;                    // THEME MANIA's info label
        default: break;
    }
    if (set != GS_SMALLFONT)
        c = c < 0x80 ? (uint32)toupper(c) : c >= 0xE0 && c != 0xF7 && c != 0xFF ? c - 0x20 : c;
    Accent accent = ACC_NONE;
    if (GlyphSlot(c) < 0)
        c = '?';
    else if (c > 0x7F && !sGame[set][GlyphSlot(c)].has && !((c == 0xA1 || c == 0xBF) && sGame[GS_SMALLFONT][GlyphSlot(c)].has)) {
        c = BaseLetter(c, &accent);
        if (set != GS_SMALLFONT)
            c = (uint32)toupper(c); // (the sharp s)
    }
    int32 slot = GlyphSlot(c);
    if (slot < 0)
        slot = '?' - GLYPH_FIRST;
    while (!sGame[set][slot].has && set != GS_SMALLFONT) {
        // the medium capitals lack the digits: the small ones twice as large; the small capitals lack some signs
        if (set == GS_MEDIUM || set == GS_SLIM)
            set = GS_LETTERS, s *= 2;
        else
            set = GS_SMALLFONT;
    }
    const GameGlyph *g = &sGame[set][slot];
    if (!g->has)
        g = &sGame[GS_SMALLFONT]['?' - GLYPH_FIRST];
    return { g, s, set == GS_MEDIUM ? -1 : 0, c == ' ', accent };
}
// A space 4 pixels wide at every size (the capitals' own are wider than their letters)
int32 GameAdv(const GameRef &r) { return r.g->pix && !r.space ? (r.g->w + r.gap) * r.s : 4 * r.s; }

// TXT_CROSS / TXT_CIRCLE in a text: that face button's icon in its place (OPTIONS > ACCEPT BUTTON's values), the game's
// own when its art was copied (DrawInlineBtn, below)
#define TXT_CROSS  "\x01"
#define TXT_CIRCLE "\x02"
enum { INLINE_BTN_W = 26 };
inline bool InlineBtn(uint32 c) { return c == 1 || c == 2; }
void DrawInlineBtn(char c, int32 x, int32 cy);

// n: only its first n bytes
int32 TextW(const char *s, int font = F_BODY, int32 n = -1)
{
    int32 w = 0;
    if (GameText()) {
        for (int32 i = 0, len; s[i] && (n < 0 || i < n); i += len) {
            const uint32 c = CharAt(s + i, &len);
            w += InlineBtn(c) ? INLINE_BTN_W : Wide(c) ? GlyphOf(font, c).adv : GameAdv(GameGlyphOf(font, c));
        }
        return w;
    }
    for (int32 i = 0, len; s[i] && (n < 0 || i < n); i += len) {
        const uint32 c = CharAt(s + i, &len);
        w += InlineBtn(c) ? INLINE_BTN_W : GlyphOf(font, c).adv;
    }
    return w;
}

// An accent over a game letter that has none of its own (under it: the cedilla), in the letters' pixels with their dark
// edge around it. The capitals' ink starts a pixel down, their edge.
void GameAccentAt(int32 x, int32 cy, const GameRef &r, uint32 c)
{
    static const char *const kShape[][3] = { { "", "", "" }, { "#..", ".#.", "" }, { "..#", ".#.", "" }, { ".#.", "#.#", "" },
                                             { ".#.#", "#.#.", "" }, { "#.#", "", "" }, { ".#", "#.", "" } };
    const GameGlyph &g = *r.g;
    const char *const *shape = kShape[r.accent];
    const int32 s = r.s, w = (int32)strlen(shape[0]), h = shape[1][0] ? 2 : 1;
    const int32 left = (g.w - w) / 2, top = r.accent == ACC_CEDILLA ? g.h - 1 : -h;
    for (int pass = 0; pass < 2; ++pass) // the edge, then the ink
        for (int32 j = 0; j < h; ++j)
            for (int32 i = 0; i < w; ++i) {
                if (shape[j][i] != '#')
                    continue;
                const int32 px = x + (left + i) * s, py = cy + (g.py + top + j) * s;
                if (!pass)
                    Fill(px - s, py - s, 3 * s, (j == h - 1 && r.accent != ACC_CEDILLA ? 2 : 3) * s, WithAlpha(Rgba(0, 0, 0), A(c)));
                else
                    Fill(px, py, s, s, c);
            }
}

// A game letter centred (by its pivot) on cy, its left edge at x; the light pixels (the letter, not its edge) tinted
void GameGlyphAt(int32 x, int32 cy, const GameRef &r, uint32 c)
{
    const GameGlyph &g = *r.g;
    if (!g.pix)
        return;
    const int32 s = r.s, top = cy + g.py * s;
    for (int32 j = 0; j < g.h; ++j)
        for (int32 i = 0; i < g.w; ++i) {
            uint32 p = g.pix[j * g.w + i];
            if (!p)
                continue;
            const int lum = R(p) > G(p) ? (R(p) > B(p) ? R(p) : B(p)) : (G(p) > B(p) ? G(p) : B(p));
            if (lum > 128)
                p = Rgba(R(p) * R(c) / 255, G(p) * G(c) / 255, B(p) * B(c) / 255);
            p = WithAlpha(p, A(c));
            if (s == 1)
                Plot(x + i, top + j, p);
            else
                Fill(x + i * s, top + j * s, s, s, p);
        }
    if (r.accent != ACC_NONE)
        GameAccentAt(x, cy, r, c);
}

void GlyphAt(int32 x, int32 baseline, const Glyph &g, uint32 c)
{
    if (!g.a)
        return;
    const int32 ox = x + g.left, oy = baseline - g.top;
    const int ca   = A(c);
    for (int32 j = 0; j < g.h; ++j) {
        const uint8 *row = g.a + j * g.w;
        for (int32 i = 0; i < g.w; ++i)
            if (row[i])
                Plot(ox + i, oy + j, WithAlpha(c, ca * row[i] / 255));
    }
}

enum { LEFT, CENTER, RIGHT };

// `s` with its capitals centred on cy, from x (or centred on it, or ending at it), at most maxW pixels wide (bigger
// letters go down a size at a time for it; what still does not fit is cut with "..."); returns its width.
int32 Text(int32 x, int32 cy, const char *s, uint32 c, int font = F_BODY, int align = LEFT, int32 maxW = 0, bool shadow = true)
{
    char buf[384];
    snprintf(buf, sizeof(buf), "%s", s);
    while (maxW > 0 && TextW(buf, font) > maxW) {
        const int smaller = font == F_BANNER ? F_LABEL : font == F_LABEL ? F_TITLE : font == F_TITLE ? F_HEAD : font == F_HEAD ? F_BOLD : font == F_BOLD ? F_SMALL : -1;
        if (smaller < 0)
            break;
        font = smaller;
    }
    if (maxW > 0 && TextW(buf, font) > maxW) {
        int32 n = (int32)strlen(buf);
        while (n > 0 && TextW(buf, font, n) + TextW("...", font) > maxW) {
            --n;
            while (n > 0 && !CharStart(buf[n])) --n;
        }
        strcpy(buf + n, "...");
    }
    const int32 w = TextW(buf, font);
    ShearElem shear(cy);
    if (align == CENTER)
        x -= w / 2;
    else if (align == RIGHT)
        x -= w;
    if (GameText()) { // the game's letters carry their own edge: no shadow
        Mark(cy - 30, 60);
        int32 at = x;
        for (int32 i = 0, len; buf[i]; i += len) {
            const uint32 ch = CharAt(buf + i, &len);
            if (InlineBtn(ch)) {
                DrawInlineBtn((char)ch, at, cy);
                at += INLINE_BTN_W;
                continue;
            }
            if (Wide(ch)) {
                const Glyph &g   = GlyphOf(font, ch);
                const int32 base = cy + sFont[font].cap / 2;
                GlyphAt(at + 1, base + 1, g, Rgba(0, 0, 0, 160));
                GlyphAt(at, base, g, c);
                at += g.adv;
                continue;
            }
            const GameRef r = GameGlyphOf(font, ch);
            if (!r.space)
                GameGlyphAt(at, cy, r, c);
            at += GameAdv(r);
        }
        return w;
    }
    const int32 cap = sFont[font].cap, baseline = cy + cap / 2;
    Mark(baseline - cap * 2, cap * 3);
    const int32 sh = font == F_TITLE ? 2 : 1;
    if (shadow) {
        int32 at = x;
        for (int32 i = 0, len; buf[i]; i += len) {
            const uint32 ch = CharAt(buf + i, &len);
            if (InlineBtn(ch)) {
                at += INLINE_BTN_W;
                continue;
            }
            const Glyph &g = GlyphOf(font, ch);
            GlyphAt(at + sh, baseline + sh, g, Rgba(0, 0, 0, 160));
            at += g.adv;
        }
    }
    int32 at = x;
    for (int32 i = 0, len; buf[i]; i += len) {
        const uint32 ch = CharAt(buf + i, &len);
        if (InlineBtn(ch)) {
            DrawInlineBtn((char)ch, at, cy);
            at += INLINE_BTN_W;
            continue;
        }
        const Glyph &g = GlyphOf(font, ch);
        GlyphAt(at, baseline, g, c);
        at += g.adv;
    }
    return w;
}

// Whether a line may end between two characters: at a side of a Japanese one, but not before a closing sign, a small kana
// or a long vowel, nor after an opening bracket
bool CanBreak(uint32 a, uint32 b)
{
    static const uint16 kNotFirst[] = { 0x3001, 0x3002, 0xFF0C, 0xFF0E, 0xFF09, 0x300D, 0x300F, 0xFF01, 0xFF1F, 0xFF1A, 0x30FC, 0x30FB, 0x3041, 0x3043,
                                        0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087, 0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30C3, 0x30E3,
                                        0x30E5, 0x30E7, ')', ',', '.', '!', '?', ':', '%' };
    if ((!Wide(a) && !Wide(b)) || a == '(' || a == 0xFF08 || a == 0x300C || a == 0x300E)
        return false;
    for (uint16 c : kNotFirst)
        if (b == c)
            return false;
    return true;
}

// Words over lines `width` pixels wide, the first line's capitals centred on cy, at most `maxLines`; the lines used.
// measureOnly: nothing drawn.
int32 Wrapped(int32 x, int32 cy, const char *s, uint32 c, int32 width, int32 maxLines, int32 lineH, int font = F_BODY, int align = LEFT,
              bool measureOnly = false)
{
    int32 lines = 0;
    while (*s && lines < maxLines) {
        while (*s == ' ') ++s;
        if (!*s)
            break;
        int32 n = 0, lastBreak = -1, len;
        uint32 prev = ' ';
        while (s[n]) {
            const uint32 ch = CharAt(s + n, &len);
            if (s[n] == ' ' || CanBreak(prev, ch))
                lastBreak = n;
            if (TextW(s, font, n + 1) > width)
                break;
            prev = ch;
            n += len;
        }
        if (s[n] && lastBreak > 0)
            n = lastBreak;
        if (!n)
            CharAt(s, &n);
        char line[384];
        snprintf(line, sizeof(line), "%.*s", (int)n, s);
        if (!measureOnly)
            Text(align == CENTER ? x + width / 2 : x, cy + lines * lineH, line, c, font, align);
        s += n;
        ++lines;
    }
    return lines;
}

// ---- the 3DS screen's shapes

int32 CutOf(int32 h) { return h * 2 / 5 < 18 ? h * 2 / 5 : 18; }

// A cut panel: a rectangle without its top-right corner (Panel on the 3DS)
void CutShape(int32 x, int32 y, int32 w, int32 h, int32 c, uint32 col)
{
    Fill(x, y, w - c, h, col);
    Fill(x + w - c, y + c, c, h - c, col);
    Tri((float)(x + w - c), (float)y, (float)(x + w - c), (float)(y + c), (float)(x + w), (float)(y + c), col);
}

// ---- the game's menu shapes (THEME MANIA and PAUSE): UIWidgets_DrawParallelogram's slanted boxes, a black one over one
// in colour put a little up and to the left (UIButton_Draw), the chosen one's colour the pink of UIWidgets->buttonColor

bool Styled() { return Port::theme != Port::THEME_CLASSIC; }
const uint32 kPulse = Hex(0xD07CA0); // UIWidgets->buttonColors, half way through their cycle
// As the game's UIWidgets_DrawParallelogram for its buttons, choices, info labels and the pause menu: 45 degrees (the
// edge as wide as the shape is tall)
int32 LeanOf(int32 h) { return h; }

// A parallelogram leaning right: its top edge from x + lean to x + w, its bottom from x to x + w - lean
void Slant(int32 x, int32 y, int32 w, int32 h, int32 lean, uint32 col)
{
    if (h <= 0)
        return;
    ShearNone still;
    for (int32 j = 0; j < h; ++j) {
        const int32 off = h > 1 ? lean * (h - 1 - j) / (h - 1) : 0;
        Fill(x + off, y + j, w - lean, 1, col);
    }
}

// A slanted button: its colour behind, the black body in front; lean -1: 45 degrees. Returns the lean.
int32 SlantBox(int32 x, int32 y, int32 w, int32 h, uint32 col, int32 o = 4, int32 lean = -1, uint32 body = Rgba(0, 0, 0))
{
    const int32 l = lean >= 0 ? lean : LeanOf(h - o);
    Slant(x, y, w - o, h - o, l, col);
    Slant(x + o, y + o, w - o, h - o, l, body);
    return l;
}

// The info label (UIInfoLabel): a black slanted box in a white one. Returns the lean.
int32 SlantFrame(int32 x, int32 y, int32 w, int32 h, uint32 edge = Hex(0xF0F0F0))
{
    const int32 l = LeanOf(h);
    Slant(x, y, w, h, l, edge);
    Slant(x + 4, y + 3, w - 8, h - 6, l * (h - 6) / h, Rgba(0, 0, 0));
    return l;
}

// A cut panel with a shadow under it and a light top edge. THEME MANIA and PAUSE: a slanted box, its contents sheared
// to follow it (ShearBox; the caller ends it), which must fit lean / 2 in from each side (lean -1: 45 degrees). Returns
// the lean (0 in CLASSIC).
int32 Panel(int32 x, int32 y, int32 w, int32 h, uint32 edge, uint32 fill, int inset = 1, bool shadow = true, int32 lean = -1)
{
    if (Styled()) {
        const int32 l = SlantBox(x, y, w, h, edge, 4, lean);
        ShearBox(y, h, l);
        return l;
    }
    const int32 c      = CutOf(h);
    const uint32 solid = Mix(edge, fill, inset > 1 ? 0.75f : 0.45f);
    if (shadow)
        CutShape(x + 4, y + 4, w, h, c, Rgba(0, 0, 0, 110));
    CutShape(x, y, w, h, c, solid);
    Fill(x, y, w - c, 2, Mix(solid, Hex(0xFFFFFF), 0.45f));
    return 0;
}

// The outline of a cut panel, `t` pixels thick (the chosen cell, a question's box)
void Outline(int32 x, int32 y, int32 w, int32 h, uint32 col, int32 t = 2)
{
    const int32 c = CutOf(h);
    Fill(x, y, w - c, t, col);
    Fill(x, y, t, h, col);
    Fill(x, y + h - t, w, t, col);
    Fill(x + w - t, y + c, t, h - c, col);
    Line(x + w - c - 0.5f + t / 2.0f, y + t / 2.0f, x + w - t / 2.0f, y + c + 0.5f - t / 2.0f, (float)t + 0.4f, col);
}

// A cell: in its colour, the chosen one brighter with a white outline
void Cell(int32 x, int32 y, int32 w, int32 h, int i, bool on, bool lit = true)
{
    if (Styled()) {
        x += ShearAt(y + h / 2); // a button in a sheared box
        SlantBox(x, y, w, h, on ? kPulse : lit ? CellEdge(i) : kTabOffE, on ? 6 : 4);
        return;
    }
    if (on) {
        Panel(x, y, w, h, CellEdge(i), Mix(CellEdge(i), kBg, 0.25f));
        Outline(x, y, w, h, kText, 3);
    }
    else if (lit)
        Panel(x, y, w, h, CellEdge(i), CellFill(i));
    else
        Panel(x, y, w, h, kTabOffE, kTabOffF);
}

// A box that asks or tells: the navy of the menus with a gold outline. THEME MANIA and PAUSE: a slanted frame half its
// height wider each side, so that what is laid out in (x, w) fits; its contents sheared (the caller ends it).
void PopBox(int32 x, int32 y, int32 w, int32 h)
{
    if (Styled()) {
        ShearBox(y, h, SlantFrame(x - h / 2, y, w + h, h));
        return;
    }
    Panel(x, y, w, h, kPopFill, kPopFill, 2);
    Outline(x, y, w, h, kPopEdge, 3);
}

// A panel that tells (the loading box, the toasts): as PopBox, wider in THEME MANIA and PAUSE so its layout stays;
// body: its colour there (black: the game's buttons')
int32 WidePanel(int32 x, int32 y, int32 w, int32 h, uint32 edge, uint32 fill, uint32 body = Rgba(0, 0, 0))
{
    if (Styled()) {
        const int32 l = SlantBox(x - h / 2, y, w + h, h, edge, 4, -1, body);
        ShearBox(y, h, l);
        return l;
    }
    return Panel(x, y, w, h, edge, fill, 1);
}

// The navy of the game's menus over the whole canvas, with its diagonal stripes a shade lighter from top to bottom
void Backdrop(int32 top, int32 bottom, int alpha)
{
    // drawn once for each (top, bottom, alpha) and copied after that
    static uint32 *cache[2];
    static int32 cacheKey[2] = { -1, -1 };
    const int32 key = (top << 20) | (bottom << 8) | alpha, slot = cacheKey[0] == key ? 0 : cacheKey[1] == key ? 1 : -1;
    Mark(0, H);
    if (slot >= 0 && cache[slot]) {
        memcpy(sCanvas, cache[slot], (size_t)W * H * 4);
        return;
    }
    const uint32 bg = WithAlpha(kBg, alpha), stripe = WithAlpha(Mix(kBg, Hex(0x2A6CF0), 0.14f), alpha);
    for (int32 y = 0; y < H; ++y) {
        uint32 *row = sCanvas + y * W;
        if (y < top || y >= bottom) {
            for (int32 x = 0; x < W; ++x) row[x] = bg;
            continue;
        }
        int32 k = (H * 132 - y) % 132; // the stripes rise to the right, 60 pixels wide, every 132
        for (int32 x = 0; x < W; ++x, k = k == 131 ? 0 : k + 1) row[x] = k < 60 ? stripe : bg;
    }
    static int32 next;
    if (!cache[next])
        cache[next] = (uint32 *)malloc((size_t)W * H * 4);
    if (cache[next]) {
        memcpy(cache[next], sCanvas, (size_t)W * H * 4);
        cacheKey[next] = key;
        next ^= 1;
    }
}

// Rows of '.' / 'X', centred on (cx, cy), each pixel s x s
void Bitmap(const char *const *rows, int32 n, int32 cx, int32 cy, uint32 col, int32 s = 2)
{
    const int32 w = (int32)strlen(rows[0]);
    for (int32 r = 0; r < n; ++r)
        for (int32 c = 0; c < w; ++c)
            if (rows[r][c] == 'X')
                Fill(cx - w * s / 2 + c * s, cy - n * s / 2 + r * s, s, s, col);
}

// ---- the console's buttons

// BTN_OK / BTN_BACK: the accept and back buttons, drawn as cross and circle, or swapped (OPTIONS > ACCEPT BUTTON)
enum Btn { BTN_OK, BTN_BACK, BTN_TRIANGLE, BTN_SQUARE, BTN_UPDOWN, BTN_LEFTRIGHT, BTN_DPAD, BTN_L, BTN_R, BTN_SELECT, BTN_START };
enum { BTN_R_PX = 11 }; // a face button's radius

int32 BtnW(Btn b)
{
    switch (b) {
        case BTN_L:
        case BTN_R: return 32;
        case BTN_SELECT:
        case BTN_START: return TextW(b == BTN_SELECT ? "SELECT" : "START", F_SMALL) + 18;
        default: return 2 * BTN_R_PX + 1;
    }
}

bool DrawGameButton(int i, int32 cx, int32 cy); // the game's own PlayStation button (below, with the game's art)

// The button `b` with its left edge at x, centred on cy; returns its width.
int32 DrawBtn(int32 x, int32 cy, Btn b, bool literal = false)
{
    if (!literal && Port::CircleAccepts() && (b == BTN_OK || b == BTN_BACK))
        b = b == BTN_OK ? BTN_BACK : BTN_OK; // the shape below: BTN_OK's is the cross
    ShearElem shear(cy);
    const float r = BTN_R_PX, cx = x + r + 0.5f, fy = (float)cy;
    const uint32 disc = Rgba(28, 30, 40), rim = Rgba(150, 156, 172);
    switch (b) {
        case BTN_OK:
        case BTN_BACK:
        case BTN_TRIANGLE:
        case BTN_SQUARE: {
            if (Styled() && DrawGameButton(b == BTN_OK ? 0 : b == BTN_BACK ? 1 : b == BTN_SQUARE ? 2 : 3, (int32)cx, cy))
                return BtnW(b);
            Ring(cx, fy, r, 0, rim);
            Ring(cx, fy, r - 1.5f, 0, disc);
            const float k = r * 0.42f, t = r * 0.2f;
            if (b == BTN_OK) {
                const uint32 c = Rgba(124, 178, 232);
                Line(cx - k, fy - k, cx + k, fy + k, t, c);
                Line(cx - k, fy + k, cx + k, fy - k, t, c);
            }
            else if (b == BTN_BACK)
                Ring(cx, fy, r * 0.52f, r * 0.33f, Rgba(255, 102, 102));
            else if (b == BTN_TRIANGLE) {
                const uint32 c = Rgba(64, 224, 160);
                Line(cx, fy - k * 1.1f, cx - k, fy + k * 0.75f, t * 0.9f, c);
                Line(cx - k, fy + k * 0.75f, cx + k, fy + k * 0.75f, t * 0.9f, c);
                Line(cx + k, fy + k * 0.75f, cx, fy - k * 1.1f, t * 0.9f, c);
            }
            else {
                const uint32 c = Rgba(240, 128, 200);
                const float q  = k * 0.85f;
                Line(cx - q, fy - q, cx + q, fy - q, t * 0.9f, c);
                Line(cx + q, fy - q, cx + q, fy + q, t * 0.9f, c);
                Line(cx + q, fy + q, cx - q, fy + q, t * 0.9f, c);
                Line(cx - q, fy + q, cx - q, fy - q, t * 0.9f, c);
            }
            return BtnW(b);
        }
        case BTN_UPDOWN:
        case BTN_LEFTRIGHT:
        case BTN_DPAD: { // the d-pad, the arms in use lit
            const uint32 off = Rgba(90, 96, 112), on = kText;
            const int32 a = 7, len = 2 * BTN_R_PX + 1, ix = (int32)cx;
            Fill(ix - a / 2, cy - len / 2, a, len, b != BTN_LEFTRIGHT ? on : off);
            Fill(ix - len / 2, cy - a / 2, len, a, b != BTN_UPDOWN ? on : off);
            Fill(ix - a / 2, cy - a / 2, a, a, Rgba(60, 64, 78));
            return BtnW(b);
        }
        case BTN_L:
        case BTN_R:
        case BTN_SELECT:
        case BTN_START: {
            const char *s = b == BTN_L ? "L" : b == BTN_R ? "R" : b == BTN_SELECT ? "SELECT" : "START";
            const int32 w = BtnW(b), h = 20;
            Fill(x + 3, cy - h / 2, w - 6, h, rim);
            Fill(x, cy - h / 2 + 3, w, h - 6, rim);
            Fill(x + 4, cy - h / 2 + 2, w - 8, h - 4, disc);
            Fill(x + 2, cy - h / 2 + 4, w - 4, h - 8, disc);
            Text(x + w / 2, cy, s, kText, b == BTN_L || b == BTN_R ? F_BOLD : F_SMALL, CENTER, 0, false);
            return w;
        }
    }
    return 0;
}

struct Hint {
    Btn b, b2; // b2 = b: one button
    const char *label; // in English (translated where drawn)
};

// Hints in a row, centred on cx: buttons then their label
int32 HintsW(const Hint *h, int32 n)
{
    int32 total = 0;
    for (int32 i = 0; i < n; ++i)
        total += BtnW(h[i].b) + (h[i].b2 != h[i].b ? BtnW(h[i].b2) + 4 : 0) + 8 + TextW(Port::Tr(h[i].label), F_BOLD) + (i + 1 < n ? 32 : 0);
    return total;
}

void Hints(int32 cx, int32 cy, const Hint *h, int32 n, uint32 col)
{
    const int32 total = HintsW(h, n);
    int32 x = cx - total / 2;
    for (int32 i = 0; i < n; ++i) {
        x += DrawBtn(x, cy, h[i].b);
        if (h[i].b2 != h[i].b)
            x += 4 + DrawBtn(x + 4, cy, h[i].b2);
        x += 8;
        x += Text(x, cy, Port::Tr(h[i].label), col, F_BOLD) + 32;
    }
}

// ---------------------------------------------------------------- the game's art

// Copies of the game's sprite frames (RGBA), made at boot through their palettes: the HUD (Global/HUD.bin: the labels,
// their red frames, the time's marks, the "x", the digits, the heads), the ring, the item boxes' icons, and the save
// select's emeralds (UI/SaveSelect.bin animation 4: the seven, then the empty slot). As BottomUi.cpp's LoadArt.
enum { ITEM_TYPES = 18 };
enum ArtId {
    ART_SCORE, ART_TIME, ART_TIME_RED, ART_RINGS, ART_RINGS_RED, ART_MARKS, ART_X, ART_DIGIT,
    ART_LIFE    = ART_DIGIT + 10,
    ART_STOCK   = ART_LIFE + 5,
    ART_RING    = ART_STOCK + 5,
    ART_ITEM,
    ART_EMERALD = ART_ITEM + ITEM_TYPES, // 8: the seven, then the empty slot
    ART_PSBTN   = ART_EMERALD + 8,       // UI/Buttons.bin's PS4 set: cross, circle, square, triangle
    ART_ARROW   = ART_PSBTN + 4,         // UI/UIElements.bin's arrows: left, right, up, down
    ART_HEADBAR = ART_ARROW + 4,         // UI/UIElements.bin's heading bar (UIHeading)
    ART_HEADING,                         // UI/HeadingsEN.bin's OPTIONS, EXTRAS
    ART_SPINNER = ART_HEADING + 2,       // UI/WaitSpinner.bin's spinning ball (OPTIONS > LOADING: ICON)
    ART_COUNT   = ART_SPINNER + 8,
};
struct Art {
    int16 w, h, px, py;
    uint32 *pix; // w x h, NULL: not there
};
Art sArt[ART_COUNT];
bool sArtReady, sEmeraldReady;
// The spinning ball's frames: how many, each one's duration and the animation's speed (as the engine's ProcessAnimation:
// the timer goes up by the speed every game frame, the frame changes when it passes the duration)
int32 sSpinCount, sSpinSpeed, sSpinDur[8];

const SpriteFrame *FindFrame(uint16 id, int anim, int frame)
{
    if (id >= SPRFILE_COUNT)
        return NULL;
    const SpriteAnimation &sa = spriteAnimationList[id];
    if (!sa.animations || !sa.frames || anim >= sa.animCount || frame >= sa.animations[anim].frameCount)
        return NULL;
    const SpriteFrame *f   = &sa.frames[sa.animations[anim].frameListOffset + frame];
    const GFXSurface &surf = gfxSurface[f->sheetID];
    if (!surf.pixels || f->sprX + f->width > surf.width || f->sprY + f->height > surf.height || f->width <= 0 || f->height <= 0)
        return NULL;
    return f;
}

// A frame's pixels through a palette (RGB565), index 0 transparent; NULL without memory
uint32 *FramePixels(const SpriteFrame *f, const uint16 *pal)
{
    uint32 *pix = (uint32 *)malloc((size_t)f->width * f->height * 4);
    if (!pix)
        return NULL;
    const GFXSurface &surf = gfxSurface[f->sheetID];
    for (int y = 0; y < f->height; ++y)
        for (int x = 0; x < f->width; ++x) {
            const uint8 index     = surf.pixels[(f->sprY + y) * surf.width + f->sprX + x];
            const uint16 c        = pal[index];
            pix[y * f->width + x] = index ? Rgba(((c >> 11) << 3) | (c >> 13), (((c >> 5) & 63) << 2) | ((c >> 9) & 3), ((c & 31) << 3) | ((c >> 2) & 7)) : 0;
        }
    return pix;
}

bool CopyFrame(int artId, const SpriteFrame *f, const uint16 *pal)
{
    if (!f)
        return false;
    Art &a = sArt[artId];
    a.pix  = FramePixels(f, pal);
    if (!a.pix)
        return false;
    a.w = f->width, a.h = f->height, a.px = f->pivotX, a.py = f->pivotY;
    return true;
}

// The printable ASCII and Latin-1 letters of a font animation (each frame names its character)
int32 CopyGlyphs(int set, uint16 id, int anim, const uint16 *pal)
{
    if (id >= SPRFILE_COUNT)
        return 0;
    const SpriteAnimation &sa = spriteAnimationList[id];
    if (!sa.animations || !sa.frames || anim >= sa.animCount)
        return 0;
    const SpriteAnimationEntry &e = sa.animations[anim];
    int32 n                       = 0;
    for (int i = 0; i < e.frameCount; ++i) {
        const uint16 ch = sa.frames[e.frameListOffset + i].unicodeChar;
        const int32 slot = GlyphSlot(ch);
        if (slot < 0 || sGame[set][slot].has)
            continue;
        const SpriteFrame *f = FindFrame(id, anim, i);
        GameGlyph &g         = sGame[set][slot];
        if (!f) {
            if (ch == ' ') // a space may have no pixels at all
                g.has = true, g.w = 4;
            continue;
        }
        g.pix = FramePixels(f, pal);
        if (!g.pix)
            continue;
        g.w = f->width, g.h = f->height, g.px = f->pivotX, g.py = f->pivotY, g.has = true;
        ++n;
    }
    return n;
}

// The colours a sprite file's first sheet was drawn with: its GIF's global colour table (RGB565), which does not depend
// on the scene (the menus' sprites use palette rows the game config does not hold).
bool SheetPalette(const char *bin, uint16 *pal)
{
    char path[0x100], sheet[0x100];
    snprintf(path, sizeof(path), "Data/Sprites/%s", bin);
    FileInfo info;
    InitFileInfo(&info);
    if (!LoadFile(&info, path, FMODE_RB))
        return false;
    bool ok = ReadInt32(&info, false) == RSDK_SIGNATURE_SPR;
    if (ok) {
        ReadInt32(&info, false);
        ok = ReadInt8(&info) > 0;
        if (ok)
            ReadString(&info, sheet);
    }
    CloseFile(&info);
    if (!ok)
        return false;
    snprintf(path, sizeof(path), "Data/Sprites/%s", sheet);
    InitFileInfo(&info);
    if (!LoadFile(&info, path, FMODE_RB))
        return false;
    uint8 head[13], rgb[256 * 3];
    ReadBytes(&info, head, sizeof(head));
    const int n = 2 << (head[10] & 7);
    ok          = !memcmp(head, "GIF", 3) && (head[10] & 0x80);
    if (ok)
        ReadBytes(&info, rgb, n * 3);
    CloseFile(&info);
    if (!ok)
        return false;
    for (int i = 0; i < 256; ++i)
        pal[i] = i < n ? (uint16)(((rgb[i * 3] >> 3) << 11) | ((rgb[i * 3 + 1] >> 2) << 5) | (rgb[i * 3 + 2] >> 3)) : 0;
    return true;
}

// Frame `id` drawn as the game does at (x, y): its pivot from there, `s` times its size. grey: its own shading in grey.
void DrawArt(int id, int32 x, int32 y, int32 s, bool grey = false)
{
    const Art &a = sArt[id];
    if (!a.pix)
        return;
    x += a.px * s, y += a.py * s;
    ShearElem shear(y + a.h * s / 2);
    Mark(y, a.h * s);
    for (int32 j = 0; j < a.h; ++j)
        for (int32 i = 0; i < a.w; ++i) {
            uint32 c = a.pix[j * a.w + i];
            if (!c)
                continue;
            if (grey) {
                const int l = (R(c) * 77 + G(c) * 150 + B(c) * 29) >> 8;
                c           = Rgba(l * 210 / 255, l * 215 / 255, l * 225 / 255);
            }
            Fill(x + i * s, y + j * s, s, s, c);
        }
}

// Frame `id` centred on (cx, cy)
void DrawArtCentred(int id, int32 cx, int32 cy, int32 s, bool grey = false)
{
    const Art &a = sArt[id];
    DrawArt(id, cx - a.w * s / 2 - a.px * s, cy - a.h * s / 2 - a.py * s, s, grey);
}

bool DrawGameButton(int i, int32 cx, int32 cy)
{
    if (!sArt[ART_PSBTN + i].pix)
        return false;
    DrawArtCentred(ART_PSBTN + i, cx, cy, 1);
    return true;
}

// A text's TXT_CROSS / TXT_CIRCLE: the game's own icon (its colours, whatever the theme), else the drawn one
void DrawInlineBtn(char c, int32 x, int32 cy)
{
    const int32 cx = x + INLINE_BTN_W / 2;
    if (!DrawGameButton(c == 1 ? 0 : 1, cx, cy))
        DrawBtn(cx - BTN_R_PX, cy, c == 1 ? BTN_OK : BTN_BACK, true);
}

// HUD_DrawNumbersBase10:the digits from the right, 8 px apart, the last one at (x, y); digits 0: as many as needed
void DrawNumber(int value, int digits, int32 x, int32 y, int32 s)
{
    if (value < 0)
        value = 0;
    if (!digits)
        for (int v = value; v > 0 || !digits; v /= 10) ++digits;
    for (int d = 1; digits--; d *= 10, x -= 8 * s) DrawArt(ART_DIGIT + value / d % 10, x, y, s);
}

// Where a number's last digit goes for its right edge at `right` and its bottom at `bottom`
void NumberAnchor(int32 right, int32 bottom, int32 s, int32 *x, int32 *y)
{
    const Art &d = sArt[ART_DIGIT];
    *x           = right - (d.px + d.w) * s;
    *y           = bottom - (d.py + d.h) * s;
}

SceInt64 NowUs() { return sceKernelGetProcessTimeWide(); }
bool Flash() { return (NowUs() / (1000000 * 8 / 60)) & 1; } // the HUD's 8-frame blink

// ---------------------------------------------------------------- input

// ReadPad swaps cross and circle with ACCEPT BUTTON CIRCLE: in this menu SCE_CTRL_CROSS stands for the accept
// button and SCE_CTRL_CIRCLE for the back one, whichever the player chose.
uint32 sHeld, sPressed;
uint32 SwapOkBack(uint32 b)
{
    const uint32 x = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE;
    return (b & x) == SCE_CTRL_CROSS || (b & x) == SCE_CTRL_CIRCLE ? b ^ x : b;
}
int32 sRepeatFrames;
bool sTouchDown, sTouchWas;
int32 sTouchX, sTouchY; // canvas pixels
int32 sStickRY = 128;   // the right stick's up / down (0 up, 255 down)

#if !PORT_IS_RELEASE
// Debug: ux0:data/SonicMania/debug/ui-keys.txt holds SCE_CTRL_* masks in hex ("1 200 200 200 4000": SELECT, R three
// times, CROSS), pressed one at a time, one every 15 frames, for this menu (debug/input.txt reaches only the game).
// The file is emptied as they are used, and removed at the end.
uint32 sDebugKey;
uint32 DebugKeys()
{
    static int32 frames;
    if (++frames % 15)
        return 0;
    const char *path = "ux0:data/SonicMania/debug/ui-keys.txt";
    FILE *f          = fopen(path, "r");
    if (!f)
        return 0;
    char text[512] = "";
    const size_t n = fread(text, 1, sizeof(text) - 1, f);
    fclose(f);
    text[n]    = 0;
    char *rest = NULL;
    const uint32 mask = (uint32)strtoul(text, &rest, 16);
    while (*rest == ' ' || *rest == '\r' || *rest == '\n')
        ++rest;
    if (*rest) {
        if (FILE *w = fopen(path, "w")) {
            fputs(rest, w);
            fclose(w);
        }
    }
    else
        sceIoRemove(path);
    sDebugKey = mask; // logged by VitaUi::Frame, with the menu's state
    return mask;
}
#endif

void ReadPad()
{
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
#if !PORT_IS_RELEASE
    pad.buttons |= DebugKeys();
#endif
    const uint32 b      = Port::CircleAccepts() ? SwapOkBack(pad.buttons) : pad.buttons;
    sStickRY            = pad.ry;
    sPressed            = b & ~sHeld;
    sHeld               = b;
    const uint32 arrows = SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT;
    if (b & arrows) {
        if (++sRepeatFrames >= 20 && !(sRepeatFrames % 4))
            sPressed |= b & arrows;
    }
    else
        sRepeatFrames = 0;

    SceTouchData touch;
    memset(&touch, 0, sizeof(touch));
    sTouchWas  = sTouchDown;
    sTouchDown = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) >= 0 && touch.reportNum > 0;
    if (sTouchDown) {
        sTouchX = touch.report[0].x * W / 1920;
        sTouchY = touch.report[0].y * H / 1088;
    }
}
bool Tapped() { return sTouchDown && !sTouchWas; }

// The game's own touch input (its menus answer touches, as on the phones): the front screen's fingers, 0..1 over the
// game's picture (the whole display but with WIDE VIEW OFF at a pixel-perfect scaling: Port::PictureRect). Not while
// SELECT's menu is open, nor until the finger that closed it is lifted. A touch in the bottom left corner opens SELECT's menu (the top corners are the menus' BACK and
// CONFIRM, and the top left one RSDK's dev menu when the engine has it on; the bottom left one holds only the lives).
bool sGameTouchHeld;
void GameTouch(bool menuOpen)
{
    SceTouchData touch;
    memset(&touch, 0, sizeof(touch));
    const bool down = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) >= 0 && touch.reportNum > 0;
    touchInfo.count = 0;
    if (!down)
        sGameTouchHeld = false;
    if (menuOpen || sGameTouchHeld || !down || NetPlay::Playing()) // (a match: only the keys both consoles have)
        return;
    int32 px, py, pw, ph;
    Port::PictureRect(&px, &py, &pw, &ph);
    const int32 n = touch.reportNum < 0x10 ? touch.reportNum : 0x10;
    for (int32 i = 0; i < n; ++i) {
        float x = (touch.report[i].x * 0.5f - px) / pw, y = (touch.report[i].y * 0.5f - py) / ph;
        touchInfo.x[touchInfo.count]    = x < 0 ? 0 : x > 1 ? 1 : x;
        touchInfo.y[touchInfo.count]    = y < 0 ? 0 : y > 1 ? 1 : y;
        touchInfo.down[touchInfo.count] = true;
        ++touchInfo.count;
    }
}
bool CornerTapped()
{
    return Tapped() && sTouchX * 424 <= 32 * W && (H - sTouchY) * 240 <= 32 * H;
}

// The game's menu sounds for SELECT's menu (UIWidgets' bleep and accept; the woosh going back), when the scene has them
enum { SFX_NONE, SFX_BLEEP, SFX_ACCEPT, SFX_BACK };
int32 sSound;
void MenuSound(int32 kind)
{
    const char *const names[] = { "", "Global/MenuBleep.wav", "Global/MenuAccept.wav", "Global/MenuWoosh.wav" };
    if (kind <= SFX_NONE || kind > SFX_BACK)
        return;
    const uint16 sfx = GetSfx(names[kind]);
    if (sfx < SFX_COUNT)
        PlaySfx(sfx, 0, 0xFF);
}

// What the last redraw put where (for the touch screen)
struct Hit {
    int16 x, y, w, h;
    int32 id;
};
Hit sHits[96];
int32 sHitCount;
void AddHit(int32 x, int32 y, int32 w, int32 h, int32 id)
{
    if (sHitCount < 96)
        sHits[sHitCount++] = { (int16)x, (int16)y, (int16)w, (int16)h, id };
}
int32 HitAt(int32 x, int32 y)
{
    for (int32 i = sHitCount - 1; i >= 0; --i)
        if (x >= sHits[i].x && x < sHits[i].x + sHits[i].w && y >= sHits[i].y && y < sHits[i].y + sHits[i].h)
            return sHits[i].id;
    return -1;
}
enum { HIT_TAB = 100, HIT_ROW = 200, HIT_CLOSE = 500, HIT_YES = 501, HIT_NO = 502 };

// A move on a grid of `n` cells in `cols` columns by the d-pad (each way wraps around)
int32 GridMove(int32 sel, int32 n, int32 cols, uint32 p)
{
    if (n <= 0)
        return 0;
    const int32 rows = (n + cols - 1) / cols;
    int32 r = sel / cols, c = sel % cols;
    const int32 inRow = r == rows - 1 ? n - r * cols : cols; // cells on this row
    if (p & SCE_CTRL_LEFT)
        c = (c - 1 + inRow) % inRow;
    if (p & SCE_CTRL_RIGHT)
        c = (c + 1) % inRow;
    if (p & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
        const int32 dir = p & SCE_CTRL_UP ? -1 : 1;
        do
            r = (r + dir + rows) % rows;
        while (r * cols + c >= n);
    }
    sel = r * cols + c;
    return sel < n ? sel : n - 1;
}

// ---------------------------------------------------------------- loads

struct Load {
    bool active;
    char title[64], step[48], detail[64];
    float lo, hi, frac;
    SceInt64 start, lastDraw;
    ReaderStats io0; // the reader's counters when it began
    SceInt64 boxUs;  // drawing and showing the box
    SceInt64 drawUs, copyUs; // of which: drawing it, copying it for the GPU
    int32 boxes;
};
Load sLoad;

struct LoadTime {
    char name[40];
    float ms, readMs, decryptMs;
    int32 files, streamed;
    bool whole; // VitaDev::wholeFiles
};
LoadTime sLoadTimes[8]; // the last loads, newest first
int32 sLoadTimeCount;

// ---------------------------------------------------------------- achievements (as the 3DS: dates of ours, a notice)

enum { ACH_MAX = 32 };
bool sAchSeen[ACH_MAX], sAchSeeded;
time_t sAchDate[ACH_MAX];
int32 sToastAch = -1;
SceInt64 sToastUntil;
int32 sAchDetail = -1;
const char *const kAchDates = BASE_PATH "achievement-dates.txt";

int32 AchCount() { return (int32)achievementList.size() < ACH_MAX ? (int32)achievementList.size() : ACH_MAX; }

time_t LocalNow()
{
    SceDateTime t;
    if (sceRtcGetCurrentClockLocalTime(&t) < 0)
        return time(NULL);
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = t.year - 1900, tm.tm_mon = t.month - 1, tm.tm_mday = t.day;
    tm.tm_hour = t.hour, tm.tm_min = t.minute, tm.tm_sec = t.second;
    return mktime(&tm); // newlib has no time zone: the local time kept as is
}

void LoadAchDates()
{
    FILE *f = fopen(kAchDates, "r");
    if (!f)
        return;
    char id[48];
    long long when;
    while (fscanf(f, " %47s %lld", id, &when) == 2)
        for (int32 i = 0; i < AchCount(); ++i)
            if (achievementList[i].identifier == id)
                sAchDate[i] = (time_t)when;
    fclose(f);
}

void SaveAchDates()
{
    FILE *f = fopen(kAchDates, "w");
    if (!f)
        return;
    for (int32 i = 0; i < AchCount(); ++i)
        if (sAchDate[i])
            fprintf(f, "%s %lld\n", achievementList[i].identifier.c_str(), (long long)sAchDate[i]);
    fclose(f);
}

void PollAchievements()
{
    const int32 n = AchCount();
    if (!n)
        return;
    if (!sAchSeeded) {
        LoadAchDates();
        for (int32 i = 0; i < n; ++i) sAchSeen[i] = achievementList[i].achieved;
        sAchSeeded = true;
        return;
    }
    for (int32 i = 0; i < n; ++i) {
        if (!achievementList[i].achieved || sAchSeen[i])
            continue;
        sAchSeen[i] = true;
        sAchDate[i] = LocalNow();
        SaveAchDates();
        const uint16 sfx = GetSfx("Global/Twinkle.wav");
        DEV_LOG("achievement: %s", achievementList[i].identifier.c_str());
        if (sfx < SFX_COUNT)
            PlaySfx(sfx, 0, 0xFF);
        sToastAch   = i;
        sToastUntil = NowUs() + 3000000;
        sDirty      = true;
    }
}

void AchDateText(int32 i, char *out, int32 cap)
{
    out[0] = 0;
    if (!sAchDate[i])
        return;
    const struct tm *tm = gmtime(&sAchDate[i]);
    if (tm)
        snprintf(out, cap, "%02d/%02d/%04d", tm->tm_mday, tm->tm_mon + 1, tm->tm_year + 1900);
}

// The achievements' pictures (tools/achievements: the PS4 version's trophy icons), 96 px; each size drawn is made once
// from them, each pixel the average of the square it covers (sizes that divide 96: 96, 48, 32, 24).
namespace AchIcons
{
#include "RSDK/Dev/Vita/AchIcons.inc"
}
enum { AI_SRC = 96, AI_SIZES = 4 };
struct AchSized {
    int32 size;
    uint32 *pix[AchIcons::ACH_ICONS];
};
AchSized sAchSized[AI_SIZES];

const uint32 *AchPixels(int ach, int32 size)
{
    if (ach < 0 || ach >= AchIcons::ACH_ICONS || size <= 0 || AI_SRC % size)
        return NULL;
    AchSized *set = NULL;
    for (int k = 0; k < AI_SIZES && !set; ++k)
        if (sAchSized[k].size == size || !sAchSized[k].size)
            set = &sAchSized[k];
    if (!set)
        return NULL;
    set->size = size;
    if (!set->pix[ach]) {
        uint32 *pix = (uint32 *)malloc((size_t)size * size * 4);
        if (!pix)
            return NULL;
        const int32 f = AI_SRC / size, n = f * f;
        const uint16 *src = AchIcons::kAchIcon96[ach];
        for (int32 y = 0; y < size; ++y)
            for (int32 x = 0; x < size; ++x) {
                int r = 0, g = 0, b = 0;
                for (int32 j = 0; j < f; ++j)
                    for (int32 i = 0; i < f; ++i) {
                        const uint16 c = src[(y * f + j) * AI_SRC + x * f + i];
                        r += ((c >> 11) << 3) | (c >> 13), g += (((c >> 5) & 63) << 2) | ((c >> 9) & 3), b += ((c & 31) << 3) | ((c >> 2) & 7);
                    }
                pix[y * size + x] = Rgba(r / n, g / n, b / n);
            }
        set->pix[ach] = pix;
    }
    return set->pix[ach];
}

// The mark of an achievement, `size` px square: its picture (grey and darker while locked); without it the game's ring
void AchMark(int ach, int32 cx, int32 cy, int32 size, bool unlocked)
{
    if (const uint32 *pix = AchPixels(ach, size)) {
        const int32 x = cx - size / 2, y = cy - size / 2;
        ShearElem shear(cy);
        Mark(y, size);
        for (int32 j = 0; j < size; ++j)
            for (int32 i = 0; i < size; ++i) {
                uint32 c = pix[j * size + i];
                if (!unlocked) {
                    const int l = (R(c) * 77 + G(c) * 150 + B(c) * 29) >> 8;
                    c           = Rgba(l * 150 / 255, l * 154 / 255, l * 162 / 255);
                }
                Plot(x + i, y + j, c);
            }
        return;
    }
    const int32 s = size >= 64 ? 4 : size >= 40 ? 3 : size >= 28 ? 2 : 1;
    if (sArtReady && sArt[ART_RING].pix)
        DrawArtCentred(ART_RING, cx, cy, s, !unlocked);
    else
        Ring((float)cx, (float)cy, 7.0f * s, 4.0f * s, unlocked ? kGold : Rgba(90, 96, 110));
}

// ---------------------------------------------------------------- item boxes (the row under the emeralds)

enum { ITEM_ROW = 10, ITEM_SHOW_MS = 2000 };
enum { IT_RING, IT_BLUE, IT_BUBBLE, IT_FIRE, IT_LIGHTNING, IT_INVINCIBLE, IT_SNEAKERS, IT_HYPERRING = 11, IT_SUPER = 14 };
struct {
    int type;
    SceInt64 since;
} sItems[ITEM_ROW];
int32 sItemCount;
bool sItemsReset = true;

bool ItemIsShield(int t) { return t >= IT_BLUE && t <= IT_LIGHTNING; }
bool ItemLasts(int t) { return ItemIsShield(t) || t == IT_INVINCIBLE || t == IT_SNEAKERS || t == IT_HYPERRING || t == IT_SUPER; }
void ItemRemove(int32 i)
{
    for (; i + 1 < sItemCount; ++i) sItems[i] = sItems[i + 1];
    --sItemCount;
}
void PollItems()
{
    int got[4];
    const int n = PortGame_PollItems(got, 4, sItemsReset);
    sItemsReset = false;
    for (int k = 0; k < n; ++k) {
        const int t = got[k];
        if (t < 0 || t >= ITEM_TYPES)
            continue;
        if (ItemLasts(t))
            for (int32 i = sItemCount - 1; i >= 0; --i)
                if (sItems[i].type == t || (ItemIsShield(t) && ItemIsShield(sItems[i].type)))
                    ItemRemove(i);
        if (sItemCount == ITEM_ROW)
            ItemRemove(0);
        sItems[sItemCount].type    = t;
        sItems[sItemCount++].since = NowUs();
    }
}
void ExpireItems(const PortGameInfo &gi)
{
    const SceInt64 now = NowUs();
    for (int32 i = sItemCount - 1; i >= 0; --i) {
        const int t = sItems[i].type;
        bool active = false;
        if (ItemIsShield(t))
            active = gi.shield == t;
        else if (t == IT_INVINCIBLE)
            active = gi.invincible > 0;
        else if (t == IT_SNEAKERS)
            active = gi.speedShoes > 0;
        else if (t == IT_HYPERRING)
            active = gi.hyperRing;
        else if (t == IT_SUPER)
            active = gi.super;
        if (!gi.playerValid || (!active && now - sItems[i].since >= ITEM_SHOW_MS * 1000))
            ItemRemove(i);
    }
}

// ---------------------------------------------------------------- the menu

enum Tab { TAB_GAME, TAB_ACH, TAB_OPTIONS, TAB_ONLINE, TAB_UPDATES, TAB_EXTRAS, TAB_DEBUG, TAB_COUNT };
const char *TabName(int32 tab)
{
    static const char *const kName[TAB_COUNT] = { "GAME", "ACHIEVEMENTS", "OPTIONS", "ONLINE", "UPDATES", "EXTRAS", "DEBUG" };
    return Port::Tr(kName[tab]);
}

bool sOpen;
int32 sTab;
int32 sRow[TAB_COUNT];
int32 sScroll[TAB_COUNT];
uint32 sClosing; // the button that closes the menu once released (the game must not see it pressed)
bool sClosingTouch;
int32 sPick; // EXTRAS > STAGES: 0 closed, 1 categories, 2 the scenes of sPickCat
int32 sPickCat, sPickRow, sPickScroll;
bool sPausedChannel[CHANNEL_COUNT];
SceInt64 sLastRedraw;

enum Pending { PENDING_NONE, PENDING_SCENE, PENDING_INTRO };
Pending sPending;
int32 sPendingCat, sPendingScene;

bool sAsking;
const char *sAskTitle, *const *sAskLines, *sAskYes, *sAskNo;
int32 sAskLineCount, sAskChoice;

char sPerfLine[256] = "-";
int32 sFps, sFpsFrames;         // the pictures drawn
int32 sGameFps, sGameFpsPasses; // the logic passes: the speed the game runs at
SceInt64 sFpsSince;
float sLogicMs, sRenderMs; // the last second's averages, as the 3DS's counter: a pass's logic, a picture's drawing

// EXTRAS when turned on; DEBUG in the beta and local builds only (the 3DS's release builds have no DEBUG tab either).
bool TabShown(int32 tab) { return tab == TAB_EXTRAS ? Port::extras : tab != TAB_DEBUG || !PORT_IS_RELEASE; }

void NextTab(int32 dir)
{
    int32 t = sTab;
    do
        t = (t + dir + TAB_COUNT) % TAB_COUNT;
    while (!TabShown(t));
    sTab = t;
}

// ---- ONLINE: two players over the same Wi-Fi or the internet (Net/NetPlay.hpp), another Vita or a 3DS. The rows follow what
// the link does.

enum OnlineRow { ON_STATUS, ON_HOST, ON_JOIN, ON_CANCEL, ON_MODE, ON_ZONE, ON_ACT, ON_ITEMS, ON_LIVES, ON_CHAR, ON_START, ON_LEAVE, ON_LEAVEMATCH, ON_HOSTNET, ON_JOINNET, ON_CODE, ON_FOUND };
enum { ONLINE_MAX = 10 };
bool sWantOnline; // a match ended: the menu opens on this tab once the title screen is there
int32 sOnlinePhase = -1;

// INTERNET > JOIN A GAME: the other console's room code, typed on a page of its own over the menu. The 32 characters in rows
// of 8, then three buttons.
enum { PAD_COLS = 8, PAD_KEYS = 32, PAD_BACK = PAD_KEYS, PAD_DEL, PAD_JOIN, PAD_COUNT };
bool sCodePad;
int32 sPadAt;
char sTyped[NetLink::CODE_LEN + 1];
bool OverInternet() { return NetPlay::GetWay() == NetPlay::WAY_INTERNET; }

int32 OnlineRows(int32 *ids)
{
    int32 n  = 0;
    ids[n++] = ON_STATUS;
    switch (NetPlay::GetPhase()) {
        case NetPlay::CONNECTING:
            if (OverInternet()) {
                if (NetPlay::IsHost())
                    ids[n++] = ON_CODE;
            }
            else if (!NetPlay::IsHost() && NetPlay::Chosen() < 0)
                for (int32 i = 0; i < NetPlay::FoundCount() && i < 5; ++i) ids[n++] = ON_FOUND + i;
            ids[n++] = ON_CANCEL;
            break;
        case NetPlay::LOBBY:
            if (NetPlay::IsHost())
                ids[n++] = ON_START;
            ids[n++] = ON_CHAR;
            ids[n++] = ON_MODE;
            ids[n++] = ON_ZONE;
            ids[n++] = ON_ACT;
            if (NetPlay::HostPick().mode == NetLink::MODE_VERSUS) {
                ids[n++] = ON_ITEMS;
                ids[n++] = ON_LIVES;
            }
            ids[n++] = ON_LEAVE;
            break;
        case NetPlay::PLAYING:
            ids[n++] = ON_LEAVEMATCH;
            ids[n++] = ON_LEAVE;
            break;
        default: // OFF, FAILED
            ids[n++] = ON_HOST;
            ids[n++] = ON_JOIN;
            ids[n++] = ON_HOSTNET;
            ids[n++] = ON_JOINNET;
            break;
    }
    return n;
}
int32 OnlineRowAt(int32 row)
{
    int32 ids[ONLINE_MAX];
    const int32 n = OnlineRows(ids);
    return row >= 0 && row < n ? ids[row] : -1;
}

int32 RowCount(int32 tab)
{
    switch (tab) {
        case TAB_ONLINE: {
            int32 ids[ONLINE_MAX];
            return OnlineRows(ids);
        }
        case TAB_OPTIONS: return 12;
        case TAB_UPDATES: return 4;
        case TAB_ACH: return AchCount();
        case TAB_EXTRAS: return 6;
        case TAB_DEBUG: return 4;
        default: return 0;
    }
}

// The grids' columns
enum { GRID_COLS = 3, ACH_COLS = 2, PICK_COLS = 3 };
// THEME PAUSE shows OPTIONS and EXTRAS as a list
// THEME MANIA and PAUSE show every tab but GAME, and the stage picker, as a list
bool ListTheme() { return Port::theme != Port::THEME_CLASSIC; }
bool ListTab(int32 tab) { return ListTheme() && tab != TAB_GAME; }
int32 ColsOf(int32 tab) { return ListTab(tab) ? 1 : tab == TAB_ACH ? ACH_COLS : tab == TAB_DEBUG ? 4 : GRID_COLS; }
int32 PickCols() { return ListTheme() ? 1 : PICK_COLS; }
// Where the tabs' contents start (THEME MANIA: under its heading and tabs)
int32 ContentTop() { return Port::theme == Port::THEME_MANIA ? 112 : Port::theme == Port::THEME_MENU ? 124 : HEADER_H; }

const char *const kFpsName[5]   = { "OFF", "TOP LEFT", "TOP RIGHT", "BOTTOM LEFT", "BOTTOM RIGHT" };
const char *const kScaleName[Port::SCALE_COUNT] = { "SHARP", "SMOOTH", "PIXEL", "PIXEL PERFECT", "PIXEL PERFECT X2" };
bool PerfectScale() { return Port::scale == Port::SCALE_PERFECT || Port::scale == Port::SCALE_PERFECT2; }
const char *const kThemeName[Port::THEME_COUNT] = { "CLASSIC", "MANIA", "PAUSE", "MAIN MENU" };
const char *const kCharName[Port::CHAR_COUNT]   = { "DEFAULT", "SONIC", "TAILS", "KNUCKLES", "MIGHTY", "RAY" };
// EXTRAS > CHARACTER's choices: Mighty and Ray with Plus only
int32 CharCount() { return Port::plus ? Port::CHAR_COUNT : Port::CHAR_MIGHTY; }

struct CellText {
    const char *name, *help;
    char value[64];
    int32 index, count; // the value's place among `count` (cross goes to the next); count 0: an action
};

// OPTIONS in groups: the picture (SCALING, WIDE VIEW, FRAME SKIP, SHOW FPS), the game (PLUS, EXTRAS, CAMERA), the look
// (LOADING, THEME, FONT), the controls (ACCEPT BUTTON), then INTRO VIDEO. kOptRow[place] is the option's case below
// (the settings are saved by name).
const int32 kOptRow[12] = { 1, 10, 6, 0, 3, 4, 2, 9, 7, 8, 11, 5 };
int32 OptRow(int32 tab, int32 row) { return tab == TAB_OPTIONS && row >= 0 && row < 12 ? kOptRow[row] : row; }

const char *const kNetCharName[5] = { "SONIC", "TAILS", "KNUCKLES", "MIGHTY", "RAY" };
const char *const kNetItems[3]    = { "FIXED", "RANDOM", "TELEPORT" };

// The status row's help: the whole of what is going on, or how the last match ended
const char *OnlineHelp()
{
    static char s[768];
    const NetPlay::Phase phase = NetPlay::GetPhase();
    const char *status         = Port::Tr(NetPlay::Status());
    if (phase == NetPlay::CONNECTING && OverInternet()) {
        static const char *const kRouter[] = { "", " Your router: STRICT.", " Your router: NORMAL.", " Your router: OPEN." };
        const int32 router                 = NetPlay::Router();
        snprintf(s, sizeof(s), "%s%s%s", status, router > 0 && router < 4 ? Port::Tr(kRouter[router]) : "",
                 NetPlay::ServerMissing() ? Port::Tr(" No answer from the server: peer to peer.") : "");
    }
    else if (phase == NetPlay::CONNECTING)
        snprintf(s, sizeof(s), Port::Tr("%s This console: %s"), status, NetPlay::Address());
    else if (phase == NetPlay::PLAYING)
        snprintf(s, sizeof(s), Port::Tr("The match goes on behind this menu. With %s: ping %d ms, delay %d."), NetPlay::PeerName(), NetPlay::PingMs(), NetPlay::InputDelay());
    else if (phase == NetPlay::LOBBY) {
        const NetPlay::MatchResult &r = NetPlay::LastResult();
        const int32 me                = NetPlay::IsHost() ? 0 : 1;
        int32 at = snprintf(s, sizeof(s), Port::Tr("%s%sWith %s, ping %d ms. "), status, status[0] ? ". " : "", NetPlay::PeerName(), NetPlay::PingMs());
        if (r.valid && r.finished && r.mode == NetLink::MODE_VERSUS)
            snprintf(s + at, sizeof(s) - at, Port::Tr("Last match: %s, %d'%02d\"%02d against %d'%02d\"%02d. Matches won: %d to %d."),
                     r.winner == 3 ? Port::Tr("a draw") : r.winner & (1 << me) ? Port::Tr("you won") : Port::Tr("you lost"), r.p[me].minutes, r.p[me].seconds, r.p[me].centis,
                     r.p[1 - me].minutes, r.p[1 - me].seconds, r.p[1 - me].centis, NetPlay::Wins(me), NetPlay::Wins(1 - me));
        else
            snprintf(s + at, sizeof(s) - at, "%s", NetPlay::IsHost() ? Port::Tr("Choose the stage and start.") : Port::Tr("The other player chooses the stage and starts."));
    }
    else if (phase == NetPlay::FAILED && status[0])
        snprintf(s, sizeof(s), "%s.", status);
    else
        snprintf(s, sizeof(s), Port::Tr("Two players, each on their own console (a Vita or a 3DS with the same version of the port), over the same Wi-Fi or the internet."));
    return s;
}

void OnlineRowText(int32 id, CellText *t)
{
    const int32 cap             = sizeof(t->value);
    const NetPlay::Choice pick  = NetPlay::HostPick();
    const bool host             = NetPlay::IsHost();
    const char *const hostsOnly = "The player who hosts the game chooses this.";
    t->count                    = 0;
    switch (id) {
        case ON_STATUS: {
            static const char *const kPhase[] = { "NOT CONNECTED", "CONNECTING...", "", "PLAYING", "NOT CONNECTED" };
            const NetPlay::Phase phase        = NetPlay::GetPhase();
            t->name                           = "STATUS";
            t->count                          = 1;
            if (phase == NetPlay::LOBBY)
                snprintf(t->value, cap, Port::Tr("WITH %s"), NetPlay::PeerName());
            else
                snprintf(t->value, cap, "%s", phase == NetPlay::CONNECTING && host ? Port::Tr("WAITING...") : kPhase[phase]);
            t->help = OnlineHelp();
            break;
        }
        case ON_HOST:
            t->name = "HOST A GAME";
            snprintf(t->value, cap, "SAME WI-FI");
            t->help = "The other console, on the same Wi-Fi, finds this one with JOIN A GAME.";
            break;
        case ON_JOIN:
            t->name = "JOIN A GAME";
            snprintf(t->value, cap, "SAME WI-FI");
            t->help = "Looks for a console on the same Wi-Fi that hosts a game.";
            break;
        case ON_HOSTNET:
            t->name = "HOST A GAME";
            snprintf(t->value, cap, "INTERNET");
            t->help = "Makes a room code for the other player. The two consoles learn each other's IP address.";
            break;
        case ON_JOINNET:
            t->name = "JOIN A GAME";
            snprintf(t->value, cap, "INTERNET");
            t->help = "With the room code of the console that hosts. The two consoles learn each other's IP address.";
            break;
        case ON_CODE:
            t->name  = "ROOM CODE";
            t->count = 1;
            snprintf(t->value, cap, "%.4s %.4s", NetPlay::Code(), NetPlay::Code()[0] ? NetPlay::Code() + 4 : "");
            t->help = "The other player types it in JOIN A GAME, INTERNET. Give it only to who you play with.";
            break;
        case ON_CANCEL:
            t->name = "CANCEL";
            snprintf(t->value, cap, "STOP");
            t->help = OnlineHelp();
            break;
        case ON_CHAR: {
            const int32 c = NetPlay::Character(host ? 0 : 1);
            t->name       = "YOUR CHARACTER";
            t->index      = c;
            t->count      = NetPlay::PlusHere() ? 5 : 3;
            snprintf(t->value, cap, "%s", kNetCharName[c]);
            static char help[192];
            snprintf(help, sizeof(help), Port::Tr("%s plays as %s."), NetPlay::PeerName(), kNetCharName[NetPlay::Character(host ? 1 : 0)]);
            t->help = help;
            break;
        }
        case ON_MODE:
            t->name  = "MODE";
            t->index = pick.mode, t->count = host ? 2 : 1;
            snprintf(t->value, cap, "%s", pick.mode == NetLink::MODE_COOP ? "CO-OP" : "VERSUS");
            t->help = !host ? hostsOnly : pick.mode == NetLink::MODE_COOP ? "Mania Mode, the second player as the first one's partner." : "The game's Competition: a race through one act.";
            break;
        case ON_ZONE:
            t->name  = "ZONE";
            t->index = pick.zone, t->count = host ? (int32)NetPlay::ZONES : 1;
            snprintf(t->value, cap, "%s", NetPlay::kZoneName[pick.zone]);
            t->help = host ? "The zone the match starts in." : hostsOnly;
            break;
        case ON_ACT:
            t->name  = "ACT";
            t->index = pick.act, t->count = host ? 2 : 1;
            snprintf(t->value, cap, "%d", pick.act + 1);
            t->help = host ? "" : hostsOnly;
            if (host && pick.mode == NetLink::MODE_VERSUS && !NetPlay::VersusAct(pick.zone, pick.act ^ 1)) {
                t->index = 0, t->count = 1;
                t->help  = "The zone's other act cannot be played in VERSUS.";
            }
            break;
        case ON_LIVES:
            t->name  = "LIVES";
            t->index = pick.lives == 1 ? 0 : pick.lives ? 1 : 2, t->count = host ? 3 : 1;
            snprintf(t->value, cap, "%s", pick.lives == 1 ? "1" : pick.lives ? "3" : "ENDLESS");
            t->help = host ? "Who loses a life goes on from the last star post. With none left, the other player wins." : hostsOnly;
            break;
        case ON_ITEMS:
            t->name  = "ITEM BOXES";
            t->index = pick.items, t->count = host ? 3 : 1;
            snprintf(t->value, cap, "%s", kNetItems[pick.items]);
            t->help = host ? "What the item boxes hold, as in the game's Competition." : hostsOnly;
            break;
        case ON_START:
            t->name = "START";
            snprintf(t->value, cap, "%s", NetPlay::Starting() ? "STARTING..." : "GO");
            t->help = OnlineHelp();
            break;
        case ON_LEAVE:
            t->name = "DISCONNECT";
            snprintf(t->value, cap, "LEAVE");
            t->help = "Ends the connection with the other console.";
            break;
        case ON_LEAVEMATCH:
            t->name = "LEAVE THE MATCH";
            snprintf(t->value, cap, "END IT");
            t->help = "Ends the match for both players; the consoles stay connected.";
            break;
        default:
            if (id >= ON_FOUND && id - ON_FOUND < NetPlay::FoundCount()) {
                t->name = NetPlay::FoundName(id - ON_FOUND);
                snprintf(t->value, cap, "JOIN");
                t->help = "A game found on this Wi-Fi: the accept button joins it.";
            }
            break;
    }
}

void OnlineActivate(int32 id)
{
    NetPlay::Choice &pick = NetPlay::Pick();
    const bool host       = NetPlay::IsHost();
    switch (id) {
        case ON_HOST: NetPlay::Host(NetPlay::WAY_WIFI); break;
        case ON_JOIN: NetPlay::Join(NetPlay::WAY_WIFI); break;
        case ON_HOSTNET: NetPlay::Host(NetPlay::WAY_INTERNET); break;
        case ON_JOINNET:
            sCodePad  = true;
            sPadAt    = 0;
            sTyped[0] = 0;
            break;
        case ON_CANCEL:
        case ON_LEAVE: NetPlay::Leave(); break;
        case ON_LEAVEMATCH: NetPlay::LeaveMatch(); break;
        case ON_CHAR: NetPlay::NextCharacter(); break;
        case ON_START: NetPlay::StartMatch(); break;
        case ON_MODE: if (host) NetPlay::NextMode(); break;
        case ON_ZONE: if (host) NetPlay::NextZone(1); break;
        case ON_ACT: if (host) NetPlay::NextAct(); break;
        case ON_LIVES: if (host) NetPlay::NextLives(); break;
        case ON_ITEMS: pick.items = host ? (pick.items + 1) % 3 : pick.items; break;
        default:
            if (id >= ON_FOUND)
                NetPlay::ChooseFound(id - ON_FOUND);
            break;
    }
}

// In English, but for what is put together from pieces
void RowTextEnglish(int32 tab, int32 row, CellText *t)
{
    row = OptRow(tab, row);
    t->help     = "";
    t->name     = "";
    t->value[0] = 0;
    t->index = 0, t->count = 2;
    const int32 cap = sizeof(t->value);
    auto onOff      = [&](bool v) {
        snprintf(t->value, cap, "%s", v ? "ON" : "OFF");
        t->index = v ? 1 : 0;
    };
    switch (tab) {
        case TAB_ONLINE: OnlineRowText(OnlineRowAt(row), t); break;
        case TAB_OPTIONS:
            switch (row) {
                case 0:
                    t->name = "SHOW FPS";
                    snprintf(t->value, cap, "%s", kFpsName[Port::fps]);
                    t->index = Port::fps, t->count = 5;
                    t->help  = "Frames shown a second, in a corner of the screen.";
                    break;
                case 1:
                    t->name = "SCALING";
                    snprintf(t->value, cap, "%s", kScaleName[Port::scale]);
                    t->index = Port::scale, t->count = Port::SCALE_COUNT;
                    t->help  = Port::scale == 0   ? "Even pixels with soft edges: the picture scaled to fill the screen."
                               : Port::scale == 1 ? "Bilinear: the softest picture."
                               : Port::scale == 2 ? "Nearest pixel: hard edges, some pixels wider than others."
                               : Port::scale == 3 ? (Port::wideView ? "One game pixel a screen pixel: stages fill the screen at 960x544, far more around. Heavy: FRAME SKIP helps. Menus stay 424x240."
                                                                    : "One game pixel a screen pixel: the 424x240 picture small in the middle, black around it.")
                               : Port::wideView ? "Every game pixel 2x2: stages fill the screen at 480x272, a little more around. Menus stay 424x240."
                                                : "Every game pixel 2x2: the 424x240 picture at 848x480 in the middle, a black border around it.";
                    break;
                case 10:
                    t->name = "WIDE VIEW";
                    onOff(Port::wideView);
                    t->help  = !PerfectScale() ? (Port::wideView ? "Stages show more around the player (640x362, 1.5 times larger). Menus stay 424x240."
                                                                 : "The game's own 424x240 view, as on the original, filling the screen.")
                               : Port::wideView ? "Stages grow to fill the screen at this scaling: you see more around the player."
                                                : "The game's own 424x240 view at whole pixels, as on the original, with a black border.";
                    break;
                case 2:
                    t->name = "CAMERA";
                    snprintf(t->value, cap, "%s", Port::cameraAhead ? "AHEAD" : "CLASSIC");
                    t->index = Port::cameraAhead;
                    t->help  = "AHEAD moves the view ahead of the player at high speed, and back when slowing down. CLASSIC is the game's own.";
                    break;
                case 3:
                    t->name = "SONIC MANIA PLUS";
                    snprintf(t->value, cap, Port::plus != Port::PlusApplied() ? Port::Tr("%s (NEXT START)") : "%s", Port::Tr(Port::plus ? "ON" : "OFF"));
                    t->index = Port::plus;
                    t->help  = "Mighty, Ray and Encore Mode. Turn it on only if you own Sonic Mania Plus. It changes from the next start.";
                    break;
                case 4:
                    t->name = "EXTRAS";
                    onOff(Port::extras);
                    t->help = "Shows the EXTRAS tab: immortal, air jump, a character choice and a stage select.";
                    break;
                case 5:
                    t->name  = "INTRO VIDEO";
                    t->count = 0;
                    snprintf(t->value, cap, "PLAY");
                    t->help = "The opening video, as the title screen plays it.";
                    break;
                case 6:
                    t->name = "FRAME SKIP";
                    onOff(Port::frameSkip);
                    t->help = "When a frame cannot be drawn in time, skip drawing it: the game keeps its full speed, the picture drops to 30 or 20 fps.";
                    break;
                case 7:
                    t->name = "THEME";
                    snprintf(t->value, cap, "%s", kThemeName[Port::theme]);
                    t->index = Port::theme, t->count = Port::THEME_COUNT;
                    t->help  = Port::theme == Port::THEME_CLASSIC ? "This menu as the 3DS's bottom screen: cut panels in the game's four colours."
                               : Port::theme == Port::THEME_MANIA ? "As the game's own OPTIONS menu: its heading, its rings behind, a list of slanted buttons."
                               : Port::theme == Port::THEME_PAUSE ? "As the game's pause menu: the game dimmed behind, a list of slanted buttons."
                                                                  : "As the game's main menu: its yellow, the game in a slanted window, the buttons down a diagonal.";
                    break;
                case 8:
                    t->name = "FONT";
                    snprintf(t->value, cap, "%s", Port::gameFont ? (sGameFont ? "GAME" : "GAME (NOT FOUND)") : "SYSTEM");
                    t->index = Port::gameFont;
                    t->help  = "The letters of this menu: the game's own, or the console's.";
                    break;
                case 9:
                    t->name = "LOADING";
                    snprintf(t->value, cap, "%s", Port::loadIcon ? "ICON" : "BAR");
                    t->index = Port::loadIcon;
                    t->help  = Port::loadIcon ? "Only the game's own spinning ball in the bottom right corner while it loads, as the original."
                                              : "A box with what is loading and a progress bar.";
                    break;
                case 11:
                    t->name = "ACCEPT BUTTON";
                    if (Port::acceptButton == Port::ACCEPT_AUTO)
                        snprintf(t->value, cap, "AUTO (%s)", Port::SystemCircleAccepts() ? TXT_CIRCLE : TXT_CROSS);
                    else
                        snprintf(t->value, cap, "%s", Port::acceptButton == Port::ACCEPT_CIRCLE ? TXT_CIRCLE : TXT_CROSS);
                    t->index = Port::acceptButton, t->count = Port::ACCEPT_COUNT;
                    t->help  = Port::acceptButton == Port::ACCEPT_AUTO
                                   ? "Accept and back in the menus as the console's own: circle accepts on Japanese consoles, cross on the rest."
                                   : Port::acceptButton == Port::ACCEPT_CIRCLE ? "Circle accepts and cross goes back, in the game's menus and this one."
                                                                               : "Cross accepts and circle goes back, in the game's menus and this one.";
                    break;
            }
            break;
        case TAB_EXTRAS:
            switch (row) {
                case 0:
                    t->name = "IMMORTAL";
                    onOff(Port::immortal);
                    t->help = "Player 1 stays invincible: enemies and spikes do not hurt. Pits still kill.";
                    break;
                case 1:
                    t->name = "AIR JUMP";
                    onOff(Port::airJump);
                    t->help = "Hold square in the air to keep rising.";
                    break;
                case 2:
                    t->name = "CHARACTER";
                    snprintf(t->value, cap, "%s", kCharName[Port::character]);
                    t->index = Port::character, t->count = CharCount();
                    t->help  = "Mania Mode: player 1 becomes this character at once in a stage, or from the next stage on. DEFAULT: the save's own.";
                    break;
                case 3:
                    t->name  = "STAGES";
                    t->count = 0;
                    snprintf(t->value, cap, "OPEN");
                    t->help = "Go straight to any stage of the game.";
                    break;
                case 4:
                    t->name = "SPECIAL SPEED";
                    onOff(Port::ssSpeed);
                    t->help = "Special Stages: each press of triangle raises the speed one level. Only with Plus.";
                    break;
                case 5:
                    t->name = "HIDDEN MONITORS";
                    onOff(Port::hiddenBoxes);
                    t->help = "Shows the monitors hidden near the goal. The falling signpost still has to hit them.";
                    break;
            }
            break;
        case TAB_UPDATES: {
            UpdateStatus s;
            Updater_GetStatus(&s);
            switch (row) {
                case 0:
                    t->name  = "VERSION";
                    t->count = 0;
                    snprintf(t->value, cap, "%s", PORT_VERSION_LABEL);
                    t->help = "Sonic Mania Vita by Tinaut1986. The accept button looks for a newer one on GitHub (needs Wi-Fi).";
                    break;
                case 1:
                    t->name = "UPDATE";
                    t->help = "The newest release of the channel (BETAS) against this build.";
                    switch (s.state) {
                        case UPDATE_IDLE: snprintf(t->value, cap, "NOT CHECKED"); break;
                        case UPDATE_CHECKING: snprintf(t->value, cap, "CHECKING..."); break;
                        case UPDATE_CURRENT: snprintf(t->value, cap, "UP TO DATE"); break;
                        case UPDATE_EMPTY: snprintf(t->value, cap, "NONE PUBLISHED"); break;
                        case UPDATE_AVAILABLE:
                            snprintf(t->value, cap, "%s", s.version);
                            t->help = "A newer build: the accept button downloads and installs it, then the game starts again.";
                            break;
                        case UPDATE_DOWNLOADING:
                            snprintf(t->value, cap, Port::Tr("DOWNLOADING %u%%"), s.progress);
                            t->help = "The accept button cancels the download.";
                            break;
                        case UPDATE_VERIFYING: snprintf(t->value, cap, "VERIFYING"); break;
                        case UPDATE_INSTALLING: snprintf(t->value, cap, Port::Tr("INSTALLING %u%%"), s.progress); break;
                        case UPDATE_DONE: snprintf(t->value, cap, "RESTARTING"); break;
                        case UPDATE_ERROR:
                            snprintf(t->value, cap, "FAILED");
                            t->help = s.message;
                            break;
                    }
                    t->count = s.state == UPDATE_AVAILABLE || s.state == UPDATE_DOWNLOADING ? 0 : 1;
                    break;
                case 2:
                    t->name = "BETAS";
                    onOff(Port::betas);
                    t->help = "Offer betas too: newer, tested less. Off: stable releases only.";
                    break;
                case 3:
                    t->name = "AUTO CHECK";
                    onOff(Port::autoUpdate);
                    t->help = "Look for a newer release when the game starts, and say so for a few seconds.";
                    break;
            }
            break;
        }
        case TAB_DEBUG:
            switch (row) {
                case 0:
                    t->name = "RENDERER";
                    snprintf(t->value, cap, "%s", VitaDev::gpu ? "GPU" : "CPU");
                    t->index = VitaDev::gpu ? 0 : 1;
                    t->help  = "GPU: the recorded frames drawn with SceGxm. CPU: the original software renderer.";
                    break;
                case 1:
                    t->name = "RECORD";
                    onOff(VitaDev::record);
                    t->help = "Frames recorded for the GPU (off: the software renderer draws at once).";
                    break;
                case 2:
                    t->name = "3D SCENES";
                    snprintf(t->value, cap, "%s", VitaDev::gpu3d ? "GPU" : "FACES");
                    t->index = VitaDev::gpu3d ? 0 : 1;
                    t->help  = "3D models as GPU instances, or the engine's own faces.";
                    break;
                case 3:
                    t->name = "WHOLE FILES";
                    onOff(VitaDev::wholeFiles);
                    t->help = "A pack file read at once and decrypted at once (as the 3DS), or the engine's byte-by-byte reads.";
                    break;
            }
            break;
    }
}

void RowText(int32 tab, int32 row, CellText *t)
{
    RowTextEnglish(tab, row, t);
    if (tab != TAB_ONLINE || OnlineRowAt(row) < ON_FOUND) // (the name of a console found is its own)
        t->name = Port::Tr(t->name);
    t->help           = Port::Tr(t->help);
    const char *value = Port::Tr(t->value);
    if (value != t->value)
        snprintf(t->value, sizeof(t->value), "%s", value);
}

// Cross (or a tap on the chosen cell): the next value, or the action
void ActivateRow(int32 tab, int32 row)
{
    sSound = SFX_ACCEPT;
    row    = OptRow(tab, row);
    switch (tab) {
        case TAB_ONLINE: OnlineActivate(OnlineRowAt(row)); break;
        case TAB_OPTIONS:
            switch (row) {
                case 0: Port::fps = (Port::fps + 1) % 5; break;
                case 1: Port::scale = (Port::scale + 1) % Port::SCALE_COUNT; break;
                case 2: Port::cameraAhead = !Port::cameraAhead; break;
                case 3: Port::plus = !Port::plus; break;
                case 4: Port::SetExtras(!Port::extras); break;
                case 6: Port::frameSkip = !Port::frameSkip; break;
                case 7: Port::theme = (Port::theme + 1) % Port::THEME_COUNT; break;
                case 8: Port::gameFont = !Port::gameFont; break;
                case 9: Port::loadIcon = !Port::loadIcon; break;
                case 10: Port::wideView = !Port::wideView; break;
                case 11: {
                    const bool was      = Port::CircleAccepts();
                    Port::acceptButton = (Port::acceptButton + 1) % Port::ACCEPT_COUNT;
                    Port::ApplyAccept();
                    if (Port::CircleAccepts() != was) // the button still held is the new one's name now: not a press
                        sHeld = SwapOkBack(sHeld);
                    break;
                }
                case 5:
                    if (sceneInfo.listData) {
                        sPending = PENDING_INTRO;
                        sClosing = SCE_CTRL_CROSS;
                    }
                    return;
            }
            Port::Save();
            break;
        case TAB_EXTRAS:
            switch (row) {
                case 0: Port::immortal = !Port::immortal; break;
                case 1: Port::airJump = !Port::airJump; break;
                case 4: Port::ssSpeed = !Port::ssSpeed; break;
                case 5: Port::hiddenBoxes = !Port::hiddenBoxes; break;
                case 2: Port::character = (Port::character + 1) % CharCount(); break;
                case 3:
                    if (sceneInfo.listData && sceneInfo.categoryCount) {
                        sPick       = 1;
                        sPickRow    = sceneInfo.activeCategory;
                        sPickScroll = 0;
                    }
                    return;
            }
            Port::Save();
            break;
        case TAB_UPDATES: {
            UpdateStatus s;
            Updater_GetStatus(&s);
            switch (row) {
                case 0: Updater_Check(); break;
                case 1:
                    if (s.state == UPDATE_AVAILABLE)
                        Updater_Download();
                    else if (s.state == UPDATE_DOWNLOADING)
                        Updater_Cancel();
                    else if (!Updater_Busy() && s.state != UPDATE_DONE)
                        Updater_Check();
                    break;
                case 2:
                    Port::betas = !Port::betas;
                    Port::Save();
                    Updater_SetChannel(Port::betas);
                    break;
                case 3:
                    Port::autoUpdate = !Port::autoUpdate;
                    Port::Save();
                    break;
            }
            break;
        }
        case TAB_DEBUG:
            switch (row) {
                case 0: VitaDev::gpu = !VitaDev::gpu; break;
                case 1: VitaDev::record = !VitaDev::record; break;
                case 2: VitaDev::gpu3d = !VitaDev::gpu3d; break;
                case 3: VitaDev::wholeFiles = !VitaDev::wholeFiles; break;
            }
            break;
    }
}

// Playing (a stage, a Special Stage, the bonus games, a cutscene): not the title, the menus, the credits
bool InGame()
{
    for (int32 c = 0; c < sceneInfo.categoryCount; ++c)
        if (sceneInfo.listPos >= sceneInfo.listCategory[c].sceneOffsetStart && sceneInfo.listPos <= sceneInfo.listCategory[c].sceneOffsetEnd)
            return strcmp(sceneInfo.listCategory[c].name, "Presentation") != 0;
    return false;
}

void OpenMenu()
{
    sOpen         = true;
    sClosing      = 0;
    sClosingTouch = false;
    sPick         = 0;
    sCodePad      = false;
    sAchDetail    = -1;
    sPending      = PENDING_NONE;
    if (!TabShown(sTab))
        sTab = TAB_GAME;
    // as the game's own pause: playing, everything stands still (the menu's own sounds still play); in the game's
    // menus the music goes on and only the sound effects stop
    // (nothing of it in a netplay match: it goes on)
    const bool all = InGame();
    for (int32 c = 0; c < CHANNEL_COUNT; ++c) {
        sPausedChannel[c] = false;
        if (NetPlay::Playing())
            continue;
        if (all ? channels[c].state != CHANNEL_IDLE && !(channels[c].state & CHANNEL_PAUSED) : channels[c].state == CHANNEL_SFX) {
            PauseChannel(c);
            sPausedChannel[c] = true;
        }
    }
    sDirty = true;
}

void CloseMenu()
{
    sOpen          = false;
    sDirty         = true;
    sGameTouchHeld = true; // the finger that closed it does not touch the game
    for (int32 c = 0; c < CHANNEL_COUNT; ++c)
        if (sPausedChannel[c])
            ResumeChannel(c);
    switch (sPending) {
        case PENDING_SCENE: Port::LoadScene(sPendingCat, sPendingScene); break;
        case PENDING_INTRO: Port::PlayIntro(false); break;
        default: break;
    }
    sPending = PENDING_NONE;
}

// ---- drawing: the tab bar

// Icons as the 3DS tabs (pixels of 2): a ring, a cup, sliders, a star, a bug
void TabIcon(int32 tab, int32 cx, int32 cy, uint32 col)
{
    auto F = [&](int32 x, int32 y, int32 w, int32 h) { Fill(cx + x * 2, cy + y * 2, w * 2, h * 2, col); };
    switch (tab) {
        case TAB_GAME: {
            static const char *const kRing[12] = { "....XXXX....", "..XXXXXXXX..", ".XXX....XXX.", ".XX......XX.", "XX........XX", "XX........XX",
                                                   "XX........XX", "XX........XX", ".XX......XX.", ".XXX....XXX.", "..XXXXXXXX..", "....XXXX...." };
            Bitmap(kRing, 12, cx, cy, col);
            break;
        }
        case TAB_OPTIONS:
            for (int32 i = 0; i < 3; ++i) {
                F(-7, -5 + i * 5, 14, 1);
                F(-5 + ((i * 5) % 9), -6 + i * 5, 3, 3);
            }
            break;
        case TAB_ACH:
            F(-4, -7, 9, 7);
            F(-3, 0, 7, 1);
            F(-7, -6, 2, 4);
            F(6, -6, 2, 4);
            F(-1, 1, 3, 3);
            F(-4, 4, 9, 2);
            break;
        case TAB_ONLINE: // two players and what joins them
            for (int32 i = 0; i < 2; ++i) {
                F(-7 + i * 10, -6, 4, 4);
                F(-8 + i * 10, -1, 6, 4);
            }
            F(-5, 5, 10, 1);
            F(-5, 4, 1, 1);
            F(4, 4, 1, 1);
            break;
        case TAB_UPDATES:
            F(-1, -7, 3, 8);
            for (int32 i = 0; i < 4; ++i) F(-4 + i, 0 + i, 9 - 2 * i, 1);
            F(-7, 5, 14, 2);
            break;
        case TAB_EXTRAS: {
            static const char *const kStar[13] = { "......X......", "......X......", ".....XXX.....", ".....XXX.....", "XXXXXXXXXXXXX",
                                                   ".XXXXXXXXXXX.", "..XXXXXXXXX..", "...XXXXXXX...", "...XXXXXXX...", "..XXXX.XXXX..",
                                                   "..XXX...XXX..", ".XXX.....XXX.", ".X.........X." };
            Bitmap(kStar, 13, cx, cy, col);
            break;
        }
        default:
            F(-3, -4, 6, 9);
            F(-2, -7, 4, 3);
            for (int32 i = 0; i < 3; ++i) {
                F(-7, -3 + i * 3, 4, 1);
                F(3, -3 + i * 3, 4, 1);
            }
            break;
    }
}

void DrawStatus(int32 cy);

void DrawTabBar()
{
    Fill(0, 0, W, HEADER_H, kBg);
    for (int32 i = 0; i < 4; ++i) Fill(i * W / 4, HEADER_H - 3, W / 4, 3, Hex(kMania[i]));
    const int32 cy = (HEADER_H - 3) / 2;
    int32 x        = M;
    x += DrawBtn(x, cy, BTN_L) + 10;
    int32 n = 0;
    for (int32 t = 0; t < TAB_COUNT; ++t) {
        if (!TabShown(t))
            continue;
        const bool on  = t == sTab;
        const int32 w  = on ? 56 + TextW(TabName(t), F_HEAD) + 18 : 60;
        const uint32 e = on ? Hex(kMania[n & 3]) : Mix(Hex(kMania[n & 3]), kBg, 0.55f);
        const uint32 f = Mix(Hex(kMania[n & 3]), kBg, on ? 0.45f : 0.85f);
        Panel(x, 8, w, HEADER_H - 19, e, f, 1, false);
        TabIcon(t, x + 30, cy, on ? kText : kTabIcon);
        if (on)
            Text(x + 56, cy, TabName(t), kText, F_HEAD);
        AddHit(x, 0, w, HEADER_H, HIT_TAB + t);
        x += w + 6;
        ++n;
    }
    DrawBtn(x + 4, cy, BTN_R);
    DrawStatus(cy);
}

// While it charges, as on the 3DS (BottomUi.cpp's DrawBubbles) at twice its size: bubbles of light that drift from the
// tip (at the right) to the left. Redrawn only while the menu is open (Update's redraw rate).
enum { BAT_STEP_US = 80000, BAT_ROUND = 40, BUBBLE_LIFE = 30 };
void DrawBubbles(int32 bx, int32 by, int32 bw, int32 filled, uint32 water)
{
    static const uint8 kBubbles[][2] = { { 0, 7 }, { 9, 3 }, { 17, 8 }, { 26, 4 }, { 33, 6 } }; // first step, height
    const int32 step = (int32)(NowUs() / BAT_STEP_US % BAT_ROUND);
    for (const auto &b : kBubbles) {
        const int32 age = (step + BAT_ROUND - b[0]) % BAT_ROUND;
        if (age >= BUBBLE_LIFE)
            continue;
        const int32 x = bx + bw - 6 - age * 3 / 2, y = by + b[1] * 2 - (age / 6 & 1) * 2;
        const bool in  = x < bx + 4 + filled;
        const uint32 under = in ? water : kBg;
        const float a = (age < 4 ? age / 4.0f : age > BUBBLE_LIFE - 5 ? (BUBBLE_LIFE - age) / 5.0f : 1) * (in ? 0.75f : 0.35f);
        const uint32 halo = Mix(under, Rgba(190, 230, 255), a * 0.6f);
        Fill(x, y, 2, 2, Mix(under, Rgba(235, 250, 255), a));
        Fill(x + 2, y, 2, 2, halo);
        Fill(x, y + 2, 2, 2, halo);
    }
}

// The battery (its charge in it) and the clock at the right end of the top, centred on cy
void DrawStatus(int32 cy)
{
    const int pct       = scePowerGetBatteryLifePercent();
    const bool charging = scePowerIsBatteryCharging();
    const int32 bw = 50, bh = 24, bx = W - M - bw - 4, by = cy - bh / 2;
    const uint32 shell = charging ? Rgba(240, 205, 90) : kDim;
    Fill(bx, by, bw, bh, shell);
    Fill(bx + bw, by + 7, 4, bh - 14, shell);
    Fill(bx + 2, by + 2, bw - 4, bh - 4, kBg);
    if (pct >= 0) {
        const uint32 c = charging ? Rgba(90, 190, 240) : pct <= 15 ? kRed : pct <= 35 ? Rgba(240, 200, 80) : kGreen;
        const uint32 fill  = Mix(c, Rgba(0, 0, 0), 0.35f);
        const int32 filled = (bw - 8) * (pct > 100 ? 100 : pct) / 100;
        Fill(bx + 4, by + 4, filled, bh - 8, fill);
        char s[8];
        snprintf(s, sizeof(s), "%d", pct);
        if (charging) { // a dark edge, so what drifts behind does not eat the number
            DrawBubbles(bx, by, bw, filled, fill);
            for (int32 i = 0; i < 4; ++i)
                Text(bx + bw / 2 + (i == 0) - (i == 1), cy + (i == 2) - (i == 3), s, Rgba(15, 45, 80), F_BOLD, CENTER, 0, false);
        }
        Text(bx + bw / 2, cy, s, kText, F_BOLD, CENTER);
    }
    SceDateTime t;
    char clock[8] = "--:--";
    if (sceRtcGetCurrentClockLocalTime(&t) >= 0)
        snprintf(clock, sizeof(clock), "%02d:%02d", t.hour, t.minute);
    Text(bx - 14, cy, clock, kDim, F_HEAD, RIGHT);
}

// ---- GAME tab

const char *CharName(int id)
{
    switch (id) {
        case 1: return "SONIC";
        case 2: return "TAILS";
        case 4: return "KNUCKLES";
        case 8: return "MIGHTY";
        case 16: return "RAY";
        default: return NULL;
    }
}

enum { ART_S = 3, LABEL_S = 2 }; // the HUD's numbers, heads and icons at three times their size, its labels at two

int32 BoxFrame(int i, int32 x, int32 y, int32 w, int32 h) { return Panel(x, y, w, h, CellEdge(i), CellFill(i)) / 2; } // returns the inset
// A HUD label's top left at (x, y)
void LabelAt(int id, int32 x, int32 y) { DrawArt(id, x - sArt[id].px * LABEL_S, y - sArt[id].py * LABEL_S, LABEL_S); }

// A line of text; THEME MAIN MENU: over the yellow, on a black slanted tail from the side of the screen it is on
int32 TailText(int32 x, int32 cy, const char *s, uint32 c, int font, int align, int32 maxW = 0)
{
    if (Port::theme == Port::THEME_MENU && s[0]) {
        const int32 tw = maxW && TextW(s, font) > maxW ? maxW : TextW(s, font), h = font == F_TITLE ? 34 : 26;
        if (align == RIGHT)
            Slant(x - tw - 24, cy - h / 2, W - (x - tw - 24) + h, h, h, Rgba(0, 0, 0));
        else
            Slant(-h, cy - h / 2, x + tw + 24 + h, h, h, Rgba(0, 0, 0));
    }
    return Text(x, cy, s, c, font, align, maxW);
}

void DrawGameTab()
{
    PortGameInfo gi;
    PortGame_GetInfo(&gi);
    char line[64];

    // Where (only where one plays: the scene lists' categories 1-6), and the mode
    int32 cy           = ContentTop() + 30;
    const bool playing = sceneInfo.activeCategory >= 1 && sceneInfo.activeCategory <= 6;
    snprintf(line, sizeof(line), "%s", sceneInfo.listData && playing ? sceneInfo.listData[sceneInfo.listPos].name : "");
    Upper(line);
    TailText(M, cy, line, kAccent, F_TITLE, LEFT, 600);
    static const char *const kModes[] = { "MANIA MODE", "ENCORE MODE", "TIME ATTACK", "COMPETITION" };
    TailText(W - M, cy, gi.gameMode >= 0 && gi.gameMode < 4 ? Port::Tr(kModes[gi.gameMode]) : "", kDim, F_BOLD, RIGHT);

    // Who
    cy += 32;
    const char *lead = CharName(gi.character), *side = CharName(gi.sidekick);
    if (lead && side)
        snprintf(line, sizeof(line), "%s & %s", lead, side);
    else
        snprintf(line, sizeof(line), "%s", lead ? lead : ""); // nobody (the title screen): nothing
    TailText(M, cy, line, kCyan, F_BOLD, LEFT);
    if (gi.saveSlot >= 0)
        snprintf(line, sizeof(line), Port::Tr("SAVE %d"), gi.saveSlot + 1);
    else
        snprintf(line, sizeof(line), Port::Tr("NO SAVE"));
    TailText(W - M, cy, line, kDim, F_BODY, RIGHT);

    // TIME, RINGS, SCORE, LIVES with the game's HUD art
    const bool inStage = gi.playerValid;
    // THEME MANIA and PAUSE: the slanted boxes side by side along their slanted edges, GAP apart, and the contents PAD in
    enum { GAP = 12, PAD = 32 };
    const bool st = Styled();
    const int32 bh = st ? 100 : 96, s = ART_S, lx = M, gl = st ? LeanOf(bh - 4) : 0, pad = st ? PAD : 18, gap = st ? GAP : 16;
    const int32 bw = (W - 2 * M - gap + gl) / 2, rx = lx + bw - gl + gap, vgap = st ? GAP : 14;
    const int32 top = st ? 4 + pad / 2 : 14, bottom = st ? 2 + pad / 2 : 14; // the labels' top, the numbers' bottom
    int32 y = cy + 22, nx, ny;
    if (sArtReady) {
        // TIME as HUD_Draw lays it out: the marks +52,-2 from the label, the hundredths' last digit +97,+14
        int32 in = BoxFrame(0, lx, y, bw, bh); // (THEME MANIA and PAUSE: the contents in from the slanted sides)
        LabelAt(sceneInfo.minutes == 9 && Flash() ? ART_TIME_RED : ART_TIME, lx + pad + in, y + top);
        if (inStage) {
            int32 ox, oy;
            NumberAnchor(lx + bw - pad - 4 - in, y + bh - bottom, s, &ox, &oy);
            ox -= 97 * s, oy -= 14 * s;
            DrawArt(ART_MARKS, ox + 52 * s, oy - 2 * s, s);
            DrawNumber(sceneInfo.milliseconds, 2, ox + 97 * s, oy + 14 * s, s);
            DrawNumber(sceneInfo.seconds, 2, ox + (97 - 25) * s, oy + 14 * s, s);
            DrawNumber(sceneInfo.minutes, sceneInfo.minutes > 9 ? 2 : 1, ox + (97 - 50) * s, oy + 14 * s, s);
        }
        // RINGS: a ring, the label (red, blinking, at none), the count
        in = BoxFrame(2, rx, y, bw, bh);
        DrawArtCentred(ART_RING, rx + pad + in + sArt[ART_RING].w * s / 2, y + bh / 2, s);
        LabelAt(inStage && !gi.rings && Flash() ? ART_RINGS_RED : ART_RINGS, rx + 2 * pad + in + sArt[ART_RING].w * s, y + top);
        NumberAnchor(rx + bw - pad - 4 - in, y + bh - bottom, s, &nx, &ny);
        if (inStage)
            DrawNumber(gi.rings, 0, nx, ny, s);
        y += bh + vgap;
        // SCORE
        in = BoxFrame(1, lx, y, bw, bh);
        LabelAt(ART_SCORE, lx + pad + in, y + top);
        NumberAnchor(lx + bw - pad - 4 - in, y + bh - bottom, s, &nx, &ny);
        if (inStage)
            DrawNumber(gi.score, 0, nx, ny, s);
        // LIVES: the head and the "x" as the HUD places them; Encore: the team's heads, the stock as small letters
        in = BoxFrame(3, rx, y, bw, bh);
        auto headOf = [](int id) {
            int h = -1;
            for (int c = id; c > 0; c >>= 1) ++h;
            return h < 0 || h >= 5 ? 0 : h;
        };
        if (gi.teamCount > 0) {
            int32 hx = rx + pad + in;
            for (int i = 0; i < gi.teamCount; ++i) {
                const int hd  = headOf(gi.team[i]);
                const int id  = i >= 2 && sArt[ART_STOCK + hd].pix ? ART_STOCK + hd : ART_LIFE + hd;
                const Art &hf = sArt[id];
                DrawArt(id, hx - hf.px * s, y + (bh - hf.h * s) / 2 - hf.py * s, s);
                hx += hf.w * s + 8;
            }
        }
        else {
            const int hd   = headOf(gi.character);
            const Art &hf  = sArt[ART_LIFE + hd];
            const int32 hx = rx + pad + in - hf.px * s, hy = y + (bh - hf.h * s) / 2 - hf.py * s;
            DrawArt(ART_LIFE + hd, hx, hy, s);
            DrawArt(ART_X, hx, hy, s);
            NumberAnchor(rx + bw - pad - 4 - in, y + bh - bottom, s, &nx, &ny);
            if (inStage)
                DrawNumber(gi.lives, 0, nx, ny, s);
        }
        y += bh + vgap;
    }
    else { // without the art (it could not be copied): in text
        static const char *const kLabel[4] = { "TIME", "RINGS", "SCORE", "LIVES" };
        static const int kTint[4]          = { 0, 2, 1, 3 };
        for (int32 i = 0; i < 4; ++i) {
            const int32 bx = (i & 1) ? rx : lx, by = y + (i >> 1) * (bh + vgap);
            const int32 in = BoxFrame(kTint[i], bx, by, bw, bh);
            Text(bx + pad + in, by + 24, Port::Tr(kLabel[i]), kDim, F_HEAD);
            switch (i) {
                case 0: snprintf(line, sizeof(line), "%d'%02d\"%02d", sceneInfo.minutes, sceneInfo.seconds, sceneInfo.milliseconds); break;
                case 1: snprintf(line, sizeof(line), "%d", gi.rings); break;
                case 2: snprintf(line, sizeof(line), "%d", gi.score); break;
                default: snprintf(line, sizeof(line), "%d", gi.lives); break;
            }
            Text(bx + bw - pad - 4 - in, by + bh - 30, inStage ? line : "-", kText, F_TITLE, RIGHT);
        }
        y += 2 * (bh + vgap);
    }

    // The save's chaos emeralds, the save select's icons, and the item boxes picked lately, on one row
    const int32 rowCy = y + 34;
    static const uint32 kEmerald[7] = { Rgba(60, 200, 90),   Rgba(240, 210, 60), Rgba(70, 120, 240), Rgba(170, 90, 220),
                                        Rgba(190, 195, 205), Rgba(80, 220, 230), Rgba(235, 70, 70) };
    const int32 el = st ? LeanOf(68 - 4) : 0, ew = (W - 2 * M - gap + el) / 2, erx = lx + ew - el + gap;
    int32 in        = Panel(lx, y, ew, 68, kNoteEdge, kNoteFill, 2) / 2;
    const int32 ex0 = lx + pad + in + Text(lx + pad + in, rowCy, Port::Tr("EMERALDS"), kDim, F_BOLD) + 40, ex1 = lx + ew - (st ? pad + 16 : 34) - in;
    for (int32 i = 0; i < 7; ++i) {
        const int32 ex = ex0 + i * (ex1 - ex0) / 6, ey = rowCy;
        const bool got = gi.emeralds > 0 && (gi.emeralds & (1 << i));
        if (sEmeraldReady) {
            DrawArtCentred(ART_EMERALD + (got ? i : 7), ex, ey, 2);
            continue;
        }
        const uint32 col = got ? kEmerald[i] : kTabOffE;
        Tri((float)ex, (float)(ey - 12), (float)(ex - 12), (float)ey, (float)(ex + 12), (float)ey, col);
        Tri((float)(ex - 12), (float)ey, (float)(ex + 12), (float)ey, (float)ex, (float)(ey + 12), col);
    }
    in              = Panel(erx, y, ew, 68, kNoteEdge, kNoteFill, 2) / 2;
    const int32 ix0 = erx + pad + in + Text(erx + pad + in, rowCy, Port::Tr("ITEMS"), kDim, F_BOLD) + 24;
    ExpireItems(gi);
    if (sArtReady) {
        int32 x = ix0;
        for (int32 i = 0; i < sItemCount; ++i) {
            const Art &a = sArt[ART_ITEM + sItems[i].type];
            if (!a.pix || x + a.w * 2 > erx + ew - (st ? pad : 12) - in)
                continue;
            DrawArt(ART_ITEM + sItems[i].type, x - a.px * 2, rowCy - a.h - a.py * 2, 2);
            x += a.w * 2 + 8;
        }
    }
    ShearEnd();
}

// ---- ACHIEVEMENTS tab: a grid of two columns

enum { ACH_TOP = HEADER_H + 54, ACH_ROW = 64, ACH_CELL_H = 56, ACH_VISIBLE_ROWS = (FOOTER_Y - 6 - ACH_TOP) / ACH_ROW };

void DrawAchDetail();

void DrawAchievementsTab()
{
    const int32 n = AchCount();
    char line[96];
    int32 got = 0;
    for (int32 i = 0; i < n; ++i) got += achievementList[i].achieved ? 1 : 0;
    const int32 cy = HEADER_H + 26;
    snprintf(line, sizeof(line), "%d/%d", got, n);
    const int32 w = Text(M, cy, line, kAccent, F_TITLE);
    Text(M + w + 12, cy, Port::Tr("UNLOCKED"), kDim, F_BOLD);
    // the share unlocked as a bar
    Fill(W - M - 320, cy - 7, 320, 14, kTabOffE);
    if (n)
        Fill(W - M - 320, cy - 7, 320 * got / n, 14, kGold);

    int32 &sel = sRow[TAB_ACH], &scroll = sScroll[TAB_ACH]; // scroll: in rows
    if (sel >= n)
        sel = n ? n - 1 : 0;
    const int32 rows = (n + ACH_COLS - 1) / ACH_COLS;
    if (sel / ACH_COLS < scroll)
        scroll = sel / ACH_COLS;
    if (sel / ACH_COLS >= scroll + ACH_VISIBLE_ROWS)
        scroll = sel / ACH_COLS - ACH_VISIBLE_ROWS + 1;
    const int32 cw = (W - 2 * M - 14 - 16) / ACH_COLS;
    for (int32 k = 0; k < ACH_VISIBLE_ROWS * ACH_COLS; ++k) {
        const int32 i = scroll * ACH_COLS + k;
        if (i >= n)
            break;
        const int32 x = M + (k % ACH_COLS) * (cw + 14), y = ACH_TOP + (k / ACH_COLS) * ACH_ROW;
        const AchievementInfo &a = achievementList[i];
        const bool on = i == sel, gotIt = a.achieved;
        Cell(x, y, cw, ACH_CELL_H, i, on, gotIt);
        AchMark(i, x + 32, y + ACH_CELL_H / 2, 48, gotIt);
        AchDateText(i, line, sizeof(line));
        const int32 tx = x + 62, right = x + cw - 18;
        const int32 dw = line[0] ? Text(right, y + 19, line, kDim, F_SMALL, RIGHT) + 12 : 0;
        Text(tx, y + 19, a.name.c_str(), gotIt ? kAccent : kDim, F_BOLD, LEFT, right - dw - tx);
        Text(tx, y + 39, Port::Tr(a.description.c_str()), gotIt ? kText : kDim, F_SMALL, LEFT, right - tx);
        AddHit(x, y, cw, ACH_CELL_H, HIT_ROW + i);
    }
    if (rows > ACH_VISIBLE_ROWS) {
        const int32 view = ACH_VISIBLE_ROWS * ACH_ROW - (ACH_ROW - ACH_CELL_H), thumb = view * ACH_VISIBLE_ROWS / rows;
        Fill(W - M - 6, ACH_TOP, 6, view, kTabOffF);
        Fill(W - M - 6, ACH_TOP + (view - thumb) * scroll / (rows - ACH_VISIBLE_ROWS), 6, thumb, CellLine(0));
    }

    DrawAchDetail();
}

// One opened: its picture, name, description, when
void DrawAchDetail()
{
    const int32 n = AchCount();
    char line[96];
    if (sAchDetail >= 0 && sAchDetail < n) {
        const AchievementInfo &a = achievementList[sAchDetail];
        Fill(0, HEADER_H, W, H - HEADER_H, Rgba(0, 0, 0, 150));
        if (Styled()) {
            // THEME MANIA and PAUSE: across the screen, as tall as its text: the ring at the left, the name, the
            // description and when at its right, each line along the slanted sides
            enum { PAD = 22, RING_W = 110, NAME_H = 34, LINE_H = 26, LAST_H = 34 };
            int32 lines = 1, bh = 0, bw = 0;
            for (;; ++lines) {
                bh = 2 * PAD + NAME_H + lines * LINE_H + LAST_H;
                bw = W - 2 * M - bh; // PopBox adds bh
                if (lines >= 4 || Wrapped(0, 0, Port::Tr(a.description.c_str()), 0, bw - RING_W - 40, 4, LINE_H, F_BODY, LEFT, true) <= lines)
                    break;
            }
            const int32 bx = M + bh / 2, by = HEADER_H + (H - HEADER_H - bh) / 2, tx = bx + RING_W;
            PopBox(bx, by, bw, bh);
            AchMark(sAchDetail, bx + RING_W / 2, by + bh / 2, 96, a.achieved);
            Text(tx, by + PAD + NAME_H / 2, a.name.c_str(), a.achieved ? kAccent : kDim, F_HEAD, LEFT, bw - RING_W - 20);
            Wrapped(tx, by + PAD + NAME_H + LINE_H / 2, Port::Tr(a.description.c_str()), kText, bw - RING_W - 40, lines, LINE_H, F_BODY);
            AchDateText(sAchDetail, line, sizeof(line));
            char status[64];
            snprintf(status, sizeof(status), "%s%s%s", Port::Tr(a.achieved ? "UNLOCKED" : "LOCKED"), line[0] ? "  " : "", line);
            const int32 ly = by + bh - PAD - LAST_H / 2;
            Text(tx, ly, status, a.achieved ? kGreen : kDim, F_BOLD);
            const Hint h[] = { { BTN_BACK, BTN_BACK, "CLOSE" } };
            Hints(bx + bw - 20 - HintsW(h, 1) / 2, ly, h, 1, kText);
            ShearEnd();
            AddHit(0, 0, W, H, HIT_CLOSE);
            return;
        }
        const int32 bw = 620, bh = 330, bx = (W - bw) / 2, by = HEADER_H + (H - HEADER_H - bh) / 2;
        PopBox(bx, by, bw, bh);
        AchMark(sAchDetail, W / 2, by + 64, 96, a.achieved);
        Text(W / 2, by + 132, a.name.c_str(), a.achieved ? kAccent : kDim, F_HEAD, CENTER, bw - 40);
        Wrapped(bx + 40, by + 172, Port::Tr(a.description.c_str()), kText, bw - 80, 3, 24, F_BODY, CENTER);
        AchDateText(sAchDetail, line, sizeof(line));
        char status[64];
        snprintf(status, sizeof(status), "%s%s%s", Port::Tr(a.achieved ? "UNLOCKED" : "LOCKED"), line[0] ? "  " : "", line);
        Text(W / 2, by + bh - 74, status, a.achieved ? kGreen : kDim, F_BOLD, CENTER);
        const Hint h[] = { { BTN_BACK, BTN_BACK, "CLOSE" } };
        Hints(W / 2, by + bh - 34, h, 1, kText);
        AddHit(0, 0, W, H, HIT_CLOSE);
    }
}

// ---- OPTIONS / EXTRAS / DEBUG: a grid of cells as the 3DS screen's OPTIONS, cross changes the chosen one

enum { CELL_H = 80, CELL_GAP = 14 };
// Four rows of cells (OPTIONS) are shorter, to leave room for the help under them
int32 GridRows(int32 tab) { return (RowCount(tab) + ColsOf(tab) - 1) / ColsOf(tab); }
int32 CellH(int32 tab) { return GridRows(tab) > 3 ? 66 : CELL_H; }
int32 CellGap(int32 tab) { return GridRows(tab) > 3 ? 12 : CELL_GAP; }

int32 GridBottom(int32 tab, int32 y0) { return y0 + GridRows(tab) * (CellH(tab) + CellGap(tab)) - CellGap(tab); }

void DrawGrid(int32 tab, int32 y0, bool infoBox)
{
    const int32 count = RowCount(tab), cols = ColsOf(tab), cw = (W - 2 * M - (cols - 1) * CELL_GAP) / cols;
    const int32 ch = CellH(tab), mid = ch / 2;
    CellText chosen;
    chosen.help = "";
    chosen.name = "";
    for (int32 r = 0; r < count; ++r) {
        CellText t;
        RowText(tab, r, &t);
        const int32 x = M + (r % cols) * (cw + CELL_GAP), y = y0 + (r / cols) * (ch + CellGap(tab));
        const bool on = r == sRow[tab];
        Cell(x, y, cw, ch, r, on);
        if (Styled()) { // as the game's menus: the option's name large, its value small
            Text(x + 24, y + mid - 12, t.name, on ? kText : kLabel, F_HEAD, LEFT, cw - 44);
            Text(x + 24, y + mid + 16, t.value, kAccent, F_BOLD, LEFT, cw - 100);
        }
        else {
            Text(x + 20, y + mid - 14, t.name, on ? kText : kLabel, F_BOLD, LEFT, cw - 40);
            Text(x + 20, y + mid + 14, t.value, kAccent, F_HEAD, LEFT, cw - 80);
        }
        // where the value is among its choices, as dots; an action: the button that does it
        if (t.count >= 2) {
            for (int32 k = 0; k < t.count; ++k) {
                const float dx = (float)(x + cw - 24 - (t.count - 1 - k) * 16), dy = (float)(y + ch - 20);
                if (k == t.index)
                    Ring(dx, dy, 5.0f, 0, kAccent);
                else
                    Ring(dx, dy, 4.5f, 2.5f, Mix(kDim, kBg, 0.3f));
            }
        }
        if (on && t.count == 0)
            DrawBtn(x + cw - 24 - 2 * BTN_R_PX, y + mid + 14, BTN_OK);
        if (on)
            chosen = t;
        AddHit(x, y, cw, ch, HIT_ROW + r);
    }
    if (infoBox && chosen.help[0]) {
        const int32 by = GridBottom(tab, y0) + 18, room = FOOTER_Y - 12 - by;
        const int32 lines = Wrapped(0, 0, chosen.help, 0, W - 2 * M - 44, 4, 26, F_BODY, LEFT, true);
        const int32 bh    = 84 + (lines - 1) * 26 < room ? 84 + (lines - 1) * 26 : room;
        if (bh > 50) {
            Panel(M, by, W - 2 * M, bh, kNoteEdge, kNoteFill, 2);
            Text(M + 22, by + 26, chosen.name, kAccent, F_BOLD);
            Wrapped(M + 22, by + 58, chosen.help, kDim, W - 2 * M - 44, (bh - 40) / 26, 26, F_BODY);
        }
    }
}

// The performance line and the last loads, in two panels from y down to `bottom`
void DrawDebugPanels(int32 y, int32 bottom)
{
    int32 in = Panel(M, y, W - 2 * M, 94, kNoteEdge, kNoteFill, 2) / 2; // (in from the slanted sides)
    Text(M + 20 + in, y + 22, "PERFORMANCE (5 S)", kAccent, F_BOLD);
    Wrapped(M + 20 + in, y + 48, sPerfLine, kText, W - 2 * M - 40 - 2 * in, 2, 22, F_SMALL);
    ShearEnd();
    y += 108;
    const int32 bh = bottom - y;
    if (bh < 60)
        return;
    in = Panel(M, y, W - 2 * M, bh, kNoteEdge, kNoteFill, 2) / 2;
    // name, how its files were read, how many read whole (+ left to a FILE), ms reading and decrypting them, total ms
    const int32 right = W - M - in;
    const int32 kCol[5] = { right - 470, right - 360, right - 240, right - 120, right - 20 };
    static const char *const kHead[5] = { "READ", "FILES", "READ MS", "DECRYPT MS", "MS" };
    Text(M + 20 + in, y + 22, "LOADS", kAccent, F_BOLD);
    for (int32 c = 0; c < 5; ++c) Text(kCol[c], y + 22, kHead[c], kDim, F_SMALL, RIGHT);
    for (int32 i = 0; i < sLoadTimeCount && 46 + i * 21 + 8 < bh; ++i) {
        const LoadTime &l = sLoadTimes[i];
        const uint32 col  = i ? kDim : kText;
        const int32 ly    = y + 48 + i * 21;
        char v[5][24];
        snprintf(v[0], sizeof(v[0]), "%s", l.whole ? "WHOLE" : "BYTES");
        snprintf(v[1], sizeof(v[1]), l.streamed ? "%d+%d" : "%d", (int)l.files, (int)l.streamed);
        snprintf(v[2], sizeof(v[2]), "%.0f", l.readMs);
        snprintf(v[3], sizeof(v[3]), l.whole ? "%.0f" : "-", l.decryptMs);
        snprintf(v[4], sizeof(v[4]), "%.0f", l.ms);
        Text(M + 20 + in, ly, l.name, col, F_BODY, LEFT, kCol[0] - 90 - M - 20 - in);
        for (int32 c = 0; c < 5; ++c) Text(kCol[c], ly, v[c], col, F_BODY, RIGHT);
    }
    ShearEnd();
}

void DrawDebugTab()
{
    const int32 y0 = HEADER_H + 18;
    DrawGrid(TAB_DEBUG, y0, false);
    DrawDebugPanels(GridBottom(TAB_DEBUG, y0) + 16, FOOTER_Y - 12);
}

// ---- UPDATES: the grid, then the chosen cell's help and the release notes (as the 3DS's UPDATES tab)

// A panel from y down to `bottom`: the chosen row's help (help: true) and the notes of the releases between this build
// and the newest (Update_ParseReleases), two columns of 42
enum { NOTES_MAX = 256 }; // lines of notes kept (Update_FormatNotes' 42 columns)
float sNotesScroll;       // the first line shown, in lines

// The text that scrolls (one at a time): drawn by the last redraw, moved by ScrollInput
struct ScrollBox {
    bool on;
    int32 x, y, w, h, lineH, max;
    float *pos;
} sScrollBox;

// Registers the box [x, y, w, h] as the one that scrolls, and draws its bar from barTop to barBottom at its right
// A bar `w` wide whose left edge is at x on the box's middle line, from top down h lines, slanted with the box's shear
void ShearBar(int32 x, int32 top, int32 w, int32 h, uint32 col)
{
    const int32 lean = ShearAt(top) - ShearAt(top + h - 1);
    Slant(x + ShearAt(top + h - 1), top, w + lean, h, lean, col);
}

void SetScrollBox(int32 x, int32 y, int32 w, int32 h, int32 barX, int32 barTop, int32 barBottom, float *pos, int32 max, int32 lineH,
                  int32 first, int32 shown, int32 count)
{
    sScrollBox        = { true, x, y, w, h, lineH, max, pos };
    const int32 track = barBottom - barTop;
    int32 thumb       = track * shown / count;
    if (thumb < 16)
        thumb = 16;
    ShearBar(barX, barTop, 4, track, Mix(kNoteEdge, kNoteFill, 0.6f));
    ShearBar(barX, barTop + (track - thumb) * first / max, 4, thumb, kNoteEdge);
}

// The right stick (anywhere) or a finger dragged on the box moves the scrolling text
void ScrollInput()
{
    static bool dragging;
    static int32 dragY;
    static float dragPos;
    if (!sScrollBox.on) {
        dragging = false;
        return;
    }
    const ScrollBox &b = sScrollBox;
    float pos          = *b.pos;
    const int32 d      = sStickRY - 128, dead = 40;
    if (d > dead || d < -dead)
        pos += (d > 0 ? d - dead : d + dead) / (float)(128 - dead) * 0.5f; // up to half a line a frame
    if (Tapped() && sTouchX >= b.x && sTouchX < b.x + b.w && sTouchY >= b.y && sTouchY < b.y + b.h)
        dragging = true, dragY = sTouchY, dragPos = pos;
    if (!sTouchDown)
        dragging = false;
    if (dragging)
        pos = dragPos + (dragY - sTouchY) / (float)b.lineH;
    if (pos < 0)
        pos = 0;
    if (pos > b.max)
        pos = (float)b.max;
    if ((int32)pos != (int32)*b.pos)
        sDirty = true;
    *b.pos = pos;
}

void DrawUpdatesNotes(int32 x, int32 w, int32 y, int32 bottom, bool help, int32 cols)
{
    const int32 bh = bottom - y;
    if (bh < 60)
        return;
    static char notes[12289];
    static char lines[NOTES_MAX][43];
    Updater_GetNotes(notes, sizeof(notes));
    const int32 count = notes[0] ? (int32)Update_FormatNotes(notes, lines, NOTES_MAX) : 0;
    // THEME MANIA and PAUSE (one column): the box leans as far as its longest line leaves room for, the lines with it
    int32 lean = -1;
    if (cols == 1 && Styled() && count) {
        int32 widest = 0;
        for (int32 i = 0; i < count; ++i) {
            const bool head = lines[i][0] == UPDATE_NOTES_HEADING;
            const int32 lw  = TextW(lines[i] + (head ? 1 : 0), head ? F_BOLD : F_SMALL);
            widest          = lw > widest ? lw : widest;
        }
        lean = w - 4 - 2 * 18 - 22 - widest; // the margins, the scroll bar
        lean = lean < 0 ? 0 : lean > bh - 4 ? bh - 4 : lean;
    }
    else if (cols == 1 && Styled())
        lean = 48; // nothing but the line that says so: room for it
    const int32 in = Panel(x, y, w, bh, kNoteEdge, kNoteFill, 2, true, lean) / 2;
    x += in, w -= 2 * in; // (the contents in from the slanted sides)
    int32 top = y + 30;
    if (help) {
        CellText chosen;
        RowText(TAB_UPDATES, sRow[TAB_UPDATES], &chosen);
        Text(x + 20, y + 22, chosen.name, kAccent, F_BOLD);
        Wrapped(x + 20, y + 48, chosen.help, kDim, w - 40, 1, 22, F_SMALL);
        top = y + 78;
    }
    if (!count) {
        if (!help)
            Wrapped(x + 20, y + 26, Port::Tr("NO RELEASE NOTES: CROSS ON VERSION LOOKS FOR A NEWER BUILD"), kDim, w - 40, 5, 22, F_BOLD);
        ShearEnd();
        return;
    }
    const int32 lineH = 22, perCol = (y + bh - 10 - top) / lineH, colW = (w - 40 - 20 * (cols - 1)) / cols - (cols == 1 ? 16 : 0);
    if (perCol <= 0) {
        ShearEnd();
        return;
    }
    if (help)
        Fill(x + 20, top - 12, w - 40, 1, kNoteEdge);
    // more than fits: (two columns read as one,) moved a line at a time by the right stick or the finger (ScrollInput)
    const int32 shown = cols * perCol, maxScroll = count > shown ? count - shown : 0;
    if (sNotesScroll > maxScroll)
        sNotesScroll = (float)maxScroll;
    const int32 first = (int32)sNotesScroll;
    for (int32 k = 0; k < shown && first + k < count; ++k) {
        const int32 i = first + k, col = k / perCol, row = k % perCol;
        const bool head = lines[i][0] == UPDATE_NOTES_HEADING;
        Text(x + 20 + col * (colW + 20), top + row * lineH, lines[i] + (head ? 1 : 0), head ? kAccent : kText, head ? F_BOLD : F_SMALL,
             LEFT, colW);
    }
    if (maxScroll > 0)
        SetScrollBox(x - in, y, w + 2 * in, bh, x + w - 14, top - 12, y + bh - 8, &sNotesScroll, maxScroll, lineH, first, shown, count);
    ShearEnd();
}

void DrawUpdatesTab()
{
    const int32 y0 = HEADER_H + 18;
    DrawGrid(TAB_UPDATES, y0, false);
    DrawUpdatesNotes(M, W - 2 * M, GridBottom(TAB_UPDATES, y0) + 16, FOOTER_Y - 12, true, 2);
}

// ---- EXTRAS > STAGES: a grid of three columns

enum { PICK_TOP = HEADER_H + 54, PICK_ROW = 52, PICK_CELL_H = 44, PICK_VISIBLE_ROWS = (FOOTER_Y - 6 - PICK_TOP) / PICK_ROW };

int32 PickCount() { return sPick == 1 ? sceneInfo.categoryCount : sceneInfo.listCategory[sPickCat].sceneCount; }

void DrawPicker()
{
    const int32 count = PickCount();
    Text(M, HEADER_H + 26, sPick == 1 ? Port::Tr("STAGES") : sceneInfo.listCategory[sPickCat].name, kAccent, F_TITLE);
    const int32 rows = (count + PICK_COLS - 1) / PICK_COLS;
    if (sPickRow / PICK_COLS < sPickScroll)
        sPickScroll = sPickRow / PICK_COLS;
    if (sPickRow / PICK_COLS >= sPickScroll + PICK_VISIBLE_ROWS)
        sPickScroll = sPickRow / PICK_COLS - PICK_VISIBLE_ROWS + 1;
    const int32 cw = (W - 2 * M - 14 - 2 * 12) / PICK_COLS;
    for (int32 k = 0; k < PICK_VISIBLE_ROWS * PICK_COLS; ++k) {
        const int32 r = sPickScroll * PICK_COLS + k;
        if (r >= count)
            break;
        const int32 x = M + (k % PICK_COLS) * (cw + 12), y = PICK_TOP + (k / PICK_COLS) * PICK_ROW;
        const bool on = r == sPickRow;
        Cell(x, y, cw, PICK_CELL_H, r, on);
        const char *name = sPick == 1 ? sceneInfo.listCategory[r].name : sceneInfo.listData[sceneInfo.listCategory[sPickCat].sceneOffsetStart + r].name;
        Text(x + 18, y + PICK_CELL_H / 2, name, on ? kText : kLabel, F_BOLD, LEFT, cw - 36);
        AddHit(x, y, cw, PICK_CELL_H, HIT_ROW + r);
    }
    if (rows > PICK_VISIBLE_ROWS) {
        const int32 view = PICK_VISIBLE_ROWS * PICK_ROW - (PICK_ROW - PICK_CELL_H), thumb = view * PICK_VISIBLE_ROWS / rows;
        Fill(W - M - 6, PICK_TOP, 6, view, kTabOffF);
        Fill(W - M - 6, PICK_TOP + (view - thumb) * sPickScroll / (rows - PICK_VISIBLE_ROWS), 6, thumb, CellLine(0));
    }
}

// ---- THEME MANIA and PAUSE: every tab but GAME as a list of the game's slanted buttons (UIButton / UIChoice), the
// chosen one's help in an info label (UIInfoLabel). MANIA: the game's OPTIONS menu (UIBackground's rings, UIHeading's
// bar, wide rows, the hints at the top); PAUSE: the game's pause menu (the game dimmed behind, the name in PauseMenu's
// red band, a staircase of rows down the right, the yellow corner under the hints).

const uint32 kPauseRed    = Hex(0xE82858);
const uint32 kPauseYellow = Hex(0xF0C818);
const uint32 kManiaBg     = Hex(0x183090);
const uint32 kManiaRing1  = Hex(0x2444B0);
const uint32 kManiaRing2  = Hex(0x203CA4);
const uint32 kMenuBg      = Hex(0xF0C800); // the main menu's UIBackground
const uint32 kMenuRing1   = Hex(0xF08C18);
const uint32 kMenuRing2   = Hex(0x80A0B0);

// THEME MAIN MENU is THEME MANIA's layout in the main menu's colours, its lists down a diagonal
bool ManiaTheme() { return Port::theme == Port::THEME_MANIA || Port::theme == Port::THEME_MENU; }
bool MenuTheme() { return Port::theme == Port::THEME_MENU; }

int32 TabStep(int32 dir)
{
    int32 t = sTab;
    do
        t = (t + dir + TAB_COUNT) % TAB_COUNT;
    while (!TabShown(t));
    return t;
}

int32 AchUnlocked()
{
    int32 got = 0;
    for (int32 i = 0; i < AchCount(); ++i) got += achievementList[i].achieved ? 1 : 0;
    return got;
}

// The name of what is shown: the tab, the stage picker's list or the room code's page
bool SubPage() { return sPick || sCodePad; } // no tabs to go to from here
const char *ShownName() { return sCodePad ? Port::Tr("ROOM CODE") : sPick == 1 ? Port::Tr("STAGES") : sPick == 2 ? sceneInfo.listCategory[sPickCat].name : TabName(sTab); }

// The hints of the tab shown (withTab: with L / R)
const Hint *MenuHints(int32 *n, bool withTab)
{
    static const Hint kPick[] = { { BTN_DPAD, BTN_DPAD, "CHOOSE" }, { BTN_OK, BTN_OK, "GO" }, { BTN_BACK, BTN_BACK, "BACK" } };
    static const Hint kGame[] = { { BTN_L, BTN_R, "TAB" }, { BTN_BACK, BTN_BACK, "RESUME" } };
    static const Hint kAch[]  = { { BTN_L, BTN_R, "TAB" }, { BTN_DPAD, BTN_DPAD, "CHOOSE" }, { BTN_OK, BTN_OK, "OPEN" }, { BTN_BACK, BTN_BACK, "RESUME" } };
    static const Hint kRest[] = { { BTN_L, BTN_R, "TAB" }, { BTN_DPAD, BTN_DPAD, "CHOOSE" }, { BTN_OK, BTN_OK, "CHANGE" }, { BTN_BACK, BTN_BACK, "RESUME" } };
    static const Hint kPad[]  = { { BTN_DPAD, BTN_DPAD, "CHOOSE" }, { BTN_OK, BTN_OK, "TYPE" }, { BTN_SQUARE, BTN_SQUARE, "DELETE" }, { BTN_BACK, BTN_BACK, "BACK" } };
    const Hint *h = sCodePad ? kPad : sPick ? kPick : sTab == TAB_GAME ? kGame : sTab == TAB_ACH ? kAch : kRest;
    *n            = sCodePad ? 4 : sPick ? 3 : sTab == TAB_GAME ? 2 : 4;
    if (!withTab && h[0].b == BTN_L)
        ++h, --*n;
    return h;
}

void DrawPauseHeader()
{
    char title[64];
    if (!sPick && sTab == TAB_ACH)
        snprintf(title, sizeof(title), "%s %d/%d", TabName(sTab), (int)AchUnlocked(), (int)AchCount());
    else
        snprintf(title, sizeof(title), "%s", ShownName());
    const int32 tw = TextW(title, F_TITLE), top = 6, h = 50, cy = top + h / 2;
    // the red band, its right end slanted back, and the black slanted box behind the name
    const int32 bandW = M + tw + 120;
    for (int32 j = 0; j < h; ++j) Fill(0, top + j, bandW - j, 1, kPauseRed);
    Slant(M, top + 9, tw + 52 + (h - 18) / 2, h - 18, h - 18, Rgba(0, 0, 0));
    Text(M + 26, cy, title, kText, F_TITLE);
    // the tabs either side
    int32 x = bandW + 14;
    if (!SubPage()) {
        for (int32 side = 0; side < 2; ++side) {
            const int32 t = TabStep(side ? 1 : -1), x0 = x;
            x += DrawBtn(x, cy, side ? BTN_R : BTN_L) + 8;
            x += Text(x, cy, TabName(t), kDim, F_BOLD) + 22;
            AddHit(x0, 0, x - x0, HEADER_H, HIT_TAB + t);
        }
    }
    DrawStatus(cy);
}

// UIBackground: the navy, two rings and the discs on them (still)
// (drawn once, about 50 ms of rings, then copied: a redraw must keep up with the d-pad)
void DrawManiaBackdrop()
{
    static uint32 *caches[2]; // THEME MANIA's blue, MAIN MENU's yellow
    uint32 *&cache = caches[MenuTheme() ? 1 : 0];
    Mark(0, H);
    if (cache) {
        memcpy(sCanvas, cache, (size_t)W * H * 4);
        return;
    }
    const uint32 bg = MenuTheme() ? kMenuBg : kManiaBg, r1 = MenuTheme() ? kMenuRing1 : kManiaRing1, r2 = MenuTheme() ? kMenuRing2 : kManiaRing2;
    for (int32 i = 0; i < W * H; ++i) sCanvas[i] = bg;
    const float cx = W / 2.0f, cy = H / 2.0f;
    Ring(cx, cy, 232, 216, r1);
    Ring(cx, cy, 296, 280, r2);
    Ring(cx + 160, cy - 160, 64, 0, r1);
    Ring(cx - 160, cy + 160, 32, 0, r1);
    Ring(cx - 280, cy - 60, 64, 0, r2);
    cache = (uint32 *)malloc((size_t)W * H * 4);
    if (cache)
        memcpy(cache, sCanvas, (size_t)W * H * 4);
}

// Draws the backdrop once, off screen (the canvas kept as it was), so that the first SELECT does not wait for the rings
void WarmManiaBackdrop()
{
    const int32 lo = sDrawnLo, hi = sDrawnHi;
    uint32 *keep   = (uint32 *)malloc((size_t)W * H * 4);
    if (!keep)
        return;
    memcpy(keep, sCanvas, (size_t)W * H * 4);
    DrawManiaBackdrop();
    memcpy(sCanvas, keep, (size_t)W * H * 4);
    free(keep);
    sDrawnLo = lo, sDrawnHi = hi;
}

const char *TabShort(int32 tab)
{
    static const char *const kName[TAB_COUNT] = { "GAME", "ACH.", "OPT.", "ONLINE", "UPD.", "EXTRAS", "DEBUG" };
    return Port::Tr(kName[tab]);
}
enum { MANIA_TABS_Y = 88, MANIA_TOP = 138, MENU_TABS_Y = 104, MENU_TOP = 152 };

// UIButtonPrompt (THEME MAIN MENU): the button, its word on a black slanted tail. Returns its width.
int32 MenuPromptW(Btn b, const char *label) { return BtnW(b) + 6 + TextW(Port::Tr(label), F_HEAD) + 30; }
void MenuPrompt(int32 x, int32 cy, Btn b, const char *label)
{
    const int32 w = MenuPromptW(b, label);
    Slant(x + BTN_R_PX, cy - 11, w - BTN_R_PX, 22, 22, Rgba(0, 0, 0));
    const int32 bw = DrawBtn(x, cy, b);
    Text(x + bw + 6, cy, Port::Tr(label), kText, F_HEAD);
}

// UIHeading: the game's bar with the name (the game's own OPTIONS / EXTRAS heading when the game's letters are on, in English);
// the hints at the right, the tabs under them
void DrawManiaHeader()
{
    const bool menu = MenuTheme(); // MAIN MENU: the bar in the middle, the prompts in the corners, the tabs under it
    const int32 bx = menu ? (W - 428) / 2 : 12, by = 10, bcx = bx + 214, bcy = by + 32, tabsY = menu ? MENU_TABS_Y : MANIA_TABS_Y;
    if (sArt[ART_HEADBAR].pix)
        DrawArt(ART_HEADBAR, bx - sArt[ART_HEADBAR].px * 2, by - sArt[ART_HEADBAR].py * 2, 2);
    else
        SlantBox(bx, by, 428, 64, Hex(0x2A6CF0));
    const int heading = sPick ? -1 : sTab == TAB_OPTIONS ? 0 : sTab == TAB_EXTRAS ? 1 : -1;
    if (heading >= 0 && GameText() && Port::TextLanguage() == LANGUAGE_EN && sArt[ART_HEADING + heading].pix)
        DrawArtCentred(ART_HEADING + heading, bcx, bcy - 2, 2);
    else
        Text(bcx, bcy - 2, ShownName(), kAccent, F_BANNER, CENTER, 400);

    int32 n;
    const Hint *h = MenuHints(&n, false);
    if (menu) { // BACK at the left, CONFIRM at the right
        for (int32 i = 0; i < n; ++i) {
            if (h[i].b == BTN_BACK)
                MenuPrompt(M, 34, BTN_BACK, h[i].label);
            else if (h[i].b == BTN_OK)
                MenuPrompt(W - M - MenuPromptW(BTN_OK, h[i].label), 34, BTN_OK, h[i].label);
        }
    }
    else
        Hints(W - M - HintsW(h, n) / 2, 34, h, n, kText);

    if (SubPage())
        return;
    if (sTab == TAB_ACH) {
        char line[32];
        snprintf(line, sizeof(line), Port::Tr("%d/%d UNLOCKED"), (int)AchUnlocked(), (int)AchCount());
        if (menu) { // at the right of the tabs, on a tail from the side
            const int32 tw = TextW(line, F_BOLD);
            Slant(W - M - tw - 24, tabsY - 13, M + tw + 24 + 26, 26, 26, Rgba(0, 0, 0));
            Text(W - M, tabsY, line, kAccent, F_BOLD, RIGHT);
        }
        else
            Text(M, tabsY, line, kAccent, F_HEAD);
    }
    // the tabs, the one shown in white, from the right (MAIN MENU: in the middle, on a black band)
    int32 w = BtnW(BTN_L) + BtnW(BTN_R) + 24;
    for (int32 t = 0; t < TAB_COUNT; ++t)
        if (TabShown(t))
            w += TextW(TabShort(t), F_HEAD) + 14;
    int32 x = menu ? (W - w) / 2 : W - M - w;
    if (menu)
        Slant(x - 34, tabsY - 17, w + 68, 34, 34, Rgba(0, 0, 0));
    x += DrawBtn(x, tabsY, BTN_L) + 12;
    for (int32 t = 0; t < TAB_COUNT; ++t) {
        if (!TabShown(t))
            continue;
        const int32 tw = Text(x, tabsY, TabShort(t), t == sTab ? kText : Hex(0x8C96C8), F_HEAD);
        AddHit(x - 6, tabsY - 18, tw + 12, 36, HIT_TAB + t);
        x += tw + 14;
    }
    DrawBtn(x, tabsY, BTN_R);
}

// ---- THEME MAIN MENU: the chosen button's bounce and the pulsing colour behind it (UIButton_State_HandleButtonEnter /
// Leave, UIWidgets->buttonColors), the list gliding to the chosen one. In the game's pixels, drawn twice as big.
struct MenuAnim {
    int32 src = -1, cur = -1, prev = -1;
    float off = 0, vel = 0, text = 0, tvel = 0; // the chosen one: its button and its text (UIButton's bounce offsets)
    bool moving = false, tmoving = false;       // a velocity can pass through exactly 0 on its way down
    float prevOff = 0, prevText = 0;            // the one left: back a pixel a frame
    float pos = 0;                              // the list's place, in rows
    SceInt64 last = 0;
} sMenuAnim;

void MenuAnimStep(int32 src, int32 sel)
{
    MenuAnim &a        = sMenuAnim;
    const SceInt64 now = NowUs();
    if (a.src != src) {
        a      = MenuAnim();
        a.src  = src;
        a.pos  = (float)sel;
        a.last = now;
    }
    if (a.cur != sel) {
        a.prev = a.cur, a.prevOff = a.off, a.prevText = a.text;
        a.cur = sel, a.off = 0, a.vel = -2, a.text = 0, a.tvel = -2;
        a.moving = a.tmoving = true;
    }
    int32 steps = (int32)((now - a.last) / 16667);
    a.last += (SceInt64)steps * 16667;
    if (steps > 30)
        steps = 30;
    for (; steps > 0; --steps) {
        if (a.tmoving) {
            a.tvel += 0.25f, a.text += a.tvel;
            if (a.text >= 0 && a.tvel > 0)
                a.text = 0, a.tvel = 0, a.tmoving = false;
        }
        if (a.moving) {
            a.vel += 0.28125f, a.off += a.vel;
            if (a.off >= -2 && a.vel > 0)
                a.off = -2, a.vel = 0, a.moving = false;
        }
        a.prevOff  = a.prevOff < -1 ? a.prevOff + 1 : a.prevOff > 1 ? a.prevOff - 1 : 0;
        a.prevText = a.prevText < -1 ? a.prevText + 1 : a.prevText > 1 ? a.prevText - 1 : 0;
        a.pos += (sel - a.pos) * 0.25f;
        if (fabsf(sel - a.pos) < 0.01f)
            a.pos = (float)sel;
    }
}

// UIWidgets->buttonColors, a step every two frames
uint32 MenuPulse()
{
    static const uint32 k[16] = { 0xB00000, 0xB81820, 0xBC3440, 0xC44C60, 0xCC6480, 0xD07CA0, 0xD898C0, 0xE0B0E0,
                                  0xE0B0E0, 0xD898C0, 0xD07CA0, 0xCC6480, 0xC44C60, 0xBC3440, 0xB81820, 0xB00000 };
    return Hex(k[(NowUs() / 16667 >> 1) & 15]);
}

// A row's bounce (game pixels) and its text's
void MenuRowBounce(int32 r, float *off, float *text)
{
    const MenuAnim &a = sMenuAnim;
    *off              = r == a.cur ? a.off : r == a.prev ? a.prevOff : 0;
    *text             = r == a.cur ? a.text : r == a.prev ? a.prevText : 0;
}

// UIButton_Draw: the colour behind moved down-right by the bounce, the black body up-left by as much
void MenuButton(int32 x, int32 y, int32 w, int32 h, float off, uint32 col)
{
    const int32 d = (int32)lroundf(-off * 2), lean = LeanOf(h);
    if (d)
        Slant(x + d, y + d, w, h, lean, col);
    Slant(x - d, y - d, w, h, lean, Rgba(0, 0, 0));
}

// A row of a list: an option (OPTIONS, EXTRAS, UPDATES, DEBUG), an achievement or a stage picker's entry
struct ListItem {
    const char *name, *help;
    char value[64];
    int32 index, count; // count >= 2: a choice (arrows on the chosen one); 0: an action (cross); 1: a state
    int32 mark;         // an achievement's picture: -1 none, 0 locked, 1 unlocked
    int32 ach;          // which
};
enum { SRC_PICK = TAB_COUNT };

int32 ItemCount(int32 src) { return src == SRC_PICK ? PickCount() : RowCount(src); }

void GetItem(int32 src, int32 r, ListItem *it)
{
    it->help = "", it->value[0] = 0, it->index = 0, it->count = 1, it->mark = -1, it->ach = -1;
    if (src == SRC_PICK) {
        it->name  = sPick == 1 ? sceneInfo.listCategory[r].name : sceneInfo.listData[sceneInfo.listCategory[sPickCat].sceneOffsetStart + r].name;
        it->count = 0;
        return;
    }
    if (src == TAB_ACH) {
        const AchievementInfo &a = achievementList[r];
        it->name                 = a.name.c_str();
        it->help                 = Port::Tr(a.description.c_str());
        it->mark                 = a.achieved ? 1 : 0;
        it->ach                  = r;
        AchDateText(r, it->value, sizeof(it->value));
        if (!it->value[0])
            snprintf(it->value, sizeof(it->value), "%s", Port::Tr(a.achieved ? "UNLOCKED" : "LOCKED"));
        return;
    }
    CellText t;
    RowText(src, r, &t);
    it->name = t.name, it->help = t.help, it->index = t.index, it->count = t.count;
    snprintf(it->value, sizeof(it->value), "%s", t.value);
}

// UPDATES in THEMES MANIA and PAUSE: the release notes in one column down the left, the rows at the right
enum { NOTES_W = 470, SIDE_X = M + NOTES_W + 40, SIDE_W = W - M - SIDE_X };

struct ListLook {
    int32 top, rowH, step, visible;
    int32 x, w; // the rows' left (PAUSE: the first row's, the rest a staircase to the left) and width
};
ListLook LookOf(int32 src)
{
    const bool side = src == TAB_UPDATES, panel = src == TAB_DEBUG; // a panel at the left / under the rows
    if (ManiaTheme())
        return { MenuTheme() ? MENU_TOP : MANIA_TOP, 44, 62, side ? 4 : panel ? 2 : 5, side ? SIDE_X : 100, side ? SIDE_W : 740 };
    return { HEADER_H + 14, 30, 38, side || panel ? 4 : src == TAB_ACH ? 8 : 9, side ? SIDE_X + 24 : W - M - 600, side ? SIDE_W - 24 : 600 };
}

// The rows from `scroll`, the chosen one kept in sight; returns the rows' bottom
enum { ARROW_GAP = 9 }; // the list's arrows from the rows, and from what is next to them

int32 DrawListRows(int32 src, int32 &sel, int32 &scroll, int32 maxBottom = H)
{
    const int32 n = ItemCount(src);
    ListLook L    = LookOf(src);
    // as many rows as fit above maxBottom (the info label's place), the arrow under them included
    const int32 as = ManiaTheme() ? 2 : 1, fit = (maxBottom - (ARROW_GAP * 2 + 8 * as) - L.top + (L.step - L.rowH)) / L.step;
    if (fit < L.visible)
        L.visible = fit < 1 ? 1 : fit;
    const bool mania = ManiaTheme();
    if (sel >= n)
        sel = n ? n - 1 : 0;
    if (sel < scroll)
        scroll = sel;
    if (sel >= scroll + L.visible)
        scroll = sel - L.visible + 1;
    if (scroll > n - L.visible)
        scroll = n > L.visible ? n - L.visible : 0;
    const int32 lean = LeanOf(L.rowH), shown = n - scroll < L.visible ? n - scroll : L.visible;
    const bool menu  = MenuTheme();
    if (menu)
        MenuAnimStep(src, sel);
    for (int32 k = 0; k < shown; ++k) {
        const int32 r = scroll + k;
        ListItem it;
        GetItem(src, r, &it);
        const bool on = r == sel;
        const int32 w = L.w, bx = mania ? L.x : L.x - k * 8, by = L.top + k * L.step;
        int32 d = 0, td = 0; // MAIN MENU: the bounce, the text's
        if (menu) {
            float off, text;
            MenuRowBounce(r, &off, &text);
            MenuButton(bx, by, w, L.rowH, off, MenuPulse());
            d = (int32)lroundf(off * 2), td = (int32)lroundf(text * 2);
        }
        else {
            if (on)
                Slant(bx - 4, by - 4, w, L.rowH, lean, kPulse);
            Slant(bx, by, w, L.rowH, lean, Rgba(0, 0, 0));
        }
        const int32 x = bx + d, y = by + d, cy = y + L.rowH / 2 + td;
        int32 tx = x + lean + 12;
        if (it.mark >= 0) {
            AchMark(it.ach, tx + (mania ? 16 : 12), cy, mania ? 32 : 24, it.mark != 0);
            tx += mania ? 42 : 30;
        }
        // the narrow rows beside UPDATES' notes: a smaller name, the value at the right and the name in what it leaves
        const bool side     = src == TAB_UPDATES;
        const int nameFont  = mania && src != TAB_ACH && src != SRC_PICK ? (side ? F_TITLE : F_LABEL) : F_HEAD;
        const int valueFont = mania && !side ? F_HEAD : F_BOLD;
        const int32 right = x + w - lean - 14, end = right - (on && it.count == 0 ? 2 * BTN_R_PX + 8 : 0);
        int32 room = it.value[0] ? (right - tx) * 11 / 20 : right - tx;
        if (side && it.value[0]) {
            const int32 want = TextW(it.value, valueFont) + 44 + (end < right ? 2 * BTN_R_PX + 8 : 0);
            room             = right - tx - want;
            if (room < (right - tx) * 2 / 5)
                room = (right - tx) * 2 / 5;
        }
        Text(tx, cy, it.name, on ? kText : kDim, nameFont, LEFT, room);
        if (it.value[0]) {
            // the value at the right (MANIA: centred in its column), between the game's arrows when it can change,
            // the cross after it when it is an action: the value stays where it is when chosen
            const int32 vroom = right - tx - room - 44, vw = TextW(it.value, valueFont) < vroom ? TextW(it.value, valueFont) : vroom;
            const int32 vcx   = mania && !side ? x + w * 3 / 4 : (side ? end : right) - 22 - vw / 2;
            const uint32 col  = on || it.mark > 0 ? kAccent : Mix(kAccent, kBg, 0.25f);
            Text(vcx, cy, it.value, col, valueFont, CENTER, vroom);
            if (on && it.count == 0)
                DrawBtn(vcx + vw / 2 + 8, cy, BTN_OK);
            else if (on && it.count >= 2 && sArt[ART_ARROW].pix && sArt[ART_ARROW + 1].pix) {
                DrawArtCentred(ART_ARROW, vcx - vw / 2 - 14, cy, mania ? 2 : 1);
                DrawArtCentred(ART_ARROW + 1, vcx + vw / 2 + 14, cy, mania ? 2 : 1);
            }
        }
        else if (on && it.count == 0)
            DrawBtn(mania ? x + w * 3 / 4 - BTN_R_PX : right - 22 - BTN_R_PX, cy, BTN_OK);
        AddHit(bx, by, w, L.rowH, HIT_ROW + r);
    }
    // more above or below: the game's arrows
    const int32 ax = mania ? L.x + L.w / 2 : L.x + L.w / 2 - 12, s = mania ? 2 : 1, bottom = L.top + shown * L.step - (L.step - L.rowH);
    if (scroll > 0 && sArt[ART_ARROW + 2].pix)
        DrawArtCentred(ART_ARROW + 2, ax, L.top - ARROW_GAP - 4 * s, s);
    if (scroll + shown < n && sArt[ART_ARROW + 3].pix)
        DrawArtCentred(ART_ARROW + 3, ax, bottom + ARROW_GAP + 4 * s, s);
    return bottom;
}

// UIInfoLabel: PAUSE: under the rows from y, returns its bottom (y: none); MANIA: at the bottom of the screen (in its
// middle unless maxW is given), returns its top (H: none). The lines centred, each moved along the slanted sides.
enum { LABEL_PAD_X = 34, LABEL_PAD_Y = 14, LABEL_LINE_H = 20, LABEL_TOP = 2 * ARROW_GAP + 8 }; // PAUSE's: under the rows' arrow

// measureOnly: the label's height (0: none), nothing drawn
int32 DrawInfoLabel(const char *text, int32 y, int32 x = M, int32 maxW = 0, bool measureOnly = false)
{
    const bool mania = ManiaTheme();
    if (!text || !text[0])
        return measureOnly ? 0 : mania ? H : y;
    const bool centred = mania && !maxW;
    if (!maxW)
        maxW = W - 2 * M - (mania ? 0 : 200);
    // the small letters of the game's own info label (UIInfoLabel's SmallFont), in every theme
    const int font = F_BODY, lineH = LABEL_LINE_H, maxLines = 4;
    enum { PAD_X = LABEL_PAD_X, PAD_Y = LABEL_PAD_Y };
    // the fewest lines that fit: the box leans as far as it is tall, which takes from the lines' width
    int32 lines = 1, bh = 0, room = 0;
    for (;; ++lines) {
        bh   = 2 * PAD_Y + lines * lineH;
        room = maxW - bh - 2 * PAD_X;
        if (lines >= maxLines || Wrapped(0, 0, text, 0, room, maxLines, lineH, font, LEFT, true) <= lines)
            break;
    }
    if (measureOnly)
        return bh;
    const int32 tw = lines == 1 && TextW(text, font) < room ? TextW(text, font) : room, bw = tw + bh + 2 * PAD_X;
    if (centred)
        x = (W - bw) / 2;
    if (mania)
        y = H - 14 - bh;
    const int32 lean = SlantFrame(x, y, bw, bh);
    ShearBox(y, bh, lean);
    Wrapped(x + lean / 2 + PAD_X, y + PAD_Y + lineH / 2, text, kText, tw, lines, lineH, font, CENTER);
    ShearEnd();
    return mania ? y : y + bh;
}

// THEME MAIN MENU's lists: the rows down a diagonal (each a row lower and as far to the left, their slanted ends in a
// line), the chosen one always at the same place, the list gliding to it; at their left a window onto the game, its
// slanted side along theirs (MainMenu's diorama).
enum { DG_H = 50, DG_STEP = 76, DG_W = 660, DG_X = 290, DG_Y = 270, DG_GAP = 50, DG_WIN_TOP = 150, DG_WIN_BOTTOM = 446 };

// The window: what the game shows, a black edge round it; edge: x + y along its slanted right side
void DrawDiorama(int32 top, int32 bottom, int32 edge)
{
    enum { B = 6 };
    Mark(top - B, bottom - top + 2 * B);
    for (int32 y = top - B; y < bottom + B; ++y) {
        if (y < 0 || y >= H)
            continue;
        uint32 *row   = sCanvas + y * W;
        const int32 e = edge - y;
        const bool in = y >= top && y < bottom;
        for (int32 x = 0; x < W && x < e + B; ++x) row[x] = in && x < e ? 0 : Rgba(0, 0, 0);
    }
}

void DrawDiagList(int32 src, int32 &sel, int32 clipBottom)
{
    const int32 n = ItemCount(src);
    if (sel >= n)
        sel = n ? n - 1 : 0;
    MenuAnimStep(src, sel);
    const MenuAnim &a  = sMenuAnim;
    const uint32 pulse = MenuPulse();
    const int32 lean = LeanOf(DG_H), clipTop = MENU_TABS_Y + 17; // (under the tabs' band, drawn after)
    const int nameFont = src == TAB_ACH || src == SRC_PICK ? F_HEAD : F_LABEL;
    sClipTop = clipTop, sClipBot = clipBottom;
    for (int32 r = (int32)floorf(a.pos) - 4; r <= (int32)ceilf(a.pos) + 4; ++r) {
        if (r < 0 || r >= n)
            continue;
        const int32 k = (int32)lroundf((r - a.pos) * DG_STEP), bx = DG_X - k, by = DG_Y + k;
        if (by + DG_H + 16 < clipTop || by - 16 > clipBottom)
            continue;
        ListItem it;
        GetItem(src, r, &it);
        const bool on = r == sel;
        float off, text;
        MenuRowBounce(r, &off, &text);
        MenuButton(bx, by, DG_W, DG_H, off, pulse);
        const int32 d = (int32)lroundf(off * 2), x = bx + d, cy = by + d + DG_H / 2 + (int32)lroundf(text * 2);
        int32 tx = x + lean + 10;
        if (it.mark >= 0) {
            AchMark(it.ach, tx + 16, cy, 32, it.mark != 0);
            tx += 42;
        }
        const int32 right = x + DG_W - lean - 14;
        // the value in a column at the right (as wide as it needs, 160 at least), the name in what it leaves (half at least)
        int32 col = it.value[0] ? TextW(it.value, F_HEAD) + 64 : 0;
        if (it.value[0] && col < 160)
            col = 160;
        if (col > (right - tx) / 2)
            col = (right - tx) / 2;
        const int32 room = right - tx - col;
        Text(tx, cy, it.name, kText, nameFont, LEFT, room);
        if (it.value[0]) {
            const int32 vroom = col - 44, vw = TextW(it.value, F_HEAD) < vroom ? TextW(it.value, F_HEAD) : vroom;
            const int32 vcx   = right - col / 2;
            Text(vcx, cy, it.value, on || it.mark > 0 ? kAccent : Mix(kAccent, kBg, 0.25f), F_HEAD, CENTER, vroom);
            if (on && it.count == 0)
                DrawBtn(vcx + vw / 2 + 8, cy, BTN_OK);
            else if (on && it.count >= 2 && sArt[ART_ARROW].pix && sArt[ART_ARROW + 1].pix) {
                DrawArtCentred(ART_ARROW, vcx - vw / 2 - 14, cy, 2);
                DrawArtCentred(ART_ARROW + 1, vcx + vw / 2 + 14, cy, 2);
            }
        }
        else if (on && it.count == 0)
            DrawBtn(right - 22 - BTN_R_PX, cy, BTN_OK);
        const int32 hy = by < clipTop ? clipTop : by, hb = by + DG_H > clipBottom ? clipBottom : by + DG_H;
        if (hb > hy)
            AddHit(bx, hy, DG_W, hb - hy, HIT_ROW + r);
    }
    sClipTop = 0, sClipBot = H;
}

// THEME MAIN MENU's UPDATES: the release notes in the window at the left. Its right side slants, so each line is as
// wide as the window is at its height: the notes' 42-column lines are joined back into paragraphs (a bullet, a heading
// or a blank line starts one) and wrapped again here, line by line, from the first one shown.
struct NotesPara {
    char kind; // 'h' a heading, 'b' a blank line, 'p' a paragraph
    int32 start, len;
};
enum { NOTES_PARA_MAX = 256, WIN_LINE_H = 22, WIN_PAD = 16 };
char sParaText[12289];
NotesPara sParas[NOTES_PARA_MAX];
int32 sParaCount;
int32 sWinPara, sWinOff, sWinRow; // the first line shown: its paragraph, where in it, and how many lines down that is

void LoadNotesParas()
{
    static char notes[12289];
    static char lines[NOTES_MAX][43];
    Updater_GetNotes(notes, sizeof(notes));
    const int32 count = notes[0] ? (int32)Update_FormatNotes(notes, lines, NOTES_MAX) : 0;
    int32 used = 0, n = 0;
    bool open = false; // the last paragraph takes more lines
    for (int32 i = 0; i < count && n < NOTES_PARA_MAX; ++i) {
        const char *l  = lines[i];
        const bool head = l[0] == UPDATE_NOTES_HEADING;
        if (head)
            ++l;
        const int32 len = (int32)strlen(l);
        if (used + len + 2 >= (int32)sizeof(sParaText))
            break;
        if (!len) {
            if (n && sParas[n - 1].kind != 'b')
                sParas[n++] = { 'b', used, 0 };
            open = false;
            continue;
        }
        const bool item = (l[0] == '-' && l[1] == ' ') || (l[0] >= '0' && l[0] <= '9' && strchr(l, '.') && strchr(l, '.') - l <= 2);
        if (head && n && sParas[n - 1].kind != 'b' && n < NOTES_PARA_MAX - 1)
            sParas[n++] = { 'b', used, 0 }; // a blank line before a release's heading
        if (!head && !item && open) { // the line goes on the last paragraph
            sParaText[used++] = ' ';
            memcpy(sParaText + used, l, len);
            used += len;
            sParas[n - 1].len += len + 1;
            continue;
        }
        sParas[n++] = { head ? 'h' : 'p', used, len };
        memcpy(sParaText + used, l, len);
        used += len;
        open = !head;
    }
    sParaText[used] = 0;
    sParaCount      = n;
    if (sWinPara >= n)
        sWinPara = 0, sWinOff = 0, sWinRow = 0, sNotesScroll = 0;
}

// Where the line from (para, off) that is `width` wide ends (a whole number of words; one word at least)
int32 NotesLineEnd(int32 para, int32 off, int32 width)
{
    const NotesPara &q = sParas[para];
    const char *t      = sParaText + q.start;
    if (q.kind == 'b')
        return q.len;
    const int font = q.kind == 'h' ? F_BOLD : F_SMALL;
    int32 end = off, i = off;
    while (i < q.len) {
        int32 j = i;
        while (j < q.len && t[j] == ' ') ++j;
        while (j < q.len && t[j] != ' ') ++j;
        if (end > off && TextW(t + off, font, j - off) > width)
            break;
        end = i = j;
    }
    while (end < q.len && t[end] == ' ') ++end;
    return end > off ? end : q.len;
}
// A bullet's lines after its first: in by its "- "
int32 NotesIndent(int32 para, int32 off) { return off > 0 && sParaText[sParas[para].start] == '-' ? TextW("- ", F_SMALL) : 0; }

// The window's lines: line r's room (its bottom along the slanted side)
int32 WinLineW(int32 top, int32 edge, int32 r) { return edge - (top + WIN_PAD + (r + 1) * WIN_LINE_H) - 2 * WIN_PAD - 10; }

// One line down from (para, off), `width` wide; false at the end
bool NotesNext(int32 &para, int32 &off, int32 width)
{
    if (para >= sParaCount)
        return false;
    off = NotesLineEnd(para, off, width - NotesIndent(para, off));
    if (off >= sParas[para].len)
        ++para, off = 0;
    return para < sParaCount;
}
// One line up: the last start before (para, off), the paragraph wrapped `width` wide from its beginning
void NotesPrev(int32 &para, int32 &off, int32 width)
{
    if (!off) {
        if (!para)
            return;
        --para, off = sParas[para].len;
    }
    int32 at = 0, last = 0;
    while (at < off) {
        last    = at;
        int32 p = para;
        at      = NotesLineEnd(p, at, width - NotesIndent(para, at));
        if (at <= last)
            break;
    }
    off = last;
}

void DrawNotesWindow(int32 top, int32 bottom, int32 edge)
{
    enum { B = 6 };
    Mark(top - B, bottom - top + 2 * B);
    for (int32 y = top - B; y < bottom + B; ++y) {
        if (y < 0 || y >= H)
            continue;
        uint32 *row   = sCanvas + y * W;
        const int32 e = edge - y;
        const bool in = y >= top && y < bottom;
        for (int32 x = 0; x < W && x < e + B; ++x) row[x] = in && x < e ? kNoteFill : Rgba(0, 0, 0);
    }
    LoadNotesParas();
    if (!sParaCount) {
        Wrapped(WIN_PAD, top + 30, Port::Tr("NO RELEASE NOTES: CROSS ON VERSION LOOKS FOR A NEWER BUILD"), kDim, edge - top - 60 - 2 * WIN_PAD, 5, 22, F_BOLD);
        return;
    }
    const int32 shown = (bottom - top - 2 * WIN_PAD) / WIN_LINE_H;
    // the lines the stick or the finger asks for, one at a time from the first shown
    const int32 want = (int32)sNotesScroll;
    while (sWinRow < want) {
        int32 p = sWinPara, o = sWinOff;
        if (!NotesNext(p, o, WinLineW(top, edge, 0)))
            break;
        sWinPara = p, sWinOff = o, ++sWinRow;
    }
    while (sWinRow > want && sWinRow > 0) {
        NotesPrev(sWinPara, sWinOff, WinLineW(top, edge, 0));
        if (--sWinRow == 0 || (!sWinPara && !sWinOff))
            sWinRow = 0, sWinPara = 0, sWinOff = 0;
    }
    // the lines from there
    int32 p = sWinPara, o = sWinOff, r = 0;
    for (; r < shown && p < sParaCount; ++r) {
        const NotesPara &q = sParas[p];
        const int32 w      = WinLineW(top, edge, r), in = NotesIndent(p, o), end = NotesLineEnd(p, o, w - in);
        if (q.kind != 'b') {
            char line[256];
            int32 n = end - o < 255 ? end - o : 255;
            memcpy(line, sParaText + q.start + o, n);
            while (n > 0 && line[n - 1] == ' ') --n; // (the spaces after its last word)
            line[n] = 0;
            Text(WIN_PAD + in, top + WIN_PAD + r * WIN_LINE_H + WIN_LINE_H / 2, line, q.kind == 'h' ? kAccent : kText, q.kind == 'h' ? F_BOLD : F_SMALL,
                 LEFT, w - in);
        }
        o = end;
        if (o >= q.len)
            ++p, o = 0;
    }
    const bool atEnd = p >= sParaCount;
    // how far it goes: all of it wrapped at the middle line's width (the line widths change as it moves)
    int32 total = 0;
    for (int32 pp = 0, oo = 0; pp < sParaCount && total < 4000; ++total) NotesNext(pp, oo, WinLineW(top, edge, shown / 2));
    int32 max = total - shown;
    if (atEnd)
        max = sWinRow;
    else if (max <= sWinRow)
        max = sWinRow + 1;
    if (sNotesScroll > max)
        sNotesScroll = (float)max;
    if (max <= 0)
        return;
    // the box the finger drags, the bar along the slanted side
    sScrollBox         = { true, 0, top, edge - top, bottom - top, WIN_LINE_H, max, &sNotesScroll };
    const int32 t0 = top + 10, h = bottom - top - 20, thumb = h * shown / (total > shown ? total : shown + 1) < 24 ? 24 : h * shown / (total > shown ? total : shown + 1);
    const int32 bx = edge - (t0 + h) - 14;
    Slant(bx, t0, 4 + h, h, h, Mix(kNoteEdge, kNoteFill, 0.6f));
    const int32 ty = t0 + (h - thumb) * sWinRow / max;
    Slant(edge - (ty + thumb) - 14, ty, 4 + thumb, thumb, thumb, kNoteEdge);
}

void DrawListTab()
{
    const int32 src = sPick ? SRC_PICK : sTab;
    int32 &sel = sPick ? sPickRow : sRow[sTab], &scroll = sPick ? sPickScroll : sScroll[sTab];
    if (MenuTheme() && src != TAB_DEBUG) { // the diagonal beside the window onto the game (UPDATES: onto its notes)
        ListItem it;
        it.help = "";
        if (ItemCount(src) > 0)
            GetItem(src, sel < ItemCount(src) ? sel : ItemCount(src) - 1, &it);
        const int32 lh = DrawInfoLabel(it.help, 0, M, 0, true);
        if (src == TAB_UPDATES)
            DrawNotesWindow(DG_WIN_TOP, DG_WIN_BOTTOM, DG_X + DG_Y + DG_H - DG_GAP);
        else
            DrawDiorama(DG_WIN_TOP, DG_WIN_BOTTOM, DG_X + DG_Y + DG_H - DG_GAP);
        DrawDiagList(src, sel, lh ? H - 14 - lh + 2 : H); // (they slide under the label)
        DrawInfoLabel(it.help, 0);
        if (src == TAB_ACH && sAchDetail >= 0)
            DrawAchDetail();
        return;
    }
    // the chosen row's help first: the rows give it room (fewer of them shown), so it never covers them
    ListItem it;
    it.help = "";
    if (ItemCount(src) > 0)
        GetItem(src, sel, &it);
    const bool mania = ManiaTheme(), side = src == TAB_UPDATES;
    const ListLook L0 = LookOf(src);
    const int32 lx = side ? L0.x - (mania ? 0 : 3 * 8) : M, lw = side ? L0.w + (mania ? 0 : 3 * 8) : 0;
    const int32 lh = DrawInfoLabel(it.help, 0, lx, lw, true);
    // MANIA: the label at the bottom of the screen; PAUSE: under the rows, above the hints
    const int32 maxBottom = lh ? (mania ? H - 14 - lh : FOOTER_Y - 10 - lh) : H; // (the rows' arrow kept above it)
    const int32 sel0 = sel;
    const int32 bottom = DrawListRows(src, sel, scroll, side || src == TAB_DEBUG ? H : maxBottom);
    if (sel != sel0 && ItemCount(src) > 0)
        GetItem(src, sel, &it);
    if (side) { // the notes down the left, the help under the rows at the right
        const ListLook &L = L0;
        DrawInfoLabel(it.help, bottom + 18, lx, lw);
        DrawUpdatesNotes(M, NOTES_W, L.top - 4, mania ? H - 14 : FOOTER_Y - 12, false, 1);
        return;
    }
    const int32 label = DrawInfoLabel(it.help, bottom + LABEL_TOP);
    // DEBUG's numbers: in a panel under the rows
    const int32 top = mania ? bottom + 30 : label + 12, end = mania ? label - 14 : FOOTER_Y - 12;
    if (src == TAB_DEBUG)
        DrawDebugPanels(top, end);
    else if (src == TAB_ACH && sAchDetail >= 0)
        DrawAchDetail();
}

void DrawFooter()
{
    const bool pause = Port::theme == Port::THEME_PAUSE;
    if (!pause) {
        Fill(0, FOOTER_Y, W, H - FOOTER_Y, Mix(kBg, Rgba(0, 0, 0), 0.3f));
        for (int32 i = 0; i < 4; ++i) Fill(i * W / 4, FOOTER_Y, W / 4, 2, Hex(kMania[i]));
    }
    const int32 cy = FOOTER_Y + (H - FOOTER_Y) / 2 + 1;
    int32 n;
    const Hint *h = MenuHints(&n, !pause); // the pause menu's: at the right, over the corner; L / R are at the top
    Hints(pause ? W - M - HintsW(h, n) / 2 : W / 2, cy, h, n, pause ? kText : kFooter);
}

// The room code's page (sCodePad), under the theme's own heading, as the 3DS's: the code so far, the characters, three buttons.
// A slanted key keeps the whole of its width (SlantBox takes its lean out of it), its sides along its neighbours'.
void PadKey(int32 x, int32 y, int32 w, int32 h, const char *label, int32 colour, bool on, bool live)
{
    if (Styled()) {
        const int32 lean = LeanOf(h - 4);
        if (on)
            SlantBox(x - lean / 2, y, w + lean, h, kText, 4, -1, MenuTheme() ? MenuPulse() : kPulse);
        else
            SlantBox(x - lean / 2, y, w + lean, h, live ? CellEdge(colour) : kTabOffE);
    }
    else
        Cell(x, y, w, h, colour, on, live);
    Text(x + w / 2, y + h / 2, label, live ? kText : kDim, F_HEAD, CENTER);
}

void DrawCodePad()
{
    enum { KEY_W = 98, KEY_H = 54, GAP = 8, TITLE_H = 32, PART = 12, PAD_W = PAD_COLS * KEY_W + (PAD_COLS - 1) * GAP };
    enum { BOX = 64, BOXES_W = NetLink::CODE_LEN * BOX + (NetLink::CODE_LEN - 1) * GAP, PAD_H = TITLE_H + 6 * KEY_H + 3 * GAP + 3 * PART };
    ShearNone still;
    const int32 top = ManiaTheme() ? 78 : HEADER_H, bottom = ManiaTheme() ? (int32)H : (int32)FOOTER_Y;
    const int32 left = (W - PAD_W) / 2, titleY = top + (bottom - top - PAD_H) / 2, codeY = titleY + TITLE_H + PART, keysY = codeY + KEY_H + PART,
                buttonsY = keysY + 4 * (KEY_H + GAP) - GAP + PART;
    const int32 len         = (int32)strlen(sTyped);
    const char *const title = Port::Tr("Type the code on the other player's screen");
    if (Styled()) {
        const int32 tw = TextW(title, F_BOLD) + 2 * TITLE_H + 24;
        Slant((W - tw) / 2, titleY, tw, TITLE_H, TITLE_H, Rgba(0, 0, 0));
    }
    Text(W / 2, titleY + TITLE_H / 2, title, kText, F_BOLD, CENTER);
    for (int32 i = 0; i < NetLink::CODE_LEN; ++i) {
        const int32 x   = (W - BOXES_W) / 2 + i * (BOX + GAP);
        const char c[2] = { i < len ? sTyped[i] : (char)0, 0 };
        PadKey(x, codeY, BOX, KEY_H, "", i == len ? 2 : 0, false, i <= len);
        Text(x + BOX / 2, codeY + KEY_H / 2, c, kAccent, F_TITLE, CENTER);
    }
    for (int32 i = 0; i < PAD_KEYS; ++i) {
        const int32 x = left + (i % PAD_COLS) * (KEY_W + GAP), y = keysY + (i / PAD_COLS) * (KEY_H + GAP);
        const char c[2] = { NetLink::kCodeChars[i], 0 };
        PadKey(x, y, KEY_W, KEY_H, c, 0, i == sPadAt, true);
        AddHit(x, y, KEY_W, KEY_H, HIT_ROW + i);
    }
    static const char *const kButton[3] = { "BACK", "DELETE", "JOIN" };
    static const int32 kColour[3]       = { 0, 1, 3 };
    const int32 bw = (PAD_W - 2 * GAP) / 3;
    for (int32 b = 0; b < 3; ++b) {
        const int32 x   = left + b * (bw + GAP);
        const bool live = b == 0 || (b == 1 ? len > 0 : len == NetLink::CODE_LEN);
        PadKey(x, buttonsY, bw, KEY_H, Port::Tr(kButton[b]), kColour[b], PAD_KEYS + b == sPadAt, live);
        AddHit(x, buttonsY, bw, KEY_H, HIT_ROW + PAD_KEYS + b);
    }
}

void DrawMenu()
{
    sHitCount = 0;
    sScrollBox.on = false;
    if (Port::theme == Port::THEME_PAUSE) { // the game stays in sight, dimmed
        Mark(0, H);
        for (int32 i = 0; i < W * H; ++i) sCanvas[i] = Rgba(0, 0, 0, 165);
        for (int32 j = 0; j < 200; ++j) Fill(W - j * 260 / 200, H - 200 + j, j * 260 / 200, 1, kPauseYellow); // its yellow corner
        DrawPauseHeader();
    }
    else if (ManiaTheme()) {
        DrawManiaBackdrop();
        if (!MenuTheme()) // MAIN MENU: after the lists, which slide under its tabs
            DrawManiaHeader();
    }
    else {
        Backdrop(HEADER_H, FOOTER_Y, 238);
        DrawTabBar();
    }
    if (sCodePad)
        DrawCodePad();
    else if (ListTheme() && (sPick || sTab != TAB_GAME))
        DrawListTab();
    else if (sPick)
        DrawPicker();
    else
        switch (sTab) {
            case TAB_GAME: DrawGameTab(); break;
            case TAB_ACH: DrawAchievementsTab(); break;
            case TAB_OPTIONS: DrawGrid(TAB_OPTIONS, HEADER_H + 18, true); break;
            case TAB_ONLINE: DrawGrid(TAB_ONLINE, HEADER_H + 18, true); break;
            case TAB_UPDATES: DrawUpdatesTab(); break;
            case TAB_EXTRAS: DrawGrid(TAB_EXTRAS, HEADER_H + 18, true); break;
            case TAB_DEBUG: DrawDebugTab(); break;
        }
    if (MenuTheme())
        DrawManiaHeader();
    if (!ManiaTheme() && !(sTab == TAB_ACH && sAchDetail >= 0 && !sPick))
        DrawFooter();
}

// ---- the question, the loading box, the counter, the notice

// THEME MANIA, PAUSE and MAIN MENU: the game's own dialog (UIDialog): black behind, a light blue slanted box, black
// buttons over a white one (the one taken by CROSS over the buttons' pulsing colour, as the game's chosen button)
const uint32 kDialogFill = Hex(0x30A0F0);

void DrawAsk()
{
    sHitCount = 0;
    if (Styled()) {
        ShearNone still;
        Fill(0, 0, W, H, Rgba(0, 0, 0));
    }
    else
        Backdrop(0, H, 245);
    const int32 lineH = 26;
    // The styled box leans by a fixed amount (45 degrees of a tall box would push its buttons out), half of it out on
    // each side of (bx, bw) at mid height, so that it fits the screen
    enum { ASK_LEAN = 150 };
    const int32 bw = Styled() ? W - 2 * M - ASK_LEAN : 680;
    int32 textH    = 0;
    for (int32 i = 0; i < sAskLineCount; ++i) textH += Wrapped(0, 0, Port::Tr(sAskLines[i]), 0, bw - 80, 4, lineH, F_BODY, LEFT, true) * lineH + 10;
    const int32 bh = 84 + textH + 86;
    const int32 bx = (W - bw) / 2, by = (H - bh) / 2;
    if (Styled()) {
        Slant(bx - ASK_LEAN / 2, by, bw + ASK_LEAN, bh, ASK_LEAN, kDialogFill);
        ShearBox(by, bh, ASK_LEAN);
    }
    else
        PopBox(bx, by, bw, bh);
    Text(W / 2, by + 40, Port::Tr(sAskTitle), Styled() ? kText : kAccent, F_TITLE, CENTER);
    int32 y = by + 92;
    for (int32 i = 0; i < sAskLineCount; ++i) y += Wrapped(bx + 40, y, Port::Tr(sAskLines[i]), kText, bw - 80, 4, lineH, F_BODY) * lineH + 10;
    const int32 btnW = 280, btnH = 50, btnY = by + bh - btnH - 24;
    const int32 buttons = sAskNo ? 2 : 1; // no second answer: one button in the middle
    for (int32 b = 0; b < buttons; ++b) {
        const int32 x = buttons == 1 ? W / 2 - btnW / 2 : W / 2 + (b ? 12 : -12 - btnW);
        const bool on = sAskChoice >= 0 && (b == 0) == (sAskChoice == 1);
        if (Styled())
            SlantBox(x + ShearAt(btnY + btnH / 2), btnY, btnW, btnH, on || (sAskChoice < 0 && !b) ? kPulse : Hex(0xF0F0F0), on ? 6 : 4);
        else
            Cell(x, btnY, btnW, btnH, b ? 1 : 0, on);
        const Hint h[] = { { b ? BTN_BACK : BTN_OK, b ? BTN_BACK : BTN_OK, b ? sAskNo : sAskYes } };
        Hints(x + btnW / 2, btnY + btnH / 2, h, 1, kText);
        AddHit(x, btnY, btnW, btnH, b ? HIT_NO : HIT_YES);
    }
    ShearEnd();
}

// In the middle of the screen, as the 3DS bottom screen shows it. Drawn whole once a load (DrawLoadBoxStatic) and kept:
// each update puts back the band where the step, the bar and the time are, and draws them (the whole box took 13 ms of
// CPU an update, 12% of a load).
enum { BOX_W = 620, BOX_H = 230, BOX_X = (W - BOX_W) / 2, BOX_Y = (H - BOX_H) / 2, BOX_BAND0 = BOX_Y + 62, BOX_BAND1 = BOX_Y + BOX_H - 10 };
uint32 *sBoxBand; // the band's rows without what changes
bool sBoxReady, sLastBoxOnly;

void DrawLoadBoxStatic()
{
    WidePanel(BOX_X, BOX_Y, BOX_W, BOX_H, kNoteEdge, kNoteFill, Hex(0x183090)); // (THEME MANIA's blue: seen on a black screen)
    char line[64];
    snprintf(line, sizeof(line), "%s", sLoad.title);
    Upper(line);
    Text(W / 2, BOX_Y + 40, Port::Tr(line), kAccent, F_TITLE, CENTER, BOX_W - 40);
    Text(BOX_X + 26, BOX_Y + BOX_H - 30, "SONIC MANIA VITA", kFooter, F_BOLD);
    ShearEnd();
}

void DrawLoadBoxDynamic()
{
    const int32 bx = BOX_X, by = BOX_Y, bw = BOX_W, bh = BOX_H;
    ShearBox(by, bh, Styled() ? LeanOf(bh - 4) : 0); // as DrawLoadBoxStatic's (WidePanel)
    char line[64];
    Text(W / 2, by + 80, Port::Tr(sLoad.step), kText, F_BOLD, CENTER, bw - 40);
    Text(W / 2, by + 104, Port::Tr(sLoad.detail), kDim, F_SMALL, CENTER, bw - 40);
    const int32 px = bx + 32, py = by + 126, pw = bw - 64, ph = 34;
    const float f = sLoad.frac < 0 ? 0 : sLoad.frac > 1 ? 1 : sLoad.frac;
    // the bar in the game's four colours, one after another along it; THEME MANIA and PAUSE: slanted as the box (each
    // piece a parallelogram, the next one along its edge)
    const int32 fw = (int32)(pw * f);
    if (Styled()) {
        const int32 lean = ph, bx0 = px - lean / 2 + ShearAt(py + ph / 2);
        Slant(bx0, py, pw + lean, ph, lean, Hex(0x0C1850));
        for (int32 i = 0; i < 4; ++i) {
            const int32 x0 = pw * i / 4, x1 = pw * (i + 1) / 4;
            if (fw > x0)
                Slant(bx0 + x0, py, (fw < x1 ? fw : x1) - x0 + lean, ph, lean, Hex(kMania[i]));
        }
    }
    else {
        Fill(px, py, pw, ph, Rgba(44, 54, 70));
        for (int32 i = 0; i < 4; ++i) {
            const int32 x0 = pw * i / 4, x1 = pw * (i + 1) / 4;
            if (fw > x0)
                Fill(px + x0, py, (fw < x1 ? fw : x1) - x0, ph, Hex(kMania[i]));
        }
    }
    snprintf(line, sizeof(line), "%u%%", (unsigned)(f * 100));
    Text(W / 2, py + ph / 2, line, kText, F_HEAD, CENTER);
    snprintf(line, sizeof(line), "%.1f S", (NowUs() - sLoad.start) / 1e6);
    Text(bx + bw - 26, by + bh - 30, line, kFooter, F_BOLD, RIGHT);
    ShearEnd();
}

// OPTIONS > LOADING: ICON, instead of the box: the game's spinning ball where UIWaitSpinner draws it (24 game pixels in
// from the picture's bottom right corner, centred there), at the picture's scale. Its frame follows the time since the
// load began, as the game would animate it at 60 frames a second. Not before the boot has copied it (the first load).
bool LoadIconShown() { return Port::loadIcon && sSpinCount > 0; }

void DrawLoadIcon()
{
    int32 total = 0;
    for (int32 i = 0; i < sSpinCount; ++i) total += sSpinDur[i];
    // game frames since the load began, times the speed: where the animation's timer is in its loop
    int32 t     = (int32)(((NowUs() - sLoad.start) * 60 / 1000000 * sSpinSpeed) % (total > 0 ? total : 1));
    int32 frame = 0;
    while (frame < sSpinCount - 1 && t >= sSpinDur[frame]) t -= sSpinDur[frame++];
    const Art &a = sArt[ART_SPINNER + frame];
    if (!a.pix)
        return;
    // As big as the game's own ball in its menus, whatever the scaling: there the picture is always 424x240 (PIXEL
    // PERFECT draws stages at 960x544 or 480x272, where the ball would be a third or two thirds of that). One game
    // pixel: pw / gw by ph / gh canvas pixels (the picture's place: the display, or WIDE VIEW OFF's box in the middle);
    // each texel as its own block.
    const int32 gw = 424, gh = 240;
    int32 px, py, pw, ph;
    Port::PictureRect(&px, &py, &pw, &ph);
    for (int32 j = 0; j < a.h; ++j) {
        const int32 ya = py + (gh - 24 + a.py + j) * ph / gh, yb = py + (gh - 24 + a.py + j + 1) * ph / gh;
        for (int32 i = 0; i < a.w; ++i) {
            const uint32 c = a.pix[j * a.w + i];
            if (!c)
                continue;
            const int32 xa = px + (gw - 24 + a.px + i) * pw / gw, xb = px + (gw - 24 + a.px + i + 1) * pw / gw;
            Fill(xa, ya, xb - xa, yb - ya, c);
        }
    }
}

void DrawFps()
{
    if (!Port::fps)
        return;
    char line[16];
    if (Port::frameSkip) // two numbers: the pictures drawn and the speed the game runs at
        snprintf(line, sizeof(line), "%d/%d FPS", sFps, sGameFps);
    else
        snprintf(line, sizeof(line), "%d FPS", sFps);
#if !PORT_IS_RELEASE // logic and render times (ms), as the 3DS's
    char times[2][16];
    snprintf(times[0], sizeof(times[0]), "L%.1f", sLogicMs);
    snprintf(times[1], sizeof(times[1]), "R%.1f", sRenderMs);
    const int32 lines = 3;
#else
    const int32 lines = 1;
#endif
    const int32 w = TextW(line, F_BOLD) + 20, h = 4 + 24 * lines;
    const int32 x = (Port::fps == 1 || Port::fps == 3) ? 8 : W - w - 8, y = Port::fps <= 2 ? 8 : H - h - 8;
    Fill(x, y, w, h, Rgba(0, 0, 0, 150));
    Text(x + 10, y + 14, line, sFps >= 58 ? kGreen : sFps >= 40 ? kGold : kRed, F_BOLD);
#if !PORT_IS_RELEASE
    Text(x + 10, y + 38, times[0], Hex(0xE6E8F0), F_BOLD);
    Text(x + 10, y + 62, times[1], Hex(0x8C94AA), F_BOLD);
#endif
}

// UPDATES > AUTO CHECK found a newer build: said for a few seconds at the top (nothing installs by itself)
SceInt64 sUpdateToastUntil;
char sUpdateToast[48];

void DrawToast()
{
    if (sUpdateToastUntil && sToastAch < 0) {
        const int32 w = 560, h = 80, x = (W - w) / 2, y = 12;
        WidePanel(x, y, w, h, kAccent, kPopFill);
        Text(x + 24, y + 26, Port::Tr("UPDATE AVAILABLE"), kAccent, F_HEAD);
        char line[96];
        snprintf(line, sizeof(line), Port::Tr("%s: SELECT > UPDATES"), sUpdateToast);
        Text(x + 24, y + 56, line, kText, F_BOLD, LEFT, w - 48);
        ShearEnd();
        return;
    }
    if (sToastAch < 0)
        return;
    const int32 w = 560, h = 80, x = (W - w) / 2, y = 12;
    WidePanel(x, y, w, h, kAccent, kPopFill);
    AchMark(sToastAch, x + 44, y + h / 2, 48, true);
    Text(x + 88, y + 26, Port::Tr("ACHIEVEMENT!"), kAccent, F_HEAD);
    Text(x + 88, y + 56, achievementList[sToastAch].name.c_str(), kText, F_BOLD, LEFT, w - 104);
    ShearEnd();
}

void Redraw()
{
    const bool boxOnly = sLoad.active && !sAsking && !sOpen && sToastAch < 0 && !LoadIconShown();
    if (boxOnly && sBoxReady && sLastBoxOnly) {
        // only the load box on the canvas, as last time: its band put back and the changing parts drawn
        memcpy(sCanvas + BOX_BAND0 * W, sBoxBand, (size_t)(BOX_BAND1 - BOX_BAND0) * W * 4);
        const int32 keepLo = sDrawnLo, keepHi = sDrawnHi;
        DrawLoadBoxDynamic();
        sDrawnLo = keepLo, sDrawnHi = keepHi;
        for (Copy &c : sCopy) {
            if (BOX_BAND0 < c.lo)
                c.lo = BOX_BAND0;
            if (BOX_BAND1 > c.hi)
                c.hi = BOX_BAND1;
        }
        sDirty      = false;
        sLastRedraw = NowUs();
        return;
    }
    sLastBoxOnly = boxOnly;
    ShearEnd();
    const SceInt64 redrawStart = NowUs();
    const int32 oldLo = sDrawnLo, oldHi = sDrawnHi;
    if (oldLo < oldHi && (sAsking || !sOpen)) // (the menu's backdrop covers the whole canvas in every theme)
        memset(sCanvas + oldLo * W, 0, (size_t)(oldHi - oldLo) * W * 4);
    sDrawnLo = H, sDrawnHi = 0;
    if (sAsking)
        DrawAsk();
    else if (sOpen)
        DrawMenu();
    else {
        if (!sLoad.active)
            DrawFps();
        DrawToast();
    }
    if (sLoad.active && LoadIconShown())
        DrawLoadIcon();
    else if (sLoad.active) {
        DrawLoadBoxStatic();
        if (boxOnly) {
            if (!sBoxBand)
                sBoxBand = (uint32 *)malloc((size_t)(BOX_BAND1 - BOX_BAND0) * W * 4);
            if (sBoxBand)
                memcpy(sBoxBand, sCanvas + BOX_BAND0 * W, (size_t)(BOX_BAND1 - BOX_BAND0) * W * 4);
            sBoxReady = sBoxBand != NULL;
        }
        DrawLoadBoxDynamic();
    }
    if (sOpen) {
        const SceInt64 took = NowUs() - redrawStart;
        if (took > 40000) // a redraw that holds the menu back
            DEV_LOG("vita ui redraw: %d ms (theme %d, tab %d)", (int)(took / 1000), Port::theme, (int)sTab);
    }
    sVisible       = sDrawnLo < sDrawnHi;
    const int32 lo = oldLo < sDrawnLo ? oldLo : sDrawnLo, hi = oldHi > sDrawnHi ? oldHi : sDrawnHi;
    for (Copy &c : sCopy) {
        if (lo < c.lo)
            c.lo = lo;
        if (hi > c.hi)
            c.hi = hi;
    }
    sDirty      = false;
    sLastRedraw = NowUs();
}

void MaybeShowLoad(bool force)
{
    if (!sReady)
        return;
    const SceInt64 now = NowUs();
    if (!force && now - sLoad.lastDraw < 100000)
        return;
    sLoad.lastDraw = now;
    sDirty         = true;
    VitaPresentHold(LoadIconShown() ? 1.0f : 0.5f); // ICON: the picture as the game left it (faded out)
    sLoad.boxUs += NowUs() - now;
    ++sLoad.boxes;
}

#if !PORT_IS_RELEASE
// debug/uishot.req (dev builds): this canvas, what is laid over the game (the menu, the loading screen), to
// debug/uishot.raw (u16 w, u16 h, RGBA rows); the game's own screenshot (debug/shot.req) does not have it
void UiShot()
{
    FILE *rq = fopen(BASE_PATH "debug/uishot.req", "r");
    if (!rq)
        return;
    fclose(rq);
    if (FILE *out = fopen(BASE_PATH "debug/uishot.raw", "wb")) {
        const uint16 wh[2] = { W, H };
        fwrite(wh, sizeof(wh), 1, out);
        fwrite(sCanvas, 4, (size_t)W * H, out);
        fclose(out);
    }
    sceIoRemove(BASE_PATH "debug/uishot.req");
}
#endif

// ---- input on the open menu

void CodePadInput(uint32 p, int32 tap)
{
    const int32 was = sPadAt;
    const bool low  = sPadAt >= PAD_KEYS;
    const int32 row = low ? PAD_KEYS / PAD_COLS : sPadAt / PAD_COLS, col = low ? sPadAt - PAD_KEYS : sPadAt % PAD_COLS, cols = low ? 3 : (int32)PAD_COLS;
    if (p & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT))
        sPadAt += (col + (p & SCE_CTRL_LEFT ? cols - 1 : 1)) % cols - col;
    else if (p & (SCE_CTRL_UP | SCE_CTRL_DOWN)) { // the three buttons lie under the eight columns
        const int32 rows = PAD_KEYS / PAD_COLS + 1, to = (row + (p & SCE_CTRL_UP ? rows - 1 : 1)) % rows;
        if (to == rows - 1)
            sPadAt = PAD_KEYS + col * 3 / PAD_COLS;
        else
            sPadAt = to * PAD_COLS + (low ? col * 3 + 1 : col);
    }
    if (sPadAt != was)
        sSound = SFX_BLEEP;

    int32 key = p & SCE_CTRL_CROSS ? sPadAt : p & SCE_CTRL_CIRCLE ? (int32)PAD_BACK : p & SCE_CTRL_SQUARE ? (int32)PAD_DEL : -1;
    if (tap >= HIT_ROW && tap < HIT_ROW + PAD_COUNT)
        key = sPadAt = tap - HIT_ROW;
    const int32 len = (int32)strlen(sTyped);
    if (key == PAD_BACK) {
        sCodePad = false;
        sSound   = SFX_BACK;
    }
    else if (key == PAD_DEL && len) {
        sTyped[len - 1] = 0;
        sSound          = SFX_BACK;
    }
    else if (key == PAD_JOIN && len == NetLink::CODE_LEN) {
        sCodePad = false;
        sSound   = SFX_ACCEPT;
        NetPlay::Join(NetPlay::WAY_INTERNET, sTyped);
    }
    else if (key >= 0 && key < PAD_KEYS && len < NetLink::CODE_LEN) {
        sTyped[len] = NetLink::kCodeChars[key], sTyped[len + 1] = 0;
        sSound = SFX_ACCEPT;
        if (len + 1 == NetLink::CODE_LEN)
            sPadAt = PAD_JOIN;
    }
}

void MenuInput()
{
    ScrollInput();
    const uint32 p  = sPressed;
    const int32 tap = Tapped() ? HitAt(sTouchX, sTouchY) : -1;
    if (p || Tapped())
        sDirty = true;

    if (sCodePad) {
        CodePadInput(p, tap);
        return;
    }

    if (sTab == TAB_ACH && sAchDetail >= 0 && !sPick) {
        if ((p & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS)) || tap == HIT_CLOSE)
            sAchDetail = -1;
        return;
    }

    if (sPick) {
        const int32 count = PickCount();
        bool go           = (p & SCE_CTRL_CROSS) != 0;
        sPickRow          = GridMove(sPickRow, count, PickCols(), p);
        if (tap >= HIT_ROW && tap < HIT_ROW + 100) {
            go       = tap - HIT_ROW == sPickRow;
            sPickRow = tap - HIT_ROW;
        }
        if (p & SCE_CTRL_CIRCLE) {
            if (sPick == 2) {
                sPick    = 1;
                sPickRow = sPickCat;
            }
            else
                sPick = 0;
            sPickScroll = 0;
        }
        else if (go) {
            if (sPick == 1) {
                sPickCat    = sPickRow;
                sPick       = 2;
                sPickRow    = 0;
                sPickScroll = 0;
            }
            else {
                sPending      = PENDING_SCENE;
                sPendingCat   = sPickCat;
                sPendingScene = sPickRow;
                if (p & SCE_CTRL_CROSS)
                    sClosing = SCE_CTRL_CROSS;
                else
                    sClosingTouch = true;
            }
        }
        return;
    }

    if (p & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT | SCE_CTRL_START)) {
        sClosing = p & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT | SCE_CTRL_START);
        return;
    }
    if (p & SCE_CTRL_LTRIGGER)
        NextTab(-1);
    if (p & SCE_CTRL_RTRIGGER)
        NextTab(1);
    if (tap >= HIT_TAB && tap < HIT_TAB + TAB_COUNT) {
        sTab = tap - HIT_TAB;
        return;
    }
    const int32 count = RowCount(sTab);
    if (count) {
        int32 &row = sRow[sTab];
        if (row >= count)
            row = count - 1;
        row = GridMove(row, count, ColsOf(sTab), p);
        if (sTab == TAB_ACH) {
            if (p & SCE_CTRL_CROSS)
                sAchDetail = row;
            if (tap >= HIT_ROW && tap < HIT_ROW + 100)
                row = sAchDetail = tap - HIT_ROW;
        }
        else {
            if (ListTab(sTab) && (p & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT))) {
                CellText t;
                RowText(sTab, row, &t);
                for (int32 k = p & SCE_CTRL_RIGHT ? 1 : t.count - 1; t.count >= 2 && k > 0; --k) ActivateRow(sTab, row);
            }
            if (p & SCE_CTRL_CROSS)
                ActivateRow(sTab, row);
            else if (tap >= HIT_ROW && tap < HIT_ROW + 100) {
                if (tap - HIT_ROW == row) {
                    ActivateRow(sTab, row);
                    if (sClosing) // INTRO VIDEO by touch: once the finger is lifted
                        sClosing = 0, sClosingTouch = true;
                }
                row = tap - HIT_ROW;
            }
        }
    }
    if (!TabShown(sTab))
        sTab = TAB_OPTIONS;
}

} // namespace

// ---------------------------------------------------------------- public

void VitaUi::Init()
{
    InitFonts();
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG); // the right stick scrolls long text (ScrollInput)
    for (Copy &c : sCopy) {
        c.block = Gxm::Alloc(Gxm::POOL_LPDDR, W * H * 4, SCE_GXM_MEMORY_ATTRIB_READ, "mania_ui");
        if (!c.block.cpu)
            return;
        memset(c.block.cpu, 0, W * H * 4);
        sceGxmTextureInitLinear(&c.tex, c.block.cpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, W, H, 0);
        sceGxmTextureSetMinFilter(&c.tex, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(&c.tex, SCE_GXM_TEXTURE_FILTER_POINT);
        c.lo = H, c.hi = 0;
    }
    memset(sCanvas, 0, sizeof(sCanvas));
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    sReady = Gxm::Ready();
    DEV_LOG("vita ui: %s", sReady ? "ready" : "no GPU");
}

void VitaUi::LoadArtAtBoot()
{
    // The HUD's, the ring's and the item boxes' sprite files for the whole game (global scope, as the 3DS), copied
    // through the game config's global palette rows, where the HUD's colours are
    const uint16 hud  = LoadSpriteAnimation("Global/HUD.bin", SCOPE_GLOBAL);
    const uint16 ring = LoadSpriteAnimation("Global/Ring.bin", SCOPE_GLOBAL);
    const uint16 item = LoadSpriteAnimation("Global/ItemBox.bin", SCOPE_GLOBAL);
    const uint16 *pal = globalPalette[0];
    static const int kElements[ART_DIGIT] = { 0, 1, 2, 3, 4, 12, 14 }; // HUD.bin animation 0 (HUD_Draw)
    bool ok = true;
    for (int i = 0; i < ART_DIGIT; ++i) ok &= CopyFrame(i, FindFrame(hud, 0, kElements[i]), pal);
    for (int i = 0; i < 10; ++i) ok &= CopyFrame(ART_DIGIT + i, FindFrame(hud, 1, i), pal);
    for (int i = 0; i < 5; ++i) ok &= CopyFrame(ART_LIFE + i, FindFrame(hud, 2, i), pal);
    for (int i = 0; i < 5; ++i) CopyFrame(ART_STOCK + i, FindFrame(hud, 12, i), pal); // Plus data only
    ok &= CopyFrame(ART_RING, FindFrame(ring, 0, 0), pal);
    for (int i = 0; i < ITEM_TYPES; ++i) CopyFrame(ART_ITEM + i, FindFrame(item, 2, i), pal);
    sArtReady = ok;

    // The save select's emeralds through their own sheet's colours; the big menu sheet goes with the first scene
    static uint16 emPal[256];
    const uint16 ss = LoadSpriteAnimation("UI/SaveSelect.bin", SCOPE_STAGE);
    if (SheetPalette("UI/SaveSelect.bin", emPal)) {
        bool em = true;
        for (int i = 0; i < 8; ++i) em &= CopyFrame(ART_EMERALD + i, FindFrame(ss, 4, i), emPal);
        sEmeraldReady = em;
    }

    // The menus' letters, arrows and PlayStation buttons (OPTIONS > FONT and THEME), each through its sheet's colours
    static uint16 uiPal[256];
    int32 letters[GS_COUNT] = {};
    const uint16 font = LoadSpriteAnimation("UI/SmallFont.bin", SCOPE_STAGE);
    if (SheetPalette("UI/SmallFont.bin", uiPal))
        letters[GS_SMALLFONT] = CopyGlyphs(GS_SMALLFONT, font, 0, uiPal);
    const uint16 elements = LoadSpriteAnimation("UI/UIElements.bin", SCOPE_STAGE);
    if (SheetPalette("UI/UIElements.bin", uiPal)) {
        letters[GS_LETTERS] = CopyGlyphs(GS_LETTERS, elements, 4, uiPal);
        letters[GS_MEDIUM]  = CopyGlyphs(GS_MEDIUM, elements, 3, uiPal);
        letters[GS_SLIM]    = CopyGlyphs(GS_SLIM, elements, 5, uiPal);
        for (int i = 0; i < 4; ++i) CopyFrame(ART_ARROW + i, FindFrame(elements, 2, i), uiPal);
        CopyFrame(ART_HEADBAR, FindFrame(elements, 0, 0), uiPal);
    }
    const uint16 headings = LoadSpriteAnimation("UI/HeadingsEN.bin", SCOPE_STAGE);
    if (SheetPalette("UI/HeadingsEN.bin", uiPal))
        for (int i = 0; i < 2; ++i) CopyFrame(ART_HEADING + i, FindFrame(headings, 5 + i, 0), uiPal);
    const uint16 buttons = LoadSpriteAnimation("UI/Buttons.bin", SCOPE_STAGE);
    if (SheetPalette("UI/Buttons.bin", uiPal))
        for (int i = 0; i < 4; ++i) CopyFrame(ART_PSBTN + i, FindFrame(buttons, 3, i), uiPal);
    // OPTIONS > LOADING: ICON's spinning ball (UIWaitSpinner's animation 0, on UI/UI.gif)
    const uint16 spinner = LoadSpriteAnimation("UI/WaitSpinner.bin", SCOPE_STAGE);
    if (spinner < SPRFILE_COUNT && SheetPalette("UI/WaitSpinner.bin", uiPal)) {
        const SpriteAnimation &sa = spriteAnimationList[spinner];
        int32 n                   = 0;
        for (; n < 8 && CopyFrame(ART_SPINNER + n, FindFrame(spinner, 0, n), uiPal); ++n)
            sSpinDur[n] = sa.frames[sa.animations[0].frameListOffset + n].duration;
        sSpinSpeed = n ? sa.animations[0].animationSpeed : 0;
        sSpinCount = sSpinSpeed > 0 ? n : 0;
    }
    sGameFont = letters[GS_SMALLFONT] > 60;
    if (ManiaTheme())
        WarmManiaBackdrop();
    DEV_LOG("vita ui art: hud %s, emeralds %s, game letters %d/%d/%d/%d, buttons %s, heading %s, spinner %d frames", sArtReady ? "ready" : "NOT READY",
            sEmeraldReady ? "ready" : "NOT READY", (int)letters[0], (int)letters[1], (int)letters[2], (int)letters[3],
            sArt[ART_PSBTN].pix ? "ready" : "NOT READY", sArt[ART_HEADBAR].pix ? "ready" : "NOT READY", (int)sSpinCount);
}

bool VitaUi::HasJapanese() { return OpenJapanese(); }
bool VitaUi::Paused() { return sOpen && !NetPlay::Playing(); }
bool VitaUi::Open() { return sOpen; }
float VitaUi::Fps() { return (float)sFps; }
void VitaUi::OpenOnline() { sWantOnline = true; }
void VitaUi::CloseForMatch()
{
    sWantOnline = false;
    if (sOpen) {
        sPending = PENDING_NONE;
        CloseMenu();
    }
}

bool VitaUi::Frame()
{
    ReadPad();
#if !PORT_IS_RELEASE
    if (sDebugKey) {
        DEV_LOG("ui-keys: %X (menu %d, tab %d, row %d)", sDebugKey, (int)sOpen, sTab, sRow[sTab]);
        sDebugKey = 0;
    }
#endif
    Port::ApplyExtras();
    if (!sReady)
        return false;
#if !PORT_IS_RELEASE
    if (sOpen && !sDirty) // the menu as drawn
        UiShot();
#endif

    // UPDATES: a finished install starts the game again into the new build, two seconds after it is in
    {
        static SceInt64 doneAt;
        UpdateStatus s;
        Updater_GetStatus(&s);
        if (s.state == UPDATE_DONE) {
            if (!doneAt)
                doneAt = NowUs();
            else if (NowUs() - doneAt > 2000000)
                Updater_Restart();
        }
        if (Updater_AutoPrompt() == UPDATE_PROMPT_ASK) {
            snprintf(sUpdateToast, sizeof(sUpdateToast), "%s", s.version);
            sUpdateToastUntil = NowUs() + 6000000;
            Updater_AutoAnswer(false); // said once; the UPDATES tab keeps it
            sDirty = true;
        }
        if (sUpdateToastUntil && NowUs() >= sUpdateToastUntil) {
            sUpdateToastUntil = 0;
            sDirty            = true;
        }
    }
    if (!sOpen) {
        if (sceneInfo.state != ENGINESTATE_LOAD) {
            PollItems();
            PollAchievements();
        }
        if (sToastAch >= 0 && NowUs() >= sToastUntil) {
            sToastAch = -1;
            sDirty    = true;
        }
        const bool open = (sPressed & SCE_CTRL_SELECT) || CornerTapped();
        if (open && sceneInfo.state != ENGINESTATE_LOAD && videoSettings.screenCount != 0) {
            OpenMenu();
            MenuSound(SFX_ACCEPT);
        }
        else if (sWantOnline && sceneInfo.state == ENGINESTATE_REGULAR && videoSettings.screenCount != 0 && !NetPlay::Playing()) {
            OpenMenu();
            sTab = TAB_ONLINE;
        }
        if (sOpen) {
            sWantOnline = false;
            if (NetPlay::Playing())
                sTab = TAB_ONLINE;
        }
        GameTouch(sOpen);
        return Paused();
    }

    // the ONLINE tab's rows changed under the cursor: on to the first one that does something
    if (NetPlay::GetPhase() != sOnlinePhase) {
        sOnlinePhase       = NetPlay::GetPhase();
        sRow[TAB_ONLINE]    = sOnlinePhase == NetPlay::FAILED ? 0 : 1; // (what went wrong is the status's help)
        sScroll[TAB_ONLINE] = 0;
        sDirty              = true;
    }
    const bool hold = Paused();

    if (sClosing || sClosingTouch) { // waiting for the button (or the finger) to be let go
        if (!(sHeld & sClosing) && !sTouchDown)
            CloseMenu();
        return hold;
    }
    const int32 tab = sTab, row = sRow[sTab], pick = sPick, pickRow = sPickRow, detail = sAchDetail;
    sSound = SFX_NONE;
    MenuInput();
    if (sOpen) {
        int32 sound = sSound;
        if (sound == SFX_ACCEPT && (sPressed & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)))
            sound = SFX_BLEEP; // a value changed by left / right
        if ((sClosing || sClosingTouch) && sPending == PENDING_NONE && sound != SFX_ACCEPT)
            sound = SFX_BACK;
        else if (sClosing || sClosingTouch || sPick > pick || (detail < 0 && sAchDetail >= 0))
            sound = SFX_ACCEPT;
        else if (sPick < pick || (detail >= 0 && sAchDetail < 0))
            sound = SFX_BACK;
        else if (!sound && (sTab != tab || sRow[sTab] != row || (sPick && sPickRow != pickRow)))
            sound = SFX_BLEEP;
        MenuSound(sound);
    }
    // the HUD's blinking labels on the GAME tab; the clock and the battery elsewhere
    // THEME MAIN MENU: the pulsing colour (a step every two frames) and the bounces
    // (none of it over a netplay match: a redraw takes time from a game the other console waits for)
    const bool pulse = MenuTheme() && (sPick || sTab != TAB_GAME);
    // the charging battery: a step of its bubbles
    if (NowUs() - sLastRedraw
        > (!hold ? 2000000 : pulse ? 33000 : scePowerIsBatteryCharging() ? BAT_STEP_US : sTab == TAB_GAME && !sPick ? 125000 : sTab == TAB_UPDATES || sTab == TAB_ONLINE ? 250000 : 1000000))
        sDirty = true;
    return hold;
}

void VitaUi::FrameShown(bool drawn, unsigned presentUs)
{
#if !PORT_IS_RELEASE
    // The stages' times add up until the 5-second perf line clears them: a pass's own are what they grew by since the
    // last one (the pass of a clearing is left out)
    static unsigned long long lastUpdate, lastDraw, logicUs, renderUs;
    static int32 logicPasses, renderFrames;
    const unsigned long long update = VitaDev::stageUs[VitaDev::STAGE_UPDATE], draw = VitaDev::stageUs[VitaDev::STAGE_DRAW];
    if (update >= lastUpdate && draw >= lastDraw) {
        logicUs += update - lastUpdate;
        ++logicPasses;
        if (drawn) {
            renderUs += draw - lastDraw + presentUs;
            ++renderFrames;
        }
    }
    lastUpdate = update, lastDraw = draw;
#else
    (void)presentUs;
#endif
    const SceInt64 now = NowUs();
    if (!sFpsSince)
        sFpsSince = now;
    ++sGameFpsPasses;
    if (drawn)
        ++sFpsFrames;
    if (now - sFpsSince >= 1000000) {
        const double perSecond = 1000000.0 / (double)(now - sFpsSince);
        const int32 fps        = (int32)(sFpsFrames * perSecond + 0.5);
        const int32 gameFps    = (int32)(sGameFpsPasses * perSecond + 0.5);
        if ((fps != sFps || (Port::frameSkip && gameFps != sGameFps)) && Port::fps)
            sDirty = true;
#if !PORT_IS_RELEASE
        sLogicMs  = logicPasses ? logicUs / 1000.0f / logicPasses : 0;
        sRenderMs = renderFrames ? renderUs / 1000.0f / renderFrames : 0;
        logicUs = renderUs = 0;
        logicPasses = renderFrames = 0;
        if (Port::fps)
            sDirty = true;
#endif
        sFps       = fps;
        sGameFps   = gameFps;
        sFpsFrames = sGameFpsPasses = 0;
        sFpsSince  = now;
    }
}

void VitaUi::SetPerfLine(const char *line)
{
    snprintf(sPerfLine, sizeof(sPerfLine), "%s", line);
    if (sOpen && sTab == TAB_DEBUG)
        sDirty = true;
}

SceGxmTexture *VitaUi::Overlay(unsigned frame)
{
    if (!sReady)
        return NULL;
    static int32 lastFpsSetting = -1;
    if (lastFpsSetting != Port::fps) {
        lastFpsSetting = Port::fps;
        sDirty         = true;
    }
    const SceInt64 t0 = NowUs();
    if (sDirty)
        Redraw();
    const SceInt64 t1 = NowUs();
    if (sLoad.active)
        sLoad.drawUs += t1 - t0;
    Copy *c = &sCopy[sCur];
    if (c->lo < c->hi) {
        // the other copy, once the GPU is done with it, gets the rows it lacks
        sCur = 1 - sCur;
        c    = &sCopy[sCur];
        Gxm::WaitCompleted(c->lastUse);
        if (c->lo < c->hi)
            memcpy((uint32 *)c->block.cpu + c->lo * W, sCanvas + c->lo * W, (size_t)(c->hi - c->lo) * W * 4);
        c->lo = H, c->hi = 0;
    }
    if (sLoad.active)
        sLoad.copyUs += NowUs() - t1;
    if (!sVisible)
        return NULL;
    c->lastUse = frame;
    return &c->tex;
}

void VitaUi::OverlayRows(int *lo, int *hi) { *lo = sDrawnLo, *hi = sDrawnHi; }

void VitaUi::LoadBegin(const char *title)
{
    memset(&sLoad, 0, sizeof(sLoad));
    sLoad.active = true;
    snprintf(sLoad.title, sizeof(sLoad.title), "%s", title ? title : "");
    snprintf(sLoad.step, sizeof(sLoad.step), "LOADING");
    sLoad.start = NowUs();
    sLoad.io0   = readerStats;
    sBoxReady   = false; // a new title
    sItemsReset = true;
    MaybeShowLoad(true);
}

void VitaUi::LoadPhase(const char *step, float lo, float hi)
{
    NetPlay::KeepAlive(); // a load takes seconds: the other console hears from this one
    if (!sLoad.active)
        return;
    snprintf(sLoad.step, sizeof(sLoad.step), "%s", step);
    Upper(sLoad.step);
    sLoad.detail[0] = 0;
    sLoad.lo = sLoad.frac = lo;
    sLoad.hi              = hi;
    MaybeShowLoad(false);
}

void VitaUi::LoadItem(int i, int n)
{
    NetPlay::KeepAlive();
    if (!sLoad.active || n <= 0)
        return;
    sLoad.frac = sLoad.lo + (sLoad.hi - sLoad.lo) * (float)i / (float)n;
    MaybeShowLoad(false);
}

void VitaUi::LoadDetail(const char *file)
{
    NetPlay::KeepAlive();
    if (!sLoad.active)
        return;
    const char *slash = strrchr(file, '/');
    snprintf(sLoad.detail, sizeof(sLoad.detail), "%s", slash ? slash + 1 : file);
    Upper(sLoad.detail);
    MaybeShowLoad(false);
}

void VitaUi::LoadEnd()
{
    if (!sLoad.active)
        return;
#if !PORT_IS_RELEASE
    // debug/loadhold.txt (dev builds): the loading screen stays this many ms more, redrawn as a load does (Vita3K loads
    // too fast to see it). Its time is left out of the load's own.
    if (FILE *hf = fopen(BASE_PATH "debug/loadhold.txt", "r")) {
        int holdMs = 0;
        if (fscanf(hf, "%d", &holdMs) != 1)
            holdMs = 0;
        fclose(hf);
        const SceInt64 holdStart = NowUs();
        while (holdMs > 0 && NowUs() - holdStart < (SceInt64)holdMs * 1000) {
            MaybeShowLoad(false);
            sceKernelDelayThread(20000);
            UiShot();
        }
        sLoad.start += NowUs() - holdStart;
    }
#endif
    const float ms         = (NowUs() - sLoad.start) / 1000.0f;
    const ReaderStats &a   = sLoad.io0, &b = readerStats;
    memmove(sLoadTimes + 1, sLoadTimes, sizeof(sLoadTimes) - sizeof(sLoadTimes[0]));
    LoadTime &l = sLoadTimes[0];
    snprintf(l.name, sizeof(l.name), "%s", sLoad.title);
    l.ms        = ms;
    l.readMs    = (b.readUs - a.readUs) / 1000.0f;
    l.decryptMs = (b.decryptUs - a.decryptUs) / 1000.0f;
    l.files     = (int32)(b.wholeFiles - a.wholeFiles);
    l.streamed  = (int32)(b.streamed - a.streamed);
    l.whole     = VitaDev::wholeFiles;
    DEV_LOG("load: %s %.0f ms (%s: %d files whole, %lu KB, read %.0f ms, decrypt %.0f ms; %d by FILE)", sLoad.title, ms, l.whole ? "whole" : "bytes",
            (int)l.files, b.wholeKB - a.wholeKB, l.readMs, l.decryptMs, (int)l.streamed);
    DEV_LOG("load inside: gif %lu (%lu KB) %.0f ms, decoding %.0f ms (fast %lu, engine %lu, differing %lu); anims %lu %.0f ms; sfx %lu %.0f ms; "
            "inflate %.0f ms; box %d %.0f ms (draw %.0f, copy %.0f); sfx open %.0f ms, rest %.0f ms; defrags %lu %.0f ms",
            b.gifs - a.gifs, b.gifKB - a.gifKB, (b.gifTicks - a.gifTicks) / 1000.0, (b.gifDecodeTicks - a.gifDecodeTicks) / 1000.0, b.gifFast - a.gifFast,
            b.gifSlow - a.gifSlow, b.gifMismatch - a.gifMismatch, b.anims - a.anims, (b.animTicks - a.animTicks) / 1000.0, b.sfxs - a.sfxs,
            (b.sfxTicks - a.sfxTicks) / 1000.0, (b.inflateTicks - a.inflateTicks) / 1000.0, (int)sLoad.boxes, sLoad.boxUs / 1000.0, sLoad.drawUs / 1000.0,
            sLoad.copyUs / 1000.0, (b.sfxOpenTicks - a.sfxOpenTicks) / 1000.0, (b.sfxConvTicks - a.sfxConvTicks) / 1000.0, b.defrags - a.defrags,
            (b.defragTicks - a.defragTicks) / 1000.0);
    if (sLoadTimeCount < 8)
        ++sLoadTimeCount;
    sLoad.active = false;
    sDirty       = true;
}

int VitaUi::Ask(const char *title, const char *const *lines, int lineCount, const char *yes, const char *no)
{
    if (!sReady)
        return -1;
    sAsking       = true;
    sAskTitle     = title;
    sAskLines     = lines;
    sAskLineCount = lineCount;
    sAskYes       = yes;
    sAskNo        = no;
    sAskChoice    = -1;
    sDirty        = true;
    ReadPad(); // what is held now does not count
    int answer     = -1;
    uint32 waitFor = 0;
    bool waitTouch = false;
    while (true) {
        ReadPad();
        const int32 tap = Tapped() ? HitAt(sTouchX, sTouchY) : -1;
        if (waitFor || waitTouch) {
            if (!(sHeld & waitFor) && !sTouchDown)
                break;
        }
        else if ((sPressed & SCE_CTRL_CROSS) || tap == HIT_YES) {
            answer = 1, waitFor = sPressed & SCE_CTRL_CROSS, waitTouch = tap == HIT_YES;
            sAskChoice = 1, sDirty = true;
        }
        else if (no && ((sPressed & SCE_CTRL_CIRCLE) || tap == HIT_NO)) {
            answer = 0, waitFor = sPressed & SCE_CTRL_CIRCLE, waitTouch = tap == HIT_NO;
            sAskChoice = 0, sDirty = true;
        }
        VitaPresentHold(1.0f);
        sceDisplayWaitVblankStart();
    }
    sAsking = false;
    sDirty  = true;
    DEV_LOG("ask \"%s\": %d", title, answer);
    return answer;
}

#endif
