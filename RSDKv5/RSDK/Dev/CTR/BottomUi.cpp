#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/CTR/BottomUi.hpp"
#include "RSDK/Dev/CTR/VideoFiles.hpp"

#if RETRO_PLATFORM == RETRO_3DS

#include <3ds.h>
#include <citro2d.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <sys/iosupport.h>

#include "RSDK/Graphics/CTR/C3DPresent.hpp"
#include "RSDK/Graphics/CTR/GpuRender.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/UiFont.hpp"
#include "RSDK/Dev/CTR/PortVersion.h"
#include "RSDK/Dev/CTR/Updater.hpp"
#include "RSDK/Dev/CTR/PortText.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include <time.h>
#include <math.h>

using namespace RSDK;
using Port::Tr;

enum { W = 320, H = 240 };

static bool sReady;
static C3D_RenderTarget *sTarget;
static C2D_TextBuf sTextBuf;
static bool sDirty = true;
// The lists THEME MANIA MENU and PAUSE draw as the game's (OPTIONS, EXTRAS); MAIN MENU's diagonal also ACHIEVEMENTS and
// EXTRAS > STAGES
enum { MSRC_OPTIONS, MSRC_EXTRAS, MSRC_ACH, MSRC_PICK, MSRC_COUNT };
static void DrawDiagScreen(int src, float clipTop);
static int DiagInput(int src, u32 held, u32 down, const touchPosition &t, float clipTop);
static void DiagReset(int sel = 0);

static inline u32 Rgb(int r, int g, int b) { return C2D_Color32(r, g, b, 255); }

// Draws `s` at x and returns the x after it (for a line in several colours).
static float ShearDx(float x, float cy);
static float TextRun(const char *s, float x, float y, float scale, u32 color)
{
    x += ShearDx(x, y + 13 * scale);
    C2D_Text t;
    C2D_TextParse(&t, sTextBuf, s);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, 0.5f, scale, scale, color);
    float w = 0, h = 0;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return x + w;
}

// `wrapW`: the line width for C2D_WordWrap (without it citro2d wraps after every word).
static void Text(const char *s, float x, float y, float scale, u32 color, u32 flags = 0, float z = 0.5f, float wrapW = 0)
{
    x += ShearDx(x, y + 13 * scale); // in a slanted box (MANIA MENU): along its slant
    C2D_Text t;
    C2D_TextParse(&t, sTextBuf, s);
    C2D_TextOptimize(&t);
    if (flags & C2D_WordWrap)
        C2D_DrawText(&t, C2D_WithColor | flags, x, y, z, scale, scale, color, wrapW);
    else
        C2D_DrawText(&t, C2D_WithColor | flags, x, y, z, scale, scale, color);
}

// Bottom-screen looks (kThemes; OPTIONS > THEME and ACCENT pick one: LookOf). The CLASSIC theme is the port's own cells,
// filled panels with a cut corner (`cut`), in one of six accents: MANIA (the default) mixes the four colours of the game's
// menus, a different one for each tab and cell in turn (`multi`, kMania), over the navy of the menus with their diagonal
// stripes; the others are one colour each: Sonic's blue, Knuckles' red, Super Sonic's gold, Green Hill's green, and the
// grey of the first look. OPTIONS, PAUSE and MAIN MENU are the game's own menus (`slant`), as the Vita's themes.
struct Theme {
    const char *name;
    bool multi, cut; // cut: filled panels with the top-right corner cut (Panel)
    u32 bg, barLine, tabOnEdge, tabOnFill, tabOffEdge, tabOffFill, tabIcon;
    u32 cellEdge, cellFill, cellLine, pressEdge, pressFill, boxEdge, boxFill, noteEdge, noteFill, popEdge, popFill;
    u32 text, label, dim, footer, accent, clock, battery, loadBg;
    u8 slant; // the game's own menu buttons: Panel draws UIButton's slanted box (SlantPanel); 1 MANIA MENU, 2 PAUSE, 3 MAIN MENU
};
static inline u32 Hex(u32 rgb) { return C2D_Color32(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF, 255); }
#define THEME(n, mu, cu, a, b, c, d, e, f, g, h, i, j, k, l, m, o, p, q, r, s, t, u, v, w, x, y, z, aa)                                          \
    { n, mu, cu, Hex(a), Hex(b), Hex(c), Hex(d), Hex(e), Hex(f), Hex(g), Hex(h), Hex(i), Hex(j), Hex(k), Hex(l), Hex(m),                              \
      Hex(o), Hex(p), Hex(q), Hex(r), Hex(s), Hex(t), Hex(u), Hex(v), Hex(w), Hex(x), Hex(y), Hex(z), Hex(aa) }
#define THEME_SLANT(n, mu, cu, a, b, c, d, e, f, g, h, i, j, k, l, m, o, p, q, r, s, t, u, v, w, x, y, z, aa)                                    \
    { n, mu, cu, Hex(a), Hex(b), Hex(c), Hex(d), Hex(e), Hex(f), Hex(g), Hex(h), Hex(i), Hex(j), Hex(k), Hex(l), Hex(m),                              \
      Hex(o), Hex(p), Hex(q), Hex(r), Hex(s), Hex(t), Hex(u), Hex(v), Hex(w), Hex(x), Hex(y), Hex(z), Hex(aa), 1 }
#define THEME_MENU(n, mu, cu, a, b, c, d, e, f, g, h, i, j, k, l, m, o, p, q, r, s, t, u, v, w, x, y, z, aa)                                     \
    { n, mu, cu, Hex(a), Hex(b), Hex(c), Hex(d), Hex(e), Hex(f), Hex(g), Hex(h), Hex(i), Hex(j), Hex(k), Hex(l), Hex(m),                              \
      Hex(o), Hex(p), Hex(q), Hex(r), Hex(s), Hex(t), Hex(u), Hex(v), Hex(w), Hex(x), Hex(y), Hex(z), Hex(aa), 3 }
#define THEME_PAUSE(n, mu, cu, a, b, c, d, e, f, g, h, i, j, k, l, m, o, p, q, r, s, t, u, v, w, x, y, z, aa)                                    \
    { n, mu, cu, Hex(a), Hex(b), Hex(c), Hex(d), Hex(e), Hex(f), Hex(g), Hex(h), Hex(i), Hex(j), Hex(k), Hex(l), Hex(m),                              \
      Hex(o), Hex(p), Hex(q), Hex(r), Hex(s), Hex(t), Hex(u), Hex(v), Hex(w), Hex(x), Hex(y), Hex(z), Hex(aa), 2 }
static const Theme kThemes[] = {
    //     name          multi  cut    bg        barLine   tabOnE    tabOnF    tabOffE   tabOffF   tabIcon   cellE     cellF     cellLine  pressE
    //                    pressF    boxE      boxF      noteE     noteF     popE      popF      text      label     dim       footer
    //                    accent    clock     battery   loadBg
    THEME("MANIA",       true, true, 0x0A1438, 0x2A6CF0, 0x2A6CF0, 0x1A3C8C, 0x2A3C78, 0x101C48, 0xB4C0E6, 0x2A6CF0, 0x12245C, 0x7AA8FF, 0xFFFFFF,
                                0x3C78F0, 0xF8C820, 0x0E1A48, 0x2A6CF0, 0x070E28, 0xF8C820, 0x12245C, 0xFFFFFF, 0xE6ECFF, 0xC8D2F0, 0x8CA0D8,
                                0xFFE45C, 0xE0E8FF, 0x9AAAD8, 0x0A1438),
    THEME("GREY",        false, true, 0x0E1218, 0x2C3440, 0x2D96F0, 0x124682, 0x32384B, 0x1A1E2A, 0x8C96AF, 0x325082, 0x182032, 0x5A82B4, 0xD2EBFF,
                         0x5A96DC, 0x3A4268, 0x181C30, 0x284678, 0x0A0E18, 0x5A78AA, 0x18202E, 0xE6E8F0, 0xAAB2C8, 0x8C94AA, 0x5A7391,
                         0xFFD700, 0xD2DCEB, 0x96A0B4, 0x0E101C),
    THEME("SONIC",       false, true, 0x0A1440, 0x2850B4, 0x3CA0FF, 0x1450B4, 0x28407C, 0x101E4C, 0x8CA0D2, 0x2E64D2, 0x10225C, 0x6EAAFF, 0xD2EBFF,
                         0x468CF0, 0x2C50A8, 0x0E1C50, 0x2C50A8, 0x08102E, 0x6EAAFF, 0x10225C, 0xEBF0FF, 0xB4C3EB, 0x96AAD7, 0x6482C8,
                         0xFFD700, 0xD2DCF5, 0x96AAD7, 0x0A1440),
    THEME("KNUCKLES",    false, true, 0x2C080C, 0x8C1E28, 0xF04646, 0xA0141E, 0x6E282D, 0x3C0E14, 0xD29696, 0xBE2D37, 0x4A0E16, 0xF06E6E, 0xFFDCDC,
                         0xDC3C46, 0x962832, 0x3C0C12, 0x962832, 0x1E0608, 0xF06E6E, 0x4A0E16, 0xFAEBEB, 0xE6BEBE, 0xCD9696, 0xBE6E6E,
                         0xFFD700, 0xF5DCDC, 0xCD9696, 0x2C080C),
    THEME("SUPER SONIC", false, true, 0x2A2004, 0xA08014, 0xFFDC3C, 0xB4880A, 0x786020, 0x3E2E08, 0xDCC88C, 0xDCAF1E, 0x4A3808, 0xFFE16E, 0xFFFAD2,
                         0xEBBE28, 0xAA8214, 0x3C2C06, 0xAA8214, 0x1C1402, 0xFFE16E, 0x4A3808, 0xFFFAE6, 0xF0E1B4, 0xD7C38C, 0xC8AA5A,
                         0xFFFFFF, 0xFFF5D2, 0xD7C38C, 0x2A2004),
    THEME("GREEN HILL",  false, true, 0x082A10, 0x1E8C32, 0x5ADC64, 0x1E8C32, 0x2D6437, 0x0E3216, 0x96C8A0, 0x3CAA46, 0x103C1A, 0x82E68C, 0xDCFFDC,
                         0x46BE50, 0x328C3C, 0x0C3214, 0x328C3C, 0x06180A, 0x82E68C, 0x103C1A, 0xEBFAEB, 0xBEE6C3, 0x96C89B, 0x6EAA78,
                         0xFFD700, 0xDCF5DC, 0x96C89B, 0x082A10),
    // As the Vita's THEME MANIA: the game's OPTIONS menu (UIBackground's blue and rings, UIButton's slanted boxes: the
    // colour behind, a black body in front; the pressed one in the pink of UIWidgets->buttonColors)
    THEME_SLANT("OPTIONS", true, true, 0x183090, 0x2A6CF0, 0xFFFFFF, 0x000000, 0x2A3C78, 0x000000, 0xB4C0E6, 0x2A6CF0, 0x000000, 0x7AA8FF, 0xD07CA0,
                                0x000000, 0x2A6CF0, 0x000000, 0xF0F0F0, 0x000000, 0xF8C820, 0x000000, 0xFFFFFF, 0xE6ECFF, 0xB4C0E6, 0xB4C0E6,
                                0xF8C820, 0xFFFFFF, 0xC8D2F0, 0x183090),
    // As the Vita's THEME PAUSE: the game's pause menu (black, PauseMenu's red band with the name, a staircase of rows
    // down the right, the yellow corner)
    THEME_PAUSE("PAUSE", false, true, 0x2A2632, 0xE82858, 0xE82858, 0xB81E48, 0x5A1828, 0x000000, 0xC8B4BE, 0xE82858, 0x000000, 0xFF7896, 0xF0C818,
                                0x000000, 0xE82858, 0x000000, 0xF0F0F0, 0x000000, 0xF0C818, 0x000000, 0xFFFFFF, 0xE6E6F0, 0xC8C8D2, 0xB4B4BE,
                                0xFFE45C, 0xFFFFFF, 0xC8C8D2, 0x000000),
    // As the Vita's THEME MAIN MENU: THEME MANIA MENU's layout in the game's main menu colours (UIBackground's yellow
    // and rings), its lists down a diagonal, the chosen row always at one place
    THEME_MENU("MAIN MENU", true, true, 0xF0C800, 0x000000, 0xFFFFFF, 0x000000, 0x000000, 0x000000, 0x8C96C8, 0x2A6CF0, 0x000000, 0x7AA8FF, 0xD07CA0,
                                0x000000, 0x2A6CF0, 0x000000, 0xF0F0F0, 0x000000, 0xF8C820, 0x000000, 0xFFFFFF, 0xE6ECFF, 0xB4C0E6, 0x3A2A00,
                                0xF8C820, 0xFFFFFF, 0xC8D2F0, 0xF0C800),
};
#undef THEME_PAUSE
#undef THEME_MENU
#undef THEME_SLANT
#undef THEME
// What OPTIONS offers: THEME, the look (CLASSIC: the port's own cells, in the ACCENT's colours; the other three as the
// game's menus, without an accent), and ACCENT; each pair is one of kThemes
enum { UI_THEME_COUNT = 4, ACCENT_COUNT = 6, LOOK_OPTIONS = 6 };
static const char *const kThemeName[UI_THEME_COUNT] = { "CLASSIC", "OPTIONS", "PAUSE", "MAIN MENU" };
static const unsigned char kAccentLook[ACCENT_COUNT] = { 0, 2, 3, 4, 5, 1 }; // MANIA, SONIC, KNUCKLES, SUPER SONIC, GREEN HILL, GREY
static const Theme &LookOf(int theme, int accent)
{
    if (theme > 0 && theme < UI_THEME_COUNT)
        return kThemes[LOOK_OPTIONS + theme - 1];
    return kThemes[kAccentLook[accent >= 0 && accent < ACCENT_COUNT ? accent : 0]];
}
// While a dialog is drawn (sOnDialog) the slanted themes' colours for its light blue (DialogPanel): dark text where
// they had pale, white for the accent
static bool sOnDialog;
struct DialogScope {
    DialogScope() { sOnDialog = true; }
    ~DialogScope() { sOnDialog = false; }
};
static const Theme &T()
{
    const Theme &t = LookOf(Port::theme, Port::accent);
    if (!sOnDialog || !t.slant)
        return t;
    static Theme d;
    static const Theme *from;
    if (from != &t) {
        d        = t;
        d.text   = Hex(0xFFFFFF);
        d.label  = Hex(0x0E2A60);
        d.dim    = Hex(0x0E2A60);
        d.footer = Hex(0x0E2A60);
        d.accent = Hex(0xFFFFFF);
        from     = &t;
    }
    return d;
}

// MANIA's four colours, in the order tabs and cells take them: blue, red, yellow, green.
static const u32 kMania[4] = { 0x2A6CF0, 0xE8333C, 0xF8C820, 0x34B24A };
static u32 Mix(u32 a, u32 b, float t) // 0xRRGGBB, t of the way from a to b
{
    u32 out = 0;
    for (int sh = 0; sh <= 16; sh += 8)
        out |= (u32)(((a >> sh) & 0xFF) * (1 - t) + ((b >> sh) & 0xFF) * t) << sh;
    return out;
}
// Cell `i`'s colours: its own under MANIA, the theme's otherwise.
static u32 CellEdge(int i) { return T().multi ? Hex(kMania[i & 3]) : T().cellEdge; }
static u32 CellFill(int i) { return T().multi ? Hex(Mix(kMania[i & 3], 0x0A1438, 0.8f)) : T().cellFill; }
static u32 CellLine(int i) { return T().multi ? Hex(Mix(kMania[i & 3], 0xFFFFFF, 0.4f)) : T().cellLine; }

// A C2D colour t of the way to another
static u32 MixC(u32 a, u32 b, float t)
{
    u32 out = 0xFF000000;
    for (int sh = 0; sh <= 16; sh += 8)
        out |= (u32)(((a >> sh) & 0xFF) * (1 - t) + ((b >> sh) & 0xFF) * t) << sh;
    return out;
}

// The shape of a cut panel: a rectangle without its top-right corner (c pixels along each side), where the title of a
// box seldom reaches.
static void CutShape(float x, float y, float w, float h, float c, u32 col, float z)
{
    C2D_DrawRectSolid(x, y, z, w - c, h, col);
    C2D_DrawRectSolid(x + w - c, y + c, z, c, h - c, col);
    C2D_DrawTriangle(x + w - c, y, col, x + w - c, y + c, col, x + w, y + c, col, z);
}

// Every box of the screen: framed (an edge, the fill `inset` pixels in), or under a cut theme filled with a colour
// between its edge and fill colours, its top-right corner cut and a shadow under it, after the game's notices.
static bool sNoShadow; // a box redrawn over itself (DrawInTopFrame): its shadow is there already, and a second one darkens

// ---- MANIA MENU: UIButton's slanted boxes. A box laid out in the rectangle (x, y, w, h) leans `lean` pixels: its top
// edge from x + lean / 2 to x + w + lean / 2, its bottom one from x - lean / 2 to x + w - lean / 2, so its middle row is
// the rectangle and what is laid out in it fits once it is sheared with the box (ShearDx: Text does it).
static float SlantLean(float h) { return h; } // 45 degrees, as the Vita's (LeanOf)
// Every box at 45 degrees, half its lean past its rectangle at each side: where that is past the screen's edge the box
// runs on out of it (its contents stay in the rectangle, moved along the slant: ShearDx). The dialogs have their own
// shape (DialogShape).
enum { TALL_H = 40 };
static void SlantGeom(float x, float w, float h, float *sx, float *sw, float *lean) { *lean = SlantLean(h), *sx = x, *sw = w; }

static void SlantShape(float x, float y, float w, float h, float lean, u32 col, float z)
{
    const float l = lean / 2;
    C2D_DrawTriangle(x + l, y, col, x + w + l, y, col, x - l, y + h, col, z);
    C2D_DrawTriangle(x + w + l, y, col, x + w - l, y + h, col, x - l, y + h, col, z);
}

// The row y's span of the slanted box (x, y0, w, h)
static void SlantSpan(float x, float y0, float w, float h, float yy, float *x0, float *x1)
{
    float sx, sw, lean;
    SlantGeom(x, w, h, &sx, &sw, &lean);
    const float d = lean * (0.5f - (yy - y0) / h);
    *x0 = sx + d, *x1 = sx + sw + d;
}

// The last slanted box drawn: text inside it moves with its slant
static struct {
    bool on;
    float x, y, w, h, lean;
} sShear;

static float ShearDx(float x, float cy)
{
    if (!sShear.on || cy < sShear.y || cy > sShear.y + sShear.h || x < sShear.x - sShear.lean || x > sShear.x + sShear.w + sShear.lean)
        return 0;
    return sShear.lean * (0.5f - (cy - sShear.y) / sShear.h);
}

// The colour behind, a little up and to the left, the black body in front (UIButton_Draw)
static void SlantPanel(float x, float y, float z, float w, float h, u32 edge, u32 body)
{
    float sx, sw, lean;
    SlantGeom(x, w, h, &sx, &sw, &lean);
    const float o = h > TALL_H ? 4 : 3, lb = lean * (h - o) / h;
    if (!sNoShadow)
        SlantShape(sx + 3, y + 3, sw, h, lean, C2D_Color32(0, 0, 0, 90), z - 0.005f);
    SlantShape(sx, y, sw - o, h - o, lb, edge, z);
    SlantShape(sx + o, y + o, sw - o, h - o, lb, body, z + 0.005f);
    sShear = { true, sx, y, sw, h, lean };
}

// The game's dialogs (UIDialog, the boot's questions): a light blue band across the screen, its top-left and bottom-right
// corners cut at 45 degrees from far in, so its slanted sides run down most of its height before they leave the screen
static float sDialogCutMax = 110; // the release notes' view lowers it: a wide box of text
static float DialogCut(float h) { return h - 24 < sDialogCutMax ? (h - 24 > 20 ? h - 24 : 20) : sDialogCutMax; }
static void DialogShape(float y, float h, u32 col, float z)
{
    const float c = DialogCut(h);
    // a convex hexagon, a fan from its top-left corner
    const float px[6] = { c, W, W, W - c, 0, 0 }, py[6] = { y, y, y + h - c, y + h, y + h, y + c };
    for (int i = 1; i < 5; ++i) C2D_DrawTriangle(px[0], py[0], col, px[i], py[i], col, px[i + 1], py[i + 1], col, z);
}

// A scroll bar's thumb while it is held: the slanted themes' pressFill is the black of their boxes (it vanished)
static u32 ThumbHeld() { return T().slant ? T().pressEdge : T().pressFill; }

static void Panel(float x, float y, float z, float w, float h, u32 edge, u32 fill, int inset)
{
    if (T().slant && inset == 2) { // a dialog
        (void)x, (void)w, (void)edge, (void)fill;
        if (!sNoShadow)
            DialogShape(y + 4, h, C2D_Color32(0, 0, 0, 90), z - 0.005f);
        DialogShape(y, h, Hex(0x31A1F6), z);
        sShear.on = false;
        return;
    }
    if (T().slant) {
        (void)fill, (void)inset;
        SlantPanel(x, y, z, w, h, edge, Rgb(0, 0, 0));
        return;
    }
    if (!T().cut) {
        C2D_DrawRectSolid(x, y, z, w, h, edge);
        C2D_DrawRectSolid(x + inset, y + inset, z + 0.01f, w - 2 * inset, h - 2 * inset, fill);
        return;
    }
    const float c = h * 0.4f < 10 ? h * 0.4f : 10;
    const u32 solid = MixC(edge, fill, inset > 1 ? 0.75f : 0.45f); // the big boxes (inset 2: prompts, details) darker, for text
    if (!sNoShadow)
        CutShape(x + 2, y + 2, w, h, c, C2D_Color32(0, 0, 0, 110), z - 0.005f);
    CutShape(x, y, w, h, c, solid, z);
    C2D_DrawRectSolid(x, y, z + 0.005f, w - c, 1, MixC(solid, 0xFFFFFFFF, 0.45f)); // a light top edge
}

// MANIA's background: the diagonal stripes of the game's menus, a shade lighter than the navy.
// A ring (inner radius 0: a disc) in triangles (C2D_DrawCircleSolid drew nothing here)
static void Ring(float cx, float cy, float ro, float ri, u32 col)
{
    enum { N = 32 };
    for (int i = 0; i < N; ++i) {
        const float a0 = i * 6.2831853f / N, a1 = (i + 1) * 6.2831853f / N;
        const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
        C2D_DrawTriangle(cx + ro * c0, cy + ro * s0, col, cx + ro * c1, cy + ro * s1, col, cx + ri * c0, cy + ri * s0, col, 0.05f);
        if (ri > 0)
            C2D_DrawTriangle(cx + ro * c1, cy + ro * s1, col, cx + ri * c1, cy + ri * s1, col, cx + ri * c0, cy + ri * s0, col, 0.05f);
    }
}

static void DrawBackdrop(float top, float width = 320)
{
    if (T().slant == 2) { // PAUSE: PauseMenu's yellow corner
        const u32 y = Hex(0xF0C818);
        C2D_DrawTriangle(W, H - 80, y, W, H, y, W - 104, H, y, 0.05f);
        return;
    }
    if (T().slant) { // UIBackground: two rings and the discs on them (the Vita's, at the 3DS's scale); MAIN MENU's yellow
        (void)width;
        const bool menu = T().slant == 3;
        const u32 r1 = Hex(menu ? 0xF08C18 : 0x2444B0), r2 = Hex(menu ? 0x80A0B0 : 0x203CA4);
        const float cx = 160, cy = 120 + top / 2;
        Ring(cx, cy, 102, 95, r1);
        Ring(cx, cy, 130, 123, r2);
        Ring(cx + 70, cy - 70, 28, 0, r1);
        Ring(cx - 70, cy + 70, 14, 0, r1);
        Ring(cx - 123, cy - 26, 28, 0, r2);
        return;
    }
    if (!T().multi) // the MANIA themes
        return;
    const u32 c = Hex(Mix(0x0A1438, 0x2A6CF0, 0.14f));
    const float h = 240 - top;
    for (float k = -h; k < width; k += 44)
    { // one band at 45 degrees, two triangles
        C2D_DrawTriangle(k, 240, c, k + 20, 240, c, k + h, top, c, 0.05f);
        C2D_DrawTriangle(k + 20, 240, c, k + h + 20, top, c, k + h, top, c, 0.05f);
    }
}

// Text that ends with "..." where it would run past `maxW` pixels: measured once, cut to the share of it that fits (on a
// UTF-8 character boundary), measured again until it fits.
static void TextFit(const char *s, float x, float y, float scale, u32 color, float maxW, float z)
{
    x += ShearDx(x, y + 13 * scale);
    C2D_Text t;
    C2D_TextParse(&t, sTextBuf, s);
    float w = 0, h = 0;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    if (w <= maxW) {
        C2D_TextOptimize(&t);
        C2D_DrawText(&t, C2D_WithColor, x, y, z, scale, scale, color);
        return;
    }
    char cut[192];
    size_t len = strlen(s) < sizeof(cut) - 4 ? strlen(s) : sizeof(cut) - 4;
    for (int tries = 0; tries < 4 && len > 0; ++tries) {
        len = (size_t)(len * (maxW / w)) - 1; // its share, a little less for the dots
        if ((int)len < 1)
            len = 1;
        while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) // not inside a multi-byte character
            --len;
        memcpy(cut, s, len);
        strcpy(cut + len, "...");
        C2D_TextParse(&t, sTextBuf, cut);
        C2D_TextGetDimensions(&t, scale, scale, &w, &h);
        if (w <= maxW)
            break;
    }
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor, x, y, z, scale, scale, color);
}

static u64 sLastDraw;
static int sPressed = -1;

// The press ripple: a white disc that grows from where the touch landed until it covers the element (~220 ms), kept
// to the element's shape (a cut theme's corner too), fading out once released (~180 ms). It stands for the pressed
// colours on the elements that have it (PressedLook).
static struct {
    bool on;
    int hit;
    float x, y, w, h; // the element
    float tx, ty;     // the touch
    u64 start, released;
} sRipple;

static bool PressedLook(int hit) { return sPressed == hit && !(sRipple.on && sRipple.hit == hit); }

// Saves the options the bottom screen changed (and the dev tools' switches with them).
static void SaveAll()
{
#if MANIA_DEV_TOOLS
    DevTools::SaveSettings();
#else
    Port::Save();
#endif
}

#if MANIA_DEV_TOOLS

// ---------------------------------------------------------------- dev tools: the DEBUG tab's buttons


struct Button {
    const char *label;
    void (*tap)();
    void (*value)(char *out, unsigned cap, bool *on);
};

static void ValFrameSkip(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", Port::frameSkip ? "ON" : "OFF"); *on = Port::frameSkip; }
static void TapFrameSkip() { Port::frameSkip = !Port::frameSkip; }
static void ValMaxSkip(char *o, unsigned c, bool *on) { snprintf(o, c, "%d", DevTools::swMaxSkip); *on = true; }
static void TapMaxSkip() { DevTools::swMaxSkip = DevTools::swMaxSkip % 4 + 1; }
static void ValDraw(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", DevTools::swDraw ? "ON" : "OFF"); *on = DevTools::swDraw; }
static void TapDraw() { DevTools::swDraw = !DevTools::swDraw; }
static void ValFlip(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", DevTools::swFlipCopy ? "ON" : "OFF"); *on = DevTools::swFlipCopy; }
static void TapFlip() { DevTools::swFlipCopy = !DevTools::swFlipCopy; }
static void ValRenderer(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", DevTools::GpuMode() ? "GPU" : "CPU"); *on = DevTools::GpuMode(); }
static void TapRenderer() { DevTools::SetGpuMode(!DevTools::GpuMode()); }
static unsigned sMarks;
static void ValMark(char *o, unsigned c, bool *on) { snprintf(o, c, "%u", sMarks); *on = false; }
static void TapMark()
{
    ++sMarks;
    DevTools::Mark();
}

static void ValGpu3D(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", DevTools::swGpu3D ? "GPU" : "FACES"); *on = DevTools::swGpu3D; }
static void TapGpu3D() { DevTools::swGpu3D = !DevTools::swGpu3D; }
static void ValForce3D(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", DevTools::swForce3D ? "2 EYES" : "OFF"); *on = DevTools::swForce3D; }
static void TapForce3D()
{
    DevTools::swForce3D = !DevTools::swForce3D;
    DevTools::SaveSettings();
}
static void ValDepthTint(char *o, unsigned c, bool *on) { snprintf(o, c, "%s", GpuRender::depthTint ? "ON" : "OFF"); *on = GpuRender::depthTint; }
static void TapDepthTint() { GpuRender::depthTint = !GpuRender::depthTint; }
static void ValCapture(char *o, unsigned c, bool *on)
{
    const int n = DevTools::CaptureNumber();
    if (DevTools::freeze && n >= 0)
        snprintf(o, c, "GO %03d", n); // as long as FTP's FAILED: "#029 GO ON" ran out of the cell
    else
        snprintf(o, c, "%s", "TAKE");
    *on = DevTools::freeze;
}
static void TapCapture() { DevTools::TapCapture(); }
static void ValFtp(char *o, unsigned c, bool *on)
{
    snprintf(o, c, "%s", DevTools::FtpRunning() ? "ON" : DevTools::swFtp ? "FAILED" : "OFF");
    *on = DevTools::FtpRunning();
}
// OFF -> ON; ON -> OFF; a failed start (FAILED) -> tries again
static void TapFtp() { DevTools::SetFtp(!DevTools::FtpRunning()); }

// IMMORTAL, AIR JUMP and STAGES were here: they are the EXTRAS tab's now, in every build (OPTIONS > EXTRAS).
static const Button kButtons[] = {
    { "RENDERER", TapRenderer, ValRenderer }, { "FRAME SKIP", TapFrameSkip, ValFrameSkip }, { "MAX SKIP", TapMaxSkip, ValMaxSkip },
    { "LOG MARK", TapMark, ValMark },         { "DRAW LISTS", TapDraw, ValDraw },            { "FLIP COPY", TapFlip, ValFlip },
    { "3D SCENES", TapGpu3D, ValGpu3D },      { "FORCE 3D", TapForce3D, ValForce3D },    { "DEPTH TINT", TapDepthTint, ValDepthTint },
    { "CAPTURE", TapCapture, ValCapture },    { "FTP", TapFtp, ValFtp },
};

#endif // MANIA_DEV_TOOLS

static int sPick; // EXTRAS > STAGES: 0 closed, 1 the scene list's categories, 2 the scenes of one (sPickCat)

// Tabs, in the bar at the top (icons as in the owner's other ports). Values are saved: append only. kTabs is the
// order they show in: EXTRAS only with OPTIONS > EXTRAS on, DEBUG only with the dev tools.
enum Tab { TAB_GAME, TAB_OPTIONS, TAB_DEBUG, TAB_UPDATES, TAB_ACH, TAB_EXTRAS, TAB_ONLINE };
static const int kTabs[] = { TAB_GAME, TAB_ONLINE, TAB_ACH, TAB_OPTIONS, TAB_UPDATES, TAB_EXTRAS, TAB_DEBUG };
enum { TAB_MAX = sizeof(kTabs) / sizeof(kTabs[0]) };

static bool TabShown(int tab)
{
    if (tab == TAB_EXTRAS)
        return Port::extras;
    if (tab == TAB_DEBUG)
        return MANIA_DEV_TOOLS != 0;
    return true;
}

// The tabs shown now, in their order; returns how many.
static int ShownTabs(int out[TAB_MAX])
{
    int n = 0;
    for (int i = 0; i < TAB_MAX; ++i)
        if (TabShown(kTabs[i]))
            n++, out ? (void)(out[n - 1] = kTabs[i]) : (void)0;
    return n;
}

enum {
    HEADER_H  = 26,
    TAB_W     = 30,
    TAB_H     = 21,
    TAB_PITCH = 34,
};

#if MANIA_DEV_TOOLS

// DEBUG layout: the tab bar, the information fixed under it (sInfoH) and, in the band at the bottom, the buttons (four to
// a row), which scroll: drag them, or touch the bar on the right to jump.
enum {
    BTN_COUNT = sizeof(kButtons) / sizeof(kButtons[0]),
    BTN_COLS  = 4,
    BTN_GAP   = 4,
    BAR_W     = 4,
    BTN_W     = (W - BAR_W - 3 - (BTN_COLS + 1) * BTN_GAP) / BTN_COLS,
    BTN_H     = 28,
    BTN_ROWS  = (BTN_COUNT + BTN_COLS - 1) / BTN_COLS,
    VIEW_TOP  = HEADER_H,
    BTN_CONTENT_H = BTN_ROWS * (BTN_H + BTN_GAP) + BTN_GAP / 2,
    BAR_HIT_X = W - 20, // touches right of this in the band move the bar
};

static float sInfoH = 98; // height of the information, measured by the last draw: the buttons' band is what is under it
static float BtnTop() { return VIEW_TOP + sInfoH; }
static float BtnViewH() { return H - BtnTop(); }
static float sScroll;   // pixels of the buttons scrolled off the top of the band
static int sDragY = -1; // touch y of the drag in progress (-1: none)
static int sDragStart;  // where the touch began (a tap is a touch that did not move)
static int sBtnDown = -1; // the button under the touch that began in the band
static bool sDragMoved;
static bool sDragBar;

static float MaxScroll() { return BTN_CONTENT_H > BtnViewH() ? BTN_CONTENT_H - BtnViewH() : 0; }
static void ClampScroll()
{
    if (sScroll > MaxScroll())
        sScroll = MaxScroll();
    if (sScroll < 0)
        sScroll = 0;
}

static void ButtonRect(int i, float *x, float *y)
{
    *x = BTN_GAP + (i % BTN_COLS) * (BTN_W + BTN_GAP);
    *y = BtnTop() + BTN_GAP / 2 + (i / BTN_COLS) * (BTN_H + BTN_GAP) - sScroll;
}

// The information, drawn from y = `top`, in sInfoH pixels; z is above the cover that hides the buttons scrolled under it.
// Returns the content's height.
static float DrawInfo(float top)
{
    DevTools::Stats st;
    DevTools::GetStats(&st);
    char line[96];
    float y = top + 2;

    // Frame rate: green at 59+, yellow from 50, red below
    const u32 fpsColor = st.fps >= 59 ? Rgb(90, 220, 110) : st.fps >= 50 ? Rgb(240, 210, 70) : Rgb(235, 90, 80);
    snprintf(line, sizeof(line), "%.0f", st.fps);
    Text(line, 10, y, 1.1f, fpsColor);
    Text("fps", 74, y + 18, 0.5f, Rgb(160, 170, 180));
    snprintf(line, sizeof(line), "frame %.1f ms   skipped %u/s", st.frameMs, st.skipped);
    Text(line, 118, y + 4, 0.45f, Rgb(210, 215, 220));
    snprintf(line, sizeof(line), "scene %d   FTP %s", st.scene, DevTools::FtpStatus());
    Text(line, 118, y + 18, 0.4f, Rgb(160, 170, 180));
    y += 36;

    // Stacked bar of one 16.7 ms frame: update | draw | flip, the rest idle; each figure below in its segment's colour
    const float budget = 16.7f, barX = 8, barW = W - 16 - BAR_W - 4, barH = 12;
    C2D_DrawRectSolid(barX, y, 0.42f, barW, barH, Rgb(34, 40, 48));
    const u32 colors[3] = { Rgb(80, 140, 235), Rgb(240, 150, 60), Rgb(150, 160, 170) };
    float x = barX;
    for (int i = 0; i < 3; ++i) {
        float w = st.stageMs[i] / budget * barW;
        if (x + w > barX + barW)
            w = barX + barW - x;
        if (w > 0)
            C2D_DrawRectSolid(x, y, 0.43f, w, barH, colors[i]);
        x += w;
    }
    y += 14;
    {
        static const char *kName[3] = { "update", "draw", "flip" };
        float tx = 8;
        for (int i = 0; i < 3; ++i) {
            snprintf(line, sizeof(line), "%s %.1f   ", kName[i], st.stageMs[i]);
            tx = TextRun(line, tx, y, 0.42f, colors[i]);
        }
        snprintf(line, sizeof(line), "idle %.1f", st.stageMs[DevTools::STAGE_WAIT]);
        TextRun(line, tx, y, 0.42f, Rgb(95, 105, 120)); // the bar's empty part
    }
    y += 11;
    // What draw is made of (the draw lists' calls; in GPU mode their recording) and flip's GPU parts.
    snprintf(line, sizeof(line), "layers %.1f  sprites %.1f  3d %.1f  faces %.1f", st.stageMs[DevTools::STAGE_LAYERS], st.stageMs[DevTools::STAGE_SPRITES],
             st.stageMs[DevTools::STAGE_3D], st.stageMs[DevTools::STAGE_FACES]);
    Text(line, 8, y, 0.38f, Rgb(200, 135, 70));
    y += 11;
    snprintf(line, sizeof(line), "flip: geometry %.1f  textures %.1f  GPU frame %.1f", st.stageMs[DevTools::STAGE_PCOPY], st.stageMs[DevTools::STAGE_PXFER],
             st.stageMs[DevTools::STAGE_PFRAME]);
    Text(line, 8, y, 0.38f, Rgb(125, 135, 145));
    y += 12;

    // Renderer: frames per renderer (the mode is the RENDERER button's value), and, when the CPU drew frames in GPU
    // mode, which commands made it.
    DevTools::RenderStats rs;
    DevTools::GetRenderStats(&rs);
    const u32 gpuCol = Rgb(90, 220, 110), cpuCol = Rgb(240, 170, 70);
    snprintf(line, sizeof(line), "1 s: GPU %u  CPU %u     total: GPU %u  CPU %u", rs.secGpu, rs.secCpu, rs.totalGpu, rs.totalCpu);
    Text(line, 8, y, 0.4f, rs.lastFrameGpu ? gpuCol : cpuCol);
    y += 12;
    if (rs.gpuMode && rs.top[0].why) {
        int n = snprintf(line, sizeof(line), "CPU:");
        for (int i = 0; i < 3 && rs.top[i].why && n < (int)sizeof(line); ++i)
            n += snprintf(line + n, sizeof(line) - n, " %s %u", rs.top[i].why, rs.top[i].count);
        Text(line, 8, y, 0.38f, cpuCol);
        y += 12;
    }
    return y - top;
}

#endif // MANIA_DEV_TOOLS

// ---------------------------------------------------------------- tab bar

static void TabRect(int i, float *x, float *y)
{
    *x = 4 + i * (ShownTabs(NULL) > 6 ? TAB_W + 1 : (int)TAB_PITCH); // seven: up to the clock
    *y = 2;
}

// 14x14 icons made of rectangles: a ring (GAME), sliders (OPTIONS), a bug (DEBUG).
static void DrawTabIcon(int tab, float cx, float cy, u32 col, float z)
{
    switch (tab) {
        case TAB_GAME: { // a ring, 12x12, in runs (C2D_DrawCircleSolid drew nothing here)
            static const char *const kRing[12] = { "....XXXX....", "..XXXXXXXX..", ".XXX....XXX.", ".XX......XX.", "XX........XX", "XX........XX",
                                                   "XX........XX", "XX........XX", ".XX......XX.", ".XXX....XXX.", "..XXXXXXXX..", "....XXXX...." };
            for (int r = 0; r < 12; ++r)
                for (int c = 0; c < 12;) {
                    if (kRing[r][c] != 'X') {
                        ++c;
                        continue;
                    }
                    int e = c;
                    while (e < 12 && kRing[r][e] == 'X')
                        ++e;
                    C2D_DrawRectSolid(cx - 6 + c, cy - 6 + r, z, e - c, 1, col);
                    c = e;
                }
            break;
        }
        case TAB_OPTIONS:
            for (int i = 0; i < 3; ++i) {
                C2D_DrawRectSolid(cx - 7, cy - 5 + i * 5, z, 14, 1, col);
                C2D_DrawRectSolid(cx - 5 + ((i * 5) % 9), cy - 6 + i * 5, z, 3, 3, col);
            }
            break;
        case TAB_ACH: // a cup: bowl, handles, stem, base
            C2D_DrawRectSolid(cx - 4, cy - 7, z, 9, 7, col);
            C2D_DrawRectSolid(cx - 3, cy, z, 7, 1, col);
            C2D_DrawRectSolid(cx - 7, cy - 6, z, 2, 4, col);
            C2D_DrawRectSolid(cx + 6, cy - 6, z, 2, 4, col);
            C2D_DrawRectSolid(cx - 1, cy + 1, z, 3, 3, col);
            C2D_DrawRectSolid(cx - 4, cy + 4, z, 9, 2, col);
            break;
        case TAB_UPDATES:
            C2D_DrawRectSolid(cx - 1, cy - 7, z, 3, 7, col); // the arrow's shaft
            for (int i = 0; i < 4; ++i)                      // its head
                C2D_DrawRectSolid(cx - 4 + i, cy - 1 + i, z, 9 - 2 * i, 1, col);
            C2D_DrawRectSolid(cx - 7, cy + 2, z, 2, 5, col); // the tray
            C2D_DrawRectSolid(cx + 6, cy + 2, z, 2, 5, col);
            C2D_DrawRectSolid(cx - 7, cy + 6, z, 15, 2, col);
            break;
        case TAB_EXTRAS: { // a star, 13x13, in runs as the ring
            static const char *const kStar[13] = { "......X......", "......X......", ".....XXX.....", ".....XXX.....", "XXXXXXXXXXXXX",
                                                   ".XXXXXXXXXXX.", "..XXXXXXXXX..", "...XXXXXXX...", "...XXXXXXX...", "..XXXX.XXXX..",
                                                   "..XXX...XXX..", ".XXX.....XXX.", ".X.........X." };
            for (int r = 0; r < 13; ++r)
                for (int c = 0; c < 13;) {
                    if (kStar[r][c] != 'X') {
                        ++c;
                        continue;
                    }
                    int e = c;
                    while (e < 13 && kStar[r][e] == 'X')
                        ++e;
                    C2D_DrawRectSolid(cx - 6 + c, cy - 7 + r, z, e - c, 1, col);
                    c = e;
                }
            break;
        }
        case TAB_ONLINE: // two consoles and what links them
            for (int i = 0; i < 2; ++i) {
                C2D_DrawRectSolid(cx - 7 + i * 9, cy - 5, z, 6, 4, col);
                C2D_DrawRectSolid(cx - 7 + i * 9, cy, z, 6, 5, col);
            }
            C2D_DrawRectSolid(cx - 1, cy + 2, z, 3, 1, col);
            break;
        default:
            C2D_DrawRectSolid(cx - 3, cy - 4, z, 6, 9, col);  // body
            C2D_DrawRectSolid(cx - 2, cy - 7, z, 4, 3, col);  // head
            for (int i = 0; i < 3; ++i) {                     // legs
                C2D_DrawRectSolid(cx - 7, cy - 3 + i * 3, z, 4, 1, col);
                C2D_DrawRectSolid(cx + 3, cy - 3 + i * 3, z, 4, 1, col);
            }
            break;
    }
}

// The clock, the Wi-Fi bars and the battery are one button (from sStatusX to the right end of the tab bar): it opens a
// small menu under them (sStatusOpen) with extra actions; for now TURN SCREEN OFF (Port::bottomOff). The bulb (9x13,
// in runs) is that action's icon, and what the black screen keeps.
static float sStatusX = W - 90;
static bool sStatusOpen;
enum { STATUS_MENU_W = 150, STATUS_ROW_H = 26, STATUS_HIT = 700 };
// The screen-off line's "pop" (DrawOff): its pieces scaled by (sx, sy) around (gx, gy) while it wobbles
static struct {
    bool on;
    float gx, gy, sx, sy;
} sPopXf;
static void XfRect(float x, float y, float z, float w, float h, u32 col)
{
    if (sPopXf.on) {
        x = sPopXf.gx + (x - sPopXf.gx) * sPopXf.sx, w *= sPopXf.sx;
        y = sPopXf.gy + (y - sPopXf.gy) * sPopXf.sy, h *= sPopXf.sy;
    }
    C2D_DrawRectSolid(x, y, z, w, h, col);
}

static void DrawBulb(float cx, float cy, u32 col, float z)
{
    static const char *const kBulb[13] = { "..XXXXX..", ".XX...XX.", "XX.....XX", "X.......X", "X.......X", "XX.....XX", ".XX...XX.",
                                           "..XX.XX..", "...X.X...", "...XXX...", "...XXX...", "...XXX...", "....X...." };
    for (int r = 0; r < 13; ++r)
        for (int c = 0; c < 9;) {
            if (kBulb[r][c] != 'X') {
                ++c;
                continue;
            }
            int e = c;
            while (e < 9 && kBulb[r][e] == 'X')
                ++e;
            XfRect(cx - 4 + c, cy - 6 + r, z, e - c, 1, col);
            c = e;
        }
}

// The battery (mcu::HWC's percentage, as ../NSA; without that service, PTM's five levels and no number), read every 2 s
// by a thread of its own: the services take ~8 ms to answer on an Old 3DS, which made a frame late each time.
static volatile int sBatPercent = -1, sBatLevel = 5;
static volatile bool sBatCharging;
static void BatteryThread(void *)
{
    const bool hwc = R_SUCCEEDED(mcuHwcInit());
    while (true) {
        u8 value = 0, level = 5, charging = 0;
        sBatPercent = hwc && R_SUCCEEDED(MCUHWC_GetBatteryLevel(&value)) ? (value > 100 ? 100 : value) : -1;
        if (R_SUCCEEDED(PTMU_GetBatteryLevel(&level)))
            sBatLevel = level;
        if (R_SUCCEEDED(PTMU_GetBatteryChargeState(&charging)))
            sBatCharging = charging != 0;
#ifdef BATTERY_FAKE // to see it in an emulator (EXTRA_DEFINES=-DBATTERY_FAKE): 4 s at 72 %, 2 s at 12 %, 14 s charging
        static int turn;
        sBatPercent  = turn == 2 ? 12 : 72;
        sBatCharging = turn > 2;
        turn         = (turn + 1) % 10;
#endif
        svcSleepThread(2000000000LL);
    }
}

// While it charges: a gold shell, the charge as water, and small bubbles of light that drift in it from the tip (at the
// right) to the left. Calm on purpose, so that the eye stays on the game. A step every 80 ms, in a round of 40; -1: not charging.
enum { BAT_X = W - 30, BAT_Y = 6, BAT_W = 26, BAT_H = 12, BAT_STEP_MS = 80, BAT_ROUND = 40, BUBBLE_LIFE = 30 };
static int sBatDrawn = -1; // the step on the screen
static int BatteryStep()
{
    return sBatCharging ? (int)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000) / BAT_STEP_MS % BAT_ROUND) : -1;
}

static void DrawBubbles(int step, int filled)
{
    static const struct {
        u8 start, y;
    } kBubbles[] = { { 0, 7 }, { 9, 3 }, { 17, 8 }, { 26, 4 }, { 33, 6 } };
    for (const auto &b : kBubbles) {
        const int age = (step + BAT_ROUND - b.start) % BAT_ROUND;
        if (age >= BUBBLE_LIFE)
            continue;
        const int col = BAT_W - 4 - age * 3 / 4;
        float a       = age < 4 ? age / 4.0f : age > BUBBLE_LIFE - 5 ? (BUBBLE_LIFE - age) / 5.0f : 1; // in and out softly
        a *= col <= filled ? 0.75f : 0.35f;                                                          // fainter out of the water
        const float x = BAT_X + 1 + col, y = BAT_Y + b.y - (age / 6 & 1);
        const u32 halo = C2D_Color32(190, 230, 255, (u8)(a * 153));
        C2D_DrawRectSolid(x, y, 0.745f, 1, 1, C2D_Color32(235, 250, 255, (u8)(a * 255)));
        C2D_DrawRectSolid(x + 1, y, 0.745f, 1, 1, halo);
        C2D_DrawRectSolid(x, y + 1, 0.745f, 1, 1, halo);
    }
}

// In pixels, 4x7 a digit: the system font is a blur at this size. With a dark edge, so what drifts behind does not eat it.
static void DrawBatteryNumber(int value, bool edge)
{
    static const u8 kDigits[10][7] = { // a row each, bit 3 at the left
        { 0x6, 0x9, 0x9, 0x9, 0x9, 0x9, 0x6 },
        { 0x4, 0xC, 0x4, 0x4, 0x4, 0x4, 0xE },
        { 0x6, 0x9, 0x1, 0x2, 0x4, 0x8, 0xF },
        { 0xE, 0x1, 0x1, 0x6, 0x1, 0x1, 0xE },
        { 0x2, 0x6, 0xA, 0xA, 0xF, 0x2, 0x2 },
        { 0xF, 0x8, 0xE, 0x1, 0x1, 0x9, 0x6 },
        { 0x6, 0x8, 0x8, 0xE, 0x9, 0x9, 0x6 },
        { 0xF, 0x1, 0x2, 0x2, 0x4, 0x4, 0x4 },
        { 0x6, 0x9, 0x9, 0x6, 0x9, 0x9, 0x6 },
        { 0x6, 0x9, 0x9, 0x7, 0x1, 0x1, 0x6 }
    };
    char s[12];
    const int n = snprintf(s, sizeof(s), "%d", value), x0 = BAT_X + BAT_W / 2 - (n * 5 - 1) / 2, y0 = BAT_Y + 3;
    const auto lit = [&](int x, int y) { // x, y from the number's corner
        return x >= 0 && y >= 0 && y < 7 && x < n * 5 && x % 5 < 4 && (kDigits[s[x / 5] - '0'][y] >> (3 - x % 5) & 1);
    };
    for (int y = -1; y < 8; ++y)
        for (int x = -1; x <= n * 5; ++x) {
            if (lit(x, y))
                C2D_DrawRectSolid(x0 + x, y0 + y, 0.75f, 1, 1, Rgb(255, 255, 255));
            else if (edge && (lit(x - 1, y) || lit(x + 1, y) || lit(x, y - 1) || lit(x, y + 1)))
                C2D_DrawRectSolid(x0 + x, y0 + y, 0.748f, 1, 1, C2D_Color32(15, 45, 80, 210));
        }
}

// The charge in percent inside it (BatteryThread). It covers all it draws on, so it can be drawn again alone (DrawInTopFrame).
static void DrawBattery()
{
    const int percent = sBatPercent, level = sBatLevel, step = BatteryStep();
    const bool charging = step >= 0;
    const float bx = BAT_X, by = BAT_Y;
    const u32 shell = charging ? Rgb(240, 205, 90) : T().battery;
    C2D_DrawRectSolid(bx, by, 0.72f, BAT_W, BAT_H, shell);
    C2D_DrawRectSolid(bx + BAT_W, by + 3, 0.72f, 2, 6, shell);
    C2D_DrawRectSolid(bx + 1, by + 1, 0.73f, BAT_W - 2, BAT_H - 2, T().slant ? Rgb(0, 0, 0) : T().bg);
    const bool low = percent >= 0 ? percent <= 15 : level <= 1, mid = percent >= 0 ? percent <= 35 : level == 2;
    u32 fill = charging ? Rgb(90, 190, 240) : low ? Rgb(240, 100, 100) : mid ? Rgb(240, 200, 80) : Rgb(110, 220, 130);
    const float share = percent >= 0 ? percent / 100.0f : (level > 5 ? 5 : level) / 5.0f, width = (BAT_W - 4) * share;
    if (percent >= 0 || charging)
        fill = MixC(fill, Rgb(0, 0, 0), 0.4f); // darker, so the white number and the bubbles read on it
    C2D_DrawRectSolid(bx + 2, by + 2, 0.74f, width, BAT_H - 4, fill);
    if (charging)
        DrawBubbles(step, (int)(width + 0.5f));
    sBatDrawn = step;
    if (percent >= 0)
        DrawBatteryNumber(percent, charging);
}

static void DrawTabBar()
{
    C2D_DrawRectSolid(0, 0, 0.7f, W, HEADER_H, T().slant ? Rgb(0, 0, 0) : T().bg);
    sShear.on = false;
    if (T().multi) // the four colours in a band under the tabs
        for (int i = 0; i < 4; ++i)
            C2D_DrawRectSolid(i * W / 4.0f, HEADER_H - 2, 0.71f, W / 4.0f, 2, Hex(kMania[i]));
    else
        C2D_DrawRectSolid(0, HEADER_H - 1, 0.71f, W, 1, T().barLine);
    int tabs[TAB_MAX];
    const int tabCount = ShownTabs(tabs);
    for (int i = 0; i < tabCount; ++i) {
        float x, y;
        TabRect(i, &x, &y);
        const bool on = tabs[i] == Port::tab;
        u32 edge = on ? T().tabOnEdge : T().tabOffEdge, fill = on ? T().tabOnFill : T().tabOffFill;
        if (T().multi) { // each tab its colour; the closed ones dimmed
            edge = Hex(on ? kMania[i & 3] : Mix(kMania[i & 3], 0x0A1438, 0.55f));
            fill = Hex(Mix(kMania[i & 3], 0x0A1438, on ? 0.45f : 0.85f));
        }
        if (T().slant) // MANIA MENU: the open tab filled with its colour, the others black
            SlantPanel(x, y, 0.72f, TAB_W, TAB_H, edge, on ? (T().multi ? Hex(Mix(kMania[i & 3], 0, 0.2f)) : T().tabOnFill) : Rgb(0, 0, 0));
        else
            Panel(x, y, 0.72f, TAB_W, TAB_H, edge, fill, 1);
        DrawTabIcon(tabs[i], x + TAB_W / 2.0f, y + TAB_H / 2.0f, on ? Rgb(255, 255, 255) : T().tabIcon, 0.74f);
    }

    // Battery, then the clock, at the right end
    DrawBattery();
    const float bx = BAT_X, by = BAT_Y, bh = BAT_H;
    char clock[8];
    const time_t now = time(NULL);
    const struct tm *tm = gmtime(&now); // the 3DS clock is local time already
    snprintf(clock, sizeof(clock), "%02d:%02d", tm ? tm->tm_hour : 0, tm ? tm->tm_min : 0);
    // Wi-Fi: three rising bars (as ../zelda-tmc-3ds), lit up to the signal's strength (0-3). The bars, the clock's digits
    // and the battery share one band (by .. by + bh), so they line up.
    const int wifi  = osGetWifiStrength();
    const float wx  = bx - 18;
    const u32 faint = MixC(T().battery, T().bg, 0.65f);
    for (int i = 0; i < 3; ++i) {
        const float h = bh * (i + 1) / 3.0f;
        C2D_DrawRectSolid(wx + i * 5, by + bh - h, 0.72f, 3, h, i < wifi ? T().battery : faint);
    }
    // The system font's digits start ~0.3 of its scale's line below the text's y and are ~0.79 of it tall at 0.5:
    // scaled so they are bh tall, moved up by that offset
    Text(clock, wx - 6, by - 3.8f, 0.63f, T().clock, C2D_AlignRight, 0.75f);
    // Where the status button starts (the clock's width: its digits differ); lit while its menu is open
    C2D_Text ct;
    C2D_TextParse(&ct, sTextBuf, clock);
    float cw = 0, ch = 0;
    C2D_TextGetDimensions(&ct, 0.63f, 0.63f, &cw, &ch);
    sStatusX = wx - 6 - cw - 4;
    if (sStatusOpen)
        C2D_DrawRectSolid(sStatusX, 1, 0.715f, W - sStatusX, HEADER_H - 3, MixC(T().battery, T().slant ? Rgb(0, 0, 0) : T().bg, 0.8f));
}

static void StatusMenuRect(float *x, float *y, float *w, float *h)
{
    *w = STATUS_MENU_W, *h = STATUS_ROW_H + 4;
    *x = W - *w - 2, *y = HEADER_H + 1;
}

// The status button's menu: the rows under the clock, as THEME's dropdown
static void DrawStatusMenu()
{
    if (!sStatusOpen)
        return;
    float x, y, w, h;
    StatusMenuRect(&x, &y, &w, &h);
    C2D_DrawRectSolid(0, HEADER_H, 0.86f, W, H - HEADER_H, C2D_Color32(0, 0, 0, 90));
    if (T().slant) {
        C2D_DrawRectSolid(x - 2, y - 2, 0.87f, w + 4, h + 4, T().noteEdge);
        C2D_DrawRectSolid(x, y, 0.875f, w, h, Rgb(0, 0, 0));
    }
    else { // (the panel's fill lets the cells show through: the page's colour under it)
        C2D_DrawRectSolid(x - 1, y - 1, 0.865f, w + 2, h + 2, T().bg);
        Panel(x - 1, y - 1, 0.87f, w + 2, h + 2, T().popEdge, T().popFill, 1);
    }
    const float ry = y + 2;
    if (sPressed == STATUS_HIT)
        C2D_DrawRectSolid(x + 2, ry, 0.88f, w - 4, STATUS_ROW_H, T().slant ? T().pressEdge : T().pressFill);
    const u32 col = T().slant ? Rgb(255, 255, 255) : T().text;
    DrawBulb(x + 14, ry + STATUS_ROW_H / 2.0f, col, 0.89f);
    Text(Tr("TURN SCREEN OFF"), x + 26, ry + 6, 0.45f, col, 0, 0.89f);
}

// The screen off: the bulb that turns it on again (only a touch on it, with a margin: not by chance)
enum { OFF_BULB_X = W - 22, OFF_BULB_Y = H - 16, OFF_BULB_HIT = 18 };

// Turning the screen on or off: a circular wipe from the touch (on: the page shows inside a growing circle; off: the
// circle shrinks to the touch and leaves black), then, off, the line pops up after a moment, wobbling as a jelly.
enum { WIPE_MS = 380, POP_DELAY_MS = 450, POP_MS = 700 };
static struct {
    bool active, on;
    float cx, cy;
    u64 start;
} sWipe;
static u64 sPopStart; // 0: the line is shown still (a load's black, the boot)
static float MsSince(u64 t) { return (svcGetSystemTick() - t) * 1000.0f / SYSCLOCK_ARM11; }

// Black outside the circle of the wipe's radius now, in 2-pixel rows (citro2d has no masks): over everything drawn
static void DrawWipeMask()
{
    if (!sWipe.active)
        return;
    float k = MsSince(sWipe.start) / WIPE_MS;
    k       = k > 1 ? 1 : k;
    k       = sWipe.on ? 1 - (1 - k) * (1 - k) * (1 - k) : (1 - k) * (1 - k) * (1 - k); // eased, out and in
    const float fx = sWipe.cx > W / 2 ? sWipe.cx : W - sWipe.cx, fy = sWipe.cy > H / 2 ? sWipe.cy : H - sWipe.cy;
    const float r = sqrtf(fx * fx + fy * fy) * k + 1;
    const u32 black = Rgb(0, 0, 0);
    for (int y = 0; y < H; y += 2) {
        const float dy = y + 1 - sWipe.cy;
        if (fabsf(dy) >= r) {
            C2D_DrawRectSolid(0, y, 0.99f, W, 2, black);
            continue;
        }
        const float half = sqrtf(r * r - dy * dy), x0 = sWipe.cx - half, x1 = sWipe.cx + half;
        if (x0 > 0)
            C2D_DrawRectSolid(0, y, 0.99f, x0, 2, black);
        if (x1 < W)
            C2D_DrawRectSolid(x1, y, 0.99f, W - x1, 2, black);
    }
}

// The pop's scale now: nothing before its delay, then out from 0 past 1 and back, x and y wobbling against each other
static bool PopScale(float *sx, float *sy)
{
    *sx = *sy = 1;
    if (!sPopStart)
        return true;
    const float ms = MsSince(sPopStart) - POP_DELAY_MS;
    if (ms < 0)
        return false;
    const float t = ms / POP_MS;
    if (t >= 1)
        return true;
    const float grow = t < 0.18f ? t / 0.18f : 1, s = 1 - (1 - grow) * (1 - grow); // up fast
    const float wob  = 0.32f * expf(-5.5f * t) * sinf(t * 26);
    *sx = s * (1 + wob), *sy = s * (1 - wob);
    return true;
}
static void DrawBootTop();
static void DrawOff(bool bootTop = false)
{
    C2D_TextBufClear(sTextBuf);
    C3D_FrameBegin(0);
    C2D_Prepare();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_TargetClear(sTarget, Rgb(0, 0, 0));
    C2D_SceneBegin(sTarget);
    sShear.on = false;
    // At the bottom right, far from the game above: the bulb, a small arrow pointing at it and the line before them
    // (popping up after the wipe: all of it scaled around its middle)
    const u32 faint = Rgb(70, 70, 70);
    const float cx = OFF_BULB_X, cy = OFF_BULB_Y;
    float sx, sy;
    if (PopScale(&sx, &sy)) {
        C2D_Text txt;
        C2D_TextParse(&txt, sTextBuf, Tr("TOUCH TO TURN ON"));
        C2D_TextOptimize(&txt);
        float tw = 0, th = 0;
        C2D_TextGetDimensions(&txt, 0.4f, 0.4f, &tw, &th);
        sPopXf = { true, (cx + 5 + cx - 23 - tw) / 2, cy, sx, sy };
        DrawBulb(cx, cy, faint, 0.5f);
        for (int i = 0; i < 4; ++i) // the arrow's head, then its shaft
            XfRect(cx - 13 + i, cy - 3 + i, 0.5f, 1, 7 - 2 * i, faint);
        XfRect(cx - 19, cy, 0.5f, 6, 1, faint);
        const float tx = sPopXf.gx + (cx - 23 - tw - sPopXf.gx) * sx, ty = sPopXf.gy + (cy - 6 - sPopXf.gy) * sy;
        if (sx > 0.05f && sy > 0.05f)
            C2D_DrawText(&txt, C2D_WithColor, tx, ty, 0.5f, 0.4f * sx, 0.4f * sy, faint);
        sPopXf.on = false;
    }
    if (bootTop) // the boot's load: the top screen's colour all the same
        DrawBootTop();
    C3D_FrameEnd(0);
}

// ---------------------------------------------------------------- GAME tab

static const char *CharName(int id)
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

// ---------------------------------------------------------------- the game's HUD art

enum { ITEM_TYPES = 18 }; // ITEMBOX_RING .. ITEMBOX_STOCK (Plus)
// The GAME tab draws TIME, SCORE, RINGS and LIVES with the game's own HUD sprites, as the top screen shows them:
// Global/HUD.bin (the labels SCORE / TIME / RINGS and their red flashing frames, the time's marks, the digits, the "x"
// and the characters' heads) and a ring from Global/Ring.bin. Those sheets are stage-scoped, 8-bit and drawn through
// the palette: the first time a stage has them loaded, the frames are copied through the palette into a texture of
// ours (RGBA5551, 256x128, 64 KB), which then outlives the stage. The item boxes' icons (Global/ItemBox.bin) come with
// them, for the row of picked items. Until then the boxes use the system font.

enum ArtId {
    ART_SCORE, ART_TIME, ART_TIME_RED, ART_RINGS, ART_RINGS_RED, ART_MARKS, ART_X, ART_DIGIT,
    ART_LIFE = ART_DIGIT + 10, // Sonic, Tails, Knuckles, Mighty, Ray (HUD_CharacterIndexFromID)
    ART_STOCK = ART_LIFE + 5, // Encore's stock letters (HUD.bin animation 12), the same order; absent from data without Plus
    ART_RING = ART_STOCK + 5,
    ART_ITEM, // the item boxes' contents icons, by ITEMBOX_* (ItemBox.bin animation 2)
    ART_SUPER = ART_ITEM + ITEM_TYPES, // the Super icon and its button (SuperButtons.bin: animation 0; the Switch's X)
    ART_SUPER_KEY,
    ART_COUNT,
};
enum { ART_W = 256, ART_H = 128 };
struct ArtFrame {
    Tex3DS_SubTexture sub;
    C2D_Image img;
    int16 w, h, px, py;
};
static ArtFrame sArt[ART_COUNT];
static C3D_Tex sArtTex;
static bool sArtReady, sArtFailed;

static const SpriteFrame *FindFrame(const char *file, int anim, int frame)
{
    RETRO_HASH_MD5(hash);
    GEN_HASH_MD5(file, hash);
    for (int32 i = 0; i < SPRFILE_COUNT; ++i) {
        const SpriteAnimation &sa = spriteAnimationList[i];
        if (sa.scope == SCOPE_NONE || !HASH_MATCH_MD5(sa.hash, hash))
            continue;
        if (!sa.animations || !sa.frames || anim >= sa.animCount || frame >= sa.animations[anim].frameCount)
            return NULL;
        const SpriteFrame *f = &sa.frames[sa.animations[anim].frameListOffset + frame];
        const GFXSurface &surf = gfxSurface[f->sheetID];
        if (!surf.pixels || f->sprX + f->width > surf.width || f->sprY + f->height > surf.height || f->width <= 0 || f->height <= 0)
            return NULL;
        return f;
    }
    return NULL;
}

// Once, when the sheets are loaded: false until then (and for good if the texture cannot be made). `pal`: the colours
// to copy through (default: the top lines' bank of the scene on screen).
static bool LoadArt(const uint16 *pal = NULL)
{
    if (sArtReady || sArtFailed)
        return sArtReady;
    struct Src {
        const char *file;
        int anim, frame;
    };
    Src src[ART_COUNT];
    static const int kElements[ART_DIGIT] = { 0, 1, 2, 3, 4, 12, 14 }; // HUD.bin animation 0 (HUD_Draw)
    for (int i = 0; i < ART_DIGIT; ++i)
        src[i] = { "Global/HUD.bin", 0, kElements[i] };
    for (int i = 0; i < 10; ++i)
        src[ART_DIGIT + i] = { "Global/HUD.bin", 1, i };
    for (int i = 0; i < 5; ++i)
        src[ART_LIFE + i] = { "Global/HUD.bin", 2, i };
    for (int i = 0; i < 5; ++i)
        src[ART_STOCK + i] = { "Global/HUD.bin", 12, i };
    src[ART_RING] = { "Global/Ring.bin", 0, 0 };
    for (int i = 0; i < ITEM_TYPES; ++i)
        src[ART_ITEM + i] = { "Global/ItemBox.bin", 2, i };
    src[ART_SUPER]     = { "Global/SuperButtons.bin", 0, 0 };
    src[ART_SUPER_KEY] = { "Global/SuperButtons.bin", 4, 3 };
    const SpriteFrame *frames[ART_COUNT];
    for (int i = 0; i < ART_COUNT; ++i)
        if (!(frames[i] = FindFrame(src[i].file, src[i].anim, src[i].frame)) && i < ART_ITEM && (i < ART_STOCK || i >= ART_RING))
            return false; // not in this scene (menus, the title): next time
    if (!frames[ART_ITEM])
        return false; // a stage without item boxes loaded: wait for one that has them

    // Shelves, left to right, a pixel apart
    int sx = 0, sy = 0, shelfH = 0, at[ART_COUNT][2];
    for (int i = 0; i < ART_COUNT; ++i) {
        if (!frames[i]) // an item icon this version lacks
            continue;
        const int w = frames[i]->width, h = frames[i]->height;
        if (sx + w > ART_W)
            sx = 0, sy += shelfH + 1, shelfH = 0;
        if (w > ART_W || sy + h > ART_H) {
            sArtFailed = true;
            DEV_LOG("hud art: does not fit %dx%d", ART_W, ART_H);
            return false;
        }
        at[i][0] = sx, at[i][1] = sy;
        sx += w + 1;
        shelfH = h > shelfH ? h : shelfH;
    }
    if (!C3D_TexInit(&sArtTex, ART_W, ART_H, GPU_RGBA5551)) {
        sArtFailed = true;
        return false;
    }
    u16 *tex = (u16 *)sArtTex.data;
    memset(tex, 0, ART_W * ART_H * 2);
    if (!pal)
        pal = fullPalette[gfxLineBuffer[0]]; // the top lines' bank: the HUD's colours
    for (int i = 0; i < ART_COUNT; ++i) {
        if (!frames[i])
            continue;
        const SpriteFrame &f    = *frames[i];
        const GFXSurface &surf  = gfxSurface[f.sheetID];
        for (int y = 0; y < f.height; ++y)
            for (int x = 0; x < f.width; ++x) {
                const uint8 index = surf.pixels[(f.sprY + y) * surf.width + f.sprX + x];
                if (!index)
                    continue;
                const uint16 c = pal[index]; // RGB565
                // 8x8 tiles, Morton order inside
                const u32 tx = at[i][0] + x, ty = at[i][1] + y;
                const u32 o  = (((ty >> 3) * (ART_W >> 3) + (tx >> 3)) << 6) | (tx & 1) | ((ty & 1) << 1) | ((tx & 2) << 1) | ((ty & 2) << 2)
                              | ((tx & 4) << 2) | ((ty & 4) << 3);
                tex[o] = (u16)(((c >> 11) << 11) | (((c >> 6) & 31) << 6) | ((c & 31) << 1) | 1);
            }
        ArtFrame &a = sArt[i];
        a.w = f.width, a.h = f.height, a.px = f.pivotX, a.py = f.pivotY;
        a.sub     = { (u16)f.width, (u16)f.height, at[i][0] / (float)ART_W, 1 - at[i][1] / (float)ART_H,
                      (at[i][0] + f.width) / (float)ART_W, 1 - (at[i][1] + f.height) / (float)ART_H };
        a.img.tex    = &sArtTex;
        a.img.subtex = &a.sub;
    }
    unsigned lit = 0;
    for (int i = 0; i < ART_W * ART_H; ++i)
        lit += tex[i] != 0;
    DEV_LOG("hud art: %u texels, %d rows used, digit %dx%d pivot %d,%d, head %dx%d, ring %dx%d", lit, sy + shelfH, sArt[ART_DIGIT].w, sArt[ART_DIGIT].h,
            sArt[ART_DIGIT].px, sArt[ART_DIGIT].py, sArt[ART_LIFE].w, sArt[ART_LIFE].h, sArt[ART_RING].w, sArt[ART_RING].h);
    C3D_TexFlush(&sArtTex);
    C3D_TexSetFilter(&sArtTex, GPU_NEAREST, GPU_NEAREST);
    sArtReady = true;
    return true;
}

// The colours a sprite file's first sheet was drawn with: the global colour table of its GIF (RGB565 out). Its frames
// index that table as they index the game's palette, and unlike the palette it does not depend on the scene (the
// menus' sprites use rows the game config does not hold).
static bool SheetPalette(const char *bin, uint16 *pal)
{
    char path[0x100], sheet[0x100];
    snprintf(path, sizeof(path), "Data/Sprites/%s", bin);
    FileInfo info;
    InitFileInfo(&info);
    if (!LoadFile(&info, path, FMODE_RB))
        return false;
    bool ok = ReadInt32(&info, false) == RSDK_SIGNATURE_SPR;
    if (ok) {
        ReadInt32(&info, false); // frame count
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
    ok = !memcmp(head, "GIF", 3) && (head[10] & 0x80);
    if (ok)
        ReadBytes(&info, rgb, n * 3);
    CloseFile(&info);
    if (!ok)
        return false;
    for (int i = 0; i < 256; ++i)
        pal[i] = i < n ? (uint16)(((rgb[i * 3] >> 3) << 11) | ((rgb[i * 3 + 1] >> 2) << 5) | (rgb[i * 3 + 2] >> 3)) : 0;
    return true;
}

// The chaos emeralds as the save select draws them (UI/SaveSelect.bin animation 4: the seven, then the empty slot),
// copied at boot through their sheet's colours into a texture of ours; the big menu sheet itself goes with the first
// scene (stage scope).
enum { EMERALD_FRAMES = 8, EM_TEX_W = 128, EM_TEX_H = 32 };
static ArtFrame sEmerald[EMERALD_FRAMES];
static C3D_Tex sEmeraldTex;
static bool sEmeraldReady;

static void LoadEmeraldArt()
{
    const uint16 id = LoadSpriteAnimation("UI/SaveSelect.bin", SCOPE_STAGE);
    static uint16 pal[256];
    if (id >= SPRFILE_COUNT || !SheetPalette("UI/SaveSelect.bin", pal))
        return;
    const SpriteAnimation &sa = spriteAnimationList[id];
    if (!sa.animations || !sa.frames || sa.animCount <= 4 || sa.animations[4].frameCount < EMERALD_FRAMES)
        return;
    if (!C3D_TexInit(&sEmeraldTex, EM_TEX_W, EM_TEX_H, GPU_RGBA5551))
        return;
    u16 *tex = (u16 *)sEmeraldTex.data;
    memset(tex, 0, EM_TEX_W * EM_TEX_H * 2);
    int sx = 0;
    for (int i = 0; i < EMERALD_FRAMES; ++i) {
        const SpriteFrame &f   = sa.frames[sa.animations[4].frameListOffset + i];
        const GFXSurface &surf = gfxSurface[f.sheetID];
        if (!surf.pixels || f.width <= 0 || f.height <= 0 || f.height > EM_TEX_H || sx + f.width > EM_TEX_W ||
            f.sprX + f.width > surf.width || f.sprY + f.height > surf.height) {
            C3D_TexDelete(&sEmeraldTex);
            return;
        }
        for (int y = 0; y < f.height; ++y)
            for (int x = 0; x < f.width; ++x) {
                const uint8 index = surf.pixels[(f.sprY + y) * surf.width + f.sprX + x];
                if (!index)
                    continue;
                const uint16 c = pal[index];
                const u32 tx = sx + x, ty = y;
                const u32 o  = (((ty >> 3) * (EM_TEX_W >> 3) + (tx >> 3)) << 6) | (tx & 1) | ((ty & 1) << 1) | ((tx & 2) << 1) | ((ty & 2) << 2)
                              | ((tx & 4) << 2) | ((ty & 4) << 3);
                tex[o] = (u16)(((c >> 11) << 11) | (((c >> 6) & 31) << 6) | ((c & 31) << 1) | 1);
            }
        ArtFrame &a  = sEmerald[i];
        a.w = f.width, a.h = f.height, a.px = f.pivotX, a.py = f.pivotY;
        a.sub        = { (u16)f.width, (u16)f.height, sx / (float)EM_TEX_W, 1, (sx + f.width) / (float)EM_TEX_W, 1 - f.height / (float)EM_TEX_H };
        a.img.tex    = &sEmeraldTex;
        a.img.subtex = &a.sub;
        sx += f.width + 1;
    }
    C3D_TexFlush(&sEmeraldTex);
    C3D_TexSetFilter(&sEmeraldTex, GPU_NEAREST, GPU_NEAREST);
    sEmeraldReady = true;
}

// OPTIONS > LOADING: ICON's spinning ball, UIWaitSpinner's animation (UI/WaitSpinner.bin animation 0, on UI/UI.gif),
// copied at boot as the emeralds: its frames, their durations and the animation's speed (the engine's ProcessAnimation:
// the timer goes up by the speed every game frame, the frame changes when it passes the duration).
enum { SPIN_FRAMES = 8, SPIN_TEX_W = 128, SPIN_TEX_H = 16 };
static ArtFrame sSpin[SPIN_FRAMES];
static C3D_Tex sSpinTex;
static int sSpinCount, sSpinSpeed, sSpinDur[SPIN_FRAMES];

static void PutTexel(u16 *tex, int texW, u32 tx, u32 ty, uint16 c); // (the menu letters' texture, below)

static void LoadSpinnerArt()
{
    const uint16 id = LoadSpriteAnimation("UI/WaitSpinner.bin", SCOPE_STAGE);
    static uint16 pal[256];
    if (id >= SPRFILE_COUNT || !SheetPalette("UI/WaitSpinner.bin", pal))
        return;
    const SpriteAnimation &sa = spriteAnimationList[id];
    if (!sa.animations || !sa.frames || sa.animCount < 1 || sa.animations[0].frameCount < 1 || sa.animations[0].animationSpeed <= 0)
        return;
    const int count = sa.animations[0].frameCount < SPIN_FRAMES ? sa.animations[0].frameCount : SPIN_FRAMES;
    if (!C3D_TexInit(&sSpinTex, SPIN_TEX_W, SPIN_TEX_H, GPU_RGBA5551))
        return;
    u16 *tex = (u16 *)sSpinTex.data;
    memset(tex, 0, SPIN_TEX_W * SPIN_TEX_H * 2);
    int sx = 0;
    for (int i = 0; i < count; ++i) {
        const SpriteFrame &f   = sa.frames[sa.animations[0].frameListOffset + i];
        const GFXSurface &surf = gfxSurface[f.sheetID];
        if (!surf.pixels || f.width <= 0 || f.height <= 0 || f.height > SPIN_TEX_H || sx + f.width > SPIN_TEX_W ||
            f.sprX + f.width > surf.width || f.sprY + f.height > surf.height) {
            C3D_TexDelete(&sSpinTex);
            return;
        }
        for (int y = 0; y < f.height; ++y)
            for (int x = 0; x < f.width; ++x) {
                const uint8 index = surf.pixels[(f.sprY + y) * surf.width + f.sprX + x];
                if (index)
                    PutTexel(tex, SPIN_TEX_W, sx + x, y, pal[index]);
            }
        ArtFrame &a  = sSpin[i];
        a.w = f.width, a.h = f.height, a.px = f.pivotX, a.py = f.pivotY;
        a.sub        = { (u16)f.width, (u16)f.height, sx / (float)SPIN_TEX_W, 1, (sx + f.width) / (float)SPIN_TEX_W, 1 - f.height / (float)SPIN_TEX_H };
        a.img.tex    = &sSpinTex;
        a.img.subtex = &a.sub;
        sSpinDur[i]  = f.duration;
        sx += f.width + 1;
    }
    C3D_TexFlush(&sSpinTex);
    C3D_TexSetFilter(&sSpinTex, GPU_NEAREST, GPU_NEAREST);
    sSpinSpeed = sa.animations[0].animationSpeed;
    sSpinCount = count;
}

// ---------------------------------------------------------------- the game's menu letters and art (THEME MANIA MENU)
// As the Vita's: the small font of the menus' info labels (UI/SmallFont.bin) and UI/UIElements.bin's small, medium and
// slim capitals, its heading bar (UIHeading) and arrows, and UI/HeadingsEN.bin's OPTIONS and EXTRAS, copied at boot
// through their sheets' colours into one texture of ours (the sheets go with the first scene). A letter is kept twice:
// its light pixels (the letter, white) and its dark edge, so the letter takes the text's colour and the edge stays.
enum GameSet { GS_SMALLFONT, GS_LETTERS, GS_MEDIUM, GS_SLIM, GS_COUNT };
enum { GF_FIRST = 32, GF_COUNT = 224 }; // Latin-1: the game's own Spanish text has its accents
enum { MART_HEADBAR, MART_HEADING, MART_ARROW = MART_HEADING + 2, MART_COUNT = MART_ARROW + 4 }; // arrows: left, right, up, down
enum { GF_TEX_W = 512, GF_TEX_H = 256 };
struct GameGlyph {
    Tex3DS_SubTexture body, edge;
    int8 w, h, px, py;
    bool has, hasEdge;
};
static GameGlyph sGlyph[GS_COUNT][GF_COUNT];
static ArtFrame sMenuArt[MART_COUNT];
static C3D_Tex sGlyphTex;
static u16 *sGlyphPixels; // where the glyphs are written: a linear staging buffer while LoadGameFont runs
static bool sGameFont;

// The texture's packing: shelves left to right, a pixel apart
static struct {
    int x, y, shelf;
} sPack;

static bool PackRect(int w, int h, int *ox, int *oy)
{
    if (sPack.x + w > GF_TEX_W)
        sPack.x = 0, sPack.y += sPack.shelf + 1, sPack.shelf = 0;
    if (w > GF_TEX_W || sPack.y + h > GF_TEX_H)
        return false;
    *ox = sPack.x, *oy = sPack.y;
    sPack.x += w + 1;
    sPack.shelf = h > sPack.shelf ? h : sPack.shelf;
    return true;
}

static void PutTexel(u16 *tex, int texW, u32 tx, u32 ty, uint16 c)
{
    const u32 o = (((ty >> 3) * (texW >> 3) + (tx >> 3)) << 6) | (tx & 1) | ((ty & 1) << 1) | ((tx & 2) << 1) | ((ty & 2) << 2) | ((tx & 4) << 2)
                  | ((ty & 4) << 3);
    tex[o] = (u16)(((c >> 11) << 11) | (((c >> 6) & 31) << 6) | ((c & 31) << 1) | 1);
}

static bool Light(uint16 c) // the letter's own pixels (not its edge)
{
    const int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
    return (r > g ? (r > b ? r : b) : (g > b ? g : b)) > 128;
}

// Copies frame f's pixels (part 0: all, 1: the light ones in white, 2: the dark ones) to the texture; false if it is full
static bool CopyToGlyphTex(const SpriteFrame &f, const uint16 *pal, int part, Tex3DS_SubTexture *sub)
{
    int ox, oy;
    if (!PackRect(f.width, f.height, &ox, &oy))
        return false;
    u16 *tex               = sGlyphPixels;
    const GFXSurface &surf = gfxSurface[f.sheetID];
    for (int y = 0; y < f.height; ++y)
        for (int x = 0; x < f.width; ++x) {
            const uint8 index = surf.pixels[(f.sprY + y) * surf.width + f.sprX + x];
            if (!index)
                continue;
            const uint16 c = pal[index];
            if (part == 1 && Light(c))
                PutTexel(tex, GF_TEX_W, ox + x, oy + y, 0xFFFF);
            else if (part == 2 && !Light(c))
                PutTexel(tex, GF_TEX_W, ox + x, oy + y, c);
            else if (part == 0)
                PutTexel(tex, GF_TEX_W, ox + x, oy + y, c);
        }
    *sub = { (u16)f.width, (u16)f.height, ox / (float)GF_TEX_W, 1 - oy / (float)GF_TEX_H, (ox + f.width) / (float)GF_TEX_W,
             1 - (oy + f.height) / (float)GF_TEX_H };
    return true;
}

static const SpriteFrame *FrameOf(uint16 id, int anim, int frame)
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

// A font animation's letters (each frame names its character); returns how many
static int CopyGameGlyphs(int set, uint16 id, int anim, const uint16 *pal)
{
    if (id >= SPRFILE_COUNT)
        return 0;
    const SpriteAnimation &sa = spriteAnimationList[id];
    if (!sa.animations || !sa.frames || anim >= sa.animCount)
        return 0;
    int n = 0;
    for (int i = 0; i < sa.animations[anim].frameCount; ++i) {
        const uint16 ch = sa.frames[sa.animations[anim].frameListOffset + i].unicodeChar;
        if (ch < GF_FIRST || ch >= GF_FIRST + GF_COUNT || sGlyph[set][ch - GF_FIRST].has)
            continue;
        GameGlyph &g         = sGlyph[set][ch - GF_FIRST];
        const SpriteFrame *f = FrameOf(id, anim, i);
        if (!f) {
            if (ch == ' ')
                g.has = true, g.w = 4;
            continue;
        }
        if (!CopyToGlyphTex(*f, pal, 1, &g.body))
            return n;
        g.hasEdge = CopyToGlyphTex(*f, pal, 2, &g.edge);
        g.w = f->width, g.h = f->height, g.px = f->pivotX, g.py = f->pivotY, g.has = true;
        ++n;
    }
    return n;
}

static void CopyMenuArt(int id, const SpriteFrame *f, const uint16 *pal)
{
    ArtFrame &a = sMenuArt[id];
    if (!f || !CopyToGlyphTex(*f, pal, 0, &a.sub))
        return;
    a.w = f->width, a.h = f->height, a.px = f->pivotX, a.py = f->pivotY;
    a.img.tex    = &sGlyphTex;
    a.img.subtex = &a.sub;
}

// The texture is built in a linear buffer and copied to VRAM, then the buffer is freed: in the linear heap its 256 KB
// left the Old 3DS 2.39 MB at boot, short of the GPU renderer's atlases and vertex buffers (it fell back to the CPU,
// "GPU INIT", from v0.5.4). In linear memory as before when VRAM has no room.
static void LoadGameFont()
{
    const u32 bytes = GF_TEX_W * GF_TEX_H * 2;
    const bool vram = C3D_TexInitVRAM(&sGlyphTex, GF_TEX_W, GF_TEX_H, GPU_RGBA5551);
    if (!vram && !C3D_TexInit(&sGlyphTex, GF_TEX_W, GF_TEX_H, GPU_RGBA5551))
        return;
    sGlyphPixels = vram ? (u16 *)linearAlloc(bytes) : (u16 *)sGlyphTex.data;
    if (!sGlyphPixels) {
        C3D_TexDelete(&sGlyphTex);
        memset(&sGlyphTex, 0, sizeof(sGlyphTex));
        return;
    }
    memset(sGlyphPixels, 0, bytes);
    static uint16 pal[256];
    int letters[GS_COUNT] = {};
    const uint16 font = LoadSpriteAnimation("UI/SmallFont.bin", SCOPE_STAGE);
    if (SheetPalette("UI/SmallFont.bin", pal))
        letters[GS_SMALLFONT] = CopyGameGlyphs(GS_SMALLFONT, font, 0, pal);
    const uint16 elements = LoadSpriteAnimation("UI/UIElements.bin", SCOPE_STAGE);
    if (SheetPalette("UI/UIElements.bin", pal)) {
        CopyMenuArt(MART_HEADBAR, FrameOf(elements, 0, 0), pal);
        for (int i = 0; i < 4; ++i) CopyMenuArt(MART_ARROW + i, FrameOf(elements, 2, i), pal);
        letters[GS_LETTERS] = CopyGameGlyphs(GS_LETTERS, elements, 4, pal);
        letters[GS_MEDIUM]  = CopyGameGlyphs(GS_MEDIUM, elements, 3, pal);
        letters[GS_SLIM]    = CopyGameGlyphs(GS_SLIM, elements, 5, pal);
    }
    const uint16 headings = LoadSpriteAnimation("UI/HeadingsEN.bin", SCOPE_STAGE);
    if (SheetPalette("UI/HeadingsEN.bin", pal))
        for (int i = 0; i < 2; ++i) CopyMenuArt(MART_HEADING + i, FrameOf(headings, 5 + i, 0), pal);
    if (vram) {
        GSPGPU_FlushDataCache(sGlyphPixels, bytes);
        C3D_SyncTextureCopy((u32 *)sGlyphPixels, 0, (u32 *)sGlyphTex.data, 0, bytes, 8); // a plain copy (CopyToVram)
        // It may still be reading the buffer on return: freed at once, LoadAchIcons got the same memory and cleared it
        // before the copy was done, and the production builds (no log write in between) had no letters (v0.5.5-v0.5.6)
        C3DPresent::StagingWait();
        linearFree(sGlyphPixels);
    }
    else
        C3D_TexFlush(&sGlyphTex);
    sGlyphPixels = NULL;
    C3D_TexSetFilter(&sGlyphTex, GPU_NEAREST, GPU_NEAREST);
    sGameFont = letters[GS_SMALLFONT] > 60;
    DEV_LOG("game letters %d/%d/%d/%d, texture to row %d, heading bar %dx%d, heading %dx%d, slim A %dx%d, small a %dx%d", letters[0],
            letters[1], letters[2], letters[3], sPack.y + sPack.shelf, sMenuArt[MART_HEADBAR].w, sMenuArt[MART_HEADBAR].h,
            sMenuArt[MART_HEADING].w, sMenuArt[MART_HEADING].h, sGlyph[GS_SLIM]['A' - GF_FIRST].w, sGlyph[GS_SLIM]['A' - GF_FIRST].h,
            sGlyph[GS_SMALLFONT]['a' - GF_FIRST].w, sGlyph[GS_SMALLFONT]['a' - GF_FIRST].h);
}

// The achievements' pictures (tools/achievements: the PS4 version's trophy icons), 48 px for the opened one and the
// notice, 24 px for the rows, in one RGB565 texture of 256x256 (128 KB): 48 px five a row from the top, 24 px ten a row
// under them. Built in a linear buffer and copied to VRAM as the game font (the linear heap is short on the Old 3DS).
namespace AchIcons
{
#include "RSDK/Dev/CTR/AchIcons.inc"
}
enum { AI_TEX = 256, AI_BIG = 48, AI_SMALL = 24, AI_SMALL_Y = 4 * AI_BIG };
static C3D_Tex sAchTex;
static Tex3DS_SubTexture sAchSub[2][AchIcons::ACH_ICONS]; // [0] 48 px, [1] 24 px
static bool sAchIcons;

static void LoadAchIcons()
{
    const u32 bytes = AI_TEX * AI_TEX * 2;
    const bool vram = C3D_TexInitVRAM(&sAchTex, AI_TEX, AI_TEX, GPU_RGB565);
    if (!vram && !C3D_TexInit(&sAchTex, AI_TEX, AI_TEX, GPU_RGB565))
        return;
    u16 *tex = vram ? (u16 *)linearAlloc(bytes) : (u16 *)sAchTex.data;
    if (!tex) {
        C3D_TexDelete(&sAchTex);
        memset(&sAchTex, 0, sizeof(sAchTex));
        return;
    }
    memset(tex, 0, bytes);
    for (int i = 0; i < AchIcons::ACH_ICONS; ++i)
        for (int k = 0; k < 2; ++k) {
            const int size = k ? AI_SMALL : AI_BIG, per = AI_TEX / size;
            const int ox = (i % per) * size, oy = (k ? AI_SMALL_Y : 0) + (i / per) * size;
            const uint16 *src = k ? AchIcons::kAchIcon24[i] : AchIcons::kAchIcon48[i];
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x) {
                    const u32 tx = ox + x, ty = oy + y; // 8x8 tiles, Morton order inside (as LoadArt)
                    const u32 o  = (((ty >> 3) * (AI_TEX >> 3) + (tx >> 3)) << 6) | (tx & 1) | ((ty & 1) << 1) | ((tx & 2) << 1)
                                  | ((ty & 2) << 2) | ((tx & 4) << 2) | ((ty & 4) << 3);
                    tex[o] = src[y * size + x];
                }
            sAchSub[k][i] = { (u16)size, (u16)size, ox / (float)AI_TEX, 1 - oy / (float)AI_TEX, (ox + size) / (float)AI_TEX,
                              1 - (oy + size) / (float)AI_TEX };
        }
    if (vram) {
        GSPGPU_FlushDataCache(tex, bytes);
        C3D_SyncTextureCopy((u32 *)tex, 0, (u32 *)sAchTex.data, 0, bytes, 8);
        C3DPresent::StagingWait(); // the copy may still be reading `tex` (LoadGameFont)
        linearFree(tex);
    }
    else
        C3D_TexFlush(&sAchTex);
    C3D_TexSetFilter(&sAchTex, GPU_LINEAR, GPU_LINEAR);
    sAchIcons = true;
    DEV_LOG("achievement icons: %d, in %s", AchIcons::ACH_ICONS, vram ? "VRAM" : "linear memory");
}

// The next character of UTF-8 text (Latin-1 range; others are '?')
static unsigned NextChar(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned c             = *s++;
    if (c >= 0xC0 && c < 0xE0 && (*s & 0xC0) == 0x80)
        c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
    else if (c >= 0x80) {
        while ((*s & 0xC0) == 0x80) ++s;
        c = '?';
    }
    *p = (const char *)s;
    return c;
}

// The letter of a set, or of the next one that has it: the capitals have no lower case, the medium and slim ones no
// digits (the small capitals twice as large, as the Vita), and an accent a set lacks is its plain letter (the sheets'
// accented frames are not Latin-1); else the small font's. *scale is multiplied by the size change.
static const GameGlyph *GameGlyphOf(int set, unsigned c, float *scale = NULL)
{
    if (c >= 0xC0 && c <= 0xFF && !(c >= GF_FIRST && c < GF_FIRST + GF_COUNT && sGlyph[set][c - GF_FIRST].has)) {
        static const char kBase[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";
        c = (unsigned char)kBase[c - 0xC0];
    }
    if (set != GS_SMALLFONT && c >= 'a' && c <= 'z')
        c -= 32;
    for (;;) {
        if (c >= GF_FIRST && c < GF_FIRST + GF_COUNT && sGlyph[set][c - GF_FIRST].has)
            return &sGlyph[set][c - GF_FIRST];
        if (set == GS_MEDIUM || set == GS_SLIM) {
            set = GS_LETTERS;
            if (scale)
                *scale *= 2;
        }
        else if (set == GS_LETTERS)
            set = GS_SMALLFONT;
        else
            return sGlyph[GS_SMALLFONT]['?' - GF_FIRST].has ? &sGlyph[GS_SMALLFONT]['?' - GF_FIRST] : NULL;
    }
}

static float GameAdvance(const GameGlyph *g, unsigned c, int set) { return !g || c == ' ' || !g->h ? 4 : g->w + (set == GS_MEDIUM ? -1 : 0); }

static float GameTextW(const char *s, int set, float scale = 1)
{
    float w = 0;
    for (const char *p = s; *p;) {
        const unsigned c   = NextChar(&p);
        float k            = scale;
        const GameGlyph *g = GameGlyphOf(set, c, &k);
        w += GameAdvance(g, c, set) * k;
    }
    return w;
}

// `s` in the game's letters, centred on cy (the letters' pivots), from x (or centred on it, or ending at it)
static float GameText(const char *s, float x, float cy, int set, u32 col, u32 align = 0, float z = 0.5f, float scale = 1);

// A row's name from x, made smaller when it would reach `right` (its value and the value's arrows; long names in some
// languages, PROFUNDIDAD 3D)
static void GameTextFit(const char *s, float x, float right, float cy, int set, u32 col, float z)
{
    const float w = GameTextW(s, set), room = right - x;
    GameText(s, x, cy, set, col, 0, z, w > room && w > 0 ? (room / w < 0.6f ? 0.6f : room / w) : 1);
}

static float GameText(const char *s, float x, float cy, int set, u32 col, u32 align, float z, float scale)
{
    const float w = GameTextW(s, set, scale);
    if (align & C2D_AlignCenter)
        x -= w / 2;
    else if (align & C2D_AlignRight)
        x -= w;
    x += ShearDx(x, cy);
    // Whole pixels: at half a pixel the GPU's nearest sampling doubles some columns of the letters and drops others
    x  = floorf(x + 0.5f);
    cy = floorf(cy + 0.5f);
    // The edge through a tint that changes nothing (blend 0): one mode for both images, so citro2d does not flush its
    // batch at every letter
    C2D_ImageTint tint, keep;
    C2D_PlainImageTint(&tint, col, 1);
    C2D_PlainImageTint(&keep, col, 0);
    for (const char *p = s; *p;) {
        const unsigned c   = NextChar(&p);
        float k            = scale;
        const GameGlyph *g = GameGlyphOf(set, c, &k);
        if (g && c != ' ' && g->h) {
            C2D_Image img = { &sGlyphTex, &g->body };
            if (g->hasEdge)
                C2D_DrawImageAt({ &sGlyphTex, &g->edge }, x, cy + g->py * k, z, &keep, k, k);
            C2D_DrawImageAt(img, x, cy + g->py * k, z + 0.001f, &tint, k, k);
        }
        x += GameAdvance(g, c, set) * k;
    }
    return w;
}

void BottomUi::LoadArtAtBoot()
{
    // Once the game config (and with it the global palette rows the HUD uses) is loaded and before the first scene:
    // the four sprite files, kept for the whole game (global scope; the stages that load them get the same entry),
    // so the GAME tab has the game's art on the title screen and in the menus too. A few hundred KB of the STG pool.
    LoadSpriteAnimation("Global/HUD.bin", SCOPE_GLOBAL);
    LoadSpriteAnimation("Global/Ring.bin", SCOPE_GLOBAL);
    LoadSpriteAnimation("Global/ItemBox.bin", SCOPE_GLOBAL);
    LoadSpriteAnimation("Global/SuperButtons.bin", SCOPE_GLOBAL);
    LoadArt(globalPalette[0]); // no scene has set the palette yet: the game config's global rows, where the HUD's are
    LoadEmeraldArt();
    LoadSpinnerArt();
    LoadGameFont();
    LoadAchIcons();
    DEV_LOG("hud art at boot: %s, emeralds %s, spinner %d frames", sArtReady ? "ready" : "NOT READY", sEmeraldReady ? "ready" : "NOT READY", sSpinCount);
}

// Frame `id` drawn as the game does at (x, y): its pivot from there, `s` times its size.
static void DrawArt(int id, float x, float y, float s, float z)
{
    const ArtFrame &a = sArt[id];
    x += ShearDx(x, y + (a.py + a.h / 2.0f) * s); // in a slanted box: along its slant, as the text
    C2D_DrawImageAt(a.img, x + a.px * s, y + a.py * s, z, NULL, s, s);
}

// HUD_DrawNumbersBase10: the digits from the right, 8 px apart, the last one at (x, y); `digits` 0: as many as needed.
static void DrawNumber(int value, int digits, float x, float y, float s, float z)
{
    if (value < 0)
        value = 0;
    if (!digits)
        for (int v = value; v > 0 || !digits; v /= 10)
            ++digits;
    for (int d = 1; digits--; d *= 10, x -= 8 * s)
        DrawArt(ART_DIGIT + value / d % 10, x, y, s, z);
}

// Where a number's last digit goes for its right edge at `right` and its bottom at `bottom`.
static void NumberAnchor(float right, float bottom, float s, float *x, float *y)
{
    const ArtFrame &d = sArt[ART_DIGIT];
    *x = right - (d.px + d.w) * s;
    *y = bottom - (d.py + d.h) * s;
}

// ---- the row of picked item boxes (under the emeralds)
// Each box opened shows its icon for ITEM_SHOW_MS; a power that lasts (a shield, invincibility, speed shoes, the hyper
// ring, super) keeps it as long as the player has it. Oldest on the left; a full row drops its oldest.
enum { ITEM_ROW = 8, ITEM_SHOW_MS = 2000 };
enum { IT_RING, IT_BLUE, IT_BUBBLE, IT_FIRE, IT_LIGHTNING, IT_INVINCIBLE, IT_SNEAKERS, IT_HYPERRING = 11, IT_SUPER = 14 }; // ITEMBOX_*
static struct {
    int type;
    u64 since; // osGetTime()
} sItems[ITEM_ROW];
static int sItemCount;
static bool sItemsReset = true; // after a scene load: the boxes already open are not news

static bool ItemIsShield(int t) { return t >= IT_BLUE && t <= IT_LIGHTNING; }
static bool ItemLasts(int t) { return ItemIsShield(t) || t == IT_INVINCIBLE || t == IT_SNEAKERS || t == IT_HYPERRING || t == IT_SUPER; }

static void ItemRemove(int i)
{
    for (; i + 1 < sItemCount; ++i)
        sItems[i] = sItems[i + 1];
    --sItemCount;
}

// Every frame: the boxes opened since the last frame join the row (a lasting power replaces its older icon).
static void PollItems()
{
    int got[4];
    const int n   = PortGame_PollItems(got, 4, sItemsReset);
    sItemsReset   = false;
    for (int k = 0; k < n; ++k) {
        const int t = got[k];
        DEV_LOG("item box: %d", t);
        if (t < 0 || t >= ITEM_TYPES)
            continue;
        if (ItemLasts(t))
            for (int i = sItemCount - 1; i >= 0; --i)
                if (sItems[i].type == t || (ItemIsShield(t) && ItemIsShield(sItems[i].type)))
                    ItemRemove(i);
        if (sItemCount == ITEM_ROW)
            ItemRemove(0);
        sItems[sItemCount].type    = t;
        sItems[sItemCount++].since = osGetTime();
        sDirty                     = true;
    }
}

// Drops the icons whose time is over: ITEM_SHOW_MS for all, longer for a power the player still has.
static void ExpireItems(const PortGameInfo &gi)
{
    const u64 now = osGetTime();
    for (int i = sItemCount - 1; i >= 0; --i) {
        const int t     = sItems[i].type;
        bool active     = false;
        if (ItemIsShield(t))
            active = gi.shield == t; // SHIELD_BLUE..SHIELD_LIGHTNING follow ITEMBOX_BLUESHIELD..LIGHTNINGSHIELD
        else if (t == IT_INVINCIBLE)
            active = gi.invincible > 0;
        else if (t == IT_SNEAKERS)
            active = gi.speedShoes > 0;
        else if (t == IT_HYPERRING)
            active = gi.hyperRing;
        else if (t == IT_SUPER)
            active = gi.super;
        if (!gi.playerValid || (!active && now - sItems[i].since >= ITEM_SHOW_MS))
            ItemRemove(i);
    }
}

// The game's Super prompt, here while the top screen's HUD is hidden (TOP HUD on AUTO or HIDDEN): 0 no, 1 dimmed, 2 lit
static int SuperShown(const PortGameInfo &gi) { return Port::hud != 0 && !NetPlay::Playing() ? gi.superReady : 0; }

static bool Flash() { return (svcGetSystemTick() / (SYSCLOCK_ARM11 * 8 / 60)) & 1; } // the HUD's 8-frame blink

// A stat box's frame, in its colour (MANIA: tint i).
static void BoxFrame(int i, float x, float y, float w, float h)
{
    Panel(x, y, 0.3f, w, h, T().multi ? CellEdge(i) : T().boxEdge, T().multi ? CellFill(i) : T().boxFill, 1);
}

// The game's label sprite at the box's top left (1x).
static void BoxLabel(int id, float x, float y) { DrawArt(id, x + 7 - sArt[id].px, y + 5 - sArt[id].py, 1, 0.33f); }

enum { ART_SCALE = 2 };

// TIME as the HUD lays it out (HUD_Draw): the marks at +52,-2 from the label, the hundredths' last digit at +97,+14,
// the seconds 9 px left of the hundredths, the minutes 9 px left of the seconds.
static void DrawTimeBox(int i, float x, float y, float w, float h, bool inStage)
{
    BoxFrame(i, x, y, w, h);
    BoxLabel(sceneInfo.minutes == 9 && Flash() ? ART_TIME_RED : ART_TIME, x, y);
    if (!inStage)
        return;
    const float s = ART_SCALE;
    float ox, oy; // the HUD's time position
    NumberAnchor(x + w - 8, y + h - 5, s, &ox, &oy);
    ox -= 97 * s, oy -= 14 * s;
    DrawArt(ART_MARKS, ox + 52 * s, oy - 2 * s, s, 0.33f);
    DrawNumber(sceneInfo.milliseconds, 2, ox + 97 * s, oy + 14 * s, s, 0.33f);
    DrawNumber(sceneInfo.seconds, 2, ox + (97 - 25) * s, oy + 14 * s, s, 0.33f);
    DrawNumber(sceneInfo.minutes, sceneInfo.minutes > 9 ? 2 : 1, ox + (97 - 50) * s, oy + 14 * s, s, 0.33f);
}

static struct {
    float x, y, w, h;
    bool shown;
    int8 m, sec, ms;
} sTimeBox; // the GAME tab's TIME box as last drawn, for DrawInTopFrame

// RINGS: a ring, the label (red every other 8 frames at none, as the HUD), the count.
static void DrawRingsBox(float x, float y, float w, float h, bool inStage, int rings)
{
    const float s = ART_SCALE;
    float nx, ny;
    BoxFrame(2, x, y, w, h);
    DrawArt(ART_RING, x + 8 - sArt[ART_RING].px * s, y + (h - sArt[ART_RING].h * s) / 2 - sArt[ART_RING].py * s, s, 0.33f);
    DrawArt(inStage && !rings && Flash() ? ART_RINGS_RED : ART_RINGS, x + 50 - sArt[ART_RINGS].px, y + 5 - sArt[ART_RINGS].py, 1, 0.33f);
    NumberAnchor(x + w - 8, y + h - 5, s, &nx, &ny);
    if (inStage)
        DrawNumber(rings, 0, nx, ny, s, 0.33f);
}

static struct {
    float x, y, w, h;
    bool shown, flash;
} sRingsBox; // the RINGS box as last drawn: at none its label blinks faster than the full redraws, DrawInTopFrame keeps it

static void StatBox(int i, float x, float y, float w, float h, const char *label, const char *value, u32 valueCol)
{
    Panel(x, y, 0.3f, w, h, T().multi ? CellEdge(i) : T().boxEdge, T().multi ? CellFill(i) : T().boxFill, 1);
    Text(Tr(label), x + 7, y + 4, 0.42f, T().dim, 0, 0.32f);
    Text(value, x + w - 8, y + 15, 0.85f, valueCol, C2D_AlignRight, 0.32f);
}

static void Tail(const char *s, float x, float y, float scale, u32 align);

static void DrawGameTab()
{
    PortGameInfo gi;
    PortGame_GetInfo(&gi);
    char line[64];
    float y = HEADER_H + 6;

    // Where: the scene's name from the scene list, and the mode
    // Only where one plays (stages, the Special Stages, the bonus games, the extras): the scene lists' categories 1-6;
    // 0 is Presentation (logos, title, menus), 7 the cutscenes and 8 the videos.
    const bool playing = sceneInfo.activeCategory >= 1 && sceneInfo.activeCategory <= 6;
    const char *scene  = sceneInfo.listData && playing ? sceneInfo.listData[sceneInfo.listPos].name : "";
    snprintf(line, sizeof(line), "%s", scene);
    for (char *c = line; *c; ++c)
        *c = (char)toupper((unsigned char)*c);
    Tail(line, 10, y, 0.62f, 0);
    Text(line, 10, y, 0.62f, T().accent);
    static const char *const kModes[] = { "MANIA MODE", "ENCORE MODE", "TIME ATTACK", "COMPETITION" };
    const char *mode = gi.gameMode >= 0 && gi.gameMode < 4 ? Tr(kModes[gi.gameMode]) : "";
    Tail(mode, W - 10, y + 3, 0.45f, C2D_AlignRight);
    Text(mode, W - 10, y + 3, 0.45f, T().dim, C2D_AlignRight);
    y += 20;

    // Who
    const char *lead = CharName(gi.character), *side = CharName(gi.sidekick);
    if (lead && side)
        snprintf(line, sizeof(line), "%s & %s", lead, side);
    else
        snprintf(line, sizeof(line), "%s", lead ? lead : ""); // nobody (the title screen): nothing
    Tail(line, 10, y, 0.5f, 0);
    Text(line, 10, y, 0.5f, Rgb(100, 220, 255));
    if (gi.saveSlot >= 0)
        snprintf(line, sizeof(line), "%s %d", Tr("SAVE"), gi.saveSlot + 1);
    else
        snprintf(line, sizeof(line), "%s", Tr("NO SAVE"));
    Tail(line, W - 10, y + 1, 0.45f, C2D_AlignRight);
    Text(line, W - 10, y + 1, 0.45f, T().dim, C2D_AlignRight);
    y += 20;

    // Time, rings, score, lives: with the game's HUD art once a stage has loaded it, else in the system font
    const bool inStage = gi.playerValid;
    sTimeBox.shown     = false;
    sRingsBox.shown    = false;
    if (LoadArt()) {
        const float bw = (W - 24) / 2.0f, bh = 50, s = ART_SCALE;
        float nx, ny;
        DrawTimeBox(0, 8, y, bw, bh, inStage);
        sTimeBox = { 8, y, bw, bh, inStage, (int8)sceneInfo.minutes, (int8)sceneInfo.seconds, (int8)sceneInfo.milliseconds };
        const float rx = 16 + bw;
        DrawRingsBox(rx, y, bw, bh, inStage, gi.rings);
        sRingsBox = { rx, y, bw, bh, inStage, Flash() };
        y += bh + 6;
        BoxFrame(1, 8, y, bw, bh);
        BoxLabel(ART_SCORE, 8, y);
        NumberAnchor(8 + bw - 8, y + bh - 5, s, &nx, &ny);
        if (inStage)
            DrawNumber(gi.score, 0, nx, ny, s, 0.33f);
        // LIVES: the head (Sonic's until a character is known) and the "x" as the HUD places them; the count right-aligned
        // like the rings above it
        BoxFrame(3, rx, y, bw, bh);
        auto headOf = [](int id) {
            int h = -1;
            for (int c = id; c > 0; c >>= 1)
                ++h;
            return h < 0 || h >= 5 ? 0 : h;
        };
        if (gi.teamCount > 0) {
            // Encore: what the HUD shows in place of the lives: the leader's and the buddy's heads, then the stock as
            // small letters; in a row, shrunk to fit the box when there are too many for it at full size
            const float gap = 4, avail = bw - 16;
            auto frameOf = [&](int i) {
                const int h = headOf(gi.team[i]);
                return i >= 2 && sArt[ART_STOCK + h].w > 0 ? ART_STOCK + h : ART_LIFE + h;
            };
            float total = 0;
            for (int i = 0; i < gi.teamCount; ++i)
                total += sArt[frameOf(i)].w * s + (i ? gap : 0);
            const float k  = total > avail ? avail / total : 1.0f;
            const float hs = s * k;
            float hx       = rx + 8;
            for (int i = 0; i < gi.teamCount; ++i) {
                const int id       = frameOf(i);
                const ArtFrame &hf = sArt[id];
                DrawArt(id, hx - hf.px * hs, y + (bh - hf.h * hs) / 2 - hf.py * hs, hs, 0.33f);
                hx += hf.w * hs + gap * k;
            }
        }
        else {
            const int head     = headOf(gi.character);
            const ArtFrame &hf = sArt[ART_LIFE + head];
            const float lx = rx + 10 - hf.px * s, ly = y + (bh - hf.h * s) / 2 - hf.py * s;
            DrawArt(ART_LIFE + head, lx, ly, s, 0.33f);
            DrawArt(ART_X, lx, ly, s, 0.33f);
            NumberAnchor(rx + bw - 8, y + bh - 5, s, &nx, &ny);
            if (inStage)
                DrawNumber(gi.lives, 0, nx, ny, s, 0.33f);
        }
        y += bh + 8;
    }
    else {
        const float bw = (W - 24) / 2.0f, bh = 40;
        snprintf(line, sizeof(line), "%d'%02d\"%02d", sceneInfo.minutes, sceneInfo.seconds, sceneInfo.milliseconds);
        StatBox(0, 8, y, bw, bh, "TIME", inStage ? line : "-", T().text);
        snprintf(line, sizeof(line), "%d", gi.rings);
        StatBox(2, 16 + bw, y, bw, bh, "RINGS", inStage ? line : "-", inStage && !gi.rings ? Rgb(240, 100, 100) : Rgb(255, 215, 0));
        y += bh + 6;
        snprintf(line, sizeof(line), "%d", gi.score);
        StatBox(1, 8, y, bw, bh, "SCORE", inStage ? line : "-", T().text);
        snprintf(line, sizeof(line), "%d", gi.teamCount > 0 ? gi.teamCount : gi.lives);
        StatBox(3, 16 + bw, y, bw, bh, gi.teamCount > 0 ? "TEAM" : "LIVES", inStage ? line : "-", Rgb(110, 220, 130));
        y += bh + 8;
    }

    // Chaos emeralds of the save, in the game's order
    Tail(Tr("EMERALDS"), 10, y + 3, 0.42f, 0);
    Text(Tr("EMERALDS"), 10, y + 3, 0.42f, T().dim);
    static const u32 kEmerald[7] = { Rgb(60, 200, 90),  Rgb(240, 210, 60), Rgb(70, 120, 240), Rgb(170, 90, 220),
                                     Rgb(190, 195, 205), Rgb(80, 220, 230), Rgb(235, 70, 70) };
    for (int i = 0; i < 7; ++i) {
        // Right-aligned with the boxes above (the label is longer in some languages); the save select's icons are 24 px
        // wide at twice their size
        const float ex = W - 8 - 12 - (6 - i) * 26, ey = y + 8;
        const bool got = gi.emeralds > 0 && (gi.emeralds & (1 << i));
        if (sEmeraldReady) { // the save select's: each one, or the empty slot, centred on its place
            const ArtFrame &a = sEmerald[got ? i : 7];
            C2D_DrawImageAt(a.img, ex - a.w, ey - a.h, 0.3f, NULL, 2, 2);
            continue;
        }
        const u32 col = got ? kEmerald[i] : T().tabOffEdge;
        C2D_DrawTriangle(ex, ey - 7, col, ex - 7, ey, col, ex + 7, ey, col, 0.3f);
        C2D_DrawTriangle(ex - 7, ey, col, ex + 7, ey, col, ex, ey + 7, col, 0.3f);
    }
    y += 20;

    // The item boxes picked (PollItems), their icons in a row at twice their size
    ExpireItems(gi);
    if (sArtReady) {
        // The Super prompt at the right end, as on the top screen: the button (half seen until it does something), the icon
        const int super = SuperShown(gi);
        if (super && sArt[ART_SUPER].w > 0 && sArt[ART_SUPER_KEY].w > 0) {
            const ArtFrame &icon = sArt[ART_SUPER], &key = sArt[ART_SUPER_KEY];
            const float ix = W - 8 - icon.w * ART_SCALE, kx = ix - 4 - key.w * ART_SCALE, iy = y - 2; // (the button is taller: whole on the screen)
            C2D_ImageTint half;
            C2D_AlphaImageTint(&half, 0.5f);
            C2D_DrawImageAt(icon.img, ix, iy, 0.33f, NULL, ART_SCALE, ART_SCALE);
            C2D_DrawImageAt(key.img, kx, iy + (icon.h - key.h) * ART_SCALE / 2.0f, 0.33f, super == 2 ? NULL : &half, ART_SCALE, ART_SCALE);
        }
        float x = 10;
        for (int i = super && sItemCount > 6 ? sItemCount - 6 : 0; i < sItemCount; ++i) { // (room for six beside it)
            const ArtFrame &a = sArt[ART_ITEM + sItems[i].type];
            if (!a.w)
                continue;
            DrawArt(ART_ITEM + sItems[i].type, x - a.px * ART_SCALE, y - a.py * ART_SCALE, ART_SCALE, 0.33f);
            x += a.w * ART_SCALE + 6;
        }
    }
}

// ---------------------------------------------------------------- OPTIONS tab

enum { OPT_FRAMES, OPT_FPS, OPT_DEPTH, OPT_CAMERA, OPT_HUD, OPT_LOADING, OPT_THEME, OPT_PLUS, OPT_EXTRAS, OPT_VIDEOS, OPT_ACCENT, OPT_COUNT }; // the renderer is DEBUG's; the language the game's
enum { OPT_W = 150, OPT_H = 30, OPT_PITCH = 34 };
// THEME opens a list over the page (the dropdown); its rows are hits OPT_LIST + i, a touch elsewhere OPT_LIST_OUT.
enum { OPT_LIST = 100, OPT_LIST_OUT = 99, LIST_ROW_H = 22 };
static bool sThemeOpen;

// The cells two to a row (slot i), the options' in their own order: THEME and ACCENT side by side
static void SlotRect(int i, float *x, float *y)
{
    *x = 8 + (i % 2) * 154;
    *y = HEADER_H + 8 + (i / 2) * OPT_PITCH;
}
static const unsigned char kOptSlot[OPT_COUNT] = { 0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 7 };
static void OptRect(int i, float *x, float *y) { SlotRect(kOptSlot[i], x, y); }

// FRAMES OFF: a warning sign at the right end of the FRAMES cell, its own hit (it explains, the rest of the cell
// changes the option as always)
enum { OPT_WARN = 98, WARN_W = 24 };
// Every cell's i (what the option does, in the information box) at its right end: hits OPT_INFO + i
enum { OPT_INFO = 200, INFO_W = 24 };

static bool FramesWarning() { return !Port::lock30 && !Port::frameSkip; }

static bool InsideWarning(int px, int py)
{
    float x, y;
    OptRect(OPT_FRAMES, &x, &y);
    return FramesWarning() && px >= x + OPT_W - INFO_W - WARN_W && px < x + OPT_W - INFO_W && py >= y && py < y + OPT_H;
}

// The option whose i is under (px, py), or -1
static int InfoUnder(int px, int py)
{
    for (int i = 0; i < OPT_COUNT; ++i) {
        float x, y;
        OptRect(i, &x, &y);
        if (px >= x + OPT_W - INFO_W && px < x + OPT_W && py >= y && py < y + OPT_H)
            return i;
    }
    return -1;
}

// The i in the manner of the cells it sits on (MANIA: the light tone of the cell's top edge, and the hard black shadow
// the panels cast down and right; the other themes: their cell line colour), white while pressed. A serif i, chunky
// as the menus' letters: a dot, a stem with a tab at the top and a foot. The pieces do not overlap.
static void DrawInfoSign(float cx, float cy, int tint, bool pressed, float z)
{
    const u32 c      = pressed ? Rgb(255, 255, 255)
                       : T().cut ? MixC(MixC(CellEdge(tint), CellFill(tint), 0.45f), 0xFFFFFFFF, 0.55f)
                                 : CellLine(tint);
    const u32 shadow = C2D_Color32(0, 0, 0, 110);
    struct Piece {
        float x, y, w, h;
    };
    const Piece p[] = {
        { cx - 1, cy - 8, 3, 3 },      // dot
        { cx - 3.5f, cy - 3.5f, 2.5f, 2 }, // tab
        { cx - 1, cy - 3.5f, 3, 8.5f }, // stem
        { cx - 4, cy + 5, 9, 2 },        // foot
    };
    for (const Piece &q : p) C2D_DrawRectSolid(q.x + 1, q.y + 1, z, q.w, q.h, shadow);
    for (const Piece &q : p) C2D_DrawRectSolid(q.x, q.y, z + 0.001f, q.w, q.h, c);
}

// The sign in the game's menus' manner: a flat yellow shape with a dark outline and a hard shadow down and right
static void DrawWarningSign(float cx, float cy, bool pressed, float z)
{
    const float h = 17, w = 19, top = cy - h / 2, bot = cy + h / 2;
    const u32 shadow = C2D_Color32(0, 0, 0, 150), edge = Rgb(20, 24, 48), fill = pressed ? Rgb(255, 236, 140) : Rgb(255, 200, 0);
    C2D_DrawTriangle(cx + 2, top + 2, shadow, cx - w / 2 + 2, bot + 2, shadow, cx + w / 2 + 2, bot + 2, shadow, z);
    C2D_DrawTriangle(cx, top - 1.5f, edge, cx - w / 2 - 2, bot + 1, edge, cx + w / 2 + 2, bot + 1, edge, z + 0.001f);
    C2D_DrawTriangle(cx, top + 1, fill, cx - w / 2 + 0.5f, bot - 0.5f, fill, cx + w / 2 - 0.5f, bot - 0.5f, fill, z + 0.002f);
    C2D_DrawRectSolid(cx - 1.25f, top + 5, z + 0.003f, 2.5f, 6, edge);
    C2D_DrawRectSolid(cx - 1.25f, bot - 4.5f, z + 0.003f, 2.5f, 2.5f, edge);
}

static void ShowInfo(const char *title, const char *const *lines, int count); // the information box (below)

// OPTIONS > VIDEOS tapped: how many are converted and, while some are not, how to convert them (on a PC)
static void ExplainVideos()
{
    static char status[96], fmt[96];
    const int n = VideoFiles::Converted(), all = VideoFiles::Count();
    if (n < 0)
        return;
    snprintf(fmt, sizeof(fmt), "%s", Tr("%d OF %d VIDEOS ARE CONVERTED FOR THE 3DS."));
    snprintf(status, sizeof(status), fmt, n, all);
    const char *lines[] = { status, Tr("THE OTHERS PLAY AT A FEW FRAMES A SECOND. CONVERT THEM ON A PC WITH TOOLS/CONVERT-VIDEOS.PY AND COPY "
                                       "ITS VIDEO FOLDER NEXT TO DATA.RSDK (SEE THE README).") };
    ShowInfo(Tr("VIDEOS"), lines, n < all ? 2 : 1);
}

// What FRAMES OFF does, in the information box
static void ExplainFramesOff()
{
    char title[64];
    snprintf(title, sizeof(title), "%s: %s", Tr("FRAMES"), Tr("OFF"));
    const char *lines[] = { Tr("THE GAME DRAWS EVERY PICTURE: WHERE THE CONSOLE CANNOT KEEP UP, IT RUNS SLOWER INSTEAD OF SKIPPING PICTURES."),
                            Tr("AUTO (THE DEFAULT) SKIPS A LATE PICTURE SO THE GAME KEEPS ITS SPEED; 30 FPS DRAWS EVERY OTHER ONE.") };
    ShowInfo(title, lines, 2);
}

static void OptValue(int i, char *o, unsigned cap, u32 *col)
{
    const u32 good = Rgb(110, 220, 130), dim = T().dim, warn = Rgb(240, 200, 80);
    switch (i) {
        case OPT_FRAMES:
            snprintf(o, cap, "%s", Tr(Port::lock30 ? "30 FPS" : Port::frameSkip ? "AUTO" : "OFF"));
            *col = Port::lock30 ? good : Port::frameSkip ? good : warn;
            break;
        case OPT_FPS: {
            static const char *const k[] = { "OFF", "TOP LEFT", "TOP RIGHT", "BOTTOM LEFT", "BOTTOM RIGHT" };
            snprintf(o, cap, "%s", Tr(k[Port::fps]));
            *col = Port::fps ? good : dim;
            break;
        }
        case OPT_HUD: {
            static const char *const k[] = { "SHOWN", "AUTO", "HIDDEN" };
            snprintf(o, cap, "%s", Tr(k[Port::hud]));
            *col = Port::hud == 2 ? warn : good;
            break;
        }
        case OPT_THEME:
            snprintf(o, cap, "%s", Tr(kThemeName[Port::theme >= 0 && Port::theme < UI_THEME_COUNT ? Port::theme : 0]));
            *col = T().accent;
            break;
        case OPT_ACCENT: // the classic theme's only
            snprintf(o, cap, "%s", Port::theme ? "-" : Tr(LookOf(0, Port::accent).name));
            *col = Port::theme ? dim : T().accent;
            break;
        case OPT_DEPTH: {
            static const char *const k[] = { "50 %", "75 %", "100 %", "150 %", "200 %" };
            snprintf(o, cap, "%s", k[Port::depth3d]);
            *col = Port::depth3d == 2 ? dim : good;
            break;
        }
        case OPT_EXTRAS:
            snprintf(o, cap, "%s", Tr(Port::extras ? "ON" : "OFF"));
            *col = Port::extras ? good : dim;
            break;
        case OPT_CAMERA:
            snprintf(o, cap, "%s", Tr(Port::cameraAhead ? "AHEAD" : "CLASSIC"));
            *col = Port::cameraAhead ? good : dim;
            break;
        case OPT_LOADING:
            snprintf(o, cap, "%s", Tr(Port::loadIcon ? "ICON" : "BAR"));
            *col = Port::loadIcon ? good : dim;
            break;
        case OPT_VIDEOS: { // converted / all (VideoFiles.cpp)
            const int n = VideoFiles::Converted(), all = VideoFiles::Count();
            if (n < 0) // being counted
                snprintf(o, cap, "-/%d", all);
            else
                snprintf(o, cap, "%d/%d", n, all);
            *col = n < 0 ? dim : n == all ? good : warn;
            break;
        }
        default: // OPT_PLUS: a change counts from the next start, until then in the warning colour
            snprintf(o, cap, "%s", Tr(Port::plus ? "ON" : "OFF"));
            *col = Port::plus != Port::PlusApplied() ? warn : Port::plus ? good : dim;
            break;
    }
}

static const char *const kOptName[OPT_COUNT] = { "FRAMES", "SHOW FPS", "3D DEPTH", "CAMERA", "TOP HUD", "LOADING", "THEME", "PLUS", "EXTRAS", "VIDEOS", "ACCENT" };
static const char *const kOptHelp[OPT_COUNT] = {
    "AUTO SKIPS A LATE PICTURE TO KEEP THE SPEED, 30 FPS DRAWS EVERY OTHER ONE, OFF DRAWS THEM ALL (THE GAME SLOWS DOWN IF IT CANNOT KEEP UP)",
    "FRAME RATE ON THE TOP SCREEN: L LOGIC, R RENDER (MS)",
    "HOW STRONG THE 3D EFFECT IS WITH THE SLIDER UP. 100 % IS THE DEFAULT; LOWER IS SOFTER, HIGHER IS STRONGER",
    "AHEAD MOVES THE VIEW AHEAD OF THE PLAYER AT HIGH SPEED AND BACK WHEN SLOWING DOWN",
    "AUTO HIDES THE GAME'S HUD WHILE THE GAME TAB SHOWS IT",
    "BAR: A BOX WITH WHAT IS LOADING AND A PROGRESS BAR ON THIS SCREEN. ICON: ONLY THE GAME'S OWN SPINNING BALL ON THE TOP SCREEN, AS THE ORIGINAL",
    "THE COLOURS OF THIS SCREEN",
    "MIGHTY, RAY AND ENCORE MODE, ONLY IF YOU OWN SONIC MANIA PLUS. IT CHANGES AT THE NEXT START",
    "A TAB WITH IMMORTAL, AIR JUMP, A CHARACTER CHOICE AND A STAGE SELECT",
    "HOW MANY OF THE INTRO AND ENDING VIDEOS ARE CONVERTED FOR THE 3DS. THEY ARE CONVERTED ON A PC: SEE THE README",
    "THE COLOURS OF THE CLASSIC THEME",
};
static int sLastOpt = -1;


// The dropdown's box: over the THEME cell, moved up when it would run off the screen.
static void ThemeListRect(float *x, float *y, float *w, float *h)
{
    OptRect(OPT_THEME, x, y);
    *w = 150;
    *h = UI_THEME_COUNT * LIST_ROW_H + 4;
    if (*y + *h > H - 4)
        *y = H - 4 - *h;
}

static int ThemeListHit(int px, int py)
{
    float x, y, w, h;
    ThemeListRect(&x, &y, &w, &h);
    if (px < x || px >= x + w || py < y + 2 || py >= y + h - 2)
        return OPT_LIST_OUT;
    return OPT_LIST + (int)((py - y - 2) / LIST_ROW_H);
}

static void DrawThemeList()
{
    float x, y, w, h;
    ThemeListRect(&x, &y, &w, &h);
    C2D_DrawRectSolid(0, HEADER_H, 0.6f, W, H - HEADER_H, C2D_Color32(0, 0, 0, 120));
    if (T().slant) { // MANIA MENU: as the game's dropdowns (UIChoice's list), straight, its rows level with the touch
        C2D_DrawRectSolid(x - 2, y - 2, 0.61f, w + 4, h + 4, T().noteEdge);
        C2D_DrawRectSolid(x, y, 0.615f, w, h, Rgb(0, 0, 0));
        sShear.on = false;
    }
    else
        Panel(x - 1, y - 1, 0.61f, w + 2, h + 2, T().popEdge, T().popFill, 1);
    for (int i = 0; i < UI_THEME_COUNT; ++i) {
        const Theme &t = LookOf(i, Port::accent);
        const float ry = y + 2 + i * LIST_ROW_H;
        const bool current = i == Port::theme, pressed = sPressed == OPT_LIST + i;
        if (pressed || current)
            C2D_DrawRectSolid(x + 2, ry, 0.63f, w - 4, LIST_ROW_H, T().slant ? (pressed ? T().pressEdge : Hex(0x1A2A60)) : pressed ? T().pressFill : T().cellFill);
        // The theme's own colours: its tab, its cells, its titles
        if (t.multi) // its four colours
            for (int k = 0; k < 4; ++k)
                C2D_DrawRectSolid(x + 6 + (k & 1) * 7, ry + 4 + (k >> 1) * 7, 0.64f, 7, 7, Hex(kMania[k]));
        else {
            C2D_DrawRectSolid(x + 6, ry + 4, 0.64f, 14, 14, t.tabOnEdge);
            C2D_DrawRectSolid(x + 8, ry + 6, 0.65f, 10, 10, t.cellFill);
            C2D_DrawRectSolid(x + 10, ry + 8, 0.66f, 6, 6, t.accent);
        }
        Text(Tr(kThemeName[i]), x + 27, ry + 4, 0.48f, current ? T().accent : T().text, 0, 0.67f);
    }
}

static void TapOption(int i)
{
    if (sThemeOpen) { // a row picks its theme; any touch closes the list
        if (i >= OPT_LIST && i < OPT_LIST + UI_THEME_COUNT)
            Port::theme = i - OPT_LIST;
        sThemeOpen = false;
        sLastOpt   = OPT_THEME;
        return;
    }
    if (i == OPT_WARN) {
        ExplainFramesOff();
        return;
    }
    if (i >= OPT_INFO && i < OPT_INFO + OPT_COUNT) { // an i: what the option does
        const char *lines[] = { Tr(kOptHelp[i - OPT_INFO]) };
        ShowInfo(Tr(kOptName[i - OPT_INFO]), lines, 1);
        return;
    }
    switch (i) {
        case OPT_FRAMES: // AUTO -> 30 FPS -> OFF -> AUTO
            if (Port::lock30)
                Port::lock30 = false, Port::frameSkip = false;
            else if (Port::frameSkip)
                Port::lock30 = true;
            else
                Port::frameSkip = true;
            break;
        case OPT_FPS: Port::fps = (Port::fps + 1) % 5; break;
        case OPT_HUD: Port::hud = (Port::hud + 1) % 3; break;
        case OPT_THEME: sThemeOpen = true; break;
        case OPT_ACCENT:
            if (!Port::theme)
                Port::accent = (Port::accent + 1) % ACCENT_COUNT;
            break;
        case OPT_DEPTH: Port::depth3d = (Port::depth3d + 1) % 5; break;
        case OPT_EXTRAS:
            Port::SetExtras(!Port::extras);
            if (!Port::extras)
                sPick = 0;
            break;
        case OPT_CAMERA: Port::cameraAhead = !Port::cameraAhead; break;
        case OPT_VIDEOS: ExplainVideos(); break;
        case OPT_LOADING: Port::loadIcon = !Port::loadIcon; break;
        default: Port::plus = !Port::plus; break; // OPT_PLUS
    }
    sLastOpt = i;
}

static void DrawOptionsTab()
{
    char val[32];
    for (int i = 0; i < OPT_COUNT; ++i) {
        float x, y;
        OptRect(i, &x, &y);
        const bool pressed = PressedLook(i);
        // MANIA: the colours run along the rows and shift by one each row, so no two neighbours match
        const int tint = kOptSlot[i] + kOptSlot[i] / 2;
        Panel(x, y, 0.3f, OPT_W, OPT_H, pressed ? T().pressEdge : CellEdge(tint), pressed ? T().pressFill : CellFill(tint), 1);
        if (!T().cut)
            C2D_DrawRectSolid(x + 1, y + 1, 0.32f, 148, 1, CellLine(tint));
        u32 col;
        OptValue(i, val, sizeof(val), &col);
        Text(Tr(kOptName[i]), x + 7, y + 3, 0.42f, T().text, 0, 0.33f);
        if (i == OPT_FPS && Port::fps) {
            // A little top screen with the counter's corner filled in, as sm-3ds shows it
            const float sx = x + 7, sy = y + 15, sw = 26, sh = 14;
            C2D_DrawRectSolid(sx, sy, 0.33f, sw, sh, T().dim);
            C2D_DrawRectSolid(sx + 1, sy + 1, 0.34f, sw - 2, sh - 2, T().loadBg);
            const int corner = Port::fps - 1;
            C2D_DrawRectSolid((corner & 1) ? sx + sw - 10 : sx + 2, (corner & 2) ? sy + sh - 6 : sy + 2, 0.35f, 8, 4, col);
            Text(val, sx + sw + 6, y + 15, 0.5f, col, 0, 0.33f);
        }
        else
            Text(val, x + 7, y + 15, 0.5f, col, 0, 0.33f);
        DrawInfoSign(x + OPT_W - INFO_W / 2.0f, y + OPT_H / 2.0f, tint, sPressed == OPT_INFO + i, 0.34f);
        if (i == OPT_FRAMES && FramesWarning()) // the sign, which opens what OFF means
            DrawWarningSign(x + OPT_W - INFO_W - WARN_W / 2.0f, y + OPT_H / 2.0f, sPressed == OPT_WARN, 0.34f);
    }
    // What an option does is behind its i (the information box). (The name and version that were under the options
    // made room for the sixth row: UPDATES has the version.)
    if (sThemeOpen)
        DrawThemeList();
}

// ---------------------------------------------------------------- UPDATES tab, the update prompt
// As in ../zelda-tmc-3ds (update_ui_3ds.inc): CHANNEL, AUTO UPDATE and the RELEASE found (tapped: its notes), the
// updater's status, one action button (check, download, a confirmation, cancel); the prompt raised by the check at
// boot (Updater_AutoPrompt) covers every tab until it is answered.

enum { UHIT_CHANNEL, UHIT_AUTO, UHIT_RELEASE, UHIT_ACTION, UHIT_PREV, UHIT_CLOSE, UHIT_NEXT };
enum { PHIT_LATER, PHIT_INSTALL, PHIT_NEWS, PHIT_PREV, PHIT_CLOSE, PHIT_NEXT };

static bool sUpdConfirm, sUpdNotes, sPromptNotes;
static unsigned sDrawnRevision = ~0u;
static const char *sUpdHint; // what the last tap did, when it did nothing visible

enum { NOTE_COLS = 42, NOTE_MAX = 256 };
static char sNotes[NOTE_MAX][NOTE_COLS + 1];
static unsigned sNoteCount, sNoteRevision = ~0u;

// The notes as shown: Update_FormatNotes' 42-column lines joined back into paragraphs (a bullet, a numbered item, a
// heading or a blank line starts one) and wrapped again to the box's width in the system font; a bullet's other lines
// start under its text. The box scrolls (a drag, the New 3DS's C-stick, PREV / NEXT a box at a time).
static const float NOTE_SCALE = 0.42f, NOTE_LINE_H = 13;
enum { WRAP_MAX = 520, WRAP_COLS = 95 };
static char sWrap[WRAP_MAX][WRAP_COLS + 1];
static bool sWrapHead[WRAP_MAX];
static float sWrapIndent[WRAP_MAX];
static unsigned sWrapCount, sWrapRevision = ~0u;
static float sWrapWidth = -1;
static float sNoteScroll;                         // pixels the notes are scrolled
static float sNoteBoxX, sNoteBoxY, sNoteBoxW, sNoteBoxH; // the box last drawn (where a drag scrolls it)
static int sNoteTouchY = -1;
static bool sNoteBar; // the touch is on the bar: the notes go where it points

static void UpperCopy(char *dst, unsigned cap, const char *src)
{
    unsigned n = 0;
    for (; src && *src && n + 1 < cap; ++src)
        dst[n++] = (char)toupper((unsigned char)*src);
    dst[n] = 0;
}

// The release's notes as lines of NOTE_COLS characters (Update_FormatNotes), loaded when the updater's data changes.
static void LoadNotes(const UpdateStatus &st)
{
    if (sNoteRevision == st.revision)
        return;
    static char body[12289];
    Updater_GetNotes(body, sizeof(body));
    sNoteCount    = Update_FormatNotes(body, sNotes, NOTE_MAX);
    sNoteRevision = st.revision;
    for (unsigned i = 0; i < sNoteCount; ++i)
        UpperCopy(sNotes[i], sizeof(sNotes[i]), sNotes[i]);
}

static float NoteCharW(char c)
{
    const charWidthInfo_s *i = fontGetCharWidthInfo(NULL, fontGlyphIndexFromCodePoint(NULL, (u8)c));
    return i ? i->charWidth * NOTE_SCALE : 6 * NOTE_SCALE;
}

static float NoteTextW(const char *s, int n)
{
    float w = 0;
    for (int i = 0; i < n; ++i) w += NoteCharW(s[i]);
    return w;
}

// One paragraph wrapped to `width`, its lines after the first `indent` pixels in
static void WrapPara(const char *t, int len, bool head, float width)
{
    float indent = 0;
    if (!head) {
        int lead = 0;
        if (len > 1 && t[0] == '-' && t[1] == ' ')
            lead = 2;
        else if (t[0] >= '0' && t[0] <= '9') {
            while (lead < len && t[lead] >= '0' && t[lead] <= '9') ++lead;
            lead = lead < len && t[lead] == '.' ? lead + 1 : 0;
            while (lead && lead < len && t[lead] == ' ') ++lead;
        }
        indent = NoteTextW(t, lead);
    }
    int off = 0;
    bool first = true;
    while (off < len && sWrapCount < WRAP_MAX) {
        const float lineW = width - (first ? 0 : indent);
        int end = off, i = off;
        while (i < len) {
            int j = i;
            while (j < len && t[j] == ' ') ++j;
            while (j < len && t[j] != ' ') ++j;
            if (j - off > WRAP_COLS || (end > off && NoteTextW(t + off, j - off) > lineW))
                break;
            end = i = j;
        }
        if (end == off) // a word wider than the line: cut it
            end = off + (len - off > WRAP_COLS ? WRAP_COLS : len - off);
        memcpy(sWrap[sWrapCount], t + off, end - off);
        sWrap[sWrapCount][end - off] = 0;
        sWrapHead[sWrapCount]        = head;
        sWrapIndent[sWrapCount++]    = first ? 0 : indent;
        first                        = false;
        off                          = end;
        while (off < len && t[off] == ' ') ++off;
    }
}

static void WrapNotes(float width)
{
    if (sWrapRevision == sNoteRevision && sWrapWidth == width)
        return;
    sWrapRevision = sNoteRevision, sWrapWidth = width, sWrapCount = 0;
    static char para[4096];
    int used     = 0;
    bool open    = false, lastBlank = true;
    auto flush = [&]() {
        if (used)
            WrapPara(para, used, false, width);
        used = 0, open = false;
    };
    auto blank = [&]() {
        if (!lastBlank && sWrapCount < WRAP_MAX)
            sWrap[sWrapCount][0] = 0, sWrapHead[sWrapCount] = false, sWrapIndent[sWrapCount++] = 0;
        lastBlank = true;
    };
    for (unsigned i = 0; i < sNoteCount; ++i) {
        const char *l   = sNotes[i];
        const bool head = l[0] == UPDATE_NOTES_HEADING;
        if (head)
            ++l;
        const int len = (int)strlen(l);
        if (!len) {
            flush();
            blank();
            continue;
        }
        const bool item = (l[0] == '-' && l[1] == ' ') || (l[0] >= '0' && l[0] <= '9' && strchr(l, '.') && strchr(l, '.') - l <= 2);
        if (head) {
            flush();
            blank(); // a blank line before a release's heading
            WrapPara(l, len, true, width);
            lastBlank = false;
            continue;
        }
        if (open && !item && used + len + 1 < (int)sizeof(para)) { // the line goes on the last paragraph
            para[used++] = ' ';
            memcpy(para + used, l, len);
            used += len;
            continue;
        }
        flush();
        memcpy(para, l, len < (int)sizeof(para) ? len : sizeof(para) - 1);
        used      = len < (int)sizeof(para) ? len : sizeof(para) - 1;
        open      = true;
        lastBlank = false;
    }
    if (sNoteCount < NOTE_MAX)
        flush(); // else the notes were cut there: their last paragraph is left out rather than shown half
    while (sWrapCount && !sWrap[sWrapCount - 1][0]) --sWrapCount; // no blank line at the end
}

static float NoteMaxScroll()
{
    const float m = sWrapCount * NOTE_LINE_H - (sNoteBoxH - 8);
    return m > 0 ? m : 0;
}

static void ClampNoteScroll()
{
    if (sNoteScroll > NoteMaxScroll())
        sNoteScroll = NoteMaxScroll();
    if (sNoteScroll < 0)
        sNoteScroll = 0;
}

static void Button(float x, float y, float w, float h, const char *label, bool pressed, u32 edge, u32 textCol, float z)
{
    Panel(x, y, z, w, h, pressed ? T().pressEdge : edge, pressed ? T().pressFill : T().cellFill, 1);
    Text(Tr(label), x + w / 2, y + h / 2 - 7, 0.5f, textCol, C2D_AlignCenter, z + 0.02f);
}

// The pad's key a button answers to, in a round badge (radius 7) at the button's left: a disc in runs
// (C2D_DrawCircleSolid drew nothing here) with the letter cut out in the background colour.
static void KeyBadge(float x, float y, float h, char key, float z)
{
    const float cx = x + 14, cy = y + h / 2;
    for (int dy = -7; dy <= 7; ++dy) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= 7 * 7 + 7)
            ++dx;
        C2D_DrawRectSolid(cx - dx, cy + dy, z, 2 * dx + 1, 1, T().text);
    }
    const char k[2] = { key, 0 };
    Text(k, cx, cy - 7, 0.45f, T().bg, C2D_AlignCenter, z + 0.02f);
}

static bool Inside(int px, int py, float x, float y, float w, float h) { return px >= x && px < x + w && py >= y && py < y + h; }

// The notes in the box (x, y, w) above their PREV / CLOSE / NEXT row at `by` (hit ids prev, prev + 1, prev + 2).
static void DrawNotes(const UpdateStatus &st, float x, float y, float w, float by, int prev, float z)
{
    LoadNotes(st);
    sNoteBoxX = x, sNoteBoxY = y + 16, sNoteBoxW = w, sNoteBoxH = by - y - 20;
    WrapNotes(w - 18); // 5 at the left, the bar at the right
    ClampNoteScroll();
    char head[80], ver[48];
    UpperCopy(ver, sizeof(ver), st.version);
    snprintf(head, sizeof(head), "%s %s", Tr("WHAT'S NEW"), ver);
    Text(head, x + w / 2, y, 0.45f, T().accent, C2D_AlignCenter, z);
    Panel(x, sNoteBoxY, z, w, sNoteBoxH, T().noteEdge, T().noteFill, 1);
    // The lines inside the box: the first and last ones shown may be cut by the box's edge, so they are left out
    const float top = sNoteBoxY + 3, bottom = sNoteBoxY + sNoteBoxH - 3;
    const int first = (int)(sNoteScroll / NOTE_LINE_H);
    for (int i = first; i < (int)sWrapCount; ++i) {
        const float ly = top + i * NOTE_LINE_H - sNoteScroll;
        if (ly + NOTE_LINE_H > bottom + 1)
            break;
        if (ly < top - 0.5f)
            continue;
        Text(sWrap[i], x + 5 + sWrapIndent[i], ly, NOTE_SCALE, sWrapHead[i] ? T().accent : Rgb(220, 224, 235), 0, z + 0.02f);
    }
    // The bar: where the box is in the notes
    const float maxs = NoteMaxScroll();
    if (maxs > 0) {
        const float view = sNoteBoxH - 8, thumb = view * view / (view + maxs) < 14 ? 14 : view * view / (view + maxs);
        C2D_DrawRectSolid(x + w - 8, sNoteBoxY + 4 + (view - thumb) * sNoteScroll / maxs, z + 0.03f, 4, thumb,
                          sNoteTouchY >= 0 ? ThumbHeld() : T().cellLine);
    }
    const float bw = (w - 8) / 3;
    const u32 off = Rgb(90, 100, 115);
    Button(x, by, bw, 24, "PREV", sPressed == prev, T().cellEdge, sNoteScroll > 0 ? T().text : off, z);
    Button(x + bw + 4, by, bw, 24, "CLOSE", sPressed == prev + 1, T().cellEdge, T().text, z);
    Button(x + 2 * (bw + 4), by, bw, 24, "NEXT", sPressed == prev + 2, T().cellEdge, sNoteScroll < maxs ? T().text : off, z);
}

static int NotesHit(int px, int py, float x, float w, float by, int prev)
{
    const float bw = (w - 8) / 3;
    for (int i = 0; i < 3; ++i)
        if (Inside(px, py, x + i * (bw + 4), by, bw, 24))
            return prev + i;
    return -1;
}

static void NotesTap(int which) // 0 prev, 1 close, 2 next: a box less one line up or down
{
    const float page = (int)((sNoteBoxH - 8) / NOTE_LINE_H - 1) * NOTE_LINE_H;
    if (which == 0)
        sNoteScroll -= page;
    else if (which == 2)
        sNoteScroll += page;
    ClampNoteScroll();
}

static void NotesOpened() { sNoteScroll = 0, sNoteTouchY = -1, sNoteBar = false; }

// While the notes are shown: a drag in their box scrolls them (on the bar: the notes follow the thumb), and so does the C-stick (the game does not read it).
static void NotesInput(u32 held, u32 down, const touchPosition &t)
{
    if ((down & KEY_TOUCH) && Inside(t.px, t.py, sNoteBoxX, sNoteBoxY, sNoteBoxW, sNoteBoxH)) {
        sNoteTouchY = t.py;
        sNoteBar    = t.px >= sNoteBoxX + sNoteBoxW - 22 && NoteMaxScroll() > 0;
    }
    if ((held & KEY_TOUCH) && sNoteTouchY >= 0 && sNoteBar) {
        // The thumb's middle under the finger
        const float maxs = NoteMaxScroll(), view = sNoteBoxH - 8;
        const float thumb = view * view / (view + maxs) < 14 ? 14 : view * view / (view + maxs);
        sNoteScroll = (t.py - (sNoteBoxY + 4) - thumb / 2) * maxs / (view - thumb);
        sNoteTouchY = t.py, sDirty = true;
    }
    else if ((held & KEY_TOUCH) && sNoteTouchY >= 0) {
        if (t.py != sNoteTouchY)
            sNoteScroll += sNoteTouchY - t.py, sDirty = true;
        sNoteTouchY = t.py;
    }
    else if (!(held & KEY_TOUCH) && sNoteTouchY >= 0)
        sNoteTouchY = -1, sNoteBar = false, sDirty = true;
    circlePosition c;
    hidCstickRead(&c);
    if (c.dy > 20 || c.dy < -20) { // faster the further it is pushed
        const float v = (c.dy > 0 ? c.dy - 20 : c.dy + 20) / 140.0f;
        sNoteScroll -= v * 6, sDirty = true;
    }
    ClampNoteScroll();
}

// The page's geometry
enum { UCELL_Y = HEADER_H + 6, UCELL_H = 32, USTATUS_Y = UCELL_Y + UCELL_H + 6, USTATUS_H = 64, UACTION_Y = H - 32 };
static void UCellRect(int i, float *x, float *w)
{
    *w = (W - 16 - 8) / 3.0f;
    *x = 8 + i * (*w + 4);
}

static const char *UpdateAction(const UpdateStatus &st)
{
    if (sUpdConfirm)
        return "INSTALL UPDATE";
    if (st.state == UPDATE_INSTALLING || st.state == UPDATE_VERIFYING)
        return "PLEASE WAIT";
    if (Updater_Busy())
        return "CANCEL";
    if (st.state == UPDATE_AVAILABLE)
        return "DOWNLOAD UPDATE";
    if (st.state == UPDATE_DONE)
        return "UPDATE INSTALLED";
    return "CHECK FOR UPDATE";
}

static void DrawUpdatesTab()
{
    UpdateStatus st;
    Updater_GetStatus(&st);
    sDrawnRevision = st.revision;
    if (sUpdNotes) {
        DrawNotes(st, 8, HEADER_H + 4, W - 16, UACTION_Y, UHIT_PREV, 0.3f);
        return;
    }
    char val[48];
    const u32 good = Rgb(110, 220, 130), dim = T().dim, warn = Rgb(240, 200, 80), bad = Rgb(240, 100, 100);
    static const char *const kName[3] = { "CHANNEL", "AUTO UPDATE", "RELEASE" };
    for (int i = 0; i < 3; ++i) {
        float x, w;
        UCellRect(i, &x, &w);
        const bool pressed = i == sPressed;
        Panel(x, UCELL_Y, 0.3f, w, UCELL_H, pressed ? T().pressEdge : CellEdge(i), pressed ? T().pressFill : CellFill(i), 1);
        u32 col = T().text;
        if (i == 0)
            snprintf(val, sizeof(val), "%s", Tr(Port::betas ? "+ BETAS" : "STABLE"));
        else if (i == 1)
            snprintf(val, sizeof(val), "%s", Tr(Port::autoUpdate ? "ON" : "OFF")), col = Port::autoUpdate ? good : dim;
        else if (st.version[0])
            UpperCopy(val, sizeof(val), st.version);
        else
            snprintf(val, sizeof(val), "%s", Tr("NONE")), col = dim;
        Text(Tr(kName[i]), x + 6, UCELL_Y + 3, 0.4f, T().label, 0, 0.33f);
        Text(val, x + 6, UCELL_Y + 15, 0.45f, col, 0, 0.33f);
    }

    // Status: what the updater says (or the question before an install), with what is installed.
    Panel(8, USTATUS_Y, 0.3f, W - 16, USTATUS_H, T().boxEdge, T().boxFill, 1);
    Text(Tr("STATUS"), 14, USTATUS_Y + 4, 0.4f, dim, 0, 0.32f);
    char msg[96];
    snprintf(msg, sizeof(msg), "%s V%s", Tr("INSTALLED"), PORT_VERSION_LABEL);
    // (a slanted box: at its bottom right, where it is clear of the label)
    Text(msg, W - 14, T().slant ? USTATUS_Y + USTATUS_H - 16 : USTATUS_Y + 4, 0.38f, dim, C2D_AlignRight, 0.32f);
    UpperCopy(msg, sizeof(msg), sUpdConfirm ? "DOWNLOAD AND INSTALL THIS VERSION?" : st.message[0] ? st.message : "CHECK LOOKS FOR A NEW VERSION");
    const u32 col = st.state == UPDATE_ERROR ? bad : (st.state == UPDATE_AVAILABLE || sUpdConfirm) ? warn
                    : (st.state == UPDATE_DONE || st.state == UPDATE_CURRENT) ? good : T().text;
    Text(Tr(msg), 14, USTATUS_Y + 20, 0.5f, col, C2D_WordWrap, 0.32f, W - 28);
    const bool working = st.state == UPDATE_DOWNLOADING || st.state == UPDATE_VERIFYING || st.state == UPDATE_INSTALLING;
    if (working) {
        const float bx = 14, by = USTATUS_Y + USTATUS_H - 14, bw = W - 28;
        C2D_DrawRectSolid(bx, by, 0.33f, bw, 8, Rgb(44, 54, 70));
        C2D_DrawRectSolid(bx, by, 0.34f, bw * (st.progress > 100 ? 100 : st.progress) / 100.0f, 8, Rgb(60, 160, 100));
    }
    const char *hint = sUpdConfirm ? "UNSAVED PROGRESS IS LOST" : sUpdHint ? sUpdHint : st.version[0] ? "TAP RELEASE FOR WHAT'S NEW" : "";
    Text(Tr(hint), W / 2.0f, USTATUS_Y + USTATUS_H + 8, 0.4f, sUpdConfirm ? warn : T().footer, C2D_AlignCenter, 0.32f);
    // Who makes the port and where it comes from: its installers get shared without the page. Here and not in OPTIONS
    // because every theme has this tab as it is
    Text("SONIC MANIA 3DS BY TINAUT1986", W / 2.0f, UACTION_Y - 40, 0.42f, T().text, C2D_AlignCenter, 0.32f);
    Text("github.com/tinaut1986/RSDKv5-Decompilation", W / 2.0f, UACTION_Y - 25, 0.4f, T().footer, C2D_AlignCenter, 0.32f);

    Button(8, UACTION_Y, W - 16, 26, UpdateAction(st), sPressed == UHIT_ACTION, sUpdConfirm ? warn : T().cellEdge, T().text, 0.3f);
}

static int UpdatesHit(int px, int py, bool down)
{
    (void)down;
    if (sUpdNotes)
        return NotesHit(px, py, 8, W - 16, UACTION_Y, UHIT_PREV);
    for (int i = 0; i < 3; ++i) {
        float x, w;
        UCellRect(i, &x, &w);
        if (Inside(px, py, x, UCELL_Y, w, UCELL_H))
            return i;
    }
    return Inside(px, py, 8, UACTION_Y, W - 16, 26) ? UHIT_ACTION : -1;
}

static void UpdatesTap(int i)
{
    UpdateStatus st;
    Updater_GetStatus(&st);
    sUpdHint = NULL;
    if (sUpdNotes) {
        if (i == UHIT_CLOSE)
            sUpdNotes = false;
        else
            NotesTap(i - UHIT_PREV);
        return;
    }
    if (st.state == UPDATE_INSTALLING || st.state == UPDATE_DONE)
        return;
    const bool busy = Updater_Busy();
    if (i == UHIT_ACTION) {
        const bool confirm = sUpdConfirm;
        sUpdConfirm = false;
        if (busy)
            Updater_Cancel();
        else if (confirm && st.state == UPDATE_AVAILABLE)
            Updater_Download();
        else if (st.state == UPDATE_AVAILABLE)
            sUpdConfirm = true;
        else
            Updater_Check();
        return;
    }
    sUpdConfirm = false;
    if (busy) {
        sUpdHint = "WAIT FOR THE UPDATER TO FINISH";
        return;
    }
    switch (i) {
        case UHIT_CHANNEL:
            Port::betas = !Port::betas;
            Updater_SetChannel(Port::betas);
            break;
        case UHIT_AUTO:
            Port::autoUpdate = !Port::autoUpdate;
            sUpdHint         = Port::autoUpdate ? "LOOKS FOR A NEW VERSION AT EVERY START" : "ONLY WHEN YOU CHECK HERE";
            break;
        case UHIT_RELEASE:
            if (st.version[0])
                sUpdNotes = true, NotesOpened();
            break;
        default: break;
    }
}

static bool UpdatesBusy()
{
    float p;
    return Updater_Busy() || Port::RelaunchSecondsLeft(&p) != 0;
}

static bool UpdatesChanged()
{
    UpdateStatus st;
    Updater_GetStatus(&st);
    return st.revision != sDrawnRevision;
}

static bool UpdatePromptShown() { return Updater_AutoPrompt() != UPDATE_PROMPT_NONE; }


// The prompt's box
enum { PBOX_X = 16, PBOX_Y = HEADER_H + 10, PBOX_W = W - 32, PBOX_H = H - HEADER_H - 20 };
static const float kPromptBy = PBOX_Y + PBOX_H - 32;

// ---- the dialogs' layout. In the slanted themes a dialog is a band across the screen with its corners cut far in
// (DialogShape), so what is in it is laid out row by row in what the shape leaves at that height: each line of text,
// button or picture centred on the blue at its height, as the game's dialogs do (so the lines step along the slant).
// Elsewhere the rows are the box's.
struct Dlg {
    float x, y, w, h; // the rectangle Panel got
};
static const Dlg kPBox = { PBOX_X - 2, PBOX_Y - 2, PBOX_W + 4, PBOX_H + 4 };

// What the dialog leaves between the rows y0 and y1, a margin in
static void DlgSpan(const Dlg &d, float y0, float y1, float *l, float *r)
{
    enum { M = 8 };
    if (!T().slant) {
        *l = d.x + M + 2, *r = d.x + d.w - M - 2;
        return;
    }
    const float c = DialogCut(d.h), L = c - (y0 - d.y) + M, R = W - c + (d.h - (y1 - d.y)) - M;
    *l = L > M ? L : M;
    *r = R < W - M ? R : W - M;
}

static float SysTextWAt(const char *s, float scale)
{
    static C2D_TextBuf buf;
    if (!buf)
        buf = C2D_TextBufNew(256);
    C2D_TextBufClear(buf);
    C2D_Text t;
    C2D_TextParse(&t, buf, s);
    float w = 0, h = 0;
    C2D_TextGetDimensions(&t, scale, scale, &w, &h);
    return w;
}

// `s` from y in lines of lineH, each as wide as the dialog leaves at its rows, centred on the screen when it fits there;
// returns the y under the last
static float DlgText(const Dlg &d, const char *s, float y, float scale, u32 col, float lineH, float z, int maxLines = 6)
{
    char line[160];
    for (int n = 0; *s && n < maxLines; ++n) {
        while (*s == ' ')
            ++s;
        float l, r;
        DlgSpan(d, y, y + lineH, &l, &r);
        const char *end = s, *fit = NULL;
        for (;;) { // whole words while they fit
            const char *w = end;
            while (*w == ' ')
                ++w;
            while (*w && *w != ' ')
                ++w;
            const int len = (int)(w - s) < (int)sizeof(line) - 1 ? (int)(w - s) : (int)sizeof(line) - 1;
            memcpy(line, s, len);
            line[len] = 0;
            if (fit && SysTextWAt(line, scale) > r - l)
                break;
            fit = end = w;
            if (!*w)
                break;
        }
        const int len = (int)(fit - s) < (int)sizeof(line) - 1 ? (int)(fit - s) : (int)sizeof(line) - 1;
        memcpy(line, s, len);
        line[len] = 0;
        s             = fit;
        const float lw = SysTextWAt(line, scale);
        const float x  = (l + r) / 2 - lw / 2;
        Text(line, x, y, scale, col, 0, z);
        y += lineH;
    }
    return y;
}

// THEME MAIN MENU: a line of text on the yellow, over a black slanted tail from the side of the screen it is on
// (the Vita's TailText); nothing in the other themes
static void Tail(const char *s, float x, float y, float scale, u32 align = 0)
{
    if (T().slant != 3 || !s || !s[0])
        return;
    const float tw = SysTextWAt(s, scale), h = 30 * scale + 4, top = y - 1;
    if (align & C2D_AlignRight)
        SlantShape(x - tw - 10, top, W - (x - tw - 10) + h, h, h, Rgb(0, 0, 0), 0.06f);
    else
        SlantShape(-h, top, x + tw + 10 + h, h, h, Rgb(0, 0, 0), 0.06f);
}

// The middle of the blue between the rows y0 and y1
static float DlgCentre(const Dlg &d, float y0, float y1)
{
    float l, r;
    DlgSpan(d, y0, y1, &l, &r);
    return (l + r) / 2;
}

// A row of n buttons `want` wide (less where the dialog is narrower), 8 apart, centred as the text: the first's x, the
// width (a slanted button's ends stick out half its height)
static void DlgRow(const Dlg &d, float y, float h, int n, float want, float *x0, float *bw)
{
    float l, r;
    DlgSpan(d, y, y + h, &l, &r);
    if (T().slant)
        l += h / 2, r -= h / 2;
    float w = want;
    if (n * w + (n - 1) * 8 > r - l)
        w = (r - l - (n - 1) * 8) / n;
    *x0 = (l + r) / 2 - (n * w + (n - 1) * 8) / 2, *bw = w;
}

// An information box over the bottom screen while the game goes on above (Ask stops the game and takes the top screen
// too): a title, a few lines, OK. It takes every touch while it is up; the buttons stay the game's.
static struct {
    bool open;
    char title[64];
    const char *lines[3];
    int count;
} sInfo;
enum { INFO_OK = 0 };

static void ShowInfo(const char *title, const char *const *lines, int count)
{
    snprintf(sInfo.title, sizeof(sInfo.title), "%s", title);
    sInfo.count = count > 3 ? 3 : count;
    for (int i = 0; i < sInfo.count; ++i) sInfo.lines[i] = lines[i];
    sInfo.open = true;
    sDirty     = true;
}

static void InfoOkRect(float *x, float *y, float *w, float *h)
{
    DlgRow(kPBox, kPromptBy, 24, 1, 120, x, w);
    *h = 24, *y = kPromptBy;
}

static int InfoHit(int px, int py)
{
    float x, y, w, h;
    InfoOkRect(&x, &y, &w, &h);
    return Inside(px, py, x, y, w, h) ? INFO_OK : -1;
}

static void DrawInfoBox()
{
    if (!sInfo.open)
        return;
    DialogScope dialog;
    const float bx = PBOX_X, by = PBOX_Y, bw = PBOX_W;
    C2D_DrawRectSolid(0, 0, 0.8f, W, H, C2D_Color32(0, 0, 0, 170));
    Panel(bx - 2, by - 2, 0.82f, bw + 4, PBOX_H + 4, T().popEdge, T().popFill, 2);
    (void)bw;
    float ly = DlgText(kPBox, sInfo.title, by + 10, 0.6f, T().accent, 18, 0.95f) + 10;
    for (int i = 0; i < sInfo.count; ++i)
        ly = DlgText(kPBox, sInfo.lines[i], ly, 0.45f, i == sInfo.count - 1 && sInfo.count > 1 ? T().dim : T().text, 14, 0.95f) + 8;
    float x, y, w, h;
    InfoOkRect(&x, &y, &w, &h);
    Button(x, y, w, h, "OK", PressedLook(INFO_OK), T().cellEdge, T().text, 0.9f);
}

static void DrawUpdatePrompt()
{
    const UpdatePrompt prompt = Updater_AutoPrompt();
    if (prompt == UPDATE_PROMPT_NONE)
        return;
    DialogScope dialog;
    UpdateStatus st;
    Updater_GetStatus(&st);
    sDrawnRevision = st.revision;
    const float z = 0.85f;
    C2D_DrawRectSolid(0, 0, 0.8f, W, H, C2D_Color32(0, 0, 0, 170));
    sDialogCutMax = prompt == UPDATE_PROMPT_ASK && sPromptNotes ? 24 : 110; // the notes: a wide box of text
    Panel(PBOX_X - 2, PBOX_Y - 2, 0.82f, PBOX_W + 4, PBOX_H + 4, T().popEdge, T().popFill, 2);
    sDialogCutMax = 110;
    const float x = PBOX_X + 8, w = PBOX_W - 16, by = kPromptBy;
    const Dlg &d = kPBox;
    float bx, bw;
    const u32 text = T().text, dim = T().dim, warn = Rgb(240, 200, 80);
    char line[96], ver[48];
    UpperCopy(ver, sizeof(ver), st.version);
    if (prompt == UPDATE_PROMPT_ASK && sPromptNotes) {
        DrawNotes(st, x, PBOX_Y + 6, w, by, PHIT_PREV, z + 0.02f);
        return;
    }
    if (prompt == UPDATE_PROMPT_ASK) {
        float ly = DlgText(d, Tr("UPDATE AVAILABLE"), PBOX_Y + 8, 0.6f, T().accent, 18, 0.95f) + 8;
        snprintf(line, sizeof(line), "%s: %s", Tr("NEW VERSION"), ver);
        ly = DlgText(d, line, ly, 0.5f, text, 15, 0.95f) + 2;
        ly = DlgText(d, Tr("INSTALL IT NOW?"), ly, 0.5f, text, 15, 0.95f) + 2;
        ly = DlgText(d, Tr("UNSAVED PROGRESS IS LOST"), ly, 0.42f, T().slant ? Hex(0x7A1030) : warn, 13, 0.95f) + 2;
        snprintf(line, sizeof(line), "(%s: %s)", Tr("UPDATES TAB"), Tr("AUTO UPDATE"));
        DlgText(d, line, ly, 0.4f, dim, 12, 0.95f);
        DlgRow(d, PBOX_Y + 108, 24, 1, 150, &bx, &bw);
        Button(bx, PBOX_Y + 108, bw, 24, "WHAT'S NEW", sPressed == PHIT_NEWS, T().cellEdge, Rgb(100, 220, 255), 0.9f);
        DlgRow(d, by, 24, 2, (w - 8) / 2, &bx, &bw);
        Button(bx, by, bw, 24, "LATER", sPressed == PHIT_LATER, T().cellEdge, text, 0.9f);
        Button(bx + bw + 8, by, bw, 24, "INSTALL", sPressed == PHIT_INSTALL, warn, text, 0.9f);
        return;
    }
    if (prompt == UPDATE_PROMPT_ERROR) {
        DlgText(d, Tr("UPDATE FAILED"), PBOX_Y + 8, 0.6f, T().slant ? Hex(0x7A1030) : Rgb(240, 100, 100), 18, 0.95f);
        UpperCopy(line, sizeof(line), st.message);
        float ly = DlgText(d, Tr(line), PBOX_Y + 44, 0.5f, text, 15, 0.95f) + 6;
        DlgText(d, Tr("THE GAME KEEPS RUNNING AS IT WAS."), ly, 0.42f, dim, 13, 0.95f);
        DlgRow(d, by, 24, 1, 120, &bx, &bw);
        Button(bx, by, bw, 24, "OK", sPressed == PHIT_LATER, T().cellEdge, text, 0.9f);
        return;
    }
    // WORKING / RESTART: one bar for the download and the install, then the 10 s before the game starts again.
    float fill;
    if (prompt == UPDATE_PROMPT_RESTART) {
        const unsigned secs = Port::RelaunchSecondsLeft(&fill);
        snprintf(line, sizeof(line), "%u S", secs);
        DlgText(d, Tr("RESTARTING THE GAME"), PBOX_Y + 40, 0.5f, text, 15, 0.95f, 1);
    }
    else {
        fill = (st.progress > 100 ? 100 : st.progress) / 100.0f;
        snprintf(line, sizeof(line), "%u%%", st.progress > 100 ? 100 : st.progress);
        char msg[96];
        UpperCopy(msg, sizeof(msg), st.message);
        DlgText(d, Tr(msg), PBOX_Y + 40, 0.5f, text, 15, 0.95f, 1);
    }
    DlgText(d, Tr("UPDATING"), PBOX_Y + 8, 0.6f, T().accent, 18, 0.95f);
    const float py = PBOX_Y + 66, ph = 18;
    float px, pw;
    DlgRow(d, py, T().slant ? 0 : ph, 1, w - 12, &px, &pw); // a straight bar: no slanted ends
    const float cx = px + pw / 2;
    C2D_DrawRectSolid(px, py, 0.86f, pw, ph, Rgb(44, 54, 70));
    C2D_DrawRectSolid(px, py, 0.87f, pw * fill, ph, prompt == UPDATE_PROMPT_RESTART ? Rgb(235, 140, 50) : Rgb(60, 160, 100));
    Text(line, cx, py + 2, 0.5f, Rgb(255, 255, 255), C2D_AlignCenter, 0.95f);
    DlgText(d, Tr("DO NOT TURN THE CONSOLE OFF."), PBOX_Y + 96, 0.42f, T().slant ? Hex(0x7A1030) : warn, 13, 0.95f);
    const bool canCancel = prompt == UPDATE_PROMPT_WORKING && st.state == UPDATE_DOWNLOADING;
    DlgRow(d, by, 24, 1, 140, &bx, &bw);
    Button(bx, by, bw, 24, canCancel ? "CANCEL" : "PLEASE WAIT", canCancel && sPressed == PHIT_LATER, T().cellEdge,
           canCancel ? text : dim, 0.9f);
}

static int PromptHit(int px, int py)
{
    const UpdatePrompt prompt = Updater_AutoPrompt();
    const float x = PBOX_X + 8, w = PBOX_W - 16, by = kPromptBy;
    float bx, bw;
    if (prompt == UPDATE_PROMPT_ASK && sPromptNotes)
        return NotesHit(px, py, x, w, by, PHIT_PREV);
    if (prompt == UPDATE_PROMPT_ASK) {
        DlgRow(kPBox, PBOX_Y + 108, 24, 1, 150, &bx, &bw);
        if (Inside(px, py, bx, PBOX_Y + 108, bw, 24))
            return PHIT_NEWS;
        DlgRow(kPBox, by, 24, 2, (w - 8) / 2, &bx, &bw);
        if (Inside(px, py, bx, by, bw, 24))
            return PHIT_LATER;
        if (Inside(px, py, bx + bw + 8, by, bw, 24))
            return PHIT_INSTALL;
        return -1;
    }
    DlgRow(kPBox, by, 24, 1, prompt == UPDATE_PROMPT_ERROR ? 120 : 140, &bx, &bw);
    return Inside(px, py, bx, by, bw, 24) ? PHIT_LATER : -1;
}

static void PromptTap(int i)
{
    if (sPromptNotes) {
        if (i == PHIT_CLOSE)
            sPromptNotes = false;
        else
            NotesTap(i - PHIT_PREV);
        return;
    }
    if (i == PHIT_NEWS) {
        sPromptNotes = true;
        NotesOpened();
        return;
    }
    Updater_AutoAnswer(i == PHIT_INSTALL);
}

// ---------------------------------------------------------------- ACHIEVEMENTS tab
// The PC game's 18 achievements, which the decompilation's dummy core keeps on the SD card (UserCore.cpp registers them
// with their names and descriptions, Achievements.bin holds which are unlocked; the game unlocks them through the API).
// The tab: the count, where the unlock notice shows (Port::achNotice: the game's own on the top screen, ours over the
// tab bar, none) and its sound, then the list, which scrolls (drag it, or the bar on the right); a tap opens one.
// Each has its picture (LoadAchIcons), grey while locked. Unlock times are ours (achievement-dates.txt): the dummy core
// keeps no date.

enum { ACH_MAX = 32, ACH_ROW = 32, ACH_TOP = HEADER_H + 34, ACH_CELL_W = 92 };
static bool sAchSeen[ACH_MAX], sAchSeeded;
static time_t sAchDate[ACH_MAX]; // 0: unknown (unlocked before this build, or imported)
static float sAchScroll;
static int sAchTouchY = -1, sAchTouchStart;
static bool sAchDragging, sAchBar;
static int sAchDetail = -1;            // the one opened, -1: the list
static int sToastAch = -1;             // OPTIONS NOTICE BOTTOM: the one being announced
static u64 sToastUntil;
static const char *kAchDates = "sdmc:/3ds/Sonic Mania 3DS/achievement-dates.txt";

static int AchCount() { return (int)achievementList.size() < ACH_MAX ? (int)achievementList.size() : ACH_MAX; }

static void LoadAchDates()
{
    FILE *f = fopen(kAchDates, "r");
    if (!f)
        return;
    char id[48];
    long long when;
    while (fscanf(f, " %47s %lld", id, &when) == 2)
        for (int i = 0; i < AchCount(); ++i)
            if (achievementList[i].identifier == id)
                sAchDate[i] = (time_t)when;
    fclose(f);
}

static void SaveAchDates()
{
    FILE *f = fopen(kAchDates, "w");
    if (!f)
        return;
    for (int i = 0; i < AchCount(); ++i)
        if (sAchDate[i])
            fprintf(f, "%s %lld\n", achievementList[i].identifier.c_str(), (long long)sAchDate[i]);
    fclose(f);
}

// Every frame: an achievement unlocked since the last one gets its date, the sound and (NOTICE BOTTOM) our notice.
static void PollAchievements()
{
    const int n = AchCount();
    if (!n)
        return;
    if (!sAchSeeded) { // the ones unlocked before this start are not news
        LoadAchDates();
        for (int i = 0; i < n; ++i)
            sAchSeen[i] = achievementList[i].achieved;
        sAchSeeded = true;
        return;
    }
    for (int i = 0; i < n; ++i) {
        if (!achievementList[i].achieved || sAchSeen[i])
            continue;
        sAchSeen[i] = true;
        sAchDate[i] = time(NULL);
        SaveAchDates();
        const uint16 sfx = GetSfx("Global/Twinkle.wav"); // a sparkle of the game's own (loaded for the whole game)
        DEV_LOG("achievement: %s (sound %d)", achievementList[i].identifier.c_str(), sfx < SFX_COUNT ? (int)sfx : -1);
        if (Port::achSound && sfx < SFX_COUNT)
            PlaySfx(sfx, 0, 0xFF);
        if (Port::achNotice == 2) {
            sToastAch   = i;
            sToastUntil = svcGetSystemTick() + 3 * (u64)SYSCLOCK_ARM11;
        }
        sDirty = true;
    }
}

// The achievement's mark, `size` px square: its picture (grey while locked); without them the game's ring once a stage
// has loaded it, else the tab's ring.
static void DrawAchMark(int ach, float cx, float cy, float size, bool unlocked, float z)
{
    if (sAchIcons && ach >= 0 && ach < AchIcons::ACH_ICONS) {
        const int k = size <= AI_SMALL + 4 ? 1 : 0; // the 24 px set for the rows, reduced or enlarged a little at most
        const float s = size / (k ? AI_SMALL : AI_BIG);
        const C2D_Image img = { &sAchTex, &sAchSub[k][ach] };
        if (unlocked)
            C2D_DrawImageAt(img, cx - size / 2, cy - size / 2, z, NULL, s, s);
        else { // in grey, darker: the picture's luminance times a grey
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, C2D_Color32(150, 154, 162, 255), 1);
            C2D_SetTintMode(C2D_TintLuma);
            C2D_DrawImageAt(img, cx - size / 2, cy - size / 2, z, &tint, s, s);
            C2D_SetTintMode(C2D_TintSolid);
        }
        return;
    }
    const float s = size / 16;
    if (sArtReady) {
        const ArtFrame &a = sArt[ART_RING];
        if (unlocked)
            C2D_DrawImageAt(a.img, cx - a.w * s / 2, cy - a.h * s / 2, z, NULL, s, s);
        else { // its own shading in grey: the texture's luminance times a mid grey
            C2D_ImageTint tint;
            C2D_PlainImageTint(&tint, C2D_Color32(210, 215, 225, 255), 1);
            C2D_SetTintMode(C2D_TintLuma);
            C2D_DrawImageAt(a.img, cx - a.w * s / 2, cy - a.h * s / 2, z, &tint, s, s);
            C2D_SetTintMode(C2D_TintSolid);
        }
    }
    else
        DrawTabIcon(TAB_GAME, cx, cy, unlocked ? Rgb(255, 215, 0) : Rgb(90, 96, 110), z);
}

static void AchDateText(int i, char *out, unsigned cap)
{
    if (!sAchDate[i]) {
        out[0] = 0;
        return;
    }
    const struct tm *tm = gmtime(&sAchDate[i]); // the 3DS clock is local time already
    if (tm)
        snprintf(out, cap, "%02d/%02d/%04d", tm->tm_mday, tm->tm_mon + 1, tm->tm_year + 1900);
    else
        out[0] = 0;
}

static float AchMaxScroll()
{
    const float h = (float)AchCount() * ACH_ROW + 4, view = H - ACH_TOP;
    return h > view ? h - view : 0;
}

static void AchCellRect(int c, float *x) { *x = W - 8 - (2 - c) * (ACH_CELL_W + 4) + 4; } // 0 NOTICE, 1 SOUND

static void DrawAchievementsTab()
{
    const int n = AchCount();
    char line[96];
    if (sAchScroll > AchMaxScroll())
        sAchScroll = AchMaxScroll();
    if (sAchScroll < 0)
        sAchScroll = 0;

    // The list, under the header row (which covers what scrolls up past it)
    if (T().slant == 3)
        DrawDiagScreen(MSRC_ACH, ACH_TOP);
    for (int i = 0; i < n && T().slant != 3; ++i) {
        const float y = ACH_TOP + 2 + i * ACH_ROW - sAchScroll;
        if (y + ACH_ROW < ACH_TOP || y > H)
            continue;
        const AchievementInfo &a = achievementList[i];
        const bool got = a.achieved;
        Panel(6, y, 0.3f, W - 20, ACH_ROW - 3, got ? CellEdge(i) : T().tabOffEdge, got ? CellFill(i) : T().tabOffFill, 1);
        DrawAchMark(i, 20, y + (ACH_ROW - 3) / 2.0f, 22, got, 0.32f);
        AchDateText(i, line, sizeof(line));
        // Within the row: the name stops short of the date, the description at the row's edge (clear of the picture
        // where the slanted themes move it left)
        enum { TX = 40 };
        TextFit(a.name.c_str(), TX, y + 2, 0.45f, got ? T().accent : T().dim, (line[0] ? W - 92 : W - 20) - TX - 4, 0.33f);
        if (line[0])
            Text(line, W - 20, y + 3, 0.36f, T().dim, C2D_AlignRight, 0.33f);
        TextFit(Tr(a.description.c_str()), TX, y + 16, 0.36f, got ? T().text : T().dim, W - 20 - TX - 4, 0.33f);
    }
    // Scroll bar
    if (AchMaxScroll() > 0 && T().slant != 3) {
        const float view = H - ACH_TOP, total = view + AchMaxScroll(), thumb = view * view / total;
        C2D_DrawRectSolid(W - 8, ACH_TOP, 0.4f, 4, view, T().tabOffFill);
        C2D_DrawRectSolid(W - 8, ACH_TOP + (view - thumb) * sAchScroll / AchMaxScroll(), 0.41f, 4, thumb,
                          sAchBar || sAchDragging ? ThumbHeld() : T().cellLine);
    }

    // Header row: the count, NOTICE and SOUND
    C2D_DrawRectSolid(0, HEADER_H, 0.5f, W, ACH_TOP - HEADER_H, T().bg);
    int got = 0;
    for (int i = 0; i < n; ++i)
        got += achievementList[i].achieved ? 1 : 0;
    snprintf(line, sizeof(line), "%d/%d", got, n);
    if (T().slant == 3) { // MAIN MENU: the count and the word on one black tail
        const float a = SysTextWAt(line, 0.7f), b = SysTextWAt(Tr("UNLOCKED"), 0.36f);
        SlantShape(-30, HEADER_H + 3, 10 + (a > b ? a : b) + 40, 30, 30, Rgb(0, 0, 0), 0.54f);
    }
    Text(line, 10, HEADER_H + 5, 0.7f, T().accent, 0, 0.55f);
    Text(Tr("UNLOCKED"), 10, HEADER_H + 22, 0.36f, T().dim, 0, 0.55f);
    static const char *const kNotice[3] = { "OFF", "TOP", "BOTTOM" };
    const char *names[2] = { "NOTICE", "SOUND" };
    const char *vals[2]  = { kNotice[Port::achNotice < 0 || Port::achNotice > 2 ? 1 : Port::achNotice], Port::achSound ? "ON" : "OFF" };
    for (int c = 0; c < 2; ++c) {
        float x;
        AchCellRect(c, &x);
        const bool pressed = sPressed == 100 + c;
        Panel(x, HEADER_H + 4, 0.55f, ACH_CELL_W, 26, pressed ? T().pressEdge : CellEdge(c + 1), pressed ? T().pressFill : CellFill(c + 1), 1);
        Text(Tr(names[c]), x + 5, HEADER_H + 5, 0.34f, T().label, 0, 0.57f);
        Text(Tr(vals[c]), x + 5, HEADER_H + 15, 0.42f, T().text, 0, 0.57f);
    }

    // One opened: its picture, name, description, when
    if (sAchDetail >= 0 && sAchDetail < n) {
        DialogScope dialog;
        const AchievementInfo &a = achievementList[sAchDetail];
        C2D_DrawRectSolid(0, HEADER_H, 0.8f, W, H - HEADER_H, C2D_Color32(0, 0, 0, 150));
        Panel(PBOX_X - 2, PBOX_Y - 2, 0.82f, PBOX_W + 4, PBOX_H + 4, T().popEdge, T().popFill, 2);
        DrawAchMark(sAchDetail, DlgCentre(kPBox, PBOX_Y + 6, PBOX_Y + 54), PBOX_Y + 30, 48, a.achieved, 0.86f);
        const float ly = DlgText(kPBox, a.name.c_str(), PBOX_Y + 60, 0.55f, a.achieved ? T().accent : T().dim, 17, 0.9f, 2) + 4;
        DlgText(kPBox, Tr(a.description.c_str()), ly, 0.45f, T().text, 14, 0.9f, 4);
        AchDateText(sAchDetail, line, sizeof(line));
        char status[96];
        if (!a.achieved)
            snprintf(status, sizeof(status), "%s", Tr("LOCKED"));
        else if (line[0])
            snprintf(status, sizeof(status), "%s %s", Tr("UNLOCKED"), line);
        else
            snprintf(status, sizeof(status), "%s", Tr("UNLOCKED"));
        DlgText(kPBox, status, PBOX_Y + PBOX_H - 58, 0.42f, a.achieved ? (T().slant ? Hex(0x0A5A2A) : Rgb(110, 220, 130)) : T().dim, 13, 0.9f, 1);
        float bx, bw;
        DlgRow(kPBox, PBOX_Y + PBOX_H - 32, 24, 1, 120, &bx, &bw);
        Button(bx, PBOX_Y + PBOX_H - 32, bw, 24, "CLOSE", sPressed == 102, T().cellEdge, T().text, 0.9f);
    }
}

// Touch on the tab: the cells act on touch, the list scrolls by dragging and opens a row on a release without a drag.
// Returns what is pressed (100, 101 cells, 102 the detail's CLOSE) for the highlight.
static int AchInput(u32 held, u32 down, const touchPosition &t)
{
    if (sAchDetail >= 0) {
        float bx, bw;
        DlgRow(kPBox, PBOX_Y + PBOX_H - 32, 24, 1, 120, &bx, &bw);
        const bool onClose = Inside(t.px, t.py, bx, PBOX_Y + PBOX_H - 32, bw, 24);
        if (down & KEY_TOUCH) {
            sAchDetail = -1; // CLOSE, or anywhere
            sDirty     = true;
        }
        return (held & KEY_TOUCH) && onClose ? 102 : -1;
    }
    if (down & KEY_TOUCH) {
        if (t.py < ACH_TOP) {
            for (int c = 0; c < 2; ++c) {
                float x;
                AchCellRect(c, &x);
                if (!Inside(t.px, t.py, x, HEADER_H + 4, ACH_CELL_W, 26))
                    continue;
                if (c == 0)
                    Port::achNotice = (Port::achNotice + 1) % 3;
                else
                    Port::achSound = !Port::achSound;
                SaveAll();
                sDirty = true;
                return 100 + c;
            }
            return -1;
        }
    }
    if (T().slant == 3)
        return DiagInput(MSRC_ACH, held, down, t, ACH_TOP);
    if (down & KEY_TOUCH) {
        sAchTouchY = sAchTouchStart = t.py;
        sAchDragging = false;
        sAchBar      = t.px >= W - 20 && AchMaxScroll() > 0;
    }
    if ((held & KEY_TOUCH) && sAchTouchY >= 0) {
        if (sAchBar) { // the thumb's middle under the finger (the screen's last row is out of reach)
            const float view = H - ACH_TOP, thumb = view * view / (view + AchMaxScroll());
            sAchScroll = (t.py - ACH_TOP - thumb / 2) * AchMaxScroll() / (view - thumb);
            if (sAchScroll < 0)
                sAchScroll = 0;
            if (sAchScroll > AchMaxScroll())
                sAchScroll = AchMaxScroll();
        }
        else {
            if (t.py - sAchTouchStart > 4 || sAchTouchStart - t.py > 4)
                sAchDragging = true;
            if (sAchDragging)
                sAchScroll += sAchTouchY - t.py;
        }
        sAchTouchY = t.py;
        sDirty     = true;
    }
    else if (!(held & KEY_TOUCH) && sAchTouchY >= 0) { // released
        if (!sAchDragging && !sAchBar) {
            const int row = (int)((sAchTouchStart - ACH_TOP - 2 + sAchScroll) / ACH_ROW);
            if (row >= 0 && row < AchCount())
                sAchDetail = row;
        }
        sAchTouchY   = -1;
        sAchDragging = sAchBar = false;
        sDirty       = true;
    }
    if (held & KEY_TOUCH)
        for (int c = 0; c < 2; ++c) {
            float x;
            AchCellRect(c, &x);
            if (Inside(t.px, t.py, x, HEADER_H + 4, ACH_CELL_W, 26))
                return 100 + c;
        }
    return -1;
}

// NOTICE BOTTOM: the unlock over the tab bar, three seconds, on any tab.
static void DrawAchToast()
{
    if (sToastAch < 0)
        return;
    if (svcGetSystemTick() >= sToastUntil || sToastAch >= AchCount()) {
        sToastAch = -1;
        return;
    }
    const float x = 4, y = 2, w = W - 8, h = 40;
    Panel(x - 1, y - 1, 0.9f, w + 2, h + 2, T().accent, T().popFill, 1);
    DrawAchMark(sToastAch, x + 20, y + h / 2, 32, true, 0.92f);
    Text(Tr("ACHIEVEMENT!"), x + 40, y + 4, 0.42f, T().accent, 0, 0.93f);
    Text(achievementList[sToastAch].name.c_str(), x + 40, y + 19, 0.55f, T().text, 0, 0.93f);
}

// ---------------------------------------------------------------- DEBUG tab

#if MANIA_DEV_TOOLS

static void DrawDebugTab()
{
    char val[32];
    ClampScroll();

    // The buttons, scrolled; those that went up past the band are under the information's cover (z 0.4) and the tab bar
    for (int i = 0; i < BTN_COUNT; ++i) {
        float bx, by;
        ButtonRect(i, &bx, &by);
        if (by + BTN_H < VIEW_TOP || by >= H)
            continue;
        bool on = false;
        val[0] = 0;
        kButtons[i].value(val, sizeof(val), &on);
        u32 fill = on ? Rgb(28, 88, 52) : Rgb(40, 46, 56);
        if (i == sPressed)
            fill = on ? Rgb(50, 130, 80) : Rgb(70, 82, 100);
        C2D_DrawRectSolid(bx, by, 0.32f, BTN_W, BTN_H, fill);
        C2D_DrawRectSolid(bx, by, 0.33f, 3, BTN_H, on ? Rgb(90, 220, 110) : Rgb(90, 100, 115));
        Text(kButtons[i].label, bx + 7, by + 2, 0.36f, Rgb(190, 198, 206), 0, 0.34f);
        Text(val, bx + 7, by + 12, 0.5f, Rgb(255, 255, 255), 0, 0.34f);
    }

    // Scroll bar, only when the buttons do not all fit
    if (MaxScroll() > 0) {
        const float bx = W - BAR_W - 2, thumbH = BtnViewH() * (float)BtnViewH() / BTN_CONTENT_H;
        const float thumbY = BtnTop() + (BtnViewH() - thumbH) * (sScroll / MaxScroll());
        C2D_DrawRectSolid(bx, BtnTop(), 0.55f, BAR_W, BtnViewH(), Rgb(34, 40, 48));
        C2D_DrawRectSolid(bx, thumbY, 0.56f, BAR_W, thumbH, sDragBar || sDragY >= 0 ? Rgb(150, 190, 240) : Rgb(100, 120, 150));
    }

    // The information's cover, then the information over it
    C2D_DrawRectSolid(0, VIEW_TOP, 0.4f, W, sInfoH, T().slant == 3 ? Rgb(0, 0, 0) : T().bg); // MAIN MENU: black under the numbers
    sInfoH = DrawInfo(VIEW_TOP) + 2;
}

#endif // MANIA_DEV_TOOLS

// ---------------------------------------------------------------- EXTRAS > STAGES

// Over the EXTRAS tab: the scene list's categories (Mania Mode, Encore Mode, Special Stage...), two to a row; one
// tapped shows its scenes, and a scene tapped is loaded (Port::LoadScene). The list scrolls by dragging; a tap
// is a release without a drag, as in ACHIEVEMENTS. Hits: 200 BACK, 201 CLOSE, 300 + i a row.
static int sPickCat;
static float sPickScroll;
static int sPickTouchX, sPickTouchY = -1, sPickTouchStart; // the touch as last held (a release reads no position)
static bool sPickDrag;
enum {
    PICK_TOP = HEADER_H + 30,
    PICK_ROW = 26,
    PICK_GAP = 4,
    PICK_W   = (W - 20 - PICK_GAP) / 2,
    PICK_BTN_W = 70,
};

// The Videos category (the endings) gets two rows after its scenes: the intro, which is not a scene (Port::PlayIntro),
// with either of the two musics the title screen alternates.
static int PickExtraRows(int category)
{
    return category < sceneInfo.categoryCount && !strcasecmp(sceneInfo.listCategory[category].name, "Videos") ? 2 : 0;
}

static int PickCount()
{
    if (sPick == 1)
        return sceneInfo.categoryCount;
    if (sPick == 2 && sPickCat < sceneInfo.categoryCount)
        return sceneInfo.listCategory[sPickCat].sceneCount + PickExtraRows(sPickCat);
    return 0;
}

static float PickMaxScroll()
{
    const float content = ((PickCount() + 1) / 2) * PICK_ROW + 4, view = H - PICK_TOP;
    return content > view ? content - view : 0;
}

static void PickRowRect(int i, float *x, float *y)
{
    *x = 6 + (i % 2) * (PICK_W + PICK_GAP);
    *y = PICK_TOP + 2 + (i / 2) * PICK_ROW - sPickScroll;
}

// A row's text: the category and its scene count, or the scene's name. The scene list names a zone's later acts
// by the act alone ("2", "2M", "1K"): those get the name of the zone above them.
static void PickLabel(int i, char *out, unsigned cap)
{
    if (sPick == 1) {
        snprintf(out, cap, "%s (%d)", sceneInfo.listCategory[i].name, (int)sceneInfo.listCategory[i].sceneCount + PickExtraRows(i));
        return;
    }
    const int scenes = sceneInfo.listCategory[sPickCat].sceneCount;
    if (i >= scenes) {
        snprintf(out, cap, "%s", Tr(i == scenes ? "INTRO" : "INTRO (ALT. MUSIC)"));
        return;
    }
    const int first  = sceneInfo.listCategory[sPickCat].sceneOffsetStart;
    const char *name = sceneInfo.listData[first + i].name;
    if (!strchr(name, ' '))
        for (int k = i - 1; k >= 0; --k) {
            const char *zone = sceneInfo.listData[first + k].name;
            const char *act  = strrchr(zone, ' ');
            if (act) {
                snprintf(out, cap, "%.*s %s", (int)(act - zone), zone, name);
                return;
            }
        }
    snprintf(out, cap, "%s", name);
}

static void DrawStagePicker()
{
    char line[96];
    if (sPickScroll > PickMaxScroll())
        sPickScroll = PickMaxScroll();
    if (sPickScroll < 0)
        sPickScroll = 0;
    const int n = PickCount();
    if (T().slant == 3)
        DrawDiagScreen(MSRC_PICK, PICK_TOP);
    for (int i = 0; i < n && T().slant != 3; ++i) {
        float x, y;
        PickRowRect(i, &x, &y);
        if (y + PICK_ROW < PICK_TOP || y > H)
            continue;
        const bool pressed = PressedLook(300 + i);
        const bool here    = sPick == 2 && sceneInfo.activeCategory == sPickCat
                          && sceneInfo.listPos == sceneInfo.listCategory[sPickCat].sceneOffsetStart + i;
        Panel(x, y, 0.3f, PICK_W, PICK_ROW - 4, pressed ? T().pressEdge : CellEdge(i), pressed ? T().pressFill : CellFill(i), 1);
        PickLabel(i, line, sizeof(line));
        TextFit(line, x + 6, y + 3, 0.42f, here ? T().accent : T().text, PICK_W - 10, 0.33f);
    }
    if (PickMaxScroll() > 0 && T().slant != 3) {
        const float view = H - PICK_TOP, total = view + PickMaxScroll(), thumb = view * view / total;
        C2D_DrawRectSolid(W - 7, PICK_TOP, 0.4f, 4, view, T().tabOffFill);
        C2D_DrawRectSolid(W - 7, PICK_TOP + (view - thumb) * sPickScroll / PickMaxScroll(), 0.41f, 4, thumb,
                          sPickDrag ? ThumbHeld() : T().cellLine);
    }
    // Header row, over what scrolls up past it: the title, BACK (in a category) and CLOSE
    C2D_DrawRectSolid(0, HEADER_H, 0.5f, W, PICK_TOP - HEADER_H, T().bg);
    const char *pickTitle = sPick == 1 ? Tr("STAGES") : sceneInfo.listCategory[sPickCat].name;
    if (T().slant == 3)
        SlantShape(-30, HEADER_H + 3, 10 + SysTextWAt(pickTitle, 0.5f) + 40, 24, 24, Rgb(0, 0, 0), 0.54f);
    Text(pickTitle, 10, HEADER_H + 7, 0.5f, T().accent, 0, 0.55f);
    if (sPick == 2)
        Button(W - 2 * PICK_BTN_W - 10, HEADER_H + 3, PICK_BTN_W, 24, "BACK", sPressed == 200, T().cellEdge, T().text, 0.55f);
    Button(W - PICK_BTN_W - 6, HEADER_H + 3, PICK_BTN_W, 24, "CLOSE", sPressed == 201, T().cellEdge, T().text, 0.55f);
}

// A row chosen: a category opens, a scene loads
static void PickChoose(int row)
{
    if (sPick == 1) {
        sPick       = 2;
        sPickCat    = row;
        sPickScroll = 0;
        DiagReset();
        return;
    }
    const int scenes = sceneInfo.listCategory[sPickCat].sceneCount;
    if (row >= scenes)
        Port::PlayIntro(row > scenes);
    else
        Port::LoadScene(sPickCat, row);
    sPick = 0;
}

// Touch on the list; returns what is pressed, for the highlight.
static int PickInput(u32 held, u32 down, const touchPosition &t)
{
    if (down & KEY_TOUCH) {
        if (t.py < PICK_TOP) {
            if (sPick == 2 && Inside(t.px, t.py, W - 2 * PICK_BTN_W - 10, HEADER_H + 3, PICK_BTN_W, 24)) {
                sPick       = 1;
                sPickScroll = 0;
                DiagReset(sPickCat); // MAIN MENU: back on the category
                sDirty      = true;
                return 200;
            }
            if (Inside(t.px, t.py, W - PICK_BTN_W - 6, HEADER_H + 3, PICK_BTN_W, 24)) {
                sPick  = 0;
                sDirty = true;
                return 201;
            }
            return -1;
        }
    }
    if (T().slant == 3)
        return DiagInput(MSRC_PICK, held, down, t, PICK_TOP);
    if (down & KEY_TOUCH) {
        sPickTouchX = t.px;
        sPickTouchY = sPickTouchStart = t.py;
        sPickDrag   = false;
    }
    if ((held & KEY_TOUCH) && sPickTouchY >= 0) {
        if (t.py - sPickTouchStart > 4 || sPickTouchStart - t.py > 4)
            sPickDrag = true;
        if (sPickDrag) {
            sPickScroll += sPickTouchY - t.py;
            sDirty = true;
        }
        sPickTouchX = t.px;
        sPickTouchY = t.py;
    }
    int row = -1;
    if (sPickTouchY >= 0 && !sPickDrag)
        for (int i = 0; i < PickCount() && row < 0; ++i) {
            float x, y;
            PickRowRect(i, &x, &y);
            if (Inside(sPickTouchX, sPickTouchY, x, y, PICK_W, PICK_ROW - 4))
                row = i;
        }
    if (!(held & KEY_TOUCH) && sPickTouchY >= 0) { // released
        if (row >= 0)
            PickChoose(row);
        sPickTouchY = -1;
        sPickDrag   = false;
        sDirty      = true;
        return -1;
    }
    return (held & KEY_TOUCH) && row >= 0 ? 300 + row : -1;
}

// ---------------------------------------------------------------- EXTRAS tab

// OPTIONS > EXTRAS on: IMMORTAL, AIR JUMP, SPECIAL SPEED and HIDDEN MONITORS (switches), CHARACTER (a choice; all saved while EXTRAS is on) and STAGES,
// which opens the list above over this tab. The cells are the OPTIONS tab's; under them, what the last one touched does.
enum { EXT_IMMORTAL, EXT_AIRJUMP, EXT_CHARACTER, EXT_STAGES, EXT_SPEED, EXT_HIDDEN, EXT_COUNT };
static const char *const kExtName[EXT_COUNT] = { "IMMORTAL", "AIR JUMP", "CHARACTER", "STAGES", "SPECIAL SPEED", "HIDDEN MONITORS" };
static const char *const kExtHelp[EXT_COUNT] = {
    "ENEMIES AND SPIKES DO NOT HURT, AND THERE IS NO DROWNING OR CRUSHING. PITS STILL KILL",
    "HOLD Y IN THE AIR TO KEEP RISING",
    "MANIA MODE: PLAYER 1 BECOMES THIS CHARACTER AT ONCE IN A STAGE, OR FROM THE NEXT STAGE ON. DEFAULT: THE SAVE'S OWN",
    "GO STRAIGHT TO ANY STAGE OF THE GAME",
    "SPECIAL STAGES: EACH PRESS OF X RAISES THE SPEED ONE LEVEL. ONLY WITH PLUS",
    "SHOWS THE MONITORS HIDDEN NEAR THE GOAL. THE FALLING SIGNPOST STILL HAS TO HIT THEM",
};
static const char *const kCharName[Port::CHAR_COUNT] = { "DEFAULT", "SONIC", "TAILS", "KNUCKLES", "MIGHTY", "RAY" };
// EXTRAS > CHARACTER's choices: Mighty and Ray with Plus only
static int CharCount() { return Port::plus ? Port::CHAR_COUNT : Port::CHAR_MIGHTY; }
static const char *ExtValue(int i, bool *on)
{
    *on = i == EXT_IMMORTAL ? Port::immortal : i == EXT_AIRJUMP ? Port::airJump : i == EXT_SPEED ? Port::ssSpeed : i == EXT_HIDDEN ? Port::hiddenBoxes : i == EXT_CHARACTER ? Port::character != Port::CHAR_DEFAULT : false;
    return i == EXT_STAGES ? "OPEN" : i == EXT_CHARACTER ? kCharName[Port::character] : *on ? "ON" : "OFF";
}
static int sLastExt = -1;

static void DrawExtrasTab()
{
    const u32 good = Rgb(110, 220, 130), dim = T().dim;
    for (int i = 0; i < EXT_COUNT; ++i) {
        float x, y;
        SlotRect(i, &x, &y);
        const bool pressed = PressedLook(i);
        const int tint     = i + i / 2;
        Panel(x, y, 0.3f, OPT_W, OPT_H, pressed ? T().pressEdge : CellEdge(tint), pressed ? T().pressFill : CellFill(tint), 1);
        if (!T().cut)
            C2D_DrawRectSolid(x + 1, y + 1, 0.32f, 148, 1, CellLine(tint));
        bool on;
        const char *val = ExtValue(i, &on);
        Text(Tr(kExtName[i]), x + 7, y + 3, 0.42f, T().text, 0, 0.33f);
        Text(Tr(val), x + 7, y + 15, 0.5f, i == EXT_STAGES ? T().accent : on ? good : dim, 0, 0.33f);
    }
    if (sLastExt >= 0)
        Text(Tr(kExtHelp[sLastExt]), 12, HEADER_H + 8 + (EXT_COUNT + 1) / 2 * OPT_PITCH + 4, 0.4f, Rgb(240, 200, 80), C2D_WordWrap, 0.33f,
             W - 24);
}

static int ExtrasHit(int px, int py)
{
    for (int i = 0; i < EXT_COUNT; ++i) {
        float x, y;
        SlotRect(i, &x, &y);
        if (Inside(px, py, x, y, OPT_W, OPT_H))
            return i;
    }
    return -1;
}

static void ExtrasTap(int i)
{
    switch (i) {
        case EXT_IMMORTAL: Port::immortal = !Port::immortal; break;
        case EXT_AIRJUMP: Port::airJump = !Port::airJump; break;
        case EXT_SPEED: Port::ssSpeed = !Port::ssSpeed; break;
        case EXT_HIDDEN: Port::hiddenBoxes = !Port::hiddenBoxes; break;
        case EXT_CHARACTER: Port::character = (Port::character + 1) % CharCount(); break;
        case EXT_STAGES:
            sPick       = 1;
            sPickScroll = 0;
            DiagReset();
            break;
        default: return;
    }
    sLastExt = i;
}

// ---------------------------------------------------------------- THEME MANIA MENU's lists
// The game's OPTIONS menu as the Vita's THEME MANIA draws it, at the game's own scale: UIHeading's bar with the page's
// heading, a column of wide slanted black rows (the name in the slim letters at the left, the value in the small
// capitals in the right quarter, between the game's arrows on the chosen row), the chosen row's colour behind it and
// UIInfoLabel at the bottom with what it does. The chosen row stays in the middle slot and the rows move under it: a
// tap on another row brings it there, a drag or the arrows move the rows and choose the one that comes to the middle;
// on the chosen row a tap changes it (its left arrow: back). A list that fits does not move. OPTIONS and EXTRAS (not
// its STAGES list).

static bool ManiaList() { return T().slant && sGameFont; }

enum { ML_HIT = 600, ML_UP = 590, ML_DOWN = 591 };
enum { ML_ARROW_GAP = 5 };
// THEME MANIA MENU: wide rows under UIHeading, the label at the bottom; THEME PAUSE: narrower rows down the right, each
// `stair` pixels further left (PauseMenu's staircase), the names in the small capitals, the label under them
struct MlLook {
    float top, row, step, x, w, stair;
    int nameSet;
    bool pause;
};
static MlLook Look()
{
    if (T().slant == 2)
        return { HEADER_H + 40, 20, 25, W - 8 - 232, 232, 5, GS_LETTERS, true };
    return { HEADER_H + 42, 28, 31, 16, 288, 0, GS_SLIM, false };
}
static float RowX(const MlLook &L, int k) { return L.x - k * L.stair; }
static const u32 kMlText = 0xFFFFFFFF;
static u32 MlDim() { return Hex(0xC8D2F0); }
static u32 MlAccent() { return Hex(0xFFE45C); }
static u32 MlPulse() { return Hex(0xD07CA0); } // UIWidgets->buttonColors, half way through their cycle

struct ManiaItem {
    const char *name, *help;
    char value[32];
    int count; // >= 2: a choice (arrows when chosen); 0: an action; 1: a state
    int mark = -1; // an achievement's picture: 0 locked, 1 unlocked
    int ach  = -1; // which
    bool here = false; // EXTRAS > STAGES: the scene being played
    char nameBuf[96];
};
static int sMlSel[MSRC_COUNT], sMlScroll[MSRC_COUNT], sMlVisible = 5;
static int sMlTouchRow = -1, sMlTouchY, sMlTouchStart, sMlTouchScroll;
static bool sMlDragging, sMlBack;

static int MlSource() { return Port::tab == TAB_EXTRAS ? MSRC_EXTRAS : MSRC_OPTIONS; }
static int MlCount(int src)
{
    return src == MSRC_ACH ? AchCount() : src == MSRC_PICK ? PickCount() : src == MSRC_EXTRAS ? (int)EXT_COUNT : (int)OPT_ACCENT; // (ACCENT: the classic theme's, never a list)
}

static void MlItem(int src, int r, ManiaItem *it)
{
    it->value[0] = 0;
    it->mark     = -1;
    it->ach      = -1;
    it->here     = false;
    if (src == MSRC_ACH) {
        const AchievementInfo &a = achievementList[r];
        it->name                 = a.name.c_str();
        it->help                 = Tr(a.description.c_str());
        it->count                = 0;
        it->mark                 = a.achieved ? 1 : 0;
        it->ach                  = r;
        AchDateText(r, it->value, sizeof(it->value));
        if (!it->value[0])
            snprintf(it->value, sizeof(it->value), "%s", Tr(a.achieved ? "UNLOCKED" : "LOCKED"));
        return;
    }
    if (src == MSRC_PICK) {
        PickLabel(r, it->nameBuf, sizeof(it->nameBuf));
        it->name  = it->nameBuf;
        it->help  = "";
        it->count = 0;
        it->here  = sPick == 2 && sceneInfo.activeCategory == sPickCat
                   && sceneInfo.listPos == sceneInfo.listCategory[sPickCat].sceneOffsetStart + r;
        return;
    }
    if (src == MSRC_EXTRAS) {
        bool on;
        const char *val = ExtValue(r, &on);
        it->name        = Tr(kExtName[r]);
        it->help        = Tr(kExtHelp[r]);
        it->count       = r == EXT_STAGES ? 0 : r == EXT_CHARACTER ? CharCount() : 2;
        if (r != EXT_STAGES)
            snprintf(it->value, sizeof(it->value), "%s", Tr(val));
        return;
    }
    static const int kCount[OPT_COUNT] = { 3, 5, 5, 2, 3, 2, UI_THEME_COUNT, 2, 2, 0, ACCENT_COUNT };
    u32 col;
    it->name  = Tr(kOptName[r]);
    it->help  = Tr(kOptHelp[r]);
    it->count = kCount[r];
    OptValue(r, it->value, sizeof(it->value), &col);
}

// The chosen row changed: forward, or back (a choice of n goes n - 1 steps forward)
static void MlStep(int src, int r, int dir)
{
    if (src == MSRC_ACH) {
        sAchDetail = r;
        return;
    }
    if (src == MSRC_PICK) {
        PickChoose(r);
        return;
    }
    if (src == MSRC_EXTRAS) {
        if (r == EXT_CHARACTER && dir < 0) // back: the previous character
            Port::character = (Port::character + CharCount() - 1) % CharCount(), sLastExt = r;
        else
            ExtrasTap(r);
        return;
    }
    if (r == OPT_THEME) {
        Port::theme = (Port::theme + (dir < 0 ? UI_THEME_COUNT - 1 : 1)) % UI_THEME_COUNT;
        return;
    }
    ManiaItem it;
    MlItem(src, r, &it);
    const int times = dir < 0 && it.count > 2 ? it.count - 1 : 1;
    for (int i = 0; i < times; ++i) TapOption(r);
}

// Wraps `s` into lines of `width` pixels of the set's letters; returns how many (at most maxLines)
enum { ML_WRAP_COLS = 96, SET_SYSTEM = -1 };
static const float ML_SYS_SCALE = 0.42f;
// The system font's width of `s` at ML_SYS_SCALE, measured in a buffer of its own (the frame's is filled by the drawing)
static float SysTextW(const char *s)
{
    static C2D_TextBuf buf;
    if (!buf)
        buf = C2D_TextBufNew(256);
    C2D_TextBufClear(buf);
    C2D_Text t;
    C2D_TextParse(&t, buf, s);
    float w = 0, h = 0;
    C2D_TextGetDimensions(&t, ML_SYS_SCALE, ML_SYS_SCALE, &w, &h);
    return w;
}
static float WrapW(const char *s, int set) { return set == SET_SYSTEM ? SysTextW(s) : GameTextW(s, set); }

// set SET_SYSTEM: the system font at ML_SYS_SCALE
static int GameWrap(const char *s, int set, float width, char lines[][ML_WRAP_COLS], int maxLines)
{
    int n = 0;
    while (*s && n < maxLines) {
        while (*s == ' ')
            ++s;
        const char *end = s, *fit = NULL;
        char buf[ML_WRAP_COLS];
        for (;;) { // whole words while they fit
            const char *w = end;
            while (*w == ' ')
                ++w;
            while (*w && *w != ' ')
                ++w;
            const int len = (int)(w - s) < ML_WRAP_COLS - 1 ? (int)(w - s) : ML_WRAP_COLS - 1;
            memcpy(buf, s, len);
            buf[len] = 0;
            if (fit && WrapW(buf, set) > width)
                break;
            fit = end = w;
            if (!*w)
                break;
        }
        const int len = (int)(fit - s) < ML_WRAP_COLS - 1 ? (int)(fit - s) : ML_WRAP_COLS - 1;
        memcpy(lines[n], s, len);
        lines[n++][len] = 0;
        s = fit;
    }
    return n;
}

// A frame of the menu art centred on (cx, cy)
static void DrawMenuArt(int id, float cx, float cy, float z)
{
    const ArtFrame &a = sMenuArt[id];
    if (a.w)
        C2D_DrawImageAt(a.img, floorf(cx - a.w / 2.0f + 0.5f), floorf(cy - a.h / 2.0f + 0.5f), z, NULL, 1, 1); // whole pixels
}

// UIHeading: the bar with the page's heading (OPTIONS, EXTRAS), the port's name at its right
static void DrawManiaHeading(int heading)
{
    const ArtFrame &bar = sMenuArt[MART_HEADBAR];
    const bool menu     = T().slant == 3; // MAIN MENU: the bar in the middle
    const float bx = menu ? (W - (bar.w ? bar.w : 214)) / 2.0f : 4, by = HEADER_H + 3;
    if (bar.w)
        C2D_DrawImageAt(bar.img, bx, by, 0.3f, NULL, 1, 1);
    else
        SlantShape(bx, by, 214, 32, 24, Hex(0x2A6CF0), 0.3f);
    const float cx = bx + (bar.w ? bar.w : 214) / 2.0f, cy = by + (bar.h ? bar.h : 32) / 2.0f - 1;
    if (sMenuArt[MART_HEADING + heading].w)
        DrawMenuArt(MART_HEADING + heading, cx, cy, 0.31f);
    else
        GameText(heading ? "EXTRAS" : "OPTIONS", cx, cy, GS_MEDIUM, MlAccent(), C2D_AlignCenter, 0.31f);
    if (menu)
        return;
    GameText("SONIC MANIA 3DS", W - 8, by + 4, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
    char ver[32]; // the version without the build's commit
    snprintf(ver, sizeof(ver), "V%s", PORT_VERSION_LABEL);
    if (strchr(ver, '+'))
        *strchr(ver, '+') = 0;
    GameText("BY TINAUT1986", W - 8, by + 15, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
    GameText(ver, W - 8, by + 26, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
}

// PauseMenu's red band, its right end slanted back, the name on a black slanted box in it; the port's name at the right
static void DrawPauseHeading(int heading)
{
    const char *title = heading ? Tr("EXTRAS") : Tr("OPTIONS");
    const float tw = GameTextW(title, GS_MEDIUM), top = HEADER_H + 4, h = 26, cy = top + h / 2;
    const float bandW = 8 + tw + 56;
    const u32 red = Hex(0xE82858);
    C2D_DrawTriangle(0, top, red, bandW, top, red, 0, top + h, red, 0.3f);
    C2D_DrawTriangle(bandW, top, red, bandW - h, top + h, red, 0, top + h, red, 0.3f);
    const float bh = h - 8;
    SlantShape(8, top + 4, tw + 26 + bh / 2, bh, bh, Rgb(0, 0, 0), 0.31f);
    GameText(title, 8 + bh / 2 + 10, cy, GS_MEDIUM, kMlText, 0, 0.32f);
    char ver[32]; // the version without the build's commit
    snprintf(ver, sizeof(ver), "V%s", PORT_VERSION_LABEL);
    if (strchr(ver, '+'))
        *strchr(ver, '+') = 0;
    GameText("SONIC MANIA 3DS", W - 8, top + 2, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
    GameText("BY TINAUT1986", W - 8, top + 13, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
    GameText(ver, W - 8, top + 24, GS_SMALLFONT, MlDim(), C2D_AlignRight, 0.31f);
}

// UIInfoLabel: the chosen row's help (the system font: the game's small one is too wide to read in four lines), centred on a black slanted box at the bottom; returns its top
enum { ML_LABEL_LINE = 12, ML_LABEL_PAD = 4, ML_LABEL_LINES = 5 };
static float DrawManiaLabel(const char *text, bool measureOnly, float py = 0)
{
    if (!text || !text[0])
        return 0;
    char lines[ML_LABEL_LINES][ML_WRAP_COLS];
    const bool pause = Look().pause;
    const float maxW = W - 16;
    int n = 0;
    float bh = 0, room = 0;
    for (int want = 1; want <= ML_LABEL_LINES; ++want) { // the box leans as far as it is tall, which takes from the lines
        bh   = 2 * ML_LABEL_PAD + want * ML_LABEL_LINE;
        room = maxW - SlantLean(bh) - 2 * 10;
        n    = GameWrap(text, SET_SYSTEM, room, lines, want);
        char rest[ML_LABEL_LINES][ML_WRAP_COLS];
        if (want == ML_LABEL_LINES || GameWrap(text, SET_SYSTEM, room, rest, want + 1) <= want)
            break;
    }
    if (measureOnly)
        return bh;
    float tw = 0;
    for (int i = 0; i < n; ++i) tw = SysTextW(lines[i]) > tw ? SysTextW(lines[i]) : tw;
    const float lean = SlantLean(bh), bw = tw + 2 * 10, x = pause ? 8 + lean / 2 : (W - bw) / 2, y = pause ? py : H - 3 - bh;
    SlantShape(x, y, bw, bh, lean, Rgb(0, 0, 0), 0.4f);
    sShear = { true, x, y, bw, bh, lean };
    for (int i = 0; i < n; ++i)
        Text(lines[i], x + bw / 2, y + ML_LABEL_PAD + i * ML_LABEL_LINE - 1, ML_SYS_SCALE, kMlText, C2D_AlignCenter, 0.41f);
    sShear.on = false;
    return bh;
}

// The rows' layout: as many as fit above the label (and the arrow under them); the first one shown follows the chosen
// one, in the middle slot (above the first row or under the last one the slots are empty)
static int MlMiddle() { return (sMlVisible - 1) / 2; }
static void MlLayout(int src)
{
    ManiaItem it;
    MlItem(src, sMlSel[src], &it);
    const MlLook L       = Look();
    const float lh       = DrawManiaLabel(it.help, true);
    // MANIA: the label at the bottom (the arrow above it); PAUSE: the arrow and the label under the rows
    const float room = L.pause ? H - 4 - (lh ? lh + 6 : 0) - 14 : H - 3 - lh - ML_ARROW_GAP - 8;
    int fit          = (int)((room - L.top + (L.step - L.row)) / L.step);
    sMlVisible           = fit < 1 ? 1 : fit;
    const int n          = MlCount(src);
    if (sMlSel[src] >= n)
        sMlSel[src] = n ? n - 1 : 0;
    sMlScroll[src] = n <= sMlVisible ? 0 : sMlSel[src] - MlMiddle();
}

// Slots drawn (all of them while the list moves) and whether rows are hidden above / below
static int MlShown(int src)
{
    const int n = MlCount(src);
    return n <= sMlVisible ? n : sMlVisible;
}

// The value's centre and width on row k (MANIA: in the right quarter; PAUSE: at the right end, the arrow after it)
static void MlValueSpan(const ManiaItem &it, int k, float *vcx, float *vw)
{
    const MlLook L = Look();
    *vw            = it.value[0] ? GameTextW(it.value, GS_LETTERS) : 0;
    *vcx           = L.pause ? RowX(L, k) + L.w - SlantLean(L.row) / 2 - 22 - *vw / 2 : L.x + L.w * 3 / 4.0f;
}

// ---- THEME MAIN MENU's lists: the rows down a diagonal (each a row lower and as far to the left, their slanted ends
// in a line), the chosen one always at the same place, the list gliding to it; the chosen button's bounce and the colour
// behind it (UIButton_State_HandleButtonEnter / Leave), in the game's pixels at about the 3DS's scale
enum { DG_H = 28, DG_STEP = 36, DG_W = 224, DG_X = 64, DG_Y = HEADER_H + 72 };
struct MenuAnim {
    int src = -1, cur = -1, prev = -1;
    float off = 0, vel = 0, text = 0, tvel = 0; // the chosen one: its button and its text
    bool moving = false, tmoving = false;       // (a speed passes through 0 at the top of the bounce)
    float prevOff = 0, prevText = 0;            // the one left: back a pixel a frame
    float pos = 0;                              // the list's place, in rows
    u64 last = 0;
};
static MenuAnim sMenuAnim;
static bool sMenuAnimDrawn; // the last redraw had the list in it

static void MenuAnimStep(int src, int sel)
{
    sMenuAnimDrawn = true;
    MenuAnim &a   = sMenuAnim;
    const u64 now = svcGetSystemTick(), frame = SYSCLOCK_ARM11 / 60;
    if (a.src != src) {
        a      = MenuAnim();
        a.src  = src;
        a.pos  = (float)sel;
        a.last = now;
    }
    if (a.cur != sel) {
        a.prev = a.cur, a.prevOff = a.off, a.prevText = a.text;
        a.cur = sel, a.off = 0, a.vel = -2, a.text = 0, a.tvel = -2, a.moving = a.tmoving = true;
        if (a.pos == (float)a.prev || a.prev < 0)
            a.last = now; // still since the last redraw (a few a second): the bounce starts now, not done at once
    }
    int steps = (int)((now - a.last) / frame);
    a.last += (u64)steps * frame;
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

static bool MenuAnimating()
{
    const MenuAnim &a = sMenuAnim;
    // Only drawing the list moves it: left half way (another tab), it asked for a redraw every frame for good (issue #44).
    return sMenuAnimDrawn && T().slant == 3 && a.src >= 0 && (a.moving || a.tmoving || a.prevOff != 0 || a.prevText != 0 || a.pos != (float)a.cur);
}

static void DiagReset(int sel)
{
    sMlSel[MSRC_PICK] = sel;
    sMenuAnim.src     = -1; // another list: no glide from the last one
}

static void DiagRow(int r, float *x, float *y)
{
    const float k = (r - sMenuAnim.pos) * DG_STEP;
    *x = DG_X - k, *y = DG_Y + k;
}

static void ScissorOff();

// More rows past the ends: the game's arrows in the room the diagonal leaves, the up one at the top left of the rows,
// the down one at the bottom right (each shown while a row is cut off on its side)
static bool DiagArrow(int src, bool down, float clipTop, float clipBottom, float *x, float *y)
{
    const int n = MlCount(src);
    if (!n)
        return false;
    float rx, ry;
    DiagRow(down ? n - 1 : 0, &rx, &ry);
    if (down ? ry + DG_H <= clipBottom + 1 : ry >= clipTop - 1)
        return false;
    *y = down ? clipBottom - 12 : clipTop + 12;
    // the rows' left (right) ends at mid height lie on a line where x + y stays the same
    *x = down ? DG_X + DG_W + DG_Y + DG_H / 2.0f - *y + 18 : DG_X + DG_Y + DG_H / 2.0f - *y - 18;
    return true;
}

// The rows between clipTop and the label (clipBottom)
static void DrawDiagList(int src, float clipTop, float clipBottom)
{
    const int n = MlCount(src);
    if (sMlSel[src] >= n)
        sMlSel[src] = n ? n - 1 : 0;
    const int sel = sMlSel[src];
    MenuAnimStep(src, sel);
    const MenuAnim &a = sMenuAnim;
    const float lean = SlantLean(DG_H), scale = 1.5f;
    const bool sys   = src == MSRC_ACH || src == MSRC_PICK; // names in the system font (small letters, accents)
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (u32)(H - clipBottom), 0, (u32)(H - clipTop), W); // (the screen's rows upside down)
    for (int r = (int)floorf(a.pos) - 5; r <= (int)ceilf(a.pos) + 5; ++r) {
        if (r < 0 || r >= n)
            continue;
        float bx, by;
        DiagRow(r, &bx, &by);
        if (by + DG_H < clipTop || by > clipBottom)
            continue;
        ManiaItem it;
        MlItem(src, r, &it);
        const bool on = r == sel, pressed = sPressed == ML_HIT + r;
        const float off = r == a.cur ? a.off : r == a.prev ? a.prevOff : 0, txt = r == a.cur ? a.text : r == a.prev ? a.prevText : 0;
        const float d = roundf(-off * scale);
        // UIButton_Draw: the colour behind moved down-right by the bounce, the black body up-left by as much
        if (d)
            SlantShape(bx + d, by + d, DG_W, DG_H, lean, pressed ? Hex(0xE0B0E0) : MlPulse(), 0.3f);
        SlantShape(bx - d, by - d, DG_W, DG_H, lean, Rgb(0, 0, 0), 0.31f);
        const float x = bx - d, y = by - d, cy = y + DG_H / 2.0f + roundf(txt * scale);
        sShear = { true, x, y, DG_W, DG_H, lean };
        float tx = x + lean / 2 + 6;
        if (it.mark >= 0) {
            DrawAchMark(it.ach, tx + 11 + ShearDx(tx + 11, cy), cy, 22, it.mark != 0, 0.32f);
            tx += 30; // the value's line, lower, is moved left by the slant
        }
        if (tx + ShearDx(tx, cy) < 8) // a row gone out at the left: its name stays on the screen
            tx = 8 - ShearDx(tx, cy);
        if (sys) { // the name, and the value under it in small letters
            const float right = x + DG_W - lean / 2 - 6;
            TextFit(it.name, tx, cy - (it.value[0] ? 12 : 8), 0.45f, it.here ? MlAccent() : kMlText, right - tx, 0.32f);
            if (it.value[0])
                TextFit(it.value, tx, cy + 1, 0.36f, it.mark > 0 ? MlAccent() : MlDim(), right - tx, 0.32f);
            if (on)
                DrawMenuArt(MART_ARROW + 1, right - 4 + ShearDx(right - 4, cy), cy, 0.33f);
        }
        else { // (the room up to the value, its arrows always counted: the name keeps its size when chosen)
            const float vw = it.value[0] ? GameTextW(it.value, GS_LETTERS) : 0, vcx = x + DG_W * 3 / 4.0f;
            GameTextFit(it.name, tx, vcx - vw / 2 - (it.count >= 2 ? 16 : 0) - 6, cy, GS_SLIM, kMlText, 0.32f);
        }
        if (!sys && (it.value[0] || on)) {
            const float vw = it.value[0] ? GameTextW(it.value, GS_LETTERS) : 0, vcx = x + DG_W * 3 / 4.0f;
            if (it.value[0])
                GameText(it.value, vcx, cy, GS_LETTERS, on ? MlAccent() : MixC(MlAccent(), Hex(0x000000), 0.25f), C2D_AlignCenter, 0.32f);
            if (on && it.count >= 2) {
                DrawMenuArt(MART_ARROW, vcx - vw / 2 - 9 + ShearDx(vcx - vw / 2 - 9, cy), cy, 0.33f);
                DrawMenuArt(MART_ARROW + 1, vcx + vw / 2 + 9 + ShearDx(vcx + vw / 2 + 9, cy), cy, 0.33f);
            }
            else if (on && it.count == 0)
                DrawMenuArt(MART_ARROW + 1, vcx + (vw ? vw / 2 + 9 : 0) + ShearDx(vcx, cy), cy, 0.33f);
        }
        sShear.on = false;
    }
    ScissorOff();
    float ax, ay;
    if (DiagArrow(src, false, clipTop, clipBottom, &ax, &ay))
        DrawMenuArt(MART_ARROW + 2, ax, ay, 0.4f);
    if (DiagArrow(src, true, clipTop, clipBottom, &ax, &ay))
        DrawMenuArt(MART_ARROW + 3, ax, ay, 0.4f);
}

// The row under a touch in the diagonal list, -1: none
static int DiagHitAt(int src, int px, int py, float clipTop, float clipBottom)
{
    if (py < clipTop || py > clipBottom)
        return -1;
    float ax, ay;
    if (DiagArrow(src, false, clipTop, clipBottom, &ax, &ay) && fabsf(px - ax) < 16 && fabsf(py - ay) < 14)
        return ML_UP;
    if (DiagArrow(src, true, clipTop, clipBottom, &ax, &ay) && fabsf(px - ax) < 16 && fabsf(py - ay) < 14)
        return ML_DOWN;
    const int n = MlCount(src);
    for (int r = (int)floorf(sMenuAnim.pos) - 5; r <= (int)ceilf(sMenuAnim.pos) + 5; ++r) {
        if (r < 0 || r >= n)
            continue;
        float bx, by;
        DiagRow(r, &bx, &by);
        if (py < by - 2 || py >= by + DG_H + 2)
            continue;
        const float d = SlantLean(DG_H) * (0.5f - (py - by) / DG_H); // along the slant
        if (px >= bx + d - 4 && px < bx + d + DG_W + 4)
            return ML_HIT + r;
    }
    return -1;
}

static float DiagClipBottom(int src)
{
    ManiaItem it;
    MlItem(src, sMlSel[src], &it);
    const float lh = DrawManiaLabel(it.help, true);
    return H - 3 - lh - (lh ? 4 : 0);
}

// MAIN MENU: a list from clipTop down a diagonal, the chosen row's help under it
static void DrawDiagScreen(int src, float clipTop)
{
    DrawDiagList(src, clipTop, DiagClipBottom(src));
    if (src == MSRC_OPTIONS || src == MSRC_EXTRAS)
        DrawManiaHeading(src == MSRC_EXTRAS ? 1 : 0);
    if (!MlCount(src))
        return;
    ManiaItem it;
    MlItem(src, sMlSel[src], &it);
    DrawManiaLabel(it.help, false);
}

static void DrawManiaList()
{
    if (T().slant == 3) {
        DrawDiagScreen(MlSource(), HEADER_H + 40);
        return;
    }
    const int src = MlSource(), n = MlCount(src);
    const MlLook L = Look();
    if (L.pause)
        DrawPauseHeading(src == MSRC_EXTRAS ? 1 : 0);
    else
        DrawManiaHeading(src == MSRC_EXTRAS ? 1 : 0);
    MlLayout(src);
    const int scroll = sMlScroll[src], shown = MlShown(src);
    const float lean = SlantLean(L.row);
    for (int k = 0; k < shown; ++k) {
        const int r = scroll + k;
        if (r < 0 || r >= n)
            continue;
        ManiaItem it;
        MlItem(src, r, &it);
        const bool on = r == sMlSel[src], pressed = sPressed == ML_HIT + r;
        const float x = RowX(L, k), y = L.top + k * L.step, cy = y + L.row / 2.0f;
        if (on)
            SlantShape(x - 2, y - 2, L.w, L.row, lean, pressed ? Hex(0xE0B0E0) : MlPulse(), 0.3f);
        SlantShape(x, y, L.w, L.row, lean, Rgb(0, 0, 0), 0.31f);
        sShear = { true, x, y, L.w, L.row, lean };
        float vcx, vw;
        MlValueSpan(it, k, &vcx, &vw);
        GameTextFit(it.name, x + lean / 2 + 8, (it.value[0] ? vcx - vw / 2 : x + L.w) - (it.count >= 2 ? 16 : 0) - 6, cy, L.nameSet,
                    on ? kMlText : MlDim(), 0.32f);
        if (it.value[0])
            GameText(it.value, vcx, cy, GS_LETTERS, on ? MlAccent() : MixC(MlAccent(), T().bg, 0.25f), C2D_AlignCenter, 0.32f);
        if (on && it.count >= 2) {
            DrawMenuArt(MART_ARROW, vcx - vw / 2 - 9 + ShearDx(vcx - vw / 2 - 9, cy), cy, 0.33f);
            DrawMenuArt(MART_ARROW + 1, vcx + vw / 2 + 9 + ShearDx(vcx + vw / 2 + 9, cy), cy, 0.33f);
        }
        else if (on && it.count == 0) // an action: the right arrow alone, where tapping goes on
            DrawMenuArt(MART_ARROW + 1, vcx + (vw ? vw / 2 + 9 : 0) + ShearDx(vcx, cy), cy, 0.33f);
        sShear.on = false;
    }
    // more above or below: the game's arrows
    const float bottom = L.top + shown * L.step - (L.step - L.row), ax = L.x + L.w / 2.0f - (shown - 1) * L.stair / 2;
    if (scroll > 0)
        DrawMenuArt(MART_ARROW + 2, ax, L.top - 4, 0.33f);
    if (scroll + shown < n)
        DrawMenuArt(MART_ARROW + 3, ax, bottom + ML_ARROW_GAP + 2, 0.33f);
    ManiaItem it;
    MlItem(src, sMlSel[src], &it);
    DrawManiaLabel(it.help, false, bottom + 14);
}

// The row under a touch (or ML_UP / ML_DOWN, the arrows), -1: none
static int MlHitAt(int src, int px, int py)
{
    const MlLook L = Look();
    const int n = MlCount(src), scroll = sMlScroll[src], shown = MlShown(src);
    const float bottom = L.top + shown * L.step - (L.step - L.row), ax = L.x + L.w / 2.0f - (shown - 1) * L.stair / 2;
    if (scroll > 0 && Inside(px, py, ax - 30, L.top - 2 * ML_ARROW_GAP - 8, 60, 2 * ML_ARROW_GAP + 6))
        return ML_UP;
    if (scroll + shown < n && Inside(px, py, ax - 30, bottom, 60, 2 * ML_ARROW_GAP + 10))
        return ML_DOWN;
    for (int k = 0; k < shown; ++k)
        if (scroll + k >= 0 && scroll + k < n && Inside(px, py, RowX(L, k) - L.row / 2.0f, L.top + k * L.step - 2, L.w + L.row, L.row + 4))
            return ML_HIT + scroll + k;
    return -1;
}

// The touches of a list: returns what looks pressed
// MAIN MENU's diagonal: a tap chooses a row (the list glides to it) or steps (opens) the chosen one; a drag up or down
// goes through the rows. Returns what looks pressed.
static int DiagInput(int src, u32 held, u32 down, const touchPosition &t, float clipTop)
{
    const int n = MlCount(src);
    {
        if (down & KEY_TOUCH) {
            sMlTouchRow = n ? DiagHitAt(src, t.px, t.py, clipTop, DiagClipBottom(src)) : -1;
            sMlTouchY = sMlTouchStart = t.py;
            sMlTouchScroll            = sMlSel[src];
            sMlDragging               = false;
            sMlBack                   = false;
            if (sMlTouchRow >= ML_HIT && sMlTouchRow - ML_HIT == sMlSel[src]) {
                ManiaItem it;
                MlItem(src, sMlSel[src], &it);
                float bx, by;
                DiagRow(sMlSel[src], &bx, &by);
                const float vw = it.value[0] ? GameTextW(it.value, GS_LETTERS) : 0, vcx = bx + DG_W * 3 / 4.0f; // (the slant moves nothing at the middle row)
                sMlBack = it.count >= 2 && t.px < vcx - vw / 2 + 2;
            }
        }
        if ((held & KEY_TOUCH) && sMlTouchY >= 0) {
            if (abs(t.py - sMlTouchStart) > 6)
                sMlDragging = true;
            if (sMlDragging) {
                int to = sMlTouchScroll + (int)((sMlTouchStart - t.py) / DG_STEP);
                to     = to < 0 ? 0 : to >= n ? n - 1 : to;
                if (to != sMlSel[src])
                    sMlSel[src] = to, sDirty = true;
            }
            sMlTouchY = t.py;
            return sMlDragging ? -1 : sMlTouchRow;
        }
        if (!(held & KEY_TOUCH) && sMlTouchY >= 0) {
            const int hit = sMlDragging ? -1 : sMlTouchRow;
            if ((hit == ML_UP && sMlSel[src] > 0) || (hit == ML_DOWN && sMlSel[src] < n - 1))
                sMlSel[src] += hit == ML_UP ? -1 : 1;
            else if (hit >= ML_HIT && hit - ML_HIT < n) {
                const int r = hit - ML_HIT;
                if (r != sMlSel[src])
                    sMlSel[src] = r;
                else
                    MlStep(src, r, sMlBack ? -1 : 1);
                SaveAll();
            }
            sMlTouchY   = -1;
            sMlDragging = false;
            sDirty      = true;
        }
        return -1;
    }
}

static int ManiaInput(u32 held, u32 down, const touchPosition &t)
{
    const int src = MlSource(), n = MlCount(src);
    if (T().slant == 3)
        return DiagInput(src, held, down, t, HEADER_H + 40);
    if (down & KEY_TOUCH) {
        sMlTouchRow = MlHitAt(src, t.px, t.py);
        sMlTouchY = sMlTouchStart = t.py;
        sMlTouchScroll            = sMlSel[src]; // (what a drag moves from: the chosen row)
        sMlDragging               = false;
        sMlBack                   = false;
        if (sMlTouchRow >= ML_HIT && sMlTouchRow - ML_HIT == sMlSel[src]) { // on the chosen row's left arrow: back
            ManiaItem it;
            MlItem(src, sMlSel[src], &it);
            float vcx, vw;
            MlValueSpan(it, sMlTouchRow - ML_HIT - sMlScroll[src], &vcx, &vw);
            sMlBack = it.count >= 2 && t.px >= vcx - vw / 2 - 22 && t.px < vcx - vw / 2 + 2;
        }
        if (sMlTouchRow < 0)
            sMlTouchY = -1;
    }
    if ((held & KEY_TOUCH) && sMlTouchY >= 0) {
        if (abs(t.py - sMlTouchStart) > 6 && sMlTouchRow >= ML_HIT)
            sMlDragging = true;
        if (sMlDragging) { // the rows follow the finger; the one in the middle is chosen
            int to = sMlTouchScroll + (int)((sMlTouchStart - t.py) / Look().step);
            to     = to < 0 ? 0 : to > n - 1 ? n - 1 : to;
            if (to != sMlSel[src]) {
                sMlSel[src] = to;
                MlLayout(src);
                sDirty = true;
            }
        }
        sMlTouchY = t.py;
        return sMlDragging ? -1 : sMlTouchRow;
    }
    if (!(held & KEY_TOUCH) && sMlTouchY >= 0) { // released: a tap acts
        const int hit = sMlDragging ? -1 : sMlTouchRow;
        if (hit == ML_UP || hit == ML_DOWN) {
            sMlSel[src] += hit == ML_UP ? -1 : 1;
            sMlSel[src] = sMlSel[src] < 0 ? 0 : sMlSel[src] > n - 1 ? n - 1 : sMlSel[src];
            MlLayout(src);
        }
        else if (hit >= ML_HIT && hit - ML_HIT < n) {
            const int r = hit - ML_HIT;
            if (r != sMlSel[src]) { // chosen: it moves to the middle
                sMlSel[src] = r;
                MlLayout(src);
            }
            else
                MlStep(src, r, sMlBack ? -1 : 1);
            SaveAll();
        }
        sMlTouchY   = -1;
        sMlDragging = false;
        sDirty      = true;
    }
    return -1;
}

// The install-only FTP server of a production build (dev-ftp.txt, DevFtp): a strip over every tab with its address and
// a CANCEL that stops it until the game is opened again.
enum { DEVFTP_X = 236, DEVFTP_Y = 208, DEVFTP_W = 78, DEVFTP_H = 28 };

static void DrawDevFtp()
{
    if (!DevFtp::InstallOnly())
        return;
    C2D_DrawRectSolid(0, DEVFTP_Y - 4, 0.76f, W, H - DEVFTP_Y + 4, C2D_Color32(0, 0, 0, 200));
    Text("FTP (INSTALL ONLY)", 8, DEVFTP_Y, 0.42f, T().accent, 0, 0.78f);
    Text(DevFtp::Address(), 8, DEVFTP_Y + 14, 0.42f, T().text, 0, 0.78f);
    Button(DEVFTP_X, DEVFTP_Y, DEVFTP_W, DEVFTP_H - 4, "CANCEL", false, T().cellEdge, T().text, 0.78f);
}

static unsigned sDrawCount;
static u64 sDrawTicks;

void BottomUi::DrawStats(unsigned *count, float *ms)
{
    *count = sDrawCount;
    *ms    = sDrawTicks * (1000.0f / SYSCLOCK_ARM11);
}

// ---------------------------------------------------------------- ONLINE tab: netplay (Net/NetPlay.hpp)

// The page is a list of buttons made anew for its state (OnlineButtons), drawn and hit alike; the rest is text.
enum {
    ON_HOST = 800, // + the way
    ON_JOIN = 810,
    ON_KEY  = 820, // + the letter
    ON_FOUND = 860,
    ON_DEL = 870, ON_KEYBACK, ON_KEYJOIN, ON_CANCEL, ON_OK, ON_MODE, ON_ZONE_PREV, ON_ZONE_NEXT, ON_ACT, ON_ITEMS, ON_LIVES, ON_CHAR, ON_START, ON_LEAVE,
    ON_LEAVEMATCH, ON_NET, ON_NETBACK, ON_P2P, ON_SERVER, ON_EDIT, ON_AKEY = 900, // + the character of the address
};
struct OnButton {
    float x, y, w, h;
    int id;
    const char *label;
    bool enabled;
};
static bool sKeypad;
static bool sNetPage;                                // INTERNET's own page: the way (peer to peer or a server), host or join
static bool sAddrPad;                                // the server's address being typed
static char sAddr[NetPlay::SERVER_MAX + 1];
static const char kAddrKeys[] = "1234567890qwertyuiopasdfghjkl-zxcvbnm.:"; // ten to a row
static char sTyped[NetLink::CODE_LEN + 1];
static const char *const kWayName[NetPlay::WAY_COUNT] = { "LOCAL WIRELESS", "SAME WI-FI", "INTERNET" };
static const char *const kWayHint[NetPlay::WAY_COUNT] = { "SIDE BY SIDE, NO ROUTER", "BOTH ON THE SAME ROUTER", "ANYWHERE, WITH A ROOM CODE" };
static const char *const kNetChar[5]                  = { "SONIC", "TAILS", "KNUCKLES", "MIGHTY", "RAY" };
static const char *const kNetItems[3]                 = { "NORMAL", "RANDOM", "TELEPORT" };

static int OnlineButtons(OnButton out[48])
{
    int n = 0;
    auto add = [&](float x, float y, float w, float h, int id, const char *label, bool enabled = true) { out[n++] = { x, y, w, h, id, label, enabled }; };
    const float top = HEADER_H + 4;
    switch (NetPlay::GetPhase()) {
        case NetPlay::OFF:
            if (sAddrPad) {
                static char keys[sizeof(kAddrKeys)][2];
                for (int i = 0; kAddrKeys[i]; ++i) {
                    keys[i][0] = kAddrKeys[i];
                    add(6 + (i % 10) * 31.0f, top + 56 + (i / 10) * 28.0f, 29, 26, ON_AKEY + i, keys[i]);
                }
                add(8, H - 34, 98, 28, ON_KEYBACK, "BACK");
                add(111, H - 34, 98, 28, ON_DEL, "DELETE", sAddr[0] != 0);
                add(214, H - 34, 98, 28, ON_KEYJOIN, "OK");
            }
            else if (sKeypad) {
                static char keys[32][2];
                for (int i = 0; i < 32; ++i) {
                    keys[i][0] = NetLink::kCodeChars[i];
                    add(8 + (i % 8) * 38.0f, top + 56 + (i / 8) * 28.0f, 36, 26, ON_KEY + i, keys[i]);
                }
                add(8, H - 34, 98, 28, ON_KEYBACK, "BACK");
                add(111, H - 34, 98, 28, ON_DEL, "DELETE", sTyped[0] != 0);
                add(214, H - 34, 98, 28, ON_KEYJOIN, "JOIN", strlen(sTyped) == NetLink::CODE_LEN);
            }
            else if (sNetPage) {
                add(8, top + 22, 304, 40, ON_P2P, "");
                add(8, top + 68, 228, 40, ON_SERVER, "");
                add(242, top + 68, 70, 40, ON_EDIT, "EDIT");
                add(8, H - 34, 98, 28, ON_NETBACK, "BACK");
                add(111, H - 34, 98, 28, ON_HOST + NetPlay::WAY_INTERNET, "HOST");
                add(214, H - 34, 98, 28, ON_JOIN + NetPlay::WAY_INTERNET, "JOIN");
            }
            else
                for (int w = 0; w < NetPlay::WAY_COUNT; ++w) {
                    if (w == NetPlay::WAY_INTERNET) {
                        add(158, top + 22 + w * 52, 154, 36, ON_NET, "PLAY ONLINE");
                        continue;
                    }
                    add(158, top + 22 + w * 52, 74, 36, ON_HOST + w, "HOST");
                    add(238, top + 22 + w * 52, 74, 36, ON_JOIN + w, "JOIN");
                }
            break;
        case NetPlay::CONNECTING:
            if (!NetPlay::IsHost() && NetPlay::GetWay() != NetPlay::WAY_INTERNET)
                for (int i = 0; i < NetPlay::FoundCount(); ++i)
                    if (NetPlay::Chosen() < 0 || NetPlay::Chosen() == i)
                        add(40, top + 36 + i * 28, W - 80, 26, ON_FOUND + i, NetPlay::FoundName(i), NetPlay::Chosen() < 0);
            add(90, H - 34, 140, 28, ON_CANCEL, "CANCEL");
            break;
        case NetPlay::LOBBY: {
            const bool host = NetPlay::IsHost();
            const NetPlay::Choice c = NetPlay::HostPick();
            add(8, top + 46, 150, 30, ON_MODE, c.mode == NetLink::MODE_VERSUS ? "VERSUS" : "CO-OP", host);
            add(162, top + 46, 150, 30, ON_CHAR, kNetChar[NetPlay::Character(host ? 0 : 1)]);
            if (host) {
                add(8, top + 80, 30, 30, ON_ZONE_PREV, "<");
                add(206, top + 80, 30, 30, ON_ZONE_NEXT, ">");
            }
            const bool versus = c.mode == NetLink::MODE_VERSUS;
            add(240, top + 80, 72, 30, ON_ACT, c.act ? "ACT 2" : "ACT 1", host && (!versus || NetPlay::VersusAct(c.zone, c.act ^ 1)));
            if (versus) {
                add(162, top + 113, 150, 28, ON_ITEMS, kNetItems[c.items], host);
                add(162, top + 144, 150, 28, ON_LIVES, c.lives == 1 ? "1 LIFE" : c.lives ? "3 LIVES" : "ENDLESS LIVES", host);
            }
            add(8, H - 34, 100, 28, ON_LEAVE, "LEAVE");
            if (host)
                add(114, H - 34, 198, 28, ON_START, NetPlay::Starting() ? "PLEASE WAIT" : "START", !NetPlay::Starting());
            break;
        }
        case NetPlay::PLAYING:
            add(60, H - 72, 200, 28, ON_LEAVEMATCH, "LEAVE THE MATCH");
            add(60, H - 38, 200, 28, ON_LEAVE, "DISCONNECT");
            break;
        case NetPlay::FAILED: add(90, H - 60, 140, 30, ON_OK, "OK"); break;
    }
    return n;
}

static int OnlineHit(int px, int py)
{
    OnButton b[48];
    const int n = OnlineButtons(b);
    for (int i = 0; i < n; ++i)
        if (b[i].enabled && Inside(px, py, b[i].x, b[i].y, b[i].w, b[i].h))
            return b[i].id;
    return -1;
}

static void OnlineTap(int id)
{
    NetPlay::Choice &c = NetPlay::Pick();
    if (id >= ON_HOST && id < ON_HOST + NetPlay::WAY_COUNT)
        NetPlay::Host((NetPlay::Way)(id - ON_HOST));
    else if (id == ON_JOIN + NetPlay::WAY_INTERNET)
        sKeypad = true, sTyped[0] = 0;
    else if (id >= ON_JOIN && id < ON_JOIN + NetPlay::WAY_COUNT)
        NetPlay::Join((NetPlay::Way)(id - ON_JOIN));
    else if (id >= ON_KEY && id < ON_KEY + 32) {
        const size_t len = strlen(sTyped);
        if (len < NetLink::CODE_LEN)
            sTyped[len] = NetLink::kCodeChars[id - ON_KEY], sTyped[len + 1] = 0;
    }
    else if (id >= ON_AKEY && id < ON_AKEY + (int)sizeof(kAddrKeys) - 1) {
        const size_t len = strlen(sAddr);
        if (len < NetPlay::SERVER_MAX)
            sAddr[len] = kAddrKeys[id - ON_AKEY], sAddr[len + 1] = 0;
    }
    else if (id >= ON_FOUND && id < ON_FOUND + NetLink::FOUND_MAX)
        NetPlay::ChooseFound(id - ON_FOUND);
    else
        switch (id) {
            case ON_NET: sNetPage = true; break;
            case ON_NETBACK: sNetPage = false; break;
            case ON_P2P: NetPlay::SetUseServer(false); break;
            case ON_SERVER:
                if (NetPlay::Server()[0]) {
                    NetPlay::SetUseServer(true);
                    break;
                }
                // none yet: straight to its address
            case ON_EDIT:
                strcpy(sAddr, NetPlay::Server());
                sAddrPad = true;
                break;
            case ON_DEL:
                if (sAddrPad) {
                    if (sAddr[0])
                        sAddr[strlen(sAddr) - 1] = 0;
                }
                else if (sTyped[0])
                    sTyped[strlen(sTyped) - 1] = 0;
                break;
            case ON_KEYBACK: sKeypad = sAddrPad = false; break;
            case ON_KEYJOIN:
                if (sAddrPad) {
                    sAddrPad = false;
                    NetPlay::SetServer(sAddr); // (empty: no server any more)
                    break;
                }
                sKeypad = false;
                NetPlay::Join(NetPlay::WAY_INTERNET, sTyped);
                break;
            case ON_MODE: NetPlay::NextMode(); break;
            case ON_ZONE_PREV: NetPlay::NextZone(-1); break;
            case ON_ZONE_NEXT: NetPlay::NextZone(1); break;
            case ON_ACT: NetPlay::NextAct(); break;
            case ON_LIVES: NetPlay::NextLives(); break;
            case ON_ITEMS: c.items = (c.items + 1) % 3; break;
            case ON_CHAR: NetPlay::NextCharacter(); break;
            case ON_START: NetPlay::StartMatch(); break;
            case ON_LEAVEMATCH: NetPlay::LeaveMatch(); break;
            case ON_CANCEL:
            case ON_OK:
            case ON_LEAVE: NetPlay::Leave(); break;
            default: break;
        }
}

static void DrawOnlineResult(float y)
{
    const NetPlay::MatchResult &r = NetPlay::LastResult();
    if (!r.valid)
        return;
    const u32 good = Rgb(110, 220, 130), bad = Rgb(240, 100, 100), warn = Rgb(240, 200, 80);
    if (!r.finished || r.mode != NetLink::MODE_VERSUS) {
        Text(Tr(r.finished ? "THE END" : "MATCH LEFT"), 12, y + 8, 0.45f, T().dim, 0, 0.33f);
        return;
    }
    const int me = NetPlay::IsHost() ? 0 : 1;
    const bool draw = r.winner == 0 || r.winner == 3;
    Text(Tr(draw ? "DRAW" : r.winner == (1 << me) ? "YOU WIN" : "YOU LOSE"), 12, y, 0.5f, draw ? warn : r.winner == (1 << me) ? good : bad, 0, 0.33f);
    for (int k = 0; k < 2; ++k) {
        const int p = k ? 1 - me : me;
        char line[64];
        if (r.p[p].finished)
            snprintf(line, sizeof(line), "%s  %d'%02d\"%02d  %d", k ? NetPlay::PeerName() : Tr("YOU"), r.p[p].minutes, r.p[p].seconds, r.p[p].centis,
                     r.p[p].score);
        else
            snprintf(line, sizeof(line), "%s  -", k ? NetPlay::PeerName() : Tr("YOU"));
        TextFit(line, 12, y + 15 + k * 11, 0.36f, T().text, 146, 0.33f);
    }
}

// The page's title; MAIN MENU: on a black tail, as pale letters are lost on its yellow
static void OnlineTitle(const char *text, float y, float scale, u32 col)
{
    if (T().slant == 3) {
        const float w = SysTextWAt(text, scale) + 16, x = (W - w) / 2;
        SlantShape(x, y - 1, w, 17, 17, Rgb(0, 0, 0), 0.3f);
        sShear.on = false;
    }
    Text(text, W / 2.0f, y, scale, col, C2D_AlignCenter, 0.33f);
}

static void DrawOnlineTab()
{
    const float top = HEADER_H + 4;
    char line[96];
    const NetPlay::Phase phase = NetPlay::GetPhase();
    if (phase != NetPlay::OFF)
        sKeypad = sAddrPad = false;
    switch (phase) {
        case NetPlay::OFF:
            if (sAddrPad) {
                OnlineTitle(Tr("THE SERVER'S ADDRESS"), top + 2, 0.45f, T().label);
                Panel(8, top + 20, 0.3f, W - 16, 30, T().boxEdge, T().boxFill, 1);
                // The end of a long one, where the typing goes on
                const size_t len = strlen(sAddr);
                snprintf(line, sizeof(line), "%s%s_", len > 32 ? "..." : "", sAddr + (len > 32 ? len - 30 : 0));
                Text(line, 14, top + 28, 0.5f, T().text, 0, 0.33f);
                break;
            }
            if (sNetPage && !sKeypad) {
                OnlineTitle(Tr("INTERNET"), top + 1, 0.5f, T().accent);
                break; // the two ways are written over their buttons, below
            }
            if (sKeypad) {
                OnlineTitle(Tr("TYPE THE HOST'S ROOM CODE"), top + 2, 0.45f, T().label);
                const size_t len = strlen(sTyped);
                for (int i = 0; i < NetLink::CODE_LEN; ++i) {
                    const float x = 28 + i * 33.0f;
                    Panel(x, top + 20, 0.3f, 30, 30, (size_t)i == len ? T().pressEdge : T().boxEdge, T().boxFill, 1);
                    if ((size_t)i < len) {
                        const char k[2] = { sTyped[i], 0 };
                        Text(k, x + 15, top + 23, 0.75f, T().text, C2D_AlignCenter, 0.33f);
                    }
                }
                break;
            }
            OnlineTitle(Tr("PLAY WITH ANOTHER CONSOLE"), top + 1, 0.5f, T().accent);
            for (int w = 0; w < NetPlay::WAY_COUNT; ++w) {
                const float y = top + 18 + w * 52;
                Panel(4, y, 0.25f, W - 8, 46, CellEdge(w), CellFill(w), 1);
                Text(Tr(kWayName[w]), 12, y + 7, 0.48f, T().text, 0, 0.33f);
                Text(Tr(kWayHint[w]), 12, y + 25, 0.34f, T().label, C2D_WordWrap, 0.33f, 142);
            }
            Text(Tr("BOTH NEED THE SAME VERSION OF THE PORT AND THE SAME DATA.RSDK"), W / 2.0f, H - 28, 0.36f, T().footer,
                 C2D_AlignCenter | C2D_WordWrap, 0.33f, W - 16);
            break;
        case NetPlay::CONNECTING:
            OnlineTitle(Tr(kWayName[NetPlay::GetWay()]), top + 1, 0.5f, T().accent);
            Text(Tr(NetPlay::Status()), W / 2.0f, top + 18, 0.45f, T().text, C2D_AlignCenter, 0.33f);
            if (NetPlay::GetWay() == NetPlay::WAY_WIFI && !NetPlay::FoundCount() && NetPlay::Address()[0]) {
                snprintf(line, sizeof(line), "%s: %s", Tr("THIS CONSOLE"), NetPlay::Address());
                Text(line, W / 2.0f, top + 60, 0.45f, T().label, C2D_AlignCenter, 0.33f);
                Text(Tr("NOTHING FOUND? BOTH ON THE SAME BOX, THE GAME LET THROUGH THE PC'S FIREWALL WITH AN EMULATOR, OR USE INTERNET"), W / 2.0f, top + 86,
                     0.38f, T().footer, C2D_AlignCenter | C2D_WordWrap, 0.33f, W - 30);
            }
            if (NetPlay::GetWay() == NetPlay::WAY_INTERNET) {
                static const char *const kRouter[] = { "", "STRICT", "NORMAL", "OPEN" };
                const bool server = NetPlay::UseServer() && !NetPlay::ServerMissing();
                const int router = server ? 0 : NetPlay::Router();
                if (router > 0 && router < 4) {
                    snprintf(line, sizeof(line), "%s: %s", Tr("YOUR ROUTER"), Tr(kRouter[router]));
                    Text(line, W / 2.0f, top + 33, 0.38f, router == NetLink::ROUTER_STRICT ? Rgb(240, 200, 80) : Rgb(110, 220, 130), C2D_AlignCenter, 0.33f);
                }
                if (NetPlay::ServerMissing())
                    TextFit(Tr("NO ANSWER FROM THE SERVER: PEER TO PEER"), 20, H - 48, 0.38f, Rgb(240, 200, 80), W - 40, 0.33f);
                if (NetPlay::IsHost()) {
                    Panel(40, top + 48, 0.3f, W - 80, 62, T().boxEdge, T().boxFill, 1);
                    Text(Tr("ROOM CODE"), W / 2.0f, top + 52, 0.4f, T().label, C2D_AlignCenter, 0.33f);
                    snprintf(line, sizeof(line), "%.4s %.4s", NetPlay::Code(), NetPlay::Code() + 4);
                    Text(line, W / 2.0f, top + 68, 1.1f, Rgb(255, 255, 255), C2D_AlignCenter, 0.33f);
                }
                Text(Tr(server ? "BOTH PLAYERS MUST CHOOSE THE SAME SERVER" : "GIVE THE CODE ONLY TO WHO YOU PLAY WITH: THE CONSOLES LEARN EACH OTHER'S IP ADDRESS"), W / 2.0f, H - 72, 0.38f, T().footer,
                     C2D_AlignCenter | C2D_WordWrap, 0.33f, W - 30);
            }
            break;
        case NetPlay::LOBBY: {
            const bool host = NetPlay::IsHost();
            const NetPlay::Choice c = NetPlay::HostPick();
            Panel(4, top, 0.25f, W - 8, 42, T().boxEdge, T().boxFill, 1);
            snprintf(line, sizeof(line), "%s: %s", Tr("WITH"), NetPlay::PeerName());
            Text(line, 12, top + 4, 0.5f, T().text, 0, 0.33f);
            snprintf(line, sizeof(line), "PING %d MS", NetPlay::PingMs());
            Text(line, W - 12, top + 4, 0.42f, NetPlay::PingMs() < 100 ? Rgb(110, 220, 130) : Rgb(240, 200, 80), C2D_AlignRight, 0.33f);
            if (NetPlay::Status()[0]) // (an older match's end, a start that failed)
                TextFit(Tr(NetPlay::Status()), 12, top + 23, 0.4f, Rgb(240, 200, 80), W - 24, 0.33f);
            else {
                snprintf(line, sizeof(line), "%s: %s", Tr("THEIR CHARACTER"), kNetChar[NetPlay::Character(host ? 1 : 0)]);
                Text(line, 12, top + 23, 0.4f, T().label, 0, 0.33f);
                snprintf(line, sizeof(line), "%s %d - %d", Tr("WINS"), NetPlay::Wins(host ? 0 : 1), NetPlay::Wins(host ? 1 : 0));
                Text(line, W - 12, top + 23, 0.4f, T().label, C2D_AlignRight, 0.33f);
            }
            Text(NetPlay::kZoneName[c.zone], host ? 122 : 116, top + 88, 0.44f, T().text, C2D_AlignCenter, 0.33f);
            if (NetPlay::LastResult().valid)
                DrawOnlineResult(top + 114);
            else
                Text(Tr(c.mode == NetLink::MODE_VERSUS ? "RACE TO THE SIGNPOST, EACH ON THEIR OWN SCREEN" : "THE WHOLE GAME TOGETHER: THE HOST LEADS, THE CAMERA FOLLOWS THEM"),
                     12, top + 116, 0.36f, T().dim, C2D_WordWrap, 0.33f, c.mode == NetLink::MODE_VERSUS ? 144 : W - 24);
            if (!host)
                Text(Tr("THE HOST CHOOSES AND STARTS"), 212, H - 27, 0.42f, T().label, C2D_AlignCenter, 0.33f);
            break;
        }
        case NetPlay::PLAYING:
            snprintf(line, sizeof(line), "%s: %s", Tr("WITH"), NetPlay::PeerName());
            Text(line, W / 2.0f, top + 14, 0.6f, T().text, C2D_AlignCenter, 0.33f);
            snprintf(line, sizeof(line), "PING %d MS   %s %d MS", NetPlay::PingMs(), Tr("INPUT DELAY"), NetPlay::InputDelay() * 1000 / 60);
            Text(line, W / 2.0f, top + 38, 0.45f, T().label, C2D_AlignCenter, 0.33f);
            Text(Tr("NOTHING IS SAVED DURING A MATCH"), W / 2.0f, top + 70, 0.42f, T().dim, C2D_AlignCenter, 0.33f);
            break;
        case NetPlay::FAILED:
            Panel(16, top + 30, 0.25f, W - 32, 80, T().boxEdge, T().boxFill, 1);
            Text(Tr(NetPlay::Status()), W / 2.0f, top + 50, 0.52f, Rgb(240, 200, 80), C2D_AlignCenter | C2D_WordWrap, 0.33f, W - 52);
            break;
    }
    OnButton b[48];
    const int n = OnlineButtons(b);
    for (int i = 0; i < n; ++i) {
        const bool pressed = sPressed == b[i].id;
        const bool yes = b[i].id == ON_START || b[i].id == ON_KEYJOIN;
        if (b[i].id == ON_P2P || b[i].id == ON_SERVER) { // a choice: the one in use lit, two lines in each
            const bool server = b[i].id == ON_SERVER, on = NetPlay::UseServer() == server;
            const u32 good = Rgb(110, 220, 130);
            Panel(b[i].x, b[i].y, 0.3f, b[i].w, b[i].h, pressed ? T().pressEdge : on ? good : T().cellEdge, pressed ? T().pressFill : T().cellFill, 1);
            snprintf(line, sizeof(line), "%s%s", on ? "> " : "", Tr(server ? "DEDICATED SERVER" : "PEER TO PEER"));
            Text(line, b[i].x + 8, b[i].y + 5, 0.46f, on ? good : T().text, 0, 0.33f);
            const char *under = !server ? Tr("CONSOLE TO CONSOLE, NOTHING TO SET UP") : NetPlay::Server()[0] ? NetPlay::Server() : Tr("NONE: TOUCH TO TYPE ITS ADDRESS");
            TextFit(under, b[i].x + 8, b[i].y + 22, 0.38f, T().label, b[i].w - 16, 0.33f);
            continue;
        }
        Button(b[i].x, b[i].y, b[i].w, b[i].h, b[i].label, pressed, yes && b[i].enabled ? Rgb(110, 220, 130) : T().cellEdge, b[i].enabled ? T().text : T().dim, 0.3f);
    }
}

// Over any tab, while the other console's keys do not come
static bool NetWaitShown() { return NetPlay::WaitingMs() > 700; }
static void DrawNetWait()
{
    if (!NetWaitShown())
        return;
    C2D_DrawRectSolid(0, H - 98, 0.94f, W, 20, Rgb(0, 0, 0));
    char line[96];
    snprintf(line, sizeof(line), "%s  %u S", Tr("WAITING FOR THE OTHER PLAYER..."), NetPlay::WaitingMs() / 1000);
    Text(line, W / 2.0f, H - 95, 0.45f, Rgb(240, 200, 80), C2D_AlignCenter, 0.95f);
}

// The element a hit stands for, where the ripple has one (cells, the stage list's rows, the information box's OK)
static bool RippleRect(int hit, float *x, float *y, float *w, float *h)
{
    if (hit < 0 || UpdatePromptShown())
        return false;
    *w = OPT_W, *h = OPT_H;
    if (sInfo.open) {
        if (hit != INFO_OK)
            return false;
        InfoOkRect(x, y, w, h);
        return true;
    }
    if (Port::tab == TAB_OPTIONS && !sThemeOpen) {
        const int cell = hit == OPT_WARN ? OPT_FRAMES : hit >= OPT_INFO && hit < OPT_INFO + OPT_COUNT ? hit - OPT_INFO : hit;
        if (cell < 0 || cell >= OPT_COUNT)
            return false;
        OptRect(cell, x, y);
        return true;
    }
    if (Port::tab == TAB_EXTRAS && !sPick && hit < EXT_COUNT) {
        SlotRect(hit, x, y);
        return true;
    }
    if (Port::tab == TAB_EXTRAS && sPick && hit >= 300 && hit < 300 + PickCount()) {
        PickRowRect(hit - 300, x, y);
        *w = PICK_W, *h = PICK_ROW - 4;
        return true;
    }
    return false;
}

static void StartRipple(int hit, int tx, int ty)
{
    float x, y, w, h;
    if (!RippleRect(hit, &x, &y, &w, &h))
        return;
    sRipple = { true, hit, x, y, w, h, (float)tx, (float)ty, svcGetSystemTick(), 0 };
}

static void DrawRipple()
{
    if (!sRipple.on)
        return;
    const u64 now  = svcGetSystemTick();
    const float t  = (float)(now - sRipple.start) / (SYSCLOCK_ARM11 * 0.22f);
    const float g  = t >= 1 ? 1 : 1 - (1 - t) * (1 - t) * (1 - t); // fast, then easing in
    float fade     = 1;
    if (sRipple.released) {
        fade = 1 - (float)(now - sRipple.released) / (SYSCLOCK_ARM11 * 0.18f);
        if (fade <= 0) {
            sRipple.on = false;
            return;
        }
    }
    const float x = sRipple.x, y = sRipple.y, w = sRipple.w, h = sRipple.h, tx = sRipple.tx, ty = sRipple.ty;
    // As far as the farthest corner, so the disc ends up covering the whole element
    const float fx = tx - x > x + w - tx ? tx - x : x + w - tx, fy = ty - y > y + h - ty ? ty - y : y + h - ty;
    const float r = sqrtf(fx * fx + fy * fy) * g;
    const u32 col = C2D_Color32(255, 255, 255, (u8)(95 * fade));
    const float c = T().cut && !T().slant ? (h * 0.4f < 10 ? h * 0.4f : 10) : 0; // the cut corner (Panel)
    for (float yy = y; yy < y + h; yy += 1) {
        const float dy = yy + 0.5f - ty;
        if (dy > r || dy < -r)
            continue;
        const float half = sqrtf(r * r - dy * dy);
        float x0 = tx - half, x1 = tx + half;
        float left = x, right = c > 0 && yy < y + c ? x + w - c + (yy - y) : x + w;
        if (T().slant) // MANIA MENU: the slanted box's row
            SlantSpan(x, y, w, h, yy + 0.5f, &left, &right);
        if (x0 < left)
            x0 = left;
        if (x1 > right)
            x1 = right;
        if (x1 > x0)
            C2D_DrawRectSolid(x0, yy, 0.97f, x1 - x0, 1, col);
    }
}

static void Draw()
{
    char val[32];
    const u64 tDraw = svcGetSystemTick();
    ++sDrawCount;
    // Any full redraw shows the updater's state as it is now. Only the UPDATES tab and the prompt took it before, so
    // after the boot's update check every other tab was redrawn every frame (7-11 ms a frame on the New 3DS).
    {
        UpdateStatus st;
        Updater_GetStatus(&st);
        sDrawnRevision = st.revision;
    }

    C2D_TextBufClear(sTextBuf);
    C3D_FrameBegin(0); // SYNCDRAW would wait for a vblank: up to 16 ms of the game's frame, four times a second
    C2D_Prepare();
    // The top-screen presentation turns blending off and the state is sticky: citro2d's glyph alpha needs it.
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_TargetClear(sTarget, T().bg);
    C2D_SceneBegin(sTarget);
    sShear.on = false;
    DrawBackdrop(HEADER_H);

    switch (Port::tab) {
        case TAB_OPTIONS:
            if (ManiaList())
                DrawManiaList();
            else
                DrawOptionsTab();
            break;
        case TAB_UPDATES: DrawUpdatesTab(); break;
        case TAB_ACH: DrawAchievementsTab(); break;
        case TAB_ONLINE: DrawOnlineTab(); break;
        case TAB_EXTRAS:
            if (sPick)
                DrawStagePicker();
            else if (ManiaList())
                DrawManiaList();
            else
                DrawExtrasTab();
            break;
#if MANIA_DEV_TOOLS
        case TAB_DEBUG: DrawDebugTab(); break;
#endif
        default: DrawGameTab(); break;
    }
    DrawTabBar();
    DrawStatusMenu();
    DrawInfoBox();
    DrawRipple();
    DrawAchToast();
    DrawUpdatePrompt();
    DrawDevFtp();
    DrawNetWait();

    // An install in progress is a modal message: the screen is dimmed and a box with the step, a bar and the
    // percentage (or the seconds left before the restart) in it takes the middle.
    float progress;
    unsigned seconds;
    char title[48];
    const int phase = DevFtp::InstallNotice(title, sizeof(title), &progress, &seconds);
    if (phase) {
        DialogScope dialog;
        C2D_DrawRectSolid(0, 0, 0.8f, W, H, C2D_Color32(0, 0, 0, 170));
        const float bx = 30, by = 80, bw = W - 60, bh = 84;
        Panel(bx - 2, by - 2, 0.82f, bw + 4, bh + 4, T().popEdge, T().popFill, 2);
        const Dlg d = { bx - 2, by - 2, bw + 4, bh + 4 };
        DlgText(d, title, by + 8, 0.6f, Rgb(255, 255, 255), 18, 0.95f, 1); // above the dimmer and the box
        const float py = by + 44, ph = 24;
        float px, pw;
        DlgRow(d, py, T().slant ? 0 : ph, 1, bw - 28, &px, &pw);
        C2D_DrawRectSolid(px, py, 0.86f, pw, ph, Rgb(44, 54, 70));
        const float fill = progress < 0 ? 0 : progress > 1 ? 1 : progress;
        C2D_DrawRectSolid(px, py, 0.88f, pw * fill, ph, phase == 3 ? Rgb(235, 140, 50) : Rgb(60, 160, 100));
        if (phase == 3)
            snprintf(val, sizeof(val), "%us", seconds);
        else if (progress >= 0)
            snprintf(val, sizeof(val), "%u%%", (unsigned)(fill * 100));
        else
            snprintf(val, sizeof(val), "...");
        Text(val, W / 2.0f, py + 3, 0.55f, Rgb(255, 255, 255), C2D_AlignCenter, 0.95f);
    }
    DrawWipeMask();

    C3D_FrameEnd(0);
    sDrawTicks += svcGetSystemTick() - tDraw;
}

// ---------------------------------------------------------------- top-screen FPS counter

// The counter's lines and box (top-screen pixels), shared by the GPU and the software drawing.
static int OverlayLines(char lines[3][16], u32 colors[3], int *bx, int *by, int *bw, int *bh)
{
    if (!Port::fps)
        return 0;
    const float fps = Port::Fps();
    // With FRAMES skipping pictures, two numbers: the pictures drawn and the speed the game runs at
    if (Port::frameSkip || Port::lock30)
        snprintf(lines[0], 16, "%.0f/%.0f FPS", fps, Port::GameFps());
    else
        snprintf(lines[0], 16, "%.0f FPS", fps);
    const float full = Port::lock30 ? 30 : 60; // FRAMES > 30 FPS: every other picture is all there is
    colors[0] = fps >= full - 1 ? 0x6EDC82 : fps >= full * 5 / 6 ? 0xF0C850 : 0xF06464;
#if MANIA_DEV_TOOLS // logic and render times (ms)
    DevTools::Stats st;
    DevTools::GetStats(&st);
    snprintf(lines[1], 16, "L%.1f", st.stageMs[0]);
    colors[1] = 0xE6E8F0;
    snprintf(lines[2], 16, "R%.1f", st.stageMs[1] + st.stageMs[2]);
    colors[2] = 0x8C94AA;
    const int n = 3;
#else
    const int n = 1;
#endif
    *bw = 9 * UiFont::ADVANCE + 3;
    *bh = n * 10 + 2;
    const int corner = Port::fps - 1; // top left, top right, bottom left, bottom right
    *bx = (corner & 1) ? 400 - 2 - *bw : 2;
    *by = (corner & 2) ? 240 - 2 - *bh : 2;
    return n;
}

// A video too big for the console (the pack's 1024x512, not converted on a PC) plays a few frames a second: said on
// the top screen, in the black band under its picture, so the game does not look broken
static bool sVideoNotice;

void BottomUi::SetVideoNotice(bool on) { sVideoNotice = on; }

unsigned BottomUi::CounterRects(void (*rect)(int x, int y, int w, int h, unsigned rgb, unsigned alpha), unsigned have)
{
    static char last[3][16];
    static u32 lastColors[3];
    static int lastN = -1, lastX, lastY;
    static unsigned version;
    char lines[3][16];
    u32 colors[3];
    int bx = 0, by = 0, bw, bh;
    const int n = OverlayLines(lines, colors, &bx, &by, &bw, &bh);
    bool same   = n == lastN && bx == lastX && by == lastY;
    for (int i = 0; i < n && same; ++i)
        same = colors[i] == lastColors[i] && !strcmp(lines[i], last[i]);
    if (!same) {
        lastN = n, lastX = bx, lastY = by;
        for (int i = 0; i < n; ++i)
            strcpy(last[i], lines[i]), lastColors[i] = colors[i];
        ++version;
    }
    if (version == have || !n)
        return version;
    rect(bx, by, bw, bh, 0, 150);
    for (int i = 0; i < n; ++i)
        UiFont::Runs(lines[i], bx + 2, by + 2 + i * 10, [&](int x, int y, int w) { rect(x, y, w, 1, colors[i], 255); });
    return version;
}

void BottomUi::DrawTopOverlayGpu(void *target, bool counter)
{
    char lines[3][16];
    u32 colors[3];
    int bx, by, bw, bh;
    const int n = counter ? OverlayLines(lines, colors, &bx, &by, &bw, &bh) : 0;
    if ((!n && !sVideoNotice) || !sReady)
        return;
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0xFF);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_SceneBegin((C3D_RenderTarget *)target);
    if (n) {
        C2D_DrawRectSolid(bx, by, 0.5f, bw, bh, C2D_Color32(0, 0, 0, 150));
        for (int i = 0; i < n; ++i) {
            const u32 c = C2D_Color32((colors[i] >> 16) & 0xFF, (colors[i] >> 8) & 0xFF, colors[i] & 0xFF, 255);
            UiFont::Runs(lines[i], bx + 2, by + 2 + i * 10, [&](int x, int y, int w) { C2D_DrawRectSolid(x, y, 0.6f, w, 1, c); });
        }
    }
    if (sVideoNotice) {
        const char *notice = Tr("NOT CONVERTED FOR THE 3DS: IT PLAYS IN JUMPS. SEE OPTIONS > VIDEOS");
        Text(notice, 201, 225, 0.38f, C2D_Color32(0, 0, 0, 255), C2D_AlignCenter, 0.65f);
        Text(notice, 200, 224, 0.38f, Rgb(240, 200, 80), C2D_AlignCenter, 0.66f);
    }
    C2D_Flush();
}

void BottomUi::DrawInTopFrame()
{
    // The GAME tab's TIME box again, alone, when the time has changed: the rest of the screen stays as the last full
    // redraw left it (the target is not cleared). It rides on the top screen's frame, so it costs no frame of its own:
    // a frame of its own waits for the GPU to finish the top picture, which the four redraws a second can afford and
    // sixty could not.
    // And the RINGS box while there are none, at each turn of its label's blink.
    // And, on every tab, the charging battery at each step of its bubbles.
    // Not over the screen turned off, nor over its wipe (issue #31: the two boxes went on flashing on the black).
    if (Port::bottomOff || sWipe.active)
        return;
    // (what covers the tab bar holds the bubbles still: the notices, the dimmed boxes)
    const bool battery = sBatDrawn >= 0 && BatteryStep() >= 0 && BatteryStep() != sBatDrawn && !sInfo.open && sToastAch < 0 && !NetWaitShown();
    const bool boxes   = (sTimeBox.shown || sRingsBox.shown) && Port::tab == TAB_GAME;
    if (!sReady || !(boxes || battery) || UpdatePromptShown())
        return;
    float p;
    unsigned secs;
    char notice[8];
    if (DevFtp::InstallNotice(notice, sizeof(notice), &p, &secs))
        return;
#if MANIA_DEV_TOOLS
    if (!DevTools::swBottomUi)
        return;
#endif
    const bool timeMoved = boxes && sTimeBox.shown && (sTimeBox.m != sceneInfo.minutes || sTimeBox.sec != sceneInfo.seconds || sTimeBox.ms != sceneInfo.milliseconds);
    PortGameInfo gi;
    bool blink = false;
    if (boxes && sRingsBox.shown && Flash() != sRingsBox.flash) {
        PortGame_GetInfo(&gi);
        blink = gi.playerValid && !gi.rings;
        sRingsBox.flash = Flash();
    }
    if (!timeMoved && !blink && !battery)
        return;
    sTimeBox.m   = (int8)sceneInfo.minutes;
    sTimeBox.sec = (int8)sceneInfo.seconds;
    sTimeBox.ms  = (int8)sceneInfo.milliseconds;
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0xFF);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_SceneBegin(sTarget);
    sShear.on = false;
    sNoShadow = true;
    if (timeMoved)
        DrawTimeBox(0, sTimeBox.x, sTimeBox.y, sTimeBox.w, sTimeBox.h, true);
    if (blink)
        DrawRingsBox(sRingsBox.x, sRingsBox.y, sRingsBox.w, sRingsBox.h, true, 0);
    if (battery)
        DrawBattery();
    sNoShadow = false;
    C2D_Flush();
}

void BottomUi::DrawTopOverlaySoft(unsigned short *fb, int pitch)
{
    char lines[3][16];
    u32 colors[3];
    int bx, by, bw, bh;
    const int n = OverlayLines(lines, colors, &bx, &by, &bw, &bh);
    if (!n)
        return;
    for (int y = by; y < by + bh; ++y) // darken the box (about the GPU's 150/255 black)
        for (int x = bx; x < bx + bw; ++x) {
            const unsigned c = fb[y * pitch + x];
            fb[y * pitch + x] = (unsigned short)(((c >> 2) & 0x39E7) + ((c >> 3) & 0x18E3));
        }
    for (int i = 0; i < n; ++i) {
        const unsigned c = colors[i], c565 = ((((c >> 16) & 0xFF) >> 3) << 11) | ((((c >> 8) & 0xFF) >> 2) << 5) | ((c & 0xFF) >> 3);
        UiFont::Runs(lines[i], bx + 2, by + 2 + i * 10, [&](int x, int y, int w) {
            for (int k = 0; k < w; ++k)
                fb[y * pitch + x + k] = (unsigned short)c565;
        });
    }
}

// ---------------------------------------------------------------- loading box

static struct {
    bool active, boot; // boot: the start of the game (the top screen gets a colour)
    bool offDrawn;     // the screen off (Port::bottomOff): black drawn for this load
    char title[64], step[48], file[64];
    float lo, hi, progress;
    u64 start, lastDraw;
    // The load's phases and their time (ms), the loading box's own drawing, the reads at the start (the load log)
    char phases[320];
    u64 phaseStart, drawTicks;
    unsigned draws;
    ReaderStats io0;
} sLoad;

// The phase that just ended into the load's log line
static void LoadPhaseEnd()
{
    if (!sLoad.phaseStart)
        return;
    const size_t n = strlen(sLoad.phases);
    snprintf(sLoad.phases + n, sizeof(sLoad.phases) - n, "%s%s %lu", n ? ", " : "", sLoad.step[0] ? sLoad.step : "START",
             (unsigned long)((svcGetSystemTick() - sLoad.phaseStart) / (SYSCLOCK_ARM11 / 1000)));
}

// ---------------------------------------------------------------- the top screen while the game starts
// One flat colour, MANIA's navy (the game's menus): the boot redraws only as its loaders report, too seldom for an
// animation (one was tried: it crawled).
static const u32 kBootTop = 0x0A1438;

// Only what is drawn between screen columns x0 and x1 (the target is the screen turned: its rows are the screen's
// columns, from the right)
static void ScissorColumns(float x0, float x1)
{
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, (u32)(W - x1 < 0 ? 0 : W - x1), H, (u32)(W - x0 > W ? W : W - x0));
}

static void ScissorOff()
{
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
}

// White text with the game's dark edge under it
static void ShadowText(const char *s, float x, float y, float scale, u32 col, u32 flags)
{
    Text(s, x + 1, y + 1, scale, Rgb(16, 24, 64), flags, 0.39f);
    Text(s, x, y, scale, col, flags, 0.4f);
}

// MANIA MENU's loading screen, as the game's own dialogs (UIDialog: the autosave notice): black, a light blue band
// across with dark corners cut at 45 degrees, the bar a slanted black box with the pink shadow of the game's buttons,
// filled in the game's four colours; its number white on the black, black where the bar is filled.
static void DrawLoadingDialog(float by, float bh)
{
    char line[64];
    DialogShape(by, bh, Hex(0x31A1F6), 0.3f);
    // each line and the bar centred on the blue at its height (DlgCentre), as the game's dialogs
    const Dlg d = { 0, by, W, bh };
    ShadowText(Tr(sLoad.title), DlgCentre(d, by + 10, by + 26), by + 10, 0.55f, Rgb(255, 255, 255), C2D_AlignCenter);
    ShadowText(Tr(sLoad.step), DlgCentre(d, by + 32, by + 47), by + 32, 0.5f, Rgb(255, 255, 255), C2D_AlignCenter);
    Text(sLoad.file, DlgCentre(d, by + 50, by + 62), by + 50, 0.4f, Hex(0x0E2A60), C2D_AlignCenter, 0.4f);

    const float ph = 18, py = by + 74;
    float px, pw;
    DlgRow(d, py, ph, 1, 200, &px, &pw);
    const float f = sLoad.progress < 0 ? 0 : sLoad.progress > 1 ? 1 : sLoad.progress, fw = pw * f;
    SlantShape(px + 3, py + 3, pw, ph, ph, Hex(0xCD6583), 0.33f);
    SlantShape(px, py, pw, ph, ph, Rgb(0, 0, 0), 0.34f);
    for (int i = 0; i < 4; ++i) {
        const float x0 = pw * i / 4, x1 = pw * (i + 1) / 4;
        if (fw > x0)
            SlantShape(px + x0, py, (fw < x1 ? fw : x1) - x0, ph, ph, Hex(kMania[i]), 0.35f + i * 0.001f);
    }
    snprintf(line, sizeof(line), "%u%%", (unsigned)(f * 100));
    // The number white, then black over it where the bar is filled (its middle row ends at px + fw)
    Text(line, px + pw / 2, py + 1, 0.48f, Rgb(255, 255, 255), C2D_AlignCenter, 0.4f);
    if (fw > 0) {
        ScissorColumns(0, px + fw);
        Text(line, px + pw / 2, py + 1, 0.48f, Rgb(0, 0, 0), C2D_AlignCenter, 0.45f);
        ScissorOff();
    }
    const float secs = (float)(svcGetSystemTick() - sLoad.start) / SYSCLOCK_ARM11;
    snprintf(line, sizeof(line), "%.1f S", secs);
    Text(line, W - 10, by + bh + 6, 0.38f, Rgb(150, 150, 170), C2D_AlignRight, 0.4f);
    Text("SONIC MANIA 3DS", W / 2.0f, H - 18, 0.42f, Rgb(150, 150, 170), C2D_AlignCenter);
}

// OPTIONS > LOADING: ICON. Instead of the box, the game's spinning ball on the top screen where UIWaitSpinner draws it,
// 24 pixels in from the bottom right corner (centred there), over the picture the game left there; the bottom screen
// keeps what it showed. The top target still holds that picture, so only the ball is drawn into it. Its frames differ
// in shape, so the target's rows under the ball (the target is the screen turned: a row of 8x8 tiles is 8 screen
// columns) are copied out at the first draw of a load and put back before each next one, by the transfer engine,
// queued ahead of the frame's drawing. Both eyes when the 3D is on. Not at boot (the ball is not copied yet).
enum { SPIN_TILE_ROW = 240 * 8 * 2, SPIN_ROWS = 4 }; // bytes of one row of tiles (RGB565), rows kept per eye
static u8 *sSpinSave;  // SPIN_ROWS rows of tiles for each eye (linear memory)
static int sSpinRow0 = -1; // the first row kept for this load; -1: nothing kept yet
static unsigned sSpinDrawn, sSpinBusy, sSpinLast = ~0u; // this load's ball draws, those skipped (GPU busy), the last frame

// (the bottom screen off: always the ball, whatever LOADING says)
static bool LoadIconShown() { return (Port::loadIcon || Port::bottomOff) && sSpinCount > 0 && !sLoad.boot && DEV_SW_GPUPRESENT && C3DPresent::Ready(); }

static void DrawLoadingIcon()
{
    if (!sSpinSave && !(sSpinSave = (u8 *)linearAlloc(2 * SPIN_ROWS * SPIN_TILE_ROW)))
        return;
    if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK)) { // the GPU still busy: next time
        ++sSpinBusy;
        return;
    }
    // the frame the game would show now: game frames since the load began, times the speed, through the durations
    int total = 0;
    for (int i = 0; i < sSpinCount; ++i) total += sSpinDur[i];
    const u64 gameFrames = (svcGetSystemTick() - sLoad.start) * 60 / SYSCLOCK_ARM11;
    int t = (int)((gameFrames * sSpinSpeed) % (u64)(total > 0 ? total : 1)), frame = 0;
    while (frame < sSpinCount - 1 && t >= sSpinDur[frame]) t -= sSpinDur[frame++];
    const ArtFrame &a = sSpin[frame];
    ++sSpinDrawn, sSpinLast = frame;
    const int gw = screens[0].size.x > 0 ? screens[0].size.x : 400, gh = screens[0].size.y > 0 ? screens[0].size.y : 240;
    const float x = (float)(gw - 24 + a.px), y = (float)(gh - 24 + a.py);

    C3D_RenderTarget *eyes[2] = { (C3D_RenderTarget *)C3DPresent::Target(), C3DPresent::Stereo() ? (C3D_RenderTarget *)C3DPresent::TargetRight() : NULL };
    // the rows of tiles that hold the screen columns x - 8 .. x + 14 + 8 (all the frames' widths, and a margin)
    int row0 = ((int)x - 8) / 8;
    row0     = row0 < 0 ? 0 : row0 > 400 / 8 - SPIN_ROWS ? 400 / 8 - SPIN_ROWS : row0;
    const bool save = sSpinRow0 != row0;
    for (int e = 0; e < 2; ++e) {
        if (!eyes[e])
            continue;
        u8 *rows = (u8 *)eyes[e]->frameBuf.colorBuf + row0 * SPIN_TILE_ROW, *kept = sSpinSave + e * SPIN_ROWS * SPIN_TILE_ROW;
        if (save)
            GX_TextureCopy((u32 *)rows, 0, (u32 *)kept, 0, SPIN_ROWS * SPIN_TILE_ROW, 8);
        else
            GX_TextureCopy((u32 *)kept, 0, (u32 *)rows, 0, SPIN_ROWS * SPIN_TILE_ROW, 8);
    }
    sSpinRow0 = row0;

    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0xFF);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    for (int e = 0; e < 2; ++e) {
        if (!eyes[e])
            continue;
        C2D_SceneBegin(eyes[e]);
        C2D_DrawImageAt(a.img, x, y, 0.5f, NULL, 1, 1);
    }
    C3D_FrameEnd(0);
    sLoad.lastDraw = svcGetSystemTick();
#if MANIA_DEV_TOOLS
    DevTools::ShotFromFile();
#endif
}

static void DrawBootTop()
{
    if (DEV_SW_GPUPRESENT && (C3DPresent::Ready() || C3DPresent::Init())) {
        C3D_RenderTarget *top = (C3D_RenderTarget *)C3DPresent::Target();
        C2D_SceneBegin(top);
        C2D_DrawRectSolid(0, 0, 0.01f, 400, 240, Hex(kBootTop)); // not C2D_TargetClear: its colour came out wrong on this RGB565 target
    }
}

static void DrawLoading()
{
    if (!sReady)
        return;
    if (LoadIconShown()) {
        DrawLoadingIcon();
        return;
    }
    if (Port::bottomOff) { // the screen off: no box, only the black screen once (whatever was there goes)
        if (!sLoad.offDrawn)
            DrawOff(sLoad.boot);
        sLoad.offDrawn = true;
        sLoad.lastDraw = svcGetSystemTick();
        return;
    }
    char line[64];
    // Not waiting for the last frame (or citro3d's frame pacing): while the GPU is still busy this redraw is skipped
    // (a wait each time was ~40 ms, 3 s of a zone's load)
    if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK))
        return;
    C2D_TextBufClear(sTextBuf);
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0xFF);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
    C2D_TargetClear(sTarget, T().slant ? Rgb(0, 0, 0) : T().loadBg); // MANIA MENU: black, as the game's dialogs
    C2D_SceneBegin(sTarget);
    sShear.on = false;
    if (!T().slant)
        DrawBackdrop(0);

    const float bx = 20, by = 62, bw = W - 40, bh = 116;
    if (T().slant)
        DrawLoadingDialog(by, bh);
    else {
        Panel(bx - 1, by - 1, 0.3f, bw + 2, bh + 2, T().noteEdge, T().noteFill, 1);
        Text(Tr(sLoad.title), W / 2.0f, by + 10, 0.55f, T().accent, C2D_AlignCenter, 0.4f);
        Text(Tr(sLoad.step), W / 2.0f, by + 34, 0.5f, T().text, C2D_AlignCenter, 0.4f);
        Text(sLoad.file, W / 2.0f, by + 52, 0.4f, T().dim, C2D_AlignCenter, 0.4f);
        const float px = bx + 14, py = by + 72, pw = bw - 28, ph = 16;
        const float f = sLoad.progress < 0 ? 0 : sLoad.progress > 1 ? 1 : sLoad.progress;
        C2D_DrawRectSolid(px, py, 0.35f, pw, ph, Rgb(44, 54, 70));
        C2D_DrawRectSolid(px, py, 0.36f, pw * f, ph, Rgb(60, 160, 100));
        snprintf(line, sizeof(line), "%u%%", (unsigned)(f * 100));
        Text(line, W / 2.0f, py + 1, 0.45f, Rgb(255, 255, 255), C2D_AlignCenter, 0.4f);
        const float secs = (float)(svcGetSystemTick() - sLoad.start) / SYSCLOCK_ARM11;
        snprintf(line, sizeof(line), "%.1f S", secs);
        Text(line, bx + bw - 8, by + bh - 14, 0.38f, T().footer, C2D_AlignRight, 0.4f);
        Text("SONIC MANIA 3DS", W / 2.0f, H - 18, 0.42f, T().footer, C2D_AlignCenter);
    }
    // The top screen's GPU target is made by the first frame the game presents, after this load: made here if not yet
    if (sLoad.boot)
        DrawBootTop();
    C3D_FrameEnd(0);
    sLoad.lastDraw = svcGetSystemTick();
#if MANIA_DEV_TOOLS
    DevTools::ShotFromFile(); // the emulator's way to a picture of the boot
#endif
}

static void MaybeDrawLoading(bool now)
{
    NetPlay::KeepAlive(); // a load takes seconds: the other console hears from this one
    // Every 200 ms: a redraw takes ~24 ms on the New 3DS, every 50 ms it was a third of a zone's load. LOADING ICON's
    // ball (one sprite and a copy) every 50 ms: its frames last 67 ms.
    if (sLoad.active && (now || svcGetSystemTick() - sLoad.lastDraw > SYSCLOCK_ARM11 / (LoadIconShown() ? 20 : 5))) {
        const u64 t0 = svcGetSystemTick();
        DrawLoading();
        sLoad.drawTicks += svcGetSystemTick() - t0;
        ++sLoad.draws;
    }
}

static void Upper(char *dst, unsigned cap, const char *src)
{
    unsigned n = 0;
    for (; src && *src && n + 1 < cap; ++src)
        dst[n++] = (char)toupper((unsigned char)*src);
    dst[n] = 0;
}

void BottomUi::LoadBegin(const char *title)
{
    Init(); // at boot this runs before the dev tools start
    Upper(sLoad.title, sizeof(sLoad.title), title);
    sLoad.boot = !strcmp(title, "Starting Sonic Mania"); // RetroEngine.cpp's boot load
    sLoad.step[0] = sLoad.file[0] = 0;
    sLoad.lo = sLoad.progress = 0;
    sLoad.hi                  = 1;
    sLoad.start               = svcGetSystemTick();
    sLoad.phaseStart          = sLoad.start;
    sLoad.phases[0]           = 0;
    sLoad.drawTicks           = 0;
    sLoad.draws               = 0;
    sLoad.io0                 = readerStats;
    sLoad.active              = true;
    sSpinRow0                 = -1; // LOADING ICON: the picture under the ball is this load's
    sLoad.offDrawn            = false;
    sSpinDrawn = sSpinBusy = 0;
    MaybeDrawLoading(true);
}

void BottomUi::LoadPhase(const char *step, float lo, float hi)
{
#if MANIA_DEV_TOOLS
    DevTools::HeapCheck(step);
#endif
    if (!sLoad.active)
        return;
    LoadPhaseEnd();
    sLoad.phaseStart = svcGetSystemTick();
    Upper(sLoad.step, sizeof(sLoad.step), step);
    sLoad.file[0] = 0;
    sLoad.lo = sLoad.progress = lo;
    sLoad.hi                  = hi;
    MaybeDrawLoading(true);
}

void BottomUi::LoadItem(int i, int n)
{
#if MANIA_DEV_TOOLS
    if (DevTools::heapCheck) {
        char where[64];
        snprintf(where, sizeof(where), "%s %d/%d", sLoad.step, i, n);
        DevTools::HeapCheck(where);
    }
#endif
    if (!sLoad.active || n <= 0)
        return;
    sLoad.progress = sLoad.lo + (sLoad.hi - sLoad.lo) * i / n;
    MaybeDrawLoading(false);
}

void BottomUi::LoadDetail(const char *file)
{
#if MANIA_DEV_TOOLS
    DevTools::HeapCheck(file ? file : "file");
#endif
    if (!sLoad.active)
        return;
    const char *slash = file ? strrchr(file, '/') : NULL;
    Upper(sLoad.file, sizeof(sLoad.file), slash ? slash + 1 : file);
    MaybeDrawLoading(false);
}

void BottomUi::LoadEnd()
{
#if MANIA_DEV_TOOLS
    // debug/loadhold.txt: the loading screen stays this many ms more, redrawn as a load does (to see it in Azahar, or
    // take a picture of it); its time is left out of the load's own
    if (sLoad.active) {
        FILE *hf = fopen("sdmc:/3ds/Sonic Mania 3DS/debug/loadhold.txt", "r");
        int holdMs = 0;
        if (hf) {
            if (fscanf(hf, "%d", &holdMs) != 1)
                holdMs = 0;
            fclose(hf);
        }
        const u64 holdStart = svcGetSystemTick();
        while (holdMs > 0 && svcGetSystemTick() - holdStart < (u64)holdMs * (SYSCLOCK_ARM11 / 1000)) {
            MaybeDrawLoading(false);
            svcSleepThread(20 * 1000 * 1000);
        }
        sLoad.start += svcGetSystemTick() - holdStart;
    }
    if (sLoad.active) {
        if (sSpinDrawn || sSpinBusy)
            DEV_LOG("load icon: %u draws, %u skipped (GPU busy), last frame %u", sSpinDrawn, sSpinBusy, sSpinLast);
        DEV_LOG("load: %s in %lu ms", sLoad.title, (unsigned long)((svcGetSystemTick() - sLoad.start) / (SYSCLOCK_ARM11 / 1000)));
        LoadPhaseEnd();
        const ReaderStats &a = sLoad.io0, &b = readerStats;
        const unsigned long ms = SYSCLOCK_ARM11 / 1000;
        DEV_LOG("load phases (ms): %s | box %u draws %lu ms | whole files %lu (%lu KB) | reads %lu (%lu KB) %lu ms, seeks %lu %lu ms, decrypt %lu ms, inflate %lu ms",
                sLoad.phases, sLoad.draws, (unsigned long)(sLoad.drawTicks / ms), b.wholeFiles - a.wholeFiles, b.wholeKB - a.wholeKB, b.reads - a.reads, (b.bytes - a.bytes) >> 10,
                (unsigned long)((b.readTicks - a.readTicks) / ms), b.seeks - a.seeks, (unsigned long)((b.seekTicks - a.seekTicks) / ms),
                (unsigned long)((b.decryptTicks - a.decryptTicks) / ms), (unsigned long)((b.inflateTicks - a.inflateTicks) / ms));
        DEV_LOG("load inside (ms): gif %lu sheets (%lu KB, fast %lu, engine %lu, differing %lu) %lu (decoding %lu), animations %lu %lu, sfx %lu %lu, stage loads %lu (gif, anim, sfx in them), creates %lu",
                b.gifs - a.gifs, b.gifKB - a.gifKB, b.gifFast - a.gifFast, b.gifSlow - a.gifSlow, b.gifMismatch - a.gifMismatch,
                (unsigned long)((b.gifTicks - a.gifTicks) / ms), (unsigned long)((b.gifDecodeTicks - a.gifDecodeTicks) / ms), b.anims - a.anims,
                (unsigned long)((b.animTicks - a.animTicks) / ms), b.sfxs - a.sfxs, (unsigned long)((b.sfxTicks - a.sfxTicks) / ms),
                (unsigned long)((b.stageLoadTicks - a.stageLoadTicks) / ms), (unsigned long)((b.createTicks - a.createTicks) / ms));
        // The engine's storage pools after the load: used / limit KB, entries, defragmentations and refused
        // allocations so far (a refused one leaves a layout empty: the scene drawn with tile 0).
        static const char *const kSet[DATASET_MAX] = { "STG", "MUS", "SFX", "STR", "TMP" };
        char line[256];
        unsigned w = 0;
        for (int d = 0; d < DATASET_MAX && w < sizeof(line); ++d)
            w += (unsigned)snprintf(line + w, sizeof(line) - w, "%s%s %u/%u KB e%u d%u f%u", d ? ", " : "", kSet[d],
                                    (unsigned)(dataStorage[d].usedStorage * 4 >> 10), (unsigned)(dataStorage[d].storageLimit >> 10),
                                    (unsigned)dataStorage[d].entryCount, (unsigned)storageDefrags[d], (unsigned)storageFails[d]);
        DEV_LOG("storage: %s", line);
    }
#endif
    sLoad.active = false;
    sDirty       = true; // the tabs again
    sItemsReset  = true;
}

// While the graphical screen is up, stdout and stderr go nowhere: the engine's prints went to the libctru text
// console, which writes into the same framebuffer and flashed over the UI until its next redraw.
static ssize_t NullWrite(struct _reent *, void *, const char *, size_t len) { return (ssize_t)len; }
static devoptab_t sNullOut;

void BottomUi::Init()
{
    if (sReady)
        return;
    if (!C3DPresent::InitCore())
        return;
    // The bottom screen is the UI's now (the text console lives in the same framebuffer): RGB565 like the top.
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    // RGBA8 like the other ports: the clear colour and the alpha blending of citro2d's text expect it; the
    // transfer to the screen converts to RGB565.
    sTarget = C3D_RenderTargetCreate(H, W, GPU_RB_RGBA8, GPU_RB_DEPTH16);
    if (!sTarget)
        return;
    C3D_RenderTargetSetOutput(sTarget, GFX_BOTTOM, GFX_LEFT,
                              GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                                  GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    ptmuInit(); // battery level for the tab bar
    sTextBuf = C2D_TextBufNew(3072);
    if (!sTextBuf)
        return;
    sNullOut.name    = "null";
    sNullOut.write_r = NullWrite;
    devoptab_list[STD_OUT] = &sNullOut;
    devoptab_list[STD_ERR] = &sNullOut;
    sReady = true;
    sDirty = true;
}

bool BottomUi::Ready() { return sReady; }

int BottomUi::Ask(const char *title, const char *const *lines, int lineCount, const char *yes, const char *no, const char *topLine,
                  int autoSeconds)
{
    if (!sReady)
        return -1;
    sDirty         = true;  // what it covered is drawn again after it (black, with the screen off)
    sLoad.offDrawn = false; // (a question in a load: the black again at the load's next redraw)
    const float by = PBOX_Y, bw = PBOX_W, bh = PBOX_H, cy = by + bh - 32;
    float btnW, yesX;
    DlgRow(kPBox, cy, 24, no ? 2 : 1, no ? (bw - 24) / 2 : 120, &yesX, &btnW);
    const float noX = yesX + btnW + 8;
    int pressed = -1;
    const u64 start = svcGetSystemTick();
    char yesLabel[64];
    while (aptMainLoop()) {
        if (autoSeconds > 0) { // the first button by itself when the time is up, its label counting down
            const int left = autoSeconds - (int)((svcGetSystemTick() - start) / SYSCLOCK_ARM11);
            if (left <= 0)
                return 1;
            snprintf(yesLabel, sizeof(yesLabel), "%s (%d)", yes, left);
        }
        else {
            snprintf(yesLabel, sizeof(yesLabel), "%s", yes);
        }
        hidScanInput();
        const u32 down = hidKeysDown(), held = hidKeysHeld();
        int hit = -1;
        if (held & KEY_TOUCH) {
            touchPosition t;
            hidTouchRead(&t);
            if (Inside(t.px, t.py, yesX, cy, btnW, 24))
                hit = 1;
            else if (no && Inside(t.px, t.py, noX, cy, btnW, 24))
                hit = 0;
        }
        if (down & KEY_A)
            return 1;
        if (no && (down & KEY_B))
            return 0;
        if (!(held & KEY_TOUCH) && pressed >= 0)
            return pressed; // released on a button
        pressed = hit;
#if MANIA_DEV_TOOLS
        static unsigned polls;
        if (++polls % 30 == 0) { // the emulator's way in (no FTP yet)
            const int fromFile = DevTools::AskFromFile();
            if (fromFile >= 0 && (fromFile || no))
                return fromFile;
        }
#endif

        C2D_TextBufClear(sTextBuf);
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_Prepare();
        // As the loading box: the top screen's target has a depth buffer, and on the console (not in Azahar) its
        // uncleared contents failed every pixel with the test on: the HOME menu's banner stayed on the top screen.
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        C3D_StencilTest(false, GPU_ALWAYS, 0, 0xFF, 0xFF);
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
        C2D_TargetClear(sTarget, T().bg);
        C2D_SceneBegin(sTarget);
        sShear.on = false;
        DrawBackdrop(0);
        DialogScope dialog;
        Panel(kPBox.x, kPBox.y, 0.82f, kPBox.w, kPBox.h, T().popEdge, T().popFill, 2);
        float ly = DlgText(kPBox, title, by + 10, 0.6f, T().accent, 18, 0.95f) + 10;
        for (int i = 0; i < lineCount; ++i)
            ly = DlgText(kPBox, lines[i], ly, 0.45f, i == lineCount - 1 && lineCount > 1 ? T().dim : T().text, 14, 0.95f) + 8;
        Button(yesX, cy, btnW, 24, yesLabel, pressed == 1, T().cellEdge, T().text, 0.9f);
        KeyBadge(yesX, cy, 24, 'A', 0.95f);
        if (no) {
            Button(noX, cy, btnW, 24, no, pressed == 0, T().cellEdge, T().text, 0.9f);
            KeyBadge(noX, cy, 24, 'B', 0.95f);
        }
        // The top screen in the same style: the boot's navy, the menus' stripes, the question's title
        if (DEV_SW_GPUPRESENT && (C3DPresent::Ready() || C3DPresent::Init())) {
            C2D_SceneBegin((C3D_RenderTarget *)C3DPresent::Target());
            C2D_DrawRectSolid(0, 0, 0.01f, 400, 240, Hex(kBootTop)); // not C2D_TargetClear: wrong colour on this RGB565 target
            DrawBackdrop(0, 400);
            Text(title, 200, 104, 0.8f, T().accent, C2D_AlignCenter, 0.5f);
            if (topLine)
                Text(topLine, 200, 140, 0.55f, T().text, C2D_AlignCenter, 0.5f);
            Text("SONIC MANIA 3DS", 200, 240 - 22, 0.45f, T().footer, C2D_AlignCenter, 0.5f);
        }
        C3D_FrameEnd(0);
    }
    return -1;
}

static volatile int sTouchX = -1, sTouchY; // a tap from SITE TOUCH (the FTP thread), taken by the next Update

void BottomUi::Touch(int x, int y)
{
    sTouchY = y;
    sTouchX = x;
}


// What the open tab and the bar show that changes without a touch (those set sDirty), as one number: the idle check, four
// times a second, draws the screen again only when it moved. The redraw is 7-16 ms of an Old 3DS's frame, and done
// each time it made a frame late four times a second (issue #44).
static u32 ShownKey()
{
    u32 key        = 2166136261u;
    const auto add = [&key](u32 v) { key = (key ^ v) * 16777619u; };
    const auto str = [&add](const char *s) {
        for (; s && *s; ++s) add((u8)*s);
        add(0x100);
    };
    // The bar
    add((u32)(time(NULL) / 60)), add(osGetWifiStrength()), add((u32)sBatPercent), add((u32)sBatLevel), add(sBatCharging);
    // The settings (SITE SET changes them without a touch) and the language
    add(Port::tab), add(Port::theme), add(Port::accent), add(Port::extras), add(Port::achNotice), add(Port::achSound), add(Port::autoUpdate), add(Port::betas);
    str(Tr("NO SAVE"));
    char val[64];
    if (Port::tab == TAB_OPTIONS)
        for (int i = 0; i < OPT_COUNT; ++i) {
            u32 col = 0;
            val[0]  = 0;
            OptValue(i, val, sizeof(val), &col);
            str(val), add(col);
        }
    if (Port::tab == TAB_EXTRAS)
        for (int i = 0; i < EXT_COUNT; ++i) {
            bool on;
            str(ExtValue(i, &on)), add(on);
        }
    if (Port::tab == TAB_ACH)
        for (int i = 0; i < AchCount(); ++i) add(achievementList[i].achieved);
    // Boxes over the tab: an achievement's notice, the install-only FTP's address
    add(svcGetSystemTick() < sToastUntil), add(sToastAch), add(DevFtp::InstallOnly());
    if (DevFtp::InstallOnly())
        str(DevFtp::Address());
    // The link moves by itself: the other player found, their choices, a match's end. The ping in a match, in steps: a redraw
    // for each of its millisecond's changes would be the four a second this key is here to save.
    add(NetWaitShown() ? 1 + NetPlay::WaitingMs() / 1000 : 0);
    if (Port::tab == TAB_ONLINE) {
        const NetPlay::Phase phase = NetPlay::GetPhase();
        add(phase), add(NetPlay::GetWay()), add(NetPlay::IsHost()), add(NetPlay::Router()), add(NetPlay::ServerMissing()), add(NetPlay::UseServer());
        str(NetPlay::Status()), str(NetPlay::Address()), str(NetPlay::Code());
        add(NetPlay::Chosen()), add(NetPlay::FoundCount());
        for (int i = 0; i < NetPlay::FoundCount(); ++i) str(NetPlay::FoundName(i));
        if (phase == NetPlay::LOBBY || phase == NetPlay::PLAYING) {
            const NetPlay::Choice c       = NetPlay::HostPick();
            const NetPlay::MatchResult &r = NetPlay::LastResult();
            str(NetPlay::PeerName());
            add(phase == NetPlay::PLAYING ? NetPlay::PingMs() / 16 : NetPlay::PingMs()), add(NetPlay::InputDelay()), add(NetPlay::Starting());
            add(c.mode), add(c.zone), add(c.act), add(c.items), add(c.lives), add(r.valid), add(r.finished), add(r.mode), add(r.winner);
            for (int i = 0; i < 2; ++i) add(NetPlay::Character(i)), add(NetPlay::Wins(i)), add(r.p[i].score), add(r.p[i].centis);
        }
    }
    if (Port::tab == TAB_GAME) {
        PortGameInfo gi;
        PortGame_GetInfo(&gi);
        ExpireItems(gi);
        add(sceneInfo.activeCategory), add(sceneInfo.listPos), add(gi.gameMode), add(gi.character), add(gi.sidekick), add(gi.saveSlot);
        add(gi.playerValid), add(gi.rings), add(gi.score), add(gi.lives), add(gi.emeralds), add(gi.teamCount), add(SuperShown(gi));
        for (int i = 0; i < gi.teamCount; ++i) add(gi.team[i]);
        for (int i = 0; i < sItemCount; ++i) add(sItems[i].type);
        add(sItemCount), add(LoadArt()), add(sEmeraldReady);
        if (!sArtReady) // the time in the system font: only the full redraws show it (DrawInTopFrame has the art's)
            add(sceneInfo.minutes * 60 + sceneInfo.seconds), add(sceneInfo.milliseconds);
    }
    return key;
}

void BottomUi::Update()
{
    if (!sReady)
        return;
    static bool batteryUp;
    if (!batteryUp) {
        batteryUp = true;
        s32 prio  = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        threadCreate(BatteryThread, NULL, 4096, prio < 0x3F ? prio + 1 : 0x3F, 0, true);
    }
    PollItems(); // every frame, whatever the tab: a box opened while another tab is open still shows
    PollAchievements();
    if (!TabShown(Port::tab)) { // EXTRAS turned off, or DEBUG saved by a beta: back to GAME
        Port::tab = TAB_GAME;
        sPick     = 0;
        sDirty    = true;
    }
#if MANIA_DEV_TOOLS
    if (!DevTools::swBottomUi)
        return;
    const bool debugTab = Port::tab == TAB_DEBUG;
#else
    const bool debugTab = false;
#endif
    u32 down = hidKeysDown(), held = hidKeysHeld();
    touchPosition t;
    hidTouchRead(&t);
    if (sTouchX >= 0) { // held for this one frame: the next one sees it lifted
        t.px = (u16)sTouchX;
        t.py = (u16)sTouchY;
        sTouchX = -1;
        down |= KEY_TOUCH;
        held |= KEY_TOUCH;
    }
#if !MANIA_DEV_TOOLS
    // The install-only FTP strip's CANCEL takes its touch before the tabs (DrawDevFtp)
    static bool devFtpSeen;
    if (DevFtp::InstallOnly() != devFtpSeen) {
        devFtpSeen = !devFtpSeen;
        sDirty     = true;
    }
    if (devFtpSeen && (down & KEY_TOUCH) && Inside(t.px, t.py, DEVFTP_X, DEVFTP_Y, DEVFTP_W, DEVFTP_H)) {
        DevFtp::Cancel();
        sDirty = true;
        down &= ~KEY_TOUCH;
        held &= ~KEY_TOUCH;
    }
#endif
    // The screen off: a touch on its bulb turns it on (anywhere else: nothing), and is not taken by what comes back
    // under it (until the finger is lifted). An update question is shown all the same (with the page under it), and the screen goes black
    // again once it is answered.
    static bool swallow, prompted;
    const bool prompt = UpdatePromptShown();
    if (prompt != prompted) {
        prompted = prompt;
        sDirty   = true;
    }
    if (Port::bottomOff && (down & KEY_TOUCH) && !prompt && abs(t.px - OFF_BULB_X) <= OFF_BULB_HIT && abs(t.py - OFF_BULB_Y) <= OFF_BULB_HIT) {
        sWipe           = { true, true, (float)t.px, (float)t.py, svcGetSystemTick() }; // the page out of the bulb
        sPopStart       = 0;
        Port::bottomOff = false;
        swallow         = (down & KEY_TOUCH) != 0;
        SaveAll();
        sDirty = true;
    }
    if (swallow && !(held & KEY_TOUCH))
        swallow = false;
    if (sWipe.active && MsSince(sWipe.start) >= WIPE_MS) {
        sWipe.active = false;
        if (!sWipe.on) { // shrunk to nothing: off, and the line pops up in a moment
            Port::bottomOff = true;
            sPopStart       = svcGetSystemTick();
            SaveAll();
        }
        sDirty = true;
    }
    if (swallow || sWipe.active || (Port::bottomOff && !prompt)) {
        down &= ~KEY_TOUCH;
        held &= ~KEY_TOUCH;
    }
    if (sPopStart && MsSince(sPopStart) < POP_DELAY_MS + POP_MS + 50)
        sDirty = true; // the pop, a frame each pass
    if (Port::bottomOff && !prompt) { // nothing else to do: drawn again only when something asked for it (a load's box ended)
        if (sDirty) {
            DrawOff();
            sDirty = false;
        }
        return;
    }
    // ACHIEVEMENTS handles its own touches (a drag scrolls, a release opens), except on the tab bar and under a prompt
    const bool achTab = Port::tab == TAB_ACH && !sStatusOpen && !UpdatePromptShown() && !sInfo.open && !((down & KEY_TOUCH) && t.py < HEADER_H);
    const int achHit  = achTab ? AchInput(held, down, t) : -1;
    // The STAGES list, the same way (its own touches but the tab bar's)
    const bool pickOpen = Port::tab == TAB_EXTRAS && sPick && !sStatusOpen && !UpdatePromptShown() && !sInfo.open && !((down & KEY_TOUCH) && t.py < HEADER_H);
    const int pickHit   = pickOpen ? PickInput(held, down, t) : -1;
    // THEME MANIA MENU's lists (OPTIONS, EXTRAS), the same way
    const bool maniaOn = ManiaList() && !sStatusOpen && (Port::tab == TAB_OPTIONS || (Port::tab == TAB_EXTRAS && !sPick)) && !UpdatePromptShown() && !sInfo.open
                         && !((down & KEY_TOUCH) && t.py < HEADER_H);
    const int maniaHit = maniaOn ? ManiaInput(held, down, t) : -1;
    // The release notes, the same way (the buttons under them are hit below)
    if (!sInfo.open && (UpdatePromptShown() ? Updater_AutoPrompt() == UPDATE_PROMPT_ASK && sPromptNotes : Port::tab == TAB_UPDATES && sUpdNotes))
        NotesInput(held, down, t);
    int hit = -1;
    if (held & KEY_TOUCH) {
        if (UpdatePromptShown()) {
            // The update prompt takes every touch while it is up.
            hit = PromptHit(t.px, t.py);
        }
        else if (sInfo.open)
            hit = InfoHit(t.px, t.py); // so does the information box
        else if (sStatusOpen) { // its menu takes every touch: its row, or a touch elsewhere closes it
            float x, y, w, h;
            StatusMenuRect(&x, &y, &w, &h);
            if (Inside(t.px, t.py, x, y + 2, w, STATUS_ROW_H))
                hit = STATUS_HIT;
            else if (down & KEY_TOUCH) {
                sStatusOpen = false;
                sDirty      = true;
            }
        }
        else if ((down & KEY_TOUCH) && t.py < HEADER_H && t.px >= sStatusX) {
            sStatusOpen = true; // the clock, Wi-Fi and battery: their menu
            sDirty      = true;
        }
        else if ((down & KEY_TOUCH) && t.py < HEADER_H) {
            // The tab bar
            int tabs[TAB_MAX];
            const int tabCount = ShownTabs(tabs);
            for (int i = 0; i < tabCount; ++i) {
                float x, y;
                TabRect(i, &x, &y);
                if (t.px >= x && t.px < x + TAB_W && t.py >= y && t.py < y + TAB_H && Port::tab != tabs[i]) {
                    Port::tab  = tabs[i];
                    sLastOpt   = -1;
                    sLastExt   = -1;
                    sThemeOpen = false;
                    SaveAll();
                    sDirty = true;
                }
            }
#if MANIA_DEV_TOOLS
            sDragY   = -1;
            sDragBar = false;
#endif
        }
        else if (pickOpen || maniaOn)
            ; // PickInput / ManiaInput took it
#if MANIA_DEV_TOOLS
        else if (debugTab) {
            // The information is fixed. A touch that starts in the buttons' band scrolls it when it moves (on the bar: jumps
            // to that place) and presses the button under it when it does not; the press acts on release.
            if (down & KEY_TOUCH) {
                const bool inBand = t.py >= BtnTop();
                sDragY     = inBand ? t.py : -1;
                sDragStart = t.py;
                sDragMoved = false;
                sDragBar   = inBand && t.px >= BAR_HIT_X && MaxScroll() > 0;
                sBtnDown   = -1;
                if (inBand && !sDragBar)
                    for (int i = 0; i < BTN_COUNT; ++i) {
                        float bx, by;
                        ButtonRect(i, &bx, &by);
                        if (t.px >= bx && t.px < bx + BTN_W && t.py >= by && t.py < by + BTN_H && by >= BtnTop() - BTN_H / 2)
                            sBtnDown = i;
                    }
            }
            if (sDragBar) {
                sScroll = (t.py - BtnTop()) * MaxScroll() / BtnViewH();
                sDirty  = true;
            }
            else if (sDragY >= 0) {
                if (!sDragMoved && abs(t.py - sDragStart) > 5)
                    sDragMoved = true;
                if (sDragMoved && t.py != sDragY) {
                    sScroll += sDragY - t.py;
                    sDirty = true;
                }
                sDragY = t.py;
                if (!sDragMoved)
                    hit = sBtnDown; // highlighted while pressed
            }
            ClampScroll();
        }
#endif
        else if (Port::tab == TAB_OPTIONS && sThemeOpen)
            hit = ThemeListHit(t.px, t.py);
        else if (Port::tab == TAB_OPTIONS) {
            for (int i = 0; i < OPT_COUNT; ++i) {
                float x, y;
                OptRect(i, &x, &y);
                if (t.px >= x && t.px < x + OPT_W && t.py >= y && t.py < y + OPT_H)
                    hit = i;
            }
            if (InsideWarning(t.px, t.py))
                hit = OPT_WARN;
            if (InfoUnder(t.px, t.py) >= 0)
                hit = OPT_INFO + InfoUnder(t.px, t.py);
        }
        else if (Port::tab == TAB_UPDATES)
            hit = UpdatesHit(t.px, t.py, (down & KEY_TOUCH) != 0);
        else if (Port::tab == TAB_EXTRAS)
            hit = ExtrasHit(t.px, t.py);
        else if (Port::tab == TAB_ONLINE)
            hit = OnlineHit(t.px, t.py);
    }
#if MANIA_DEV_TOOLS
    else if (sDragY >= 0 || sDragBar) {
        if (debugTab && !sDragBar && !sDragMoved && sBtnDown >= 0) {
            kButtons[sBtnDown].tap(); // released without a drag: the button was tapped
            SaveAll();
        }
        sDragY   = -1;
        sBtnDown = -1;
        sDragBar = false;
        sDirty   = true;
    }
#endif
    if ((down & KEY_TOUCH) && hit == STATUS_HIT) {
        sStatusOpen = false; // TURN SCREEN OFF: the page shrinks into the touch
        sWipe       = { true, false, (float)t.px, (float)t.py, svcGetSystemTick() };
        sDirty      = true;
    }
    else if ((down & KEY_TOUCH) && hit >= 0) {
        if (UpdatePromptShown())
            PromptTap(hit);
        else if (sInfo.open)
            sInfo.open = false; // OK
        else if (achTab || maniaOn)
            ; // AchInput / ManiaInput acted already
#if MANIA_DEV_TOOLS
        else if (debugTab)
            ; // the DEBUG buttons act on release (above)
#endif
        else if (Port::tab == TAB_UPDATES)
            UpdatesTap(hit);
        else if (Port::tab == TAB_EXTRAS)
            ExtrasTap(hit);
        else if (Port::tab == TAB_ONLINE)
            OnlineTap(hit);
        else
            TapOption(hit);
        SaveAll();
        sDirty = true;
    }
    if (achTab)
        hit = achHit;
    if (pickOpen)
        hit = pickHit;
    if (maniaOn)
        hit = maniaHit;
    if (hit >= 0 && hit != sPressed && (held & KEY_TOUCH))
        StartRipple(hit, t.px, t.py);
    if (sRipple.on && !sRipple.released && (hit != sRipple.hit || !(held & KEY_TOUCH)))
        sRipple.released = svcGetSystemTick();
    if (hit != sPressed) {
        sPressed = hit;
        sDirty   = true;
    }
    if (sRipple.on || MenuAnimating() || sWipe.active)
        sDirty = true; // a frame of the animation each pass while it runs
    (void)debugTab;
    const u64 now = svcGetSystemTick();
    // Quicker while something moves (an install, a download, the restart countdown), so the bar moves.
    bool busy = UpdatesBusy();
    float p;
    unsigned secs;
    char notice[8];
    busy = busy || DevFtp::InstallNotice(notice, sizeof(notice), &p, &secs) != 0;
    // Away for a while (the HOME Menu, a sleep, a load): the screen may not hold the last picture
    static u64 lastUpdate, lastCheck;
    static u32 shownKey;
    static bool wasBusy; // the bar or box gone: once more without it
    if (now - lastUpdate > SYSCLOCK_ARM11 / 2 || busy != wasBusy)
        sDirty = true;
    lastUpdate = now;
    wasBusy    = busy;
    bool changed = busy && now - sLastDraw > SYSCLOCK_ARM11 / 10;
    if (!sDirty && !changed && now - lastCheck > SYSCLOCK_ARM11 / 4) {
        lastCheck = now;
        changed   = debugTab || ShownKey() != shownKey;
    }
    if (sDirty || changed || UpdatesChanged()) {
        shownKey       = ShownKey();
        lastCheck      = now;
        sMenuAnimDrawn = false; // Draw tells
        if (Port::bottomOff && !prompted) // TURN SCREEN OFF was touched in this pass
            DrawOff();
        else
            Draw();
        sLastDraw = now;
        sDirty    = false;
    }
}

#endif
