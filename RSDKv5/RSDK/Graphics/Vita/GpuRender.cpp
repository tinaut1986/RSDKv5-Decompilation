#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Graphics/CTR/GpuFrame.hpp"
#include "RSDK/Graphics/CTR/GpuFrameCmd.hpp"
#include "RSDK/Graphics/CTR/GpuRender.hpp"
#include "RSDK/Graphics/CTR/GpuScene3D.hpp"
#include "RSDK/Graphics/Vita/GpuRenderVita.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"
#include "RSDK/Graphics/Vita/VitaDev.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"

#if RETRO_PLATFORM == RETRO_VITA

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace RSDK;
using namespace RSDK::GpuFrame;

namespace
{

// ---------------------------------------------------------------- programs

// One vertex layout for every 2D draw: the screen position (game pixels), an affine source coordinate (sheet or layer
// pixels, interpolated), a source rectangle outside which nothing is drawn, and a colour (the ink's alpha in a).
struct Vertex {
    float x, y, z; // z: the command's depth (clip space) in a depth frame (Render), else 0.5 and unused
    float u, v;
    float bounds[4];
    uint8 color[4];
};

const char *const kVertex = "void main(float3 aPos, float2 aUv, float4 aBounds, float4 aColor, uniform float4 uScreen,\n"
                            "          out float4 oPos : POSITION, out float2 oUv : TEXCOORD0, out float4 oBounds : TEXCOORD1,\n"
                            "          out half4 oColor : TEXCOORD2, out float oY : TEXCOORD3)\n"
                            "{\n"
                            "    oPos    = float4(aPos.x * uScreen.x + uScreen.z, aPos.y * uScreen.y + uScreen.w, aPos.z, 1.0f);\n"
                            "    oUv     = aUv;\n"
                            "    oBounds = aBounds;\n"
                            "    oColor  = (half4)aColor;\n"
                            "    oY      = aPos.y;\n"
                            "}\n";

// The palette of the fragment's screen line: `lines` holds each line's bank (0-7), `pal` the 8 banks of 256 colours.
// Colours are `half` (FP16) in every program, positions and texel addresses `float`: tile numbers and 1024-texel sheet
// coordinates need FP32 (FP16 is exact only up to 2048). Measured on the PCH-1000 with `gputime` (docs/vita.md):
// FP16 colours take 2-3% off the picture's GPU time and 7% off the display pass; `fixed` (FX10) was 15% slower.
// The vertex colour's rgb is white (the colour as it is) or black (its complement: INK_SUB, see SubColours).
#define PALETTE_LOOKUP                                                                                                                               \
    "    float bank = tex2D(lines, float2(vY * (1.0f / 1024.0f), 0.5f)).x;\n"                                                                  \
    "    half4 c = tex2D(pal, float2(idx * (255.0f / 256.0f) + 0.5f / 256.0f, bank * (255.0f / 8.0f) + 0.5f / 8.0f));\n"                           \
    "    return half4(abs((1 - vColor.rgb) - c.rgb), vColor.a);\n"

// Sprite sheets: the index at the source pixel (wrapped by uSheet.xy, the deformed sprites' masks), none outside the
// source rectangle; index 0 is transparent.
const char *const kSheetF = "half4 main(float2 vUv : TEXCOORD0, float4 vBounds : TEXCOORD1, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                            "            uniform sampler2D sheet : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"
                            "            uniform float4 uSheet) : COLOR\n"
                            "{\n"
                            "    float2 p = floor(vUv + 1.0f / 128.0f);\n"
                            "    if (p.x < vBounds.x || p.y < vBounds.y || p.x >= vBounds.z || p.y >= vBounds.w)\n"
                            "        discard;\n"
                            "    p = p - floor(p / uSheet.xy) * uSheet.xy;\n"
                            "    float idx = tex2D(sheet, (p + 0.5f) * uSheet.zw).x;\n"
                            "    if (idx < 0.5f / 255.0f)\n"
                            "        discard;\n" PALETTE_LOOKUP "}\n";

// Tile layers: the layer pixel (wrapped by uWrap.xy) -> its tile in the layout (16-bit entries as two bytes; 0xFFFF
// is no tile unless uWrap.z is 0, as the rotozoom draw reads it) -> the tile's pixel in the tileset (4096 tiles of
// 16x16, the flipped copies included, 64 a row of a 1024x1024 texture).
const char *const kLayerF = "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                            "            uniform sampler2D layout : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"
                            "            uniform sampler2D tiles : TEXUNIT3, uniform float4 uWrap, uniform float4 uLayout) : COLOR\n"
                            "{\n"
                            "    float2 p = floor(vUv + 1.0f / 128.0f);\n"
                            "    p = p - floor(p / uWrap.xy) * uWrap.xy;\n"
                            "    float2 t = floor(p * (1.0f / 16.0f));\n"
                            "    float2 s = p - t * 16.0f;\n"
                            "    float4 L = tex2D(layout, (t + 0.5f) * uLayout.xy);\n"
                            "    float lo = floor(L.x * 255.0f + 0.5f);\n"
                            "    float hi = floor(L.y * 255.0f + 0.5f);\n"
                            "    if (uWrap.z > 0.5f && lo + hi > 509.5f)\n"
                            "        discard;\n"
                            "    float tile = lo + fmod(hi, 16.0f) * 256.0f;\n"
                            "    float tileRow = floor(tile * (1.0f / 64.0f));\n"
                            "    float2 tp = float2(tile - tileRow * 64.0f, tileRow) * 16.0f + s + 0.5f;\n"
                            "    float idx = tex2D(tiles, tp * (1.0f / 1024.0f)).x;\n"
                            "    if (idx < 0.5f / 255.0f)\n"
                            "        discard;\n" PALETTE_LOOKUP "}\n";

// The tiles of a layer that have no transparent pixel (sTileOpaque), drawn before everything else in a depth frame:
// the layer program without discard, so the GPU's hidden-surface removal can drop whatever they cover.
const char *const kLayerOpaqueF = "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                                  "            uniform sampler2D layout : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"
                                  "            uniform sampler2D tiles : TEXUNIT3, uniform float4 uWrap, uniform float4 uLayout) : COLOR\n"
                                  "{\n"
                                  "    float2 p = floor(vUv + 1.0f / 128.0f);\n"
                                  "    p = p - floor(p / uWrap.xy) * uWrap.xy;\n"
                                  "    float2 t = floor(p * (1.0f / 16.0f));\n"
                                  "    float2 s = p - t * 16.0f;\n"
                                  "    float4 L = tex2D(layout, (t + 0.5f) * uLayout.xy);\n"
                                  "    float lo = floor(L.x * 255.0f + 0.5f);\n"
                                  "    float hi = floor(L.y * 255.0f + 0.5f);\n"
                                  "    float tile = lo + fmod(hi, 16.0f) * 256.0f;\n"
                                  "    float tileRow = floor(tile * (1.0f / 64.0f));\n"
                                  "    float2 tp = float2(tile - tileRow * 64.0f, tileRow) * 16.0f + s + 0.5f;\n"
                                  "    float idx = tex2D(tiles, tp * (1.0f / 1024.0f)).x;\n" PALETTE_LOOKUP "}\n";

// Tile quads (LayerSpans): one quad a tile, whose source coordinate is already the tile's pixel in the tileset, so
// a pixel reads the tileset, its line's bank and the palette (the layer program also reads the layout, and works out
// the wrap and the tile's place). The opaque variant has no discard, for the depth frames' first pass.
const char *const kTileF = "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                           "            uniform sampler2D tiles : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2) : COLOR\n"
                           "{\n"
                           "    float idx = tex2D(tiles, vUv * (1.0f / 1024.0f) + 0.5f / 1024.0f).x;\n"
                           "    if (idx < 0.5f / 255.0f)\n"
                           "        discard;\n" PALETTE_LOOKUP "}\n";

const char *const kTileOpaqueF = "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                                 "            uniform sampler2D tiles : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2) : COLOR\n"
                                 "{\n"
                                 "    float idx = tex2D(tiles, vUv * (1.0f / 1024.0f) + 0.5f / 1024.0f).x;\n" PALETTE_LOOKUP "}\n";
// The same with the tileset's and the line bank's coordinates made by the vertex program (as kFlatV: reads the GPU
// fetches before the fragment program runs); kTileF and kTileOpaqueF stay for "flatvert 0" (compare).
const char *const kTileV = "void main(float3 aPos, float2 aUv, float4 aBounds, float4 aColor, uniform float4 uScreen,\n"
                           "          out float4 oPos : POSITION, out float2 oTile : TEXCOORD0, out float4 oBounds : TEXCOORD1,\n"
                           "          out half4 oColor : TEXCOORD2, out float2 oLine : TEXCOORD3)\n"
                           "{\n"
                           "    oPos    = float4(aPos.x * uScreen.x + uScreen.z, aPos.y * uScreen.y + uScreen.w, aPos.z, 1.0f);\n"
                           "    oTile   = aUv * (1.0f / 1024.0f) + 0.5f / 1024.0f;\n"
                           "    oBounds = aBounds;\n"
                           "    oColor  = (half4)aColor;\n"
                           "    oLine   = float2(aPos.y * (1.0f / 1024.0f), 0.5f);\n"
                           "}\n";
#define TILE_SOURCE                                                                                                                                  \
    "half4 main(float2 vTile : TEXCOORD0, half4 vColor : TEXCOORD2, float2 vLine : TEXCOORD3,\n"                                                 \
    "            uniform sampler2D tiles : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2) : COLOR\n"            \
    "{\n"                                                                                                                                          \
    "    float idx = tex2D(tiles, vTile).x;\n"                                                                                                     \
    "    float bank = tex2D(lines, vLine).x;\n"

// Rotozoom lines from the layer's flat window (FlatWin): the layer pixel's index in a repeating texture (uWin.xy: one
// over its size), whose size divides the map's, so the map's wrap comes with the texture's.
// The window's and the line bank's texture coordinates are made by the vertex program (kFlatV), so both reads take an
// unchanged varying and the GPU fetches them before the program runs (a coordinate worked out in the fragment program
// makes a dependent read: the window read waited on the floor arithmetic, the palette read waits on both). The point
// filter floors the window coordinate as the layer program's floor did; 1/64 texel keeps an integer from rounding down.
const char *const kFlatV = "void main(float3 aPos, float2 aUv, float4 aBounds, float4 aColor, uniform float4 uScreen, uniform float4 uWinV,\n"
                           "          out float4 oPos : POSITION, out float2 oWin : TEXCOORD0, out float4 oBounds : TEXCOORD1,\n"
                           "          out half4 oColor : TEXCOORD2, out float2 oLine : TEXCOORD3)\n"
                           "{\n"
                           "    oPos    = float4(aPos.x * uScreen.x + uScreen.z, aPos.y * uScreen.y + uScreen.w, aPos.z, 1.0f);\n"
                           "    oWin    = (aUv + 1.0f / 64.0f) * uWinV.xy;\n"
                           "    oBounds = aBounds;\n"
                           "    oColor  = (half4)aColor;\n"
                           "    oLine   = float2(aPos.y * (1.0f / 1024.0f), 0.5f);\n"
                           "}\n";
#define FLAT_SOURCE                                                                                                                                  \
    "half4 main(float2 vWin : TEXCOORD0, half4 vColor : TEXCOORD2, float2 vLine : TEXCOORD3,\n"                                                  \
    "            uniform sampler2D win : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2) : COLOR\n"              \
    "{\n"                                                                                                                                          \
    "    float idx = tex2D(win, vWin).x;\n"                                                                                                        \
    "    float bank = tex2D(lines, vLine).x;\n"
#define FLAT_PALETTE                                                                                                                                 \
    "    half4 c = tex2D(pal, float2(idx * (255.0f / 256.0f) + 0.5f / 256.0f, bank * (255.0f / 8.0f) + 0.5f / 8.0f));\n"                           \
    "    return half4(abs((1 - vColor.rgb) - c.rgb), vColor.a);\n"                                                                              \
    "}\n"
const char *const kFlatF = FLAT_SOURCE "    if (idx < 0.5f / 255.0f)\n"
                                       "        discard;\n" FLAT_PALETTE;
// The same without discard: an opaque rotozoom layer in a depth frame's first pass (RotoOpaque)
const char *const kFlatOpaqueF = FLAT_SOURCE FLAT_PALETTE;
// (dev, "flatvert 0": the coordinates worked out in the fragment program, as before)
const char *const kFlatOldF = "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"
                              "            uniform sampler2D win : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"
                              "            uniform float4 uWin) : COLOR\n"
                              "{\n"
                              "    float idx = tex2D(win, (floor(vUv + 1.0f / 128.0f) + 0.5f) * uWin.xy).x;\n"
                              "    if (idx < 0.5f / 255.0f)\n"
                              "        discard;\n" PALETTE_LOOKUP "}\n";

// A waved layer (EmitWave): the layer's flat window at the screen's pixel moved by its line's shift (`shift`, a texel a
// line). One box for many lines: a box a line, 544 of them a layer, is what costs the GPU (see kDeformF).
const char *const kWaveV = "void main(float3 aPos, float2 aUv, float4 aBounds, float4 aColor, uniform float4 uScreen, uniform float4 uWinV,\n"
                           "          out float4 oPos : POSITION, out float2 oWin : TEXCOORD0, out float4 oScale : TEXCOORD1,\n"
                           "          out half4 oColor : TEXCOORD2, out float2 oLine : TEXCOORD3)\n"
                           "{\n"
                           "    oPos    = float4(aPos.x * uScreen.x + uScreen.z, aPos.y * uScreen.y + uScreen.w, aPos.z, 1.0f);\n"
                           "    oWin    = aUv * uWinV.xy;\n"
                           "    oScale  = float4(255.0f * uWinV.x, aBounds.yzw);\n"
                           "    oColor  = (half4)aColor;\n"
                           "    oLine   = float2(aPos.y * (1.0f / 1024.0f), 0.5f);\n"
                           "}\n";
#define WAVE_SOURCE                                                                                                                                  \
    "half4 main(float2 vWin : TEXCOORD0, float4 vScale : TEXCOORD1, half4 vColor : TEXCOORD2, float2 vLine : TEXCOORD3,\n"                        \
    "            uniform sampler2D win : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"                     \
    "            uniform sampler2D shift : TEXUNIT3) : COLOR\n"                                                                                  \
    "{\n"                                                                                                                                          \
    "    float idx = tex2D(win, float2(vWin.x + tex2D(shift, vLine).x * vScale.x, vWin.y)).x;\n"                                                  \
    "    float bank = tex2D(lines, vLine).x;\n"
const char *const kWaveF = WAVE_SOURCE "    if (idx < 0.5f / 255.0f)\n"
                                       "        discard;\n" FLAT_PALETTE;
const char *const kWaveOpaqueF = WAVE_SOURCE FLAT_PALETTE;

const char *const kTileVF       = TILE_SOURCE "    if (idx < 0.5f / 255.0f)\n"
                                              "        discard;\n" FLAT_PALETTE;
const char *const kTileOpaqueVF = TILE_SOURCE FLAT_PALETTE;

// Deformed sprites (DrawDeformedSprite: the special stages' plasma) as one box: each screen line's source position and
// step (ScanlineInfo position and deform, in pixels) come from `scan`, four rows of one texel a line; vUv.x is the
// screen x. A box a line cost the GPU 9.5 ms on the 960x544 plasma of the Special Stages+: one box 0.8 (docs/vita.md).
#define DEFORM_SOURCE                                                                                                                                \
    "half4 main(float2 vUv : TEXCOORD0, half4 vColor : TEXCOORD2, float vY : TEXCOORD3,\n"                                                         \
    "            uniform sampler2D sheet : TEXUNIT0, uniform sampler2D pal : TEXUNIT1, uniform sampler2D lines : TEXUNIT2,\n"                      \
    "            uniform sampler2D scan : TEXUNIT3, uniform float4 uSheet) : COLOR\n"                                                              \
    "{\n"                                                                                                                                          \
    "    float ty = vY * (1.0f / 1024.0f);\n"                                                                                                      \
    "    float px = tex2D(scan, float2(ty, 0.125f)).x;\n"                                                                                          \
    "    float py = tex2D(scan, float2(ty, 0.375f)).x;\n"                                                                                          \
    "    float dx = tex2D(scan, float2(ty, 0.625f)).x;\n"                                                                                          \
    "    float dy = tex2D(scan, float2(ty, 0.875f)).x;\n"                                                                                          \
    "    float x = floor(vUv.x + 1.0f / 128.0f);\n"                                                                                                \
    "    float2 p = floor(float2(px + x * dx, py + x * dy) + 1.0f / 128.0f);\n"                                                                    \
    "    p = p - floor(p / uSheet.xy) * uSheet.xy;\n"                                                                                              \
    "    float idx = tex2D(sheet, (p + 0.5f) * uSheet.zw).x;\n"
const char *const kDeformF = DEFORM_SOURCE "    if (idx < 0.5f / 255.0f)\n"
                                           "        discard;\n" PALETTE_LOOKUP "}\n";
// A sheet with no transparent pixel (the plasma) needs no discard, and without one the GPU tests the stencil before it
// runs the program: the masked plasma took 5.3 ms, shaded only where the stencil lets it through.
const char *const kDeformSolidF = DEFORM_SOURCE PALETTE_LOOKUP "}\n";

const char *const kColorF = "half4 main(half4 vColor : TEXCOORD2) : COLOR\n"
                            "{\n"
                            "    return vColor;\n"
                            "}\n";

// Masked inks (INK_MASKED / INK_UNMASKED): the software draws a masked pixel only where the screen already holds
// maskColor; the stencil keeps that here. Before a masked draw (when anything else was drawn since the last time) the
// scene is closed, so the picture is in memory, and a new one starts on it with one quad that reads the picture and
// sets the stencil to 1 where it holds the mask colour (uMask). Masked batches draw where the stencil is 1, unmasked
// ones where it is not. (Keeping the stencil up to date with every draw instead, a pass with discard and stencil
// writes each, cost ~15 ms of GPU time on the title screen.)
const char *const kPictureCmpF = "float4 main(float2 vUv : TEXCOORD0, uniform sampler2D picture : TEXUNIT0, uniform float4 uInv, uniform float4 uMask) : COLOR\n"
                                 "{\n"
                                 "    float4 c = tex2D(picture, (floor(vUv * uInv.z + 1.0f / 128.0f) + 0.5f) * uInv.xy);\n"
                                 "    if (any(abs(c.rgb - uMask.rgb) > 0.006f))\n"
                                 "        discard;\n"
                                 "    return c;\n"
                                 "}\n";

// INK_TINT (DrawRect, DrawCircle, DrawCircleOutline): the software replaces every covered pixel by the tint table's
// entry for it (tintLookupTable: 65536 RGB565 colours, any mapping: the pause menu's grey, FXRuby's inversion). Before a
// tint draw (when anything was drawn since the picture was last in memory) the scene is closed, as for the stencil, and
// the tint's pixels read the picture there, round it to RGB565 and look the table up (a 256x256 RGB565 texture: the
// colour's high byte is the row, the low byte the column).
const char *const kPictureTintF = "half4 main(float2 vUv : TEXCOORD0, uniform sampler2D picture : TEXUNIT0, uniform sampler2D table : TEXUNIT1,\n"
                                  "            uniform float4 uInv) : COLOR\n"
                                  "{\n"
                                  "    float4 c = tex2D(picture, (floor(vUv * uInv.z + 1.0f / 128.0f) + 0.5f) * uInv.xy);\n"
                                  "    float r = floor(c.r * 31.0f + 0.5f);\n"
                                  "    float g = floor(c.g * 63.0f + 0.5f);\n"
                                  "    float b = floor(c.b * 31.0f + 0.5f);\n"
                                  "    float gh = floor(g * 0.125f);\n"
                                  "    float2 t = float2((g - gh * 8.0f) * 32.0f + b, r * 8.0f + gh);\n"
                                  "    half4 o = tex2D(table, (t + 0.5f) * (1.0f / 256.0f));\n"
                                  "    return half4(o.rgb, 1.0f);\n"
                                  "}\n";

Gxm::Program sFlatOld, sTileV, sTileOpaqueV, sWaveProg, sWaveOpaqueProg;
Gxm::Program sSheet, sLayer, sColor, sPictureCmp, sLayerOpaque, sPictureTint, sTile, sTileOpaqueProg, sFlatProg, sFlatOpaqueProg, sDeformProg, sDeformSolidProg;
struct Params {
    const SceGxmProgramParameter *screen, *a, *b, *mask, *vert; // (vert: a vertex uniform, set from the batch's uniA)
} sWaveProgP, sWaveOpaqueProgP, sFlatOldP, sTileVP, sTileOpaqueVP, sSheetP, sLayerP, sColorP, sPictureCmpP, sLayerOpaqueP, sPictureTintP, sTileP, sTileOpaqueProgP, sFlatProgP, sFlatOpaqueProgP, sDeformProgP, sDeformSolidProgP;
bool sDeformReady; // the deformed sprites' program compiled (else they draw as a box a line)
bool sDeformSolidReady; // and the one without transparent pixels
bool sFlatOpaqueReady; // its variant without discard (opaque rotozoom layers in a depth frame's first pass)
bool sFlatReady; // the flat window program compiled (else rotozoom layers draw with the layer program)
bool sWaveReady; // the waved layers' programs compiled (else they draw as the other layers)
bool sTileVReady; // the tile programs with vertex-made coordinates (kTileV)
bool sTileReady; // both tile programs compiled (else the layers draw as layer boxes)
bool sTintReady;      // the tint program compiled (else tint frames go to the software renderer)
bool sPictureStale;   // something was drawn since the picture was last in memory (a tint draw must close the scene)
SceGxmTexture *sTintTable; // this frame's copy of the tint table (made at its first tint draw)
bool sLayerOpaqueReady; // the opaque layer program compiled (else no depth frames)
bool sMaskReady;   // the compare program compiled
bool sStencilStale; // something was drawn since the stencil was made (or it was not made yet this frame)
unsigned sStencilCount; // stencils made (debug)
unsigned sTintBreakCount; // scenes closed for a tint draw (debug)

const Params &ParamsOf(const Gxm::Program *program)
{
    return program == &sSheet         ? sSheetP
           : program == &sLayer       ? sLayerP
           : program == &sLayerOpaque ? sLayerOpaqueP
           : program == &sPictureCmp  ? sPictureCmpP
           : program == &sPictureTint ? sPictureTintP
           : program == &sTile        ? sTileP
           : program == &sTileOpaqueProg ? sTileOpaqueProgP
           : program == &sFlatProg       ? sFlatProgP
           : program == &sFlatOld        ? sFlatOldP
           : program == &sWaveProg       ? sWaveProgP
           : program == &sWaveOpaqueProg ? sWaveOpaqueProgP
           : program == &sTileV          ? sTileVP
           : program == &sTileOpaqueV    ? sTileOpaqueVP
           : program == &sFlatOpaqueProg ? sFlatOpaqueProgP
           : program == &sDeformProg     ? sDeformProgP
           : program == &sDeformSolidProg ? sDeformSolidProgP
                                      : sColorP;
}

bool sReady;

// ---------------------------------------------------------------- the picture

Gxm::Block sPictureMem;
SceGxmColorSurface sPictureSurface;
SceGxmTexture sPictureTex;
int32 sPictureW, sPictureStride;
int32 sPictureH = SCREEN_YSIZE;
const int32 kPictureMaxW = 960, kPictureMaxH = 544; // OPTIONS > SCALING > PIXEL PERFECT
const int32 kLinesW = 1024; // the line-bank textures: one texel a screen line (up to kPictureMaxH)

// The UI layer (PIXEL PERFECT: the pause menu and its dialog, GpuFrame::uiLayer): 424x240, transparent where nothing is
// drawn, scaled over the picture by the display pass as the menus' pictures are.
const int32 kUiW = 424, kUiH = SCREEN_YSIZE;
Gxm::Block sUiMem;
SceGxmColorSurface sUiSurface;
SceGxmTexture sUiTex;
bool sUiReady; // its memory and render target are there
bool sUiDrawn; // the last Render drew on it
// The UI layer's share of the screen fills recorded among its commands (the pause menu's fade out): colour * keep + add.
float sUiKeep[3], sUiAdd[3];

// The game's size (the commands' coordinates) and the picture's: Port::pictureScale times it. The vertices stay in game
// pixels (uScreen maps them to the picture), so a larger picture shades the same frame with more pixels: the 3D models'
// edges and the rotozoom layers' lines come out at its resolution, sprites and tiles as whole game pixels. sHalf is half
// a picture pixel in game pixels: Box's sources are their values at the picture pixel's centre.
int32 sGameW = 424, sGameH = SCREEN_YSIZE, sScale = 1;
float sHalf = 0.5f;

// The picture's surface and texture for a game of w x h at scale `scale` (the same memory, any size up to kPictureMaxW
// x kPictureMaxH).
bool SetPictureSize(int32 gw, int32 gh, int32 scale)
{
    const int32 w = gw * scale, h = gh * scale;
    if (w < 1 || w > kPictureMaxW || h < 1 || h > kPictureMaxH)
        return false;
    sGameW = gw, sGameH = gh, sScale = scale, sHalf = 0.5f / scale;
    sPictureW = w, sPictureH = h;
    sceGxmColorSurfaceInit(&sPictureSurface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                           SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, sPictureW, sPictureH, sPictureStride, sPictureMem.cpu);
    sceGxmTextureInitLinearStrided(&sPictureTex, sPictureMem.cpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, sPictureW, sPictureH, sPictureStride * 4);
    return Gxm::RenderTarget(sPictureW, sPictureH) != NULL;
}

// ---------------------------------------------------------------- textures

// The tileset: two copies (one may be read by a frame in flight while the other is brought up to date).
struct TilesetCopy {
    Gxm::Block block;
    SceGxmTexture tex;
    uint32 lastUse;
    uint32 dirty[TILE_COUNT / 32]; // base tiles (all four flips) not copied yet
};
TilesetCopy sTiles[2];
int32 sTilesCur;

// Every layer's tile map: two GPU copies, each with the rows it lacks (the engine notes the rows it writes:
// layoutDirtyLo/Hi in Scene.hpp).
struct LayoutTex {
    uint16 *source = NULL;
    int32 w = 0, h = 0, stride = 0; // texels (stride: w rounded up to 8)
    Gxm::Block block[2];
    SceGxmTexture tex[2];
    uint32 lastUse[2] = {};
    int32 dirtyLo[2] = {}, dirtyHi[2] = {};
    int32 cur = 0;
};
LayoutTex sLayouts[LAYER_COUNT];

// Sprite sheets, made when first drawn after a scene load.
struct SheetTex {
    Gxm::Block block;
    SceGxmTexture tex;
    const uint8 *pixels;
    int32 w, h;
    bool solid; // no transparent pixel (index 0) in the sheet
};
SheetTex sSheets[SURFACE_COUNT];
unsigned sContentVersion = ~0u;

// Constant line banks (vertical-scroll and basic layers read bank 0 or line 0's for the whole layer).
Gxm::Block sConstLines;
SceGxmTexture sConstLineTex[PALETTE_BANK_COUNT];

GpuRender::Stats sStats;
unsigned sReason;
const char *sReasonName;
char sRefusal[160];

void InitIndexTexture(SceGxmTexture *tex, void *data, SceGxmTextureFormat format, int32 w, int32 h, int32 strideBytes)
{
    const int rc = sceGxmTextureInitLinearStrided(tex, data, format, w, h, strideBytes);
    if (rc < 0) {
        static int logged;
        if (logged++ < 20)
            DEV_LOG("gpurender: texture %dx%d stride %d format %08x at %p: 0x%08x", w, h, strideBytes, (unsigned)format, data, (unsigned)rc);
    }
    sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
}

// Tile t's four flip variants into the copy (64 tiles a row of 16x16 in a 1024-wide texture). The texture is GXM's
// tiled layout (32x32 blocks, each stored row by row, the blocks row by row): a 16x16 tile is then 16 rows 32 bytes
// apart instead of 1024, which the texture cache takes far better at 960x544 (four tiles to a block).
void CopyTile(uint8 *dst, unsigned t)
{
    for (unsigned v = 0; v < 4; ++v) {
        const unsigned tile = t + v * TILE_COUNT;
        const uint8 *src    = &tilesetPixels[tile * TILE_DATASIZE];
        const unsigned tx = (tile & 63) * 16, ty = (tile >> 6) * 16;
        uint8 *out        = dst + ((ty >> 5) * 32 + (tx >> 5)) * 1024 + (ty & 31) * 32 + (tx & 31);
        for (int32 y = 0; y < 16; ++y) memcpy(out + y * 32, src + y * 16, 16);
    }
}

// Base tiles without a transparent pixel (index 0), whatever the flip; brought up to date with the tileset.
uint8 sTileOpaque[TILE_COUNT];
uint8 sTileSolid[TILE_COUNT]; // the one palette index of a tile of a single colour, 0 for the others
uint8 sTileClear[TILE_COUNT]; // base tiles with no pixel but index 0
uint32 sOpaqueDirty[TILE_COUNT / 32];

// Rotozoom layers with no transparent pixel anywhere in their map (an empty entry reads tile 0xFFF, as the software
// draws it): drawn in a depth frame's first pass without discard, the layers they cover are not shaded under them
// (the Special Stage 4 ceiling hid a screen of sky that cost 8 ms of GPU time in PIXEL PERFECT). The count of entries
// with a transparent pixel is kept per map row: a row the game rewrites is counted again, a tile change counts all.
struct RotoOpacity {
    const uint16 *layout = NULL;
    int32 cols = 0, rows = 0;
    uint16 *rowCount = NULL; // entries with a transparent pixel, per row
    int32 dirtyLo = 0, dirtyHi = 0;
    int32 total = 0;
};
RotoOpacity sRotoOpacity[LAYER_COUNT];

void BlocksStale(int32 layer, int32 lo, int32 hi);

void RotoRowsChanged(int32 layer, int32 lo, int32 hi)
{
    RotoOpacity &o = sRotoOpacity[layer];
    o.dirtyLo      = lo < o.dirtyLo ? lo : o.dirtyLo;
    o.dirtyHi      = hi > o.dirtyHi ? hi : o.dirtyHi;
    BlocksStale(layer, lo, hi);
}


void RotoTilesChanged()
{
    for (RotoOpacity &o : sRotoOpacity) o.dirtyLo = 0, o.dirtyHi = o.rows;
    for (int32 l = 0; l < LAYER_COUNT; ++l) BlocksStale(l, 0, 1 << 30);
}

void UpdateTileOpacity()
{
    bool changed = false; // (the animated tiles change every frame, their opacity seldom)
    for (unsigned i = 0; i < TILE_COUNT / 32; ++i) {
        uint32 bits = sOpaqueDirty[i];
        while (bits) {
            const unsigned t = i * 32 + __builtin_ctz(bits);
            bits &= bits - 1;
            const uint8 *px    = &tilesetPixels[t * TILE_DATASIZE];
            const uint8 opaque = !memchr(px, 0, TILE_DATASIZE);
            changed |= opaque != sTileOpaque[t];
            sTileOpaque[t] = opaque;
            uint8 solid    = px[0];
            for (int32 k = 1; k < TILE_DATASIZE && solid; ++k)
                if (px[k] != solid)
                    solid = 0;
            sTileSolid[t] = solid;
            uint8 clear   = 1;
            for (int32 k = 0; k < TILE_DATASIZE && clear; ++k)
                clear = px[k] == 0;
            sTileClear[t] = clear;
        }
        sOpaqueDirty[i] = 0;
    }
    if (changed)
        RotoTilesChanged();
}

// Whether the rotozoom layer of `c` is opaque everywhere (and the depth frames take it in their first pass).
bool RotoOpaque(const Cmd &c)
{
    if (!sFlatOpaqueReady)
        return false;
    const TileLayer *layer = (const TileLayer *)(uintptr_t)c.p[0];
    const int32 index      = (int32)(layer - tileLayers);
    if (index < 0 || index >= LAYER_COUNT || !layer->layout || !layer->xsize || !layer->ysize)
        return false;
    RotoOpacity &o   = sRotoOpacity[index];
    const int32 cols = 1 << layer->widthShift, rows = 1 << layer->heightShift;
    if (o.layout != layer->layout || o.cols != cols || o.rows != rows) {
        free(o.rowCount);
        o          = RotoOpacity{};
        o.rowCount = (uint16 *)calloc(rows, sizeof(uint16));
        if (!o.rowCount)
            return false;
        o.layout = layer->layout, o.cols = cols, o.rows = rows;
        o.dirtyLo = 0, o.dirtyHi = rows;
    }
    // rows counted again a few thousand entries a frame (Special Stage 4 sets tiles all over its 512x512 floor every
    // frame: counting it whole was 2 ms of CPU time); while rows wait the layer counts as not opaque, which is only
    // slower (the program with discard), never wrong
    if (o.dirtyLo < o.dirtyHi) {
        const int32 hi   = o.dirtyHi < rows ? o.dirtyHi : rows;
        int32 y          = o.dirtyLo < 0 ? 0 : o.dirtyLo;
        const int32 stop = y + (16384 + cols - 1) / cols < hi ? y + (16384 + cols - 1) / cols : hi;
        for (; y < stop; ++y) {
            const uint16 *row = layer->layout + y * cols;
            int32 n           = 0;
            for (int32 x = 0; x < cols; ++x) n += !sTileOpaque[(row[x] & 0xFFF) & 0x3FF];
            o.total += n - o.rowCount[y];
            o.rowCount[y] = (uint16)n;
        }
        if (y >= hi)
            o.dirtyLo = 1 << 30, o.dirtyHi = 0;
        else {
            o.dirtyLo = y;
            return false;
        }
    }
    return o.total == 0;
}

// ---------------------------------------------------------------- flat windows (rotozoom layers)

// A rotozoom layer's pixels, made once from its map and the tileset: a window of up to kFlatMax x kFlatMax map pixels
// (the whole map when it fits) in a repeating 8-bit texture where map pixel (x, y) lives at (x, y) modulo the window
// size, so a move only writes the cells that enter it. A pixel of the layer then reads one texel, its line's bank and
// the palette (kFlatF) instead of the layout, the tileset, the bank and the palette with the tile arithmetic between
// (kLayerF): the Special Stage floor was 11 of its 18 ms of GPU time in PIXEL PERFECT. Lines whose samples leave the
// window keep the layer program. Two copies, as the layouts: the GPU reads one while the other is brought up to date.
const int32 kFlatMax   = 2048; // texels (a power of two)
// Four slots: the pinball draws three rotozoom layers a frame (two 128x128-tile tables and a 16x16 one), and with two
// slots they took each other's every frame (8 MB freed, made and written again: 4 fps). Memory is taken per layer used.
const int32 kFlatSlots = 4;
struct FlatCopy {
    Gxm::Block block;
    SceGxmTexture tex;
    uint32 lastUse;
    bool valid;
    int32 otx, oty;                    // the window's first tile column and row (map tiles)
    uint32 tileDirty[TILE_COUNT / 32]; // base tiles changed since this copy was written
    int32 rowLo, rowHi;                // map tile rows changed since then
};
struct FlatWin {
    int32 layer = -1; // tileLayers index, -1: free
    const uint16 *source = NULL;
    int32 cols = 0, rows = 0; // the map (tiles, powers of two)
    int32 tw = 0, th = 0;     // the texture (texels)
    FlatCopy c[2];
    int32 cur        = 0;
    uint32 lastFrame = 0;
    bool blankEmpty  = false; // an empty map entry is transparent (EmitWave); else tile 0xFFF, as the software's rotozoom
};
FlatWin sFlat[kFlatSlots];
uint32 sFlatFrame;
bool sWaveFailed; // no memory for a waved layer's window (EmitWave): not tried again until the next scene

void FlatTilesChanged(const uint32 *dirty)
{
    for (FlatWin &w : sFlat)
        for (FlatCopy &c : w.c)
            for (unsigned i = 0; i < TILE_COUNT / 32; ++i) c.tileDirty[i] |= dirty[i];
}

void FlatRowsChanged(int32 layer, int32 lo, int32 hi)
{
    for (FlatWin &w : sFlat)
        if (w.layer == layer)
            for (FlatCopy &c : w.c) {
                c.rowLo = lo < c.rowLo ? lo : c.rowLo;
                c.rowHi = hi > c.rowHi ? hi : c.rowHi;
            }
}

void FreeFlat(FlatWin &w)
{
    for (FlatCopy &c : w.c) Gxm::Free(c.block);
    w = FlatWin{};
}

// The window of `layer` (a slot of its own, made or taken over), NULL without memory.
FlatWin *Flat(const TileLayer *layer)
{
    const int32 index = (int32)(layer - tileLayers);
    const int32 cols = 1 << layer->widthShift, rows = 1 << layer->heightShift;
    const int32 tw = cols * TILE_SIZE < kFlatMax ? cols * TILE_SIZE : kFlatMax, th = rows * TILE_SIZE < kFlatMax ? rows * TILE_SIZE : kFlatMax;
    FlatWin *slot = NULL;
    for (FlatWin &w : sFlat)
        if (w.layer == index && w.source == layer->layout && w.cols == cols && w.rows == rows)
            slot = &w;
    if (!slot) {
        for (FlatWin &w : sFlat)
            if (!slot || w.layer < 0 || (slot->layer >= 0 && w.lastFrame < slot->lastFrame))
                slot = &w;
        if (slot->layer >= 0 || slot->c[0].block.cpu) {
            Gxm::Finish();
            FreeFlat(*slot);
        }
        for (FlatCopy &c : slot->c) {
            c.block = Gxm::Alloc(Gxm::POOL_LPDDR, (size_t)tw * th, SCE_GXM_MEMORY_ATTRIB_READ, "mania_flat");
            if (!c.block.cpu) {
                FreeFlat(*slot);
                return NULL;
            }
            sceGxmTextureInitTiled(&c.tex, c.block.cpu, SCE_GXM_TEXTURE_FORMAT_U8_111R, tw, th, 1);
            sceGxmTextureSetMinFilter(&c.tex, SCE_GXM_TEXTURE_FILTER_POINT);
            sceGxmTextureSetMagFilter(&c.tex, SCE_GXM_TEXTURE_FILTER_POINT);
            sceGxmTextureSetUAddrMode(&c.tex, SCE_GXM_TEXTURE_ADDR_REPEAT);
            sceGxmTextureSetVAddrMode(&c.tex, SCE_GXM_TEXTURE_ADDR_REPEAT);
        }
        slot->layer = index, slot->source = layer->layout;
        slot->cols = cols, slot->rows = rows, slot->tw = tw, slot->th = th;
        DEV_LOG("gpurender: flat window for layer %d (%dx%d tiles): %dx%d texels", (int)index, (int)cols, (int)rows, (int)tw, (int)th);
    }
    slot->lastFrame = sFlatFrame;
    return slot;
}

inline int32 WrapTo(int32 v, int32 n) { return v & (n - 1); } // n a power of two

// Brings the window to origin (otx, oty) (map tiles) with the map and tileset as they are now: switches to the other
// copy when anything changes, and writes its cells that are new to it or whose row or tile changed.
SceGxmTexture *FlatAt(FlatWin &w, const TileLayer *layer, int32 otx, int32 oty)
{
    FlatCopy *c = &w.c[w.cur];
    bool tilesDirty = false;
    for (unsigned i = 0; i < TILE_COUNT / 32 && !tilesDirty; ++i) tilesDirty = c->tileDirty[i] != 0;
    if (!c->valid || c->otx != otx || c->oty != oty || c->rowLo < c->rowHi || tilesDirty) {
        w.cur = 1 - w.cur;
        c     = &w.c[w.cur];
        Gxm::WaitCompleted(c->lastUse);
        const int32 cw = w.tw / TILE_SIZE, ch = w.th / TILE_SIZE;
        uint8 *base    = (uint8 *)c->block.cpu;
        for (int32 cy = 0; cy < ch; ++cy) {
            const int32 ty      = WrapTo(oty + cy, w.rows);
            const bool rowDirty = ty >= c->rowLo && ty < c->rowHi;
            const bool rowOld   = c->valid && WrapTo(ty - c->oty, w.rows) < ch;
            const uint16 *row   = layer->layout + ty * w.cols;
            const int32 py      = (ty * TILE_SIZE) & (w.th - 1);
            for (int32 cx = 0; cx < cw; ++cx) {
                const int32 tx = WrapTo(otx + cx, w.cols);
                const uint16 e = row[tx];
                const bool old = rowOld && WrapTo(tx - c->otx, w.cols) < cw;
                if (old && !rowDirty && !((c->tileDirty[(e & 0x3FF) >> 5] >> (e & 31)) & 1))
                    continue;
                // the tile as the layer program reads it: e & 0xFFF (the flips are copies of their own; an empty
                // entry, 0xFFFF, is tile 0xFFF as the software draws it)
                const uint8 *src = &tilesetPixels[(e & 0xFFF) * TILE_DATASIZE];
                const int32 px   = (tx * TILE_SIZE) & (w.tw - 1);
                uint8 *out       = base + ((py >> 5) * (w.tw >> 5) + (px >> 5)) * 1024 + (py & 31) * 32 + (px & 31);
                if (e == 0xFFFF && w.blankEmpty)
                    for (int32 y = 0; y < TILE_SIZE; ++y) memset(out + y * 32, 0, TILE_SIZE);
                else
                    for (int32 y = 0; y < TILE_SIZE; ++y) memcpy(out + y * 32, src + y * TILE_SIZE, TILE_SIZE);
            }
        }
        c->valid = true, c->otx = otx, c->oty = oty;
        c->rowLo = 1 << 30, c->rowHi = 0;
        memset(c->tileDirty, 0, sizeof(c->tileDirty));
    }
    c->lastUse = Gxm::Submitted() + 1;
    return &c->tex;
}

// The tileset copy this frame reads, brought up to date.
SceGxmTexture *Tileset()
{
    if (GpuFrame::tileDirtyAny) {
        for (unsigned i = 0; i < TILE_COUNT / 32; ++i) sOpaqueDirty[i] |= GpuFrame::tileDirty[i];
        for (int32 c = 0; c < 2; ++c)
            for (unsigned i = 0; i < TILE_COUNT / 32; ++i) sTiles[c].dirty[i] |= GpuFrame::tileDirty[i];
        FlatTilesChanged(GpuFrame::tileDirty);
        memset(GpuFrame::tileDirty, 0, sizeof(GpuFrame::tileDirty));
        GpuFrame::tileDirtyAny = false;
    }
    bool dirty = false;
    for (unsigned i = 0; i < TILE_COUNT / 32 && !dirty; ++i) dirty = sTiles[sTilesCur].dirty[i] != 0;
    if (dirty) {
        sTilesCur        = 1 - sTilesCur;
        TilesetCopy &c   = sTiles[sTilesCur];
        Gxm::WaitCompleted(c.lastUse);
        for (unsigned i = 0; i < TILE_COUNT / 32; ++i) {
            uint32 bits = c.dirty[i];
            while (bits) {
                const unsigned b = __builtin_ctz(bits);
                bits &= bits - 1;
                CopyTile((uint8 *)c.block.cpu, i * 32 + b);
            }
            c.dirty[i] = 0;
        }
    }
    UpdateTileOpacity();
    sTiles[sTilesCur].lastUse = Gxm::Submitted() + 1;
    return &sTiles[sTilesCur].tex;
}

// The layer's tile map as a texture, copied again when the game changed it. NULL without memory.
LayoutTex *Layout(TileLayer *layer)
{
    const int32 index = (int32)(layer - tileLayers);
    if (index < 0 || index >= LAYER_COUNT || !layer->layout)
        return NULL;
    LayoutTex &l  = sLayouts[index];
    const int32 w = 1 << layer->widthShift, h = 1 << layer->heightShift;
    if (l.source != layer->layout || l.w != w || l.h != h || !l.block[0].cpu || !l.block[1].cpu) {
        Gxm::Finish();
        for (int32 c = 0; c < 2; ++c) Gxm::Free(l.block[c]);
        l        = LayoutTex{};
        l.stride = (w + 7) & ~7;
        for (int32 c = 0; c < 2; ++c) {
            l.block[c] = Gxm::Alloc(Gxm::POOL_LPDDR, (size_t)l.stride * h * 2, SCE_GXM_MEMORY_ATTRIB_READ, "mania_layout");
            if (!l.block[c].cpu)
                return NULL;
            InitIndexTexture(&l.tex[c], l.block[c].cpu, SCE_GXM_TEXTURE_FORMAT_U8U8_GR, w, h, l.stride * 2);
            l.dirtyLo[c] = 0, l.dirtyHi[c] = h;
        }
        l.source = layer->layout;
        l.w = w, l.h = h;
    }

    if (l.dirtyLo[l.cur] < l.dirtyHi[l.cur]) {
        // the copy in use is stale: bring the other one up to date (once the GPU is done with it) and switch
        l.cur = 1 - l.cur;
        Gxm::WaitCompleted(l.lastUse[l.cur]);
        const int32 lo = l.dirtyLo[l.cur] < 0 ? 0 : l.dirtyLo[l.cur], hi = l.dirtyHi[l.cur] > h ? h : l.dirtyHi[l.cur];
        uint16 *dst = (uint16 *)l.block[l.cur].cpu;
        for (int32 y = lo; y < hi; ++y) memcpy(dst + y * l.stride, layer->layout + y * w, w * 2);
        l.dirtyLo[l.cur] = h, l.dirtyHi[l.cur] = 0;
    }
    l.lastUse[l.cur] = Gxm::Submitted() + 1;
    return &l;
}

// The sheet as a texture (made after every scene load). NULL when it cannot be.
SheetTex *Sheet(int32 id)
{
    if (id < 0 || id >= SURFACE_COUNT)
        return NULL;
    GFXSurface *surface = &gfxSurface[id];
    SheetTex &s         = sSheets[id];
    if (s.block.cpu && s.pixels == surface->pixels && s.w == surface->width && s.h == surface->height)
        return &s;
    if (!surface->pixels || surface->width <= 0 || surface->height <= 0 || surface->width > 4096 || surface->height > 4096)
        return NULL;
    if (s.block.cpu) {
        Gxm::Finish();
        Gxm::Free(s.block);
    }
    const int32 stride = (surface->width + 7) & ~7;
    s.block            = Gxm::Alloc(Gxm::POOL_LPDDR, (size_t)stride * surface->height, SCE_GXM_MEMORY_ATTRIB_READ, "mania_sheet");
    if (!s.block.cpu)
        return NULL;
    uint8 *dst = (uint8 *)s.block.cpu;
    for (int32 y = 0; y < surface->height; ++y) memcpy(dst + y * stride, surface->pixels + y * surface->width, surface->width);
    InitIndexTexture(&s.tex, s.block.cpu, SCE_GXM_TEXTURE_FORMAT_U8_111R, surface->width, surface->height, stride);
    s.pixels = surface->pixels;
    s.w = surface->width, s.h = surface->height;
    s.solid  = !memchr(surface->pixels, 0, (size_t)surface->width * surface->height);
    ++sStats.spriteConversions;
    return &s;
}

void FreeModels3D();

void DropContent()
{
    Gxm::Finish();
    FreeModels3D();
    for (int32 i = 0; i < SURFACE_COUNT; ++i) {
        Gxm::Free(sSheets[i].block);
        sSheets[i] = SheetTex{};
    }
    for (int32 c = 0; c < 2; ++c) memset(sTiles[c].dirty, 0xFF, sizeof(sTiles[c].dirty));
    for (FlatWin &w : sFlat) FreeFlat(w);
    sWaveFailed = false;
    memset(sOpaqueDirty, 0xFF, sizeof(sOpaqueDirty));
    // a scene load fills the maps without noting it: copy them whole
    for (int32 i = 0; i < LAYER_COUNT; ++i) {
        layoutDirtyLo[i] = 0;
        layoutDirtyHi[i] = 1 << 16;
    }
}

// ---------------------------------------------------------------- batches

struct Batch {
    Gxm::Program *program;
    Gxm::Blend blend;
    SceGxmTexture *tex[4]; // pointers stay valid for the frame
    float uniA[4], uniB[4];
    int32 stencil; // 0: draws everywhere; 1: where the picture holds the mask colour (MASKED), and the pixels it
                   // draws no longer do (the stencil goes to 0); 2: where not (UNMASKED); 3: sets the stencil to 1
                   // (the compare quad); 4: MASKED in the mask colour itself (the stencil is kept)
};

Batch sBatch;
bool sBatchOpen;
Vertex *sVerts;      // this frame's vertex memory
uint16 *sIndices;    // and index memory
unsigned sVertCap, sIndexCap;
unsigned sVertUsed, sIndexUsed;
unsigned sBatchVert, sBatchIndex; // where the open batch starts
bool sOutOfMemory;

// Depth frames (Render): every command gets a depth by its place in the frame, later ones nearer; the opaque tiles of
// the tile layers are drawn first with depth writes (sSpanMode 1), then the frame in its order with the depth test and
// the layers' other tiles (2). Outside them (0) the layers draw all their non-empty tiles.
bool sRotoDiscard; // a rotozoom layer with transparent tiles in the first pass: the programs that discard
float sDepth = 0.5f; // the depth of the vertices being emitted (clip space)
int32 sSpanMode;

SceGxmTexture *sPalTex;  // the palette of the commands being emitted
SceGxmTexture *sLineTex; // their line banks
const uint16 (*sPalData)[256]; // what those two hold (the stream's own copies; colour boxes resolve the colour here)
const uint8 *sLineData;
SceGxmTexture *sTilesTex;

bool SameBatch(const Batch &b)
{
    return sBatchOpen && b.program == sBatch.program && b.blend == sBatch.blend && !memcmp(b.tex, sBatch.tex, sizeof(b.tex))
           && !memcmp(b.uniA, sBatch.uniA, sizeof(b.uniA)) && !memcmp(b.uniB, sBatch.uniB, sizeof(b.uniB)) && b.stencil == sBatch.stencil;
}

void DrawBatch(SceGxmContext *ctx, Gxm::Program *program, Gxm::Blend blend, unsigned count)
{
    const Params &p                 = ParamsOf(program);
    SceGxmFragmentProgram *fragment = Gxm::Fragment(*program, blend);
    if (!fragment)
        return;
    sceGxmSetVertexProgram(ctx, program->vertex);
    sceGxmSetFragmentProgram(ctx, fragment);
    void *buffer = NULL;
    sceGxmReserveVertexDefaultUniformBuffer(ctx, &buffer);
    const float screen[4] = { 2.0f / sGameW, -2.0f / sGameH, -1.0f, 1.0f };
    sceGxmSetUniformDataF(buffer, p.screen, 0, 4, screen);
    if (p.vert)
        sceGxmSetUniformDataF(buffer, p.vert, 0, 4, sBatch.uniA);
    if (p.a || p.b || p.mask) {
        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
        if (p.a)
            sceGxmSetUniformDataF(buffer, p.a, 0, 4, sBatch.uniA);
        if (p.b)
            sceGxmSetUniformDataF(buffer, p.b, 0, 4, sBatch.uniB);
        if (p.mask) {
            const uint16 m        = (uint16)maskColor;
            const float k         = 1.0f / 255.0f;
            const int32 r = m >> 11, g = (m >> 5) & 63, bl = m & 31; // widened as the palette is
            const float mask[4] = { ((r << 3) | (r >> 2)) * k, ((g << 2) | (g >> 4)) * k, ((bl << 3) | (bl >> 2)) * k, 1.0f };
            sceGxmSetUniformDataF(buffer, p.mask, 0, 4, mask);
        }
    }
    for (int32 t = 0; t < 4; ++t)
        if (sBatch.tex[t])
            sceGxmSetFragmentTexture(ctx, t, sBatch.tex[t]);
    sceGxmSetVertexStream(ctx, 0, sVerts + sBatchVert);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, sIndices + sBatchIndex, count);
}

void FlushBatch()
{
    if (!sBatchOpen)
        return;
    sBatchOpen = false;
    const unsigned count = sIndexUsed - sBatchIndex;
    if (!count)
        return;
    SceGxmContext *ctx = Gxm::Context();
    switch (sBatch.stencil) {
        case 1:
            // A masked draw covers mask-coloured pixels: later masked draws must not draw over it (UIDiorama draws its
            // picture front to back, the sky last, each only where the mask colour is still on the screen)
            sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_EQUAL, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_ZERO, SCE_GXM_STENCIL_OP_ZERO,
                                      0xFF, 0xFF);
            break;
        case 2:
        case 4:
            sceGxmSetFrontStencilFunc(ctx, sBatch.stencil == 4 ? SCE_GXM_STENCIL_FUNC_EQUAL : SCE_GXM_STENCIL_FUNC_NOT_EQUAL, SCE_GXM_STENCIL_OP_KEEP,
                                      SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
            break;
        case 3:
            sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE, SCE_GXM_STENCIL_OP_REPLACE,
                                      0xFF, 0xFF);
            break;
        default:
            sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF,
                                      0xFF);
            break;
    }
    sceGxmSetFrontStencilRef(ctx, 1);
    DrawBatch(ctx, sBatch.program, sBatch.blend, count);
    ++sStats.batches;
}

// Room for `nv` vertices and `ni` indices in a batch of state `b`; the indices written are relative to the returned
// base. NULL when this frame's memory is used up.
Vertex *Reserve(const Batch &b, unsigned nv, unsigned ni, uint16 **indices, unsigned *base)
{
    if (!SameBatch(b) || sVertUsed - sBatchVert + nv > 65000) {
        FlushBatch();
        sBatch      = b;
        sBatchOpen  = true;
        sBatchVert  = sVertUsed;
        sBatchIndex = sIndexUsed;
    }
    if (sVertUsed + nv > sVertCap || sIndexUsed + ni > sIndexCap) {
        sOutOfMemory = true;
        return NULL;
    }
    Vertex *v = sVerts + sVertUsed;
    for (unsigned i = 0; i < nv; ++i) v[i].z = sDepth;
    *base     = sVertUsed - sBatchVert;
    *indices  = sIndices + sIndexUsed;
    sVertUsed += nv;
    sIndexUsed += ni;
    return v;
}

// ---------------------------------------------------------------- inks

// The masked ink of the command being emitted (Batch::stencil), set by Ink.
int32 sInkMask;
// A tint reads the picture it draws on, at the pixel's own place: at its middle (the vertex's position, with no half pixel
// back as in the other programs), not at its corner. At the corner a rounding of the interpolated position read the pixel
// to the left or above, and on the edges of the GPU's 32-pixel tiles that one was tinted already (the tile before was in
// memory): thin lines in the original colours in FXRuby's inversion.
bool sInkTint; // the command is an INK_TINT draw (ColorBatch makes a tint batch)

// The blend and alpha (0-255) of an ink, as the software functions resolve them. False: nothing is drawn (skip);
// *refuse: an ink the GPU path does not do.
bool Ink(int32 ink, int32 alpha, Gxm::Blend *blend, uint8 *a, bool *refuse)
{
    *refuse  = false;
    sInkMask = 0;
    sInkTint = false;
    switch (ink) {
        case INK_TINT:
            if (!sTintReady) {
                *refuse = true;
                return false;
            }
            if (!tintLookupTable || !sTintTable)
                return false;
            sInkTint = true;
            *blend   = Gxm::BLEND_OPAQUE, *a = 255;
            return true;
        case INK_MASKED:
        case INK_UNMASKED:
            if (!sMaskReady) {
                *refuse = true;
                return false;
            }
            sInkMask = ink == INK_MASKED ? 1 : 2;
            if (VitaDev::stencilView)
                return false; // debug: the red stencil stays visible
            *blend   = Gxm::BLEND_OPAQUE, *a = 255;
            return true;
        case INK_NONE: *blend = Gxm::BLEND_OPAQUE, *a = 255; return true;
        case INK_BLEND: *blend = Gxm::BLEND_ALPHA, *a = 128; return true;
        case INK_ALPHA:
            if (alpha > 0xFF) {
                *blend = Gxm::BLEND_OPAQUE, *a = 255;
                return true;
            }
            if (alpha <= 0)
                return false;
            *blend = Gxm::BLEND_ALPHA, *a = (uint8)alpha;
            return true;
        case INK_ADD:
        case INK_SUB:
            if (alpha <= 0)
                return false;
            *blend = ink == INK_ADD ? Gxm::BLEND_ADD : Gxm::BLEND_SUB;
            *a     = (uint8)(alpha > 0xFF ? 0xFF : alpha);
            return true;
        default: *refuse = true; return false;
    }
}

inline uint8 Expand5(int32 v) { return (uint8)((v << 3) | (v >> 2)); }
inline uint8 Expand6(int32 v) { return (uint8)((v << 2) | (v >> 4)); }

// An 8-bit colour as the software renderer stores it (RGB565), widened again.
void Quantize(uint32 rgb, uint8 out[3])
{
    out[0] = Expand5(((rgb >> 16) & 0xFF) >> 3);
    out[1] = Expand6(((rgb >> 8) & 0xFF) >> 2);
    out[2] = Expand5((rgb & 0xFF) >> 3);
}

// ---------------------------------------------------------------- primitives

// An axis-aligned box of screen pixels [x0, x1) x [y0, y1), clipped to `clip`, whose pixel (x, y) reads source
// coordinate a0 + (x - ax) * dx + (y - ay) * dy, where (ax, ay) is the box's unclipped corner.
void SubColours(const Batch &b, Vertex *v, int32 n);

void Box(const Batch &b, float x0, float y0, float x1, float y1, const int16 *clip, float ax, float ay, const float a0[2], const float dx[2],
         const float dy[2], const float bounds[4], const uint8 color[4])
{
    if (x0 < clip[0])
        x0 = clip[0];
    if (y0 < clip[1])
        y0 = clip[1];
    if (x1 > clip[2])
        x1 = clip[2];
    if (y1 > clip[3])
        y1 = clip[3];
    if (x1 <= x0 || y1 <= y0)
        return;
    uint16 *idx;
    unsigned base;
    Vertex *v = Reserve(b, 4, 6, &idx, &base);
    if (!v)
        return;
    const float xs[4] = { x0, x1, x0, x1 }, ys[4] = { y0, y0, y1, y1 };
    // the source value at the (first) picture pixel's centre is the value of its integer position: the corner reads half
    // a picture pixel back. The tile programs round to the nearest texel instead of flooring: theirs reads half a game
    // pixel back, which puts every picture pixel of a game pixel within a quarter of the texel's centre.
    const float half = b.program == &sTile || b.program == &sTileOpaqueProg || b.program == &sTileV || b.program == &sTileOpaqueV ? 0.5f : sHalf;
    for (int32 i = 0; i < 4; ++i) {
        const float px = xs[i] - half - ax, py = ys[i] - half - ay;
        v[i].x = xs[i];
        v[i].y = ys[i];
        v[i].u = a0[0] + px * dx[0] + py * dy[0];
        v[i].v = a0[1] + px * dx[1] + py * dy[1];
        memcpy(v[i].bounds, bounds, sizeof(v[i].bounds));
        memcpy(v[i].color, color, 4);
    }
    SubColours(b, v, 4);
    const uint16 q[6] = { 0, 1, 2, 2, 1, 3 };
    for (int32 i = 0; i < 6; ++i) idx[i] = (uint16)(base + q[i]);
}

// INK_SUB: the engine subtracts the colour's complement times alpha (subtractLookupTable: 0x1F - x), not the colour
// (Green Hill's water pool is drawn with it): the vertices of a subtracting batch carry the complement of a flat
// colour, and black for a sheet or layer (whose shader then returns the complement of the palette colour).
void SubColours(const Batch &b, Vertex *v, int32 n)
{
    if (b.blend != Gxm::BLEND_SUB)
        return;
    const bool flat = b.program == &sColor;
    for (int32 i = 0; i < n; ++i)
        for (int32 k = 0; k < 3; ++k) v[i].color[k] = flat ? (uint8)(255 - v[i].color[k]) : 0;
}

const float kNoBounds[4] = { -1e9f, -1e9f, 1e9f, 1e9f };
const float kZero2[2]    = { 0, 0 };

// A convex polygon of `n` points (screen pixels, a colour each), clipped to `clip` and drawn as a fan.
void Polygon(const Batch &b, const float (*pts)[2], const uint8 (*colors)[4], int32 n, const int16 *clip)
{
    struct P {
        float x, y, c[4];
    };
    if (n < 3 || n > 64)
        return;
    // inside the clip (or the clip is the whole picture, which the GPU clips to): no clipping on the CPU
    bool inside = clip[0] <= 0 && clip[1] <= 0 && clip[2] >= sGameW && clip[3] >= sGameH;
    if (!inside) {
        inside = true;
        for (int32 i = 0; i < n && inside; ++i)
            inside = pts[i][0] >= clip[0] && pts[i][0] <= clip[2] && pts[i][1] >= clip[1] && pts[i][1] <= clip[3];
    }
    if (inside) {
        uint16 *idx;
        unsigned base;
        Vertex *v = Reserve(b, n, (n - 2) * 3, &idx, &base);
        if (!v)
            return;
        const float uv = b.program == &sPictureTint ? 1.0f : 0.0f; // a tint reads the picture at the pixel (see sInkTint)
        for (int32 i = 0; i < n; ++i) {
            v[i].x = pts[i][0], v[i].y = pts[i][1];
            v[i].u = v[i].x * uv, v[i].v = v[i].y * uv;
            memcpy(v[i].bounds, kNoBounds, sizeof(kNoBounds));
            memcpy(v[i].color, colors[i], 4);
        }
        SubColours(b, v, n);
        for (int32 i = 0; i < n - 2; ++i) {
            idx[i * 3 + 0] = (uint16)base;
            idx[i * 3 + 1] = (uint16)(base + i + 1);
            idx[i * 3 + 2] = (uint16)(base + i + 2);
        }
        return;
    }
    P bufA[80], bufB[80];
    int32 count = n;
    for (int32 i = 0; i < n; ++i) {
        bufA[i].x = pts[i][0], bufA[i].y = pts[i][1];
        for (int32 k = 0; k < 4; ++k) bufA[i].c[k] = colors[i][k];
    }
    P *in = bufA, *out = bufB;
    for (int32 edge = 0; edge < 4 && count >= 3; ++edge) {
        int32 outCount = 0;
        for (int32 i = 0; i < count; ++i) {
            const P &a = in[i], &c = in[(i + 1) % count];
            float da, dc;
            switch (edge) {
                default:
                case 0: da = a.x - clip[0], dc = c.x - clip[0]; break;
                case 1: da = clip[2] - a.x, dc = clip[2] - c.x; break;
                case 2: da = a.y - clip[1], dc = c.y - clip[1]; break;
                case 3: da = clip[3] - a.y, dc = clip[3] - c.y; break;
            }
            if (da >= 0)
                out[outCount++] = a;
            if ((da >= 0) != (dc >= 0) && outCount < 78) {
                const float t = da / (da - dc);
                P &m          = out[outCount++];
                m.x           = a.x + (c.x - a.x) * t;
                m.y           = a.y + (c.y - a.y) * t;
                for (int32 k = 0; k < 4; ++k) m.c[k] = a.c[k] + (c.c[k] - a.c[k]) * t;
            }
        }
        P *t = in;
        in = out, out = t;
        count = outCount;
    }
    if (count < 3)
        return;
    uint16 *idx;
    unsigned base;
    Vertex *v = Reserve(b, count, (count - 2) * 3, &idx, &base);
    if (!v)
        return;
    const float uv = b.program == &sPictureTint ? 1.0f : 0.0f;
    for (int32 i = 0; i < count; ++i) {
        v[i].x = in[i].x, v[i].y = in[i].y;
        v[i].u = v[i].x * uv, v[i].v = v[i].y * uv;
        memcpy(v[i].bounds, kNoBounds, sizeof(kNoBounds));
        for (int32 k = 0; k < 4; ++k) v[i].color[k] = (uint8)(in[i].c[k] + 0.5f);
    }
    SubColours(b, v, count);
    for (int32 i = 0; i < count - 2; ++i) {
        idx[i * 3 + 0] = (uint16)base;
        idx[i * 3 + 1] = (uint16)(base + i + 1);
        idx[i * 3 + 2] = (uint16)(base + i + 2);
    }
}

// The picture as a point-sampled texture (the presentation sets sPictureTex to bilinear for the scaling, and a bilinear
// read missed mask pixels in lines at the 128-pixel macrotile edges). Valid for the frame.
SceGxmTexture *PointPicture()
{
    static SceGxmTexture tex;
    tex = sPictureTex;
    sceGxmTextureSetMinFilter(&tex, SCE_GXM_TEXTURE_FILTER_POINT);
    sceGxmTextureSetMagFilter(&tex, SCE_GXM_TEXTURE_FILTER_POINT);
    return &tex;
}

Batch ColorBatch(Gxm::Blend blend)
{
    Batch b;
    memset(&b, 0, sizeof(b));
    b.program = &sColor;
    b.blend   = blend;
    b.stencil = sInkMask;
    if (sInkTint) {
        b.program = &sPictureTint;
        b.blend   = Gxm::BLEND_OPAQUE;
        b.tex[0]  = PointPicture();
        b.tex[1]  = sTintTable;
        b.uniA[0] = 1.0f / sPictureW;
        b.uniA[1] = 1.0f / sPictureH;
        b.uniA[2] = (float)sScale; // (the source is the game pixel position: the program scales it to the picture's)
    }
    return b;
}

void ColorRect(Gxm::Blend blend, float x0, float y0, float x1, float y1, const int16 *clip, const uint8 color[4])
{
    Batch b = ColorBatch(blend);
    if (b.stencil == 1) {
        // a masked rect in the mask colour leaves the pixels mask-coloured (the stencil stays 1)
        const uint16 m = (uint16)maskColor;
        const int32 r = m >> 11, g = (m >> 5) & 63, bl = m & 31;
        if (color[0] == ((r << 3) | (r >> 2)) && color[1] == ((g << 2) | (g >> 4)) && color[2] == ((bl << 3) | (bl >> 2)))
            b.stencil = 4;
    }
    if (b.program == &sPictureTint) {
        const float one[2] = { 1, 0 }, down[2] = { 0, 1 }; // the source is the picture's own pixel (see sInkTint)
        Box(b, x0, y0, x1, y1, clip, -sHalf, -sHalf, kZero2, one, down, kNoBounds, color);
        return;
    }
    Box(b, x0, y0, x1, y1, clip, x0, y0, kZero2, kZero2, kZero2, kNoBounds, color);
}

Batch SheetBatch(SheetTex *s, Gxm::Blend blend, float wrapW, float wrapH)
{
    Batch b;
    memset(&b, 0, sizeof(b));
    b.program = &sSheet;
    b.blend   = blend;
    b.tex[0]  = &s->tex;
    b.tex[1]  = sPalTex;
    b.tex[2]  = sLineTex;
    b.uniA[0] = wrapW, b.uniA[1] = wrapH;
    b.uniA[2] = 1.0f / s->w, b.uniA[3] = 1.0f / s->h;
    b.stencil = sInkMask;
    return b;
}

// ---------------------------------------------------------------- commands

struct Ctx {
    const Cmd *c;
    const uint8 *arena;
};

// Sheet 0 is the tileset as one 16-pixel-wide column (tile t at rows 16t to 16t + 15, the flipped copies after the
// plain ones), too tall for a texture (Sheet refuses it): DrawTile draws a tile from it (the collapsing floors' and
// breakable walls' falling pieces). The tileset texture (64 tiles a row) stands in, one tile a draw: *off is what to add
// to the column's source positions. NULL when the draw is not inside one tile.
SheetTex sTileSheet;
SheetTex *TileSheet(int32 sprX, int32 sprY, int32 w, int32 h, float off[2])
{
    const int32 tile = sprY >> 4;
    if (!sTilesTex || sprY < 0 || tile >= 4096 || ((sprY + h - 1) >> 4) != tile || sprX < 0 || sprX + w > TILE_SIZE)
        return NULL;
    sTileSheet.tex = *sTilesTex;
    sTileSheet.w = sTileSheet.h = 1024;
    off[0] = (float)((tile & 63) * TILE_SIZE);
    off[1] = (float)((tile >> 6) * TILE_SIZE - tile * TILE_SIZE);
    return &sTileSheet;
}

void EmitSprite(const Cmd &c)
{
    const int32 *p = c.p;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[7], p[8], &blend, &a, &refuse))
        return;
    const int32 x = p[0], y = p[1], w = p[2], h = p[3], sx = p[4], sy = p[5], dir = p[6];
    float off[2]  = { 0, 0 };
    SheetTex *s   = p[9] == 0 ? TileSheet(sx, sy, w, h, off) : Sheet(p[9]);
    if (!s)
        return;
    // Box puts the first picture pixel's centre on the texel's edge (u = sx exactly), and the GPU's interpolation can
    // land a hair under it: the shader's 1/128 margin was not always enough, so the first column or row read the texel
    // before the source rectangle and was discarded (issue #27: a line of the background or of the main menu's lime
    // mask down the left of its pictures, which start at x = 0). Moving the start half a picture pixel on puts every
    // centre in the middle of its share of the texel; a flipped axis reads its texel from the far side.
    const float inX = (dir & FLIP_X) ? 1.0f - sHalf : sHalf, inY = (dir & FLIP_Y) ? 1.0f - sHalf : sHalf;
    const float a0[2]     = { (float)((dir & FLIP_X) ? sx + w - 1 : sx) + off[0] + inX, (float)((dir & FLIP_Y) ? sy + h - 1 : sy) + off[1] + inY };
    const float dx[2]     = { (dir & FLIP_X) ? -1.0f : 1.0f, 0 };
    const float dy[2]     = { 0, (dir & FLIP_Y) ? -1.0f : 1.0f };
    const float bounds[4] = { sx + off[0], sy + off[1], sx + w + off[0], sy + h + off[1] };
    const uint8 color[4]  = { 255, 255, 255, a };
    Box(SheetBatch(s, blend, 65536.0f, 65536.0f), (float)x, (float)y, (float)(x + w), (float)(y + h), c.clip, (float)x, (float)y, a0, dx, dy, bounds,
        color);
}

// DrawSpriteRotozoom's own arithmetic: the screen box it fills and the source position of its first pixel and steps.
bool EmitRoto(const Cmd &c)
{
    const int32 *p = c.p;
    const int32 x = p[0], y = p[1], pivotX = p[2], pivotY = p[3], width = p[4], height = p[5], sprX = p[6], sprY = p[7];
    const int32 scaleX = p[8], scaleY = p[9], direction = p[10];
    const int16 rotation = (int16)p[11];
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[12], p[13], &blend, &a, &refuse))
        return !refuse;
    if (direction != FLIP_NONE && direction != FLIP_X)
        return false; // the software draws nothing sensible for these either
    if (!scaleX || !scaleY)
        return true;
    float off[2] = { 0, 0 };
    SheetTex *s  = p[14] == 0 ? TileSheet(sprX, sprY, width, height, off) : Sheet(p[14]);
    if (!s)
        return true;

    int32 angle = 0x200 - (rotation & 0x1FF);
    if (!(rotation & 0x1FF))
        angle = rotation & 0x1FF;
    const int32 sine = sin512LookupTable[angle], cosine = cos512LookupTable[angle];
    const int32 fullScaleXS = scaleX * sine >> 9, fullScaleXC = scaleX * cosine >> 9;
    const int32 fullScaleYS = scaleY * sine >> 9, fullScaleYC = scaleY * cosine >> 9;
    int32 posX[4], posY[4];
    const int32 sprXPos = TO_FIXED(sprX - pivotX), sprYPos = TO_FIXED(sprY - pivotY);
    int32 xMax, scaledX1, scaledX2, scaledY1, scaledY2;
    if (direction == FLIP_NONE) {
        scaledX1 = fullScaleXS * (pivotX - 2);
        scaledX2 = fullScaleXC * (pivotX - 2);
        scaledY1 = fullScaleYS * (pivotY - 2);
        scaledY2 = fullScaleYC * (pivotY - 2);
        xMax     = pivotX + 2 + width;
    }
    else {
        scaledX1 = fullScaleXS * (2 - pivotX);
        scaledX2 = fullScaleXC * (2 - pivotX);
        scaledY1 = fullScaleYS * (pivotY - 2);
        scaledY2 = fullScaleYC * (pivotY - 2);
        xMax     = -2 - pivotX - width;
    }
    posX[0] = x + ((scaledX2 + scaledY1) >> 9);
    posY[0] = y + ((fullScaleYC * (pivotY - 2) - scaledX1) >> 9);
    const int32 scaledXMaxS = fullScaleXS * xMax, scaledXMaxC = fullScaleXC * xMax;
    const int32 scaledYMaxC = fullScaleYC * (pivotY + 2 + height), scaledYMaxS = fullScaleYS * (pivotY + 2 + height);
    posX[1] = x + ((scaledXMaxC + scaledY1) >> 9);
    posY[1] = y + ((scaledY2 - scaledXMaxS) >> 9);
    posX[2] = x + ((scaledYMaxS + scaledX2) >> 9);
    posY[2] = y + ((scaledYMaxC - scaledX1) >> 9);
    posX[3] = x + ((scaledXMaxC + scaledYMaxS) >> 9);
    posY[3] = y + ((scaledYMaxC - scaledXMaxS) >> 9);

    int32 left = screens[0].pitch, right = 0, top = screens[0].size.y, bottom = 0;
    for (int32 i = 0; i < 4; ++i) {
        left   = posX[i] < left ? posX[i] : left;
        right  = posX[i] > right ? posX[i] : right;
        top    = posY[i] < top ? posY[i] : top;
        bottom = posY[i] > bottom ? posY[i] : bottom;
    }
    left   = left < c.clip[0] ? c.clip[0] : left;
    right  = right > c.clip[2] ? c.clip[2] : right;
    top    = top < c.clip[1] ? c.clip[1] : top;
    bottom = bottom > c.clip[3] ? c.clip[3] : bottom;
    if (right - left < 1 || bottom - top < 1)
        return true;

    const int32 fullScaleX = (int32)((512.0 / (float)scaleX) * 512.0);
    const int32 fullScaleY = (int32)((512.0 / (float)scaleY) * 512.0);
    int32 deltaXLen = fullScaleX * sine >> 2, deltaX = fullScaleX * cosine >> 2;
    const int32 deltaYLen = fullScaleY * cosine >> 2, deltaY = fullScaleY * sine >> 2;
    const int32 xLen = left - x, yLen = top - y;
    int32 drawX, drawY;
    if (direction == FLIP_X) {
        drawX     = sprXPos + deltaXLen * yLen - deltaX * xLen - (fullScaleX >> 1);
        drawY     = sprYPos + deltaYLen * yLen + deltaY * xLen;
        deltaX    = -deltaX;
        deltaXLen = -deltaXLen;
    }
    else {
        drawX = sprXPos + deltaX * xLen - deltaXLen * yLen;
        drawY = sprYPos + deltaYLen * yLen + deltaY * xLen;
    }
    const float k         = 1.0f / 65536.0f;
    const float a0[2]     = { drawX * k + off[0], drawY * k + off[1] };
    const float dx[2]     = { deltaX * k, deltaY * k };
    const float dy[2]     = { -deltaXLen * k, deltaYLen * k };
    const float bounds[4] = { sprX + off[0], sprY + off[1], sprX + width + off[0], sprY + height + off[1] };
    const uint8 color[4]  = { 255, 255, 255, a };
    const int16 clip[4]   = { (int16)left, (int16)top, (int16)right, (int16)bottom };
    Box(SheetBatch(s, blend, 65536.0f, 65536.0f), (float)left, (float)top, (float)right, (float)bottom, clip, (float)left, (float)top, a0, dx, dy,
        bounds, color);
    return true;
}

void EmitDeformed(const Cmd &c, const uint8 *arena)
{
    const int32 *p = c.p;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[1], p[2], &blend, &a, &refuse))
        return;
    SheetTex *s = Sheet(p[0]);
    if (!s)
        return;
    const ScanlineInfo *lines = (const ScanlineInfo *)(arena + c.arena);
    const uint8 color[4]      = { 255, 255, 255, a };
    const Batch b             = SheetBatch(s, blend, (float)s->w, (float)s->h);
    const float k             = 1.0f / 65536.0f;
    const float width         = (float)screens[0].pitch;
    if (sDeformReady && !((VitaDev::skipCmdTypes >> 30) & 1) /* (debug: skipcmds bit 30, a box a line) */ && c.clip[1] >= 0 && c.clip[3] <= kLinesW && c.clip[1] < c.clip[3]) {
        float *scan        = (float *)Gxm::FrameAlloc(kLinesW * 4 * sizeof(float), 128);
        SceGxmTexture *tex = (SceGxmTexture *)Gxm::FrameAlloc(sizeof(SceGxmTexture));
        if (!scan || !tex) {
            sOutOfMemory = true;
            return;
        }
        for (int32 y = c.clip[1]; y < c.clip[3]; ++y) {
            const ScanlineInfo &l = lines[y - c.clip[1]];
            scan[y]               = l.position.x * k;
            scan[kLinesW + y]     = l.position.y * k;
            scan[kLinesW * 2 + y] = l.deform.x * k;
            scan[kLinesW * 3 + y] = l.deform.y * k;
        }
        InitIndexTexture(tex, scan, SCE_GXM_TEXTURE_FORMAT_F32_R, kLinesW, 4, kLinesW * sizeof(float));
        Batch d             = b;
        d.program           = s->solid && sDeformSolidReady ? &sDeformSolidProg : &sDeformProg;
        if (VitaDev::cmdStats)
            DEV_LOG("cmdstats: deformed sheet %d (%dx%d) solid %d", (int)p[0], (int)s->w, (int)s->h, (int)s->solid);
        d.tex[3]            = tex;
        const float one[2]  = { 1, 0 }, down[2] = { 0, 1 };
        const int16 clip[4] = { 0, c.clip[1], (int16)width, c.clip[3] };
        Box(d, 0, (float)c.clip[1], width, (float)c.clip[3], clip, 0, 0, kZero2, one, down, kNoBounds, color);
        return;
    }
    for (int32 y = c.clip[1]; y < c.clip[3]; ++y) {
        const ScanlineInfo &l = lines[y - c.clip[1]];
        const float a0[2]     = { l.position.x * k, l.position.y * k };
        const float dx[2]     = { l.deform.x * k, l.deform.y * k };
        const int16 clip[4]   = { 0, (int16)y, (int16)width, (int16)(y + 1) };
        Box(b, 0, (float)y, width, (float)(y + 1), clip, 0, (float)y, a0, dx, kZero2, kNoBounds, color);
    }
}

Batch LayerBatch(LayoutTex *l, SceGxmTexture *lines, float wrapW, float wrapH, bool emptyDiscard)
{
    Batch b;
    memset(&b, 0, sizeof(b));
    b.program = sSpanMode == 1 && !sRotoDiscard ? &sLayerOpaque : &sLayer;
    b.blend   = Gxm::BLEND_OPAQUE;
    b.tex[0]  = &l->tex[l->cur];
    b.tex[1]  = sPalTex;
    b.tex[2]  = lines;
    b.tex[3]  = sTilesTex;
    b.uniA[0] = wrapW, b.uniA[1] = wrapH, b.uniA[2] = emptyDiscard ? 1.0f : 0.0f;
    b.uniB[0] = 1.0f / l->w, b.uniB[1] = 1.0f / l->h;
    return b;
}

const uint8 kOpaque[4] = { 255, 255, 255, 255 };

// A layer's screen box [x0, x1) x [y0, y1) whose pixel (x, y) reads the layer at (sx + x - x0, sy + y - y0), wrapped
// by wrapW and wrapH (multiples of the tile size): drawn only over the tiles that are not empty (0xFFFF), as a box per
// run of non-empty tiles in each tile row it crosses. Every pixel of a layer box runs the layer program (four texture
// reads) and the empty ones were discarded at the end: the tile layers were 20 of the 22 ms of GPU time of Green Hill
// in PIXEL PERFECT. All boxes keep the same anchor, so the source coordinates are the screen-wide box's.
void LayerSpans(const Batch &b, const TileLayer *layer, int32 wrapW, int32 wrapH, int32 x0, int32 y0, int32 x1, int32 y1, int32 sx, int32 sy)
{
    const float one[2] = { 1, 0 }, down[2] = { 0, 1 };
    // The layer program floors the source, whose value at a pixel's centre is a whole number: half a pixel more puts it in
    // the middle of the texel. A box one line high (a layer waved line by line) is too thin for the GPU to interpolate
    // it better than the program's 1/128, and such lines read one texel to the left.
    const float a0[2]  = { (float)sx + sHalf, (float)sy + sHalf };
    if (!VitaDev::layerSpans) { // (never in a depth frame)
        const int16 clip[4] = { (int16)x0, (int16)y0, (int16)x1, (int16)y1 };
        Box(b, (float)x0, (float)y0, (float)x1, (float)y1, clip, (float)x0, (float)y0, a0, one, down, kNoBounds, kOpaque);
        return;
    }
    // Tile quads: the same tiles, a quad each, reading the tileset directly (kTileF). Only for tile rows at least
    // tileQuadMin lines high: a layer scrolled line by line would make a quad per tile and line.
    Batch tb;
    const bool quads = sTileReady && VitaDev::tileQuadMin > 0;
    if (quads) {
        memset(&tb, 0, sizeof(tb));
        tb.program = sSpanMode == 1 ? &sTileOpaqueProg : &sTile;
        if (VitaDev::flatVert && sTileVReady)
            tb.program = sSpanMode == 1 ? &sTileOpaqueV : &sTileV;
        tb.blend   = b.blend;
        tb.tex[0]  = sTilesTex;
        tb.tex[1]  = b.tex[1];
        tb.tex[2]  = b.tex[2];
    }
    Batch cb;
    const bool solid = quads && VitaDev::solidTiles && sPalData && sLineData && b.blend == Gxm::BLEND_OPAQUE;
    if (solid) {
        memset(&cb, 0, sizeof(cb));
        cb.program = &sColor;
        cb.blend   = b.blend;
    }
    const int32 cols = 1 << layer->widthShift;
    for (int32 y = y0; y < y1;) {
        int32 srcY = (sy + y - y0) % wrapH;
        if (srcY < 0)
            srcY += wrapH;
        int32 rowEnd = y + TILE_SIZE - (srcY & (TILE_SIZE - 1));
        if (rowEnd > y1)
            rowEnd = y1;
        const int32 tileRow = srcY / TILE_SIZE;
        const uint16 *row   = tileRow < (1 << layer->heightShift) ? layer->layout + tileRow * cols : NULL;
        int32 srcX          = (sx) % wrapW;
        if (srcX < 0)
            srcX += wrapW;
        const bool rowQuads = quads && rowEnd - y >= VitaDev::tileQuadMin;
        // single-colour tiles: colour boxes, a run of the same colour one box, when the row's lines share a bank
        int32 bank = -1;
        if (rowQuads && solid) {
            bank = sLineData[y] & 7;
            for (int32 l = y + 1; l < rowEnd && bank >= 0; ++l)
                if ((sLineData[l] & 7) != bank)
                    bank = -1;
        }
        int32 solidStart = -1, solidEnd = -1;
        uint8 solidIndex = 0;
        auto flushSolid  = [&]() {
            if (solidStart < 0)
                return;
            const uint16 c       = sPalData[bank][solidIndex];
            const uint8 rgb[4]   = { Expand5(c >> 11), Expand6((c >> 5) & 63), Expand5(c & 31), 255 };
            const int16 clip[4]  = { (int16)solidStart, (int16)y, (int16)solidEnd, (int16)rowEnd };
            Box(cb, (float)solidStart, (float)y, (float)solidEnd, (float)rowEnd, clip, (float)solidStart, (float)y, kZero2, kZero2, kZero2, kNoBounds,
                rgb);
            solidStart = -1;
        };
        int32 spanStart = -1;
        for (int32 x = x0; x < x1;) {
            int32 colEnd = x + TILE_SIZE - (srcX & (TILE_SIZE - 1));
            if (colEnd > x1)
                colEnd = x1;
            const int32 tileCol = srcX / TILE_SIZE;
            const uint16 e      = row && tileCol < cols ? row[tileCol] : 0xFFFF;
            const bool empty    = e == 0xFFFF || (sSpanMode && (sTileOpaque[e & 0x3FF] != 0) != (sSpanMode == 1));
            if (rowQuads) {
                const uint8 si = bank >= 0 && !empty ? sTileSolid[e & 0x3FF] : 0;
                if (si && solidStart >= 0 && si == solidIndex && solidEnd == x)
                    solidEnd = colEnd;
                else {
                    flushSolid();
                    if (si)
                        solidStart = x, solidEnd = colEnd, solidIndex = si;
                }
                if (!empty && !si) {
                    // the tile pixel of the quad's first pixel (Box gives a pixel centre its integer position; the program adds the
                    // half texel): its place in the tileset (the flips are copies of their own)
                    const unsigned t      = e & 0xFFF;
                    const float at[2]     = { (float)((t & 63) * TILE_SIZE + (srcX & (TILE_SIZE - 1))),
                                              (float)((t >> 6) * TILE_SIZE + (srcY & (TILE_SIZE - 1))) };
                    const int16 clip[4]   = { (int16)x, (int16)y, (int16)colEnd, (int16)rowEnd };
                    Box(tb, (float)x, (float)y, (float)colEnd, (float)rowEnd, clip, (float)x, (float)y, at, one, down, kNoBounds, kOpaque);
                }
                srcX += colEnd - x;
                if (srcX >= wrapW)
                    srcX -= wrapW;
                x = colEnd;
                continue;
            }
            if (!empty && spanStart < 0)
                spanStart = x;
            else if (empty && spanStart >= 0) {
                const int16 clip[4] = { (int16)spanStart, (int16)y, (int16)x, (int16)rowEnd };
                Box(b, (float)spanStart, (float)y, (float)x, (float)rowEnd, clip, (float)x0, (float)y0, a0, one, down, kNoBounds, kOpaque);
                spanStart = -1;
            }
            srcX += colEnd - x;
            if (srcX >= wrapW)
                srcX -= wrapW;
            x = colEnd;
        }
        flushSolid();
        if (spanStart >= 0) {
            const int16 clip[4] = { (int16)spanStart, (int16)y, (int16)x1, (int16)rowEnd };
            Box(b, (float)spanStart, (float)y, (float)x1, (float)rowEnd, clip, (float)x0, (float)y0, a0, one, down, kNoBounds, kOpaque);
        }
        y = rowEnd;
    }
}

// A run of rotozoom lines that continue one another: pixel (x, y) reads a0 + (x - clip left) * dx + (y - first) * dy.
struct RotoRun {
    int32 y, end;
    float a0[2], dx[2], dy[2];
    float uv[4][2]; // a larger picture (sScale > 1): the source at the box's corners (RotoCorners)
    int32 box[4]; // the map pixels it samples, unwrapped: x0, y0, x1, y1 (inclusive)
    bool flat;
};
const unsigned kMaxRotoRuns = kPictureMaxH;
RotoRun sRotoRuns[kMaxRotoRuns];

// d's distance from 0 on a ring of n (a power of two), in -n/2 .. n/2.
inline int32 RingDelta(int32 d, int32 n) { return ((d + n / 2) & (n - 1)) - n / 2; }

// The runs' boxes; which of them read the flat window and where it sits. The window takes the runs from the narrowest
// (near lines) up while their union stays a margin smaller than it, so it moves seldom; it moves (centred on that
// union) when one of them leaves it. The others (far lines, many map pixels a screen pixel) keep the layer program.
// A larger picture: the runs' sources at their corners, so a picture row between two game lines reads between them
// (the pinball's table in perspective: one run a line, each line its own position and step). A line's values hold at
// its first picture row's centre (half a picture pixel below its top) and go linearly to the next line's when that one
// continues it (no jump of the map's wrap or a far change of step); else they stay.
void RotoCorners(const Cmd &c, const ScanlineInfo *scan, unsigned n)
{
    const float k = 1.0f / 65536.0f;
    const int32 first = c.clip[1], last = c.clip[3] - 1;
    const float span = (float)(c.clip[2] - c.clip[0]);
    auto line = [&](int32 i, float out[4]) {
        const ScanlineInfo &a = scan[i - first];
        out[0] = a.position.x * k, out[1] = a.position.y * k, out[2] = a.deform.x * k, out[3] = a.deform.y * k;
    };
    // whether line i + 1 continues line i: its start and end within 32 map pixels of line i's
    auto continues = [&](int32 i) {
        if (i < first || i + 1 > last)
            return false;
        float a[4], b[4];
        line(i, a), line(i + 1, b);
        return fabsf(b[0] - a[0]) <= 32 && fabsf(b[1] - a[1]) <= 32 && fabsf((b[2] - a[2]) * span) <= 32 && fabsf((b[3] - a[3]) * span) <= 32;
    };
    for (unsigned i = 0; i < n; ++i) {
        RotoRun &r = sRotoRuns[i];
        for (int32 e = 0; e < 2; ++e) {
            // the corner's row, as a line coordinate (a line's values hold at its first picture row's centre)
            const float row    = (e == 0 ? (float)r.y : (float)r.end) - sHalf;
            const int32 anchor = e == 0 ? r.y : r.end - 1; // the run's line nearest the corner
            const int32 lo     = (int32)floorf(row);
            float v[4];
            if (continues(lo)) { // between two lines that continue each other
                float b[4];
                line(lo, v), line(lo + 1, b);
                const float t = row - (float)lo;
                for (int32 j = 0; j < 4; ++j) v[j] += (b[j] - v[j]) * t;
            }
            else { // the run's own line, moved by the run's step (none for one line)
                line(anchor, v);
                v[0] += (row - (float)anchor) * r.dy[0], v[1] += (row - (float)anchor) * r.dy[1];
            }
            const float xs[2] = { -sHalf, span - sHalf };
            for (int32 x = 0; x < 2; ++x) {
                r.uv[e * 2 + x][0] = v[0] + xs[x] * v[2];
                r.uv[e * 2 + x][1] = v[1] + xs[x] * v[3];
            }
        }
    }
}

// A run's box from its corner sources (RotoCorners).
void CornerBox(const Batch &b, float x0, float y0, float x1, float y1, const float (*uv)[2])
{
    uint16 *idx;
    unsigned base;
    Vertex *v = Reserve(b, 4, 6, &idx, &base);
    if (!v)
        return;
    const float xs[4] = { x0, x1, x0, x1 }, ys[4] = { y0, y0, y1, y1 };
    for (int32 i = 0; i < 4; ++i) {
        v[i].x = xs[i], v[i].y = ys[i];
        v[i].u = uv[i][0], v[i].v = uv[i][1];
        memcpy(v[i].bounds, kNoBounds, sizeof(kNoBounds));
        memcpy(v[i].color, kOpaque, 4);
    }
    const uint16 q[6] = { 0, 1, 2, 2, 1, 3 };
    for (int32 i = 0; i < 6; ++i) idx[i] = (uint16)(base + q[i]);
}

// Rotozoom maps by blocks of kBlockTiles x kBlockTiles entries: OPAQUE (0) when every entry reads a tile with no
// transparent pixel, CLEAR (1) when every one reads a tile with nothing else, MIXED (2); 3: not known yet (worked out
// when a line reads it: rows the engine rewrites and tile changes make theirs unknown again). RotoLineSpans walks the
// blocks and only a mixed one tile by tile: the Special Stage 4+ floor's far lines cross hundreds of tiles.
const int32 kBlockTiles = 8;
struct RotoBlocks {
    const uint16 *layout = NULL;
    int32 cols = 0, rows = 0; // in blocks
    uint8 *kind = NULL;
};
RotoBlocks sRotoBlocks[LAYER_COUNT];

RotoBlocks *Blocks(const TileLayer *layer)
{
    const int32 index = (int32)(layer - tileLayers);
    if (index < 0 || index >= LAYER_COUNT || layer->widthShift < 3 || layer->heightShift < 3)
        return NULL;
    RotoBlocks &b    = sRotoBlocks[index];
    const int32 cols = 1 << (layer->widthShift - 3), rows = 1 << (layer->heightShift - 3);
    if (b.layout != layer->layout || b.cols != cols || b.rows != rows) {
        free(b.kind);
        b      = RotoBlocks{};
        b.kind = (uint8 *)malloc((size_t)cols * rows);
        if (!b.kind)
            return NULL;
        memset(b.kind, 3, (size_t)cols * rows);
        b.layout = layer->layout, b.cols = cols, b.rows = rows;
    }
    return &b;
}

uint8 BlockKind(RotoBlocks &b, const TileLayer *layer, int32 col, int32 row)
{
    col &= b.cols - 1, row &= b.rows - 1;
    uint8 &k = b.kind[row * b.cols + col];
    if (k == 3) {
        const int32 stride = 1 << layer->widthShift;
        const uint16 *at   = layer->layout + (row * kBlockTiles) * stride + col * kBlockTiles;
        bool opaque = true, clear = true;
        for (int32 y = 0; y < kBlockTiles && (opaque || clear); ++y)
            for (int32 x = 0; x < kBlockTiles; ++x) {
                const uint16 e   = at[y * stride + x];
                const unsigned t = (e == 0xFFFF ? 0xFFFu : e) & 0x3FF;
                opaque &= sTileOpaque[t] != 0;
                clear &= sTileClear[t] != 0;
            }
        k = opaque ? 0 : clear ? 1 : 2;
    }
    return k;
}

// tile rows lo..hi of a layer's map rewritten: their blocks unknown again
void BlocksStale(int32 layer, int32 lo, int32 hi)
{
    RotoBlocks &b = sRotoBlocks[layer];
    if (!b.kind || hi <= lo)
        return;
    int32 r0 = lo / kBlockTiles, r1 = (hi + kBlockTiles - 1) / kBlockTiles;
    r0 = r0 < 0 ? 0 : r0, r1 = r1 > b.rows ? b.rows : r1;
    if (r1 > r0)
        memset(b.kind + r0 * b.cols, 3, (size_t)(r1 - r0) * b.cols);
}

struct LineSpan {
    int16 x0, x1;
    uint16 run;
    bool opaque;
};
LineSpan sLineSpans[2048];
unsigned sLineSpanCount;

// A grid walk along a rotozoom line over cells of `size` map pixels, from screen x sa to sb (s, from the line's
// start, reads u0 + s * du, v0 + s * dv): cell(col, row, s0, s1) for each, false to stop. The cell edges come from
// the same u0/v0 at every size, so a block's tiles end where it does.
template <class F> bool GridWalk(float u0, float v0, float du, float dv, int32 size, float sa, float sb, F &&cell)
{
    const float in = sa + 1.0f / 256.0f;
    int32 col = (int32)floorf((u0 + in * du) / (float)size), row = (int32)floorf((v0 + in * dv) / (float)size);
    const int32 stepC = du > 0 ? 1 : -1, stepR = dv > 0 ? 1 : -1;
    const float deltaC = du != 0 ? (float)size / fabsf(du) : 1e30f, deltaR = dv != 0 ? (float)size / fabsf(dv) : 1e30f;
    float maxC = du > 0 ? ((float)((col + 1) * size) - u0) / du : du < 0 ? ((float)(col * size) - u0) / du : 1e30f;
    float maxR = dv > 0 ? ((float)((row + 1) * size) - v0) / dv : dv < 0 ? ((float)(row * size) - v0) / dv : 1e30f;
    float at = sa;
    while (at < sb) {
        float next = maxC < maxR ? maxC : maxR;
        if (next > sb)
            next = sb;
        if (next > at && !cell(col, row, at, next))
            return false;
        at = next > at ? next : at;
        if (maxC < maxR)
            col += stepC, maxC += deltaC;
        else
            row += stepR, maxR += deltaR;
    }
    return true;
}

// One rotozoom line (a run of one line) split by what it reads: the stretches over tiles with no transparent pixel
// drawn without discard (the GPU's hidden-surface removal works under them), those over tiles with nothing but
// transparent pixels not drawn, the rest with discard. A program that discards costs the GPU far more than its pixels
// (the Special Stage 4+ floor, mostly void: 6 of 17 ms). Where the kind changes, the pixels within a quarter pixel of
// the tile edge keep the discard, so rounding cannot draw a pixel with the wrong program. The stretches go to
// sLineSpans (drawn by EmitRotoRuns, the opaque ones first: one batch each); false: not worth it (too many tiles across
// the line, or little to gain), the line is drawn whole.
bool RotoLineSpans(const RotoRun &r, unsigned run, const TileLayer *layer, int32 x0, int32 x1)
{
    const int32 w  = x1 - x0;
    const float du = r.dx[0], dv = r.dx[1];
    if ((fabsf(du) + fabsf(dv)) * (float)w > (float)(VitaDev::spanTiles * TILE_SIZE))
        return false;
    const int32 colMask = (1 << layer->widthShift) - 1, rowMask = (1 << layer->heightShift) - 1;
    const float u0 = r.a0[0] + 1.0f / 64.0f, v0 = r.a0[1] + 1.0f / 64.0f;
    enum { OPAQUE, CLEAR, MIXED };
    struct Part {
        float s0, s1;
        uint8 kind;
    };
    static Part parts[256];
    const int32 maxParts = VitaDev::spanParts < 256 ? VitaDev::spanParts : 256;
    int32 count = 0;
    int32 kept = 0;                             // pixels drawn without discard or not at all
    float mixed = 0, mixedMax = (float)w * 0.75f; // (more than that: not worth it, stop there)
    auto part  = [&](float a, float b, uint8 kind) {
        if (kind != MIXED)
            kept += (int32)(b - a);
        else if ((mixed += b - a) > mixedMax)
            return false;
        if (count && parts[count - 1].kind == kind)
            parts[count - 1].s1 = b;
        else if (count == maxParts)
            return false;
        else
            parts[count++] = { a, b, kind };
        return true;
    };
    RotoBlocks *blocks = Blocks(layer);
    auto tile = [&](int32 col, int32 row, float a, float b) {
        const uint16 e   = layer->layout[((row & rowMask) << layer->widthShift) + (col & colMask)];
        const unsigned t = (e == 0xFFFF ? 0xFFFu : e) & 0x3FF;
        return part(a, b, sTileOpaque[t] ? OPAQUE : sTileClear[t] ? CLEAR : MIXED);
    };
    bool ok;
    if (blocks)
        ok = GridWalk(u0, v0, du, dv, TILE_SIZE * kBlockTiles, 0, (float)w, [&](int32 bc, int32 br, float a, float b) {
            const uint8 k = BlockKind(*blocks, layer, bc, br);
            return k != MIXED ? part(a, b, k) : GridWalk(u0, v0, du, dv, TILE_SIZE, a, b, tile);
        });
    else
        ok = GridWalk(u0, v0, du, dv, TILE_SIZE, 0, (float)w, tile);
    if (!ok)
        return false;
    if (count == 1 && parts[0].kind == MIXED)
        return false;
    if (kept * 4 < w || sLineSpanCount + 2 * (unsigned)count + 1 > sizeof(sLineSpans) / sizeof(sLineSpans[0]))
        return false;
    // to whole pixels (pixel x reads the source at s = x - x0): a guard with discard where the kind changes
    auto add = [&](int32 a, int32 b, bool opaque) {
        if (b <= a)
            return;
        if (sLineSpanCount) {
            LineSpan &l = sLineSpans[sLineSpanCount - 1];
            if (l.run == run && l.opaque == opaque && l.x1 == x0 + a) {
                l.x1 = (int16)(x0 + b);
                return;
            }
        }
        sLineSpans[sLineSpanCount++] = { (int16)(x0 + a), (int16)(x0 + b), (uint16)run, opaque };
    };
    int32 at = 0;
    for (int32 k = 0; k < count; ++k) {
        const Part &p  = parts[k];
        const int32 lo = k == 0 ? 0 : (int32)ceilf(p.s0 + 0.25f);
        const int32 hi = k == count - 1 ? w : (int32)ceilf(p.s1 - 0.25f);
        const int32 a  = lo > at ? lo : at;
        add(at, a, false); // the guard before it
        if (p.kind != CLEAR)
            add(a, hi, p.kind == OPAQUE);
        at = hi > a ? hi : a;
    }
    add(at, w, false);
    return true;
}

void EmitRotoRuns(const Cmd &c, TileLayer *layer, LayoutTex *l, unsigned n, float texW, float texH)
{
    const int32 mapW = (int32)texW, mapH = (int32)texH;
    const float w = (float)(c.clip[2] - c.clip[0] - 1);
    for (unsigned i = 0; i < n; ++i) {
        RotoRun &r    = sRotoRuns[i];
        const float h = (float)(r.end - r.y - 1);
        float x0 = r.a0[0], x1 = r.a0[0], y0 = r.a0[1], y1 = r.a0[1];
        float cx[3] = { r.a0[0] + w * r.dx[0], r.a0[0] + h * r.dy[0], r.a0[0] + w * r.dx[0] + h * r.dy[0] };
        float cy[3] = { r.a0[1] + w * r.dx[1], r.a0[1] + h * r.dy[1], r.a0[1] + w * r.dx[1] + h * r.dy[1] };
        if (sScale > 1) {
            x0 = x1 = r.uv[0][0], y0 = y1 = r.uv[0][1];
            for (int32 j = 0; j < 3; ++j) cx[j] = r.uv[j + 1][0], cy[j] = r.uv[j + 1][1];
        }
        for (int32 j = 0; j < 3; ++j) {
            x0 = cx[j] < x0 ? cx[j] : x0, x1 = cx[j] > x1 ? cx[j] : x1;
            y0 = cy[j] < y0 ? cy[j] : y0, y1 = cy[j] > y1 ? cy[j] : y1;
        }
        r.box[0] = (int32)floorf(x0) - 1, r.box[1] = (int32)floorf(y0) - 1;
        r.box[2] = (int32)floorf(x1) + 1, r.box[3] = (int32)floorf(y1) + 1;
        r.flat   = false;
    }

    FlatWin *win = sFlatReady && VitaDev::flatRoto && n ? Flat(layer) : NULL;
    SceGxmTexture *winTex = NULL;
    int32 otx = 0, oty = 0;
    if (win) {
        if (win->blankEmpty) { // (it was a waved layer's)
            win->blankEmpty = false;
            win->c[0].valid = win->c[1].valid = false;
        }
        const bool whole = win->tw == mapW && win->th == mapH;
        if (whole) {
            for (unsigned i = 0; i < n; ++i) sRotoRuns[i].flat = true;
        }
        else {
            // the runs from the narrowest up, while their union stays within the window less a margin
            const int32 limitW = win->tw - 512, limitH = win->th - 512;
            // a key a run, its span over its index (ties keep the line order): a perspective floor is a run a line,
            // and an insertion sort over the runs themselves was a quarter of the frame's CPU time in UFO4+
            static uint32 keys[kMaxRotoRuns];
            static uint16 order[kMaxRotoRuns];
            for (unsigned i = 0; i < n; ++i) {
                const RotoRun &r = sRotoRuns[i];
                const int32 a = r.box[2] - r.box[0], b = r.box[3] - r.box[1];
                const int32 s = a > b ? a : b;
                keys[i]       = ((uint32)(s < 0 ? 0 : s > 0xFFFF ? 0xFFFF : s) << 16) | i;
            }
            std::sort(keys, keys + n);
            for (unsigned i = 0; i < n; ++i) order[i] = (uint16)(keys[i] & 0xFFFF);
            const RotoRun &ref = sRotoRuns[order[0]];
            int32 u[4]         = { 0, 0, -1, -1 }; // the union, relative to ref's box corner (unwrapped by the ring)
            bool any           = false;
            for (unsigned i = 0; i < n; ++i) {
                RotoRun &r     = sRotoRuns[order[i]];
                const int32 dx = RingDelta(r.box[0] - ref.box[0], mapW), dy = RingDelta(r.box[1] - ref.box[1], mapH);
                const int32 b[4] = { dx, dy, dx + r.box[2] - r.box[0], dy + r.box[3] - r.box[1] };
                const int32 nu[4] = { any && u[0] < b[0] ? u[0] : b[0], any && u[1] < b[1] ? u[1] : b[1], any && u[2] > b[2] ? u[2] : b[2],
                                      any && u[3] > b[3] ? u[3] : b[3] };
                if (nu[2] - nu[0] >= limitW || nu[3] - nu[1] >= limitH)
                    continue;
                memcpy(u, nu, sizeof(u));
                any    = true;
                r.flat = true;
            }
            // keep the window where it is while every chosen run fits it
            const FlatCopy &cur = win->c[win->cur];
            bool keep           = cur.valid;
            for (unsigned i = 0; i < n && keep; ++i) {
                const RotoRun &r = sRotoRuns[i];
                if (r.flat)
                    keep = WrapTo(r.box[0] - cur.otx * TILE_SIZE, mapW) + (r.box[2] - r.box[0]) < win->tw
                           && WrapTo(r.box[1] - cur.oty * TILE_SIZE, mapH) + (r.box[3] - r.box[1]) < win->th;
            }
            if (keep)
                otx = cur.otx, oty = cur.oty;
            else {
                const int32 midX = ref.box[0] + (u[0] + u[2]) / 2, midY = ref.box[1] + (u[1] + u[3]) / 2;
                otx = WrapTo((int32)floorf((float)(midX - win->tw / 2) / TILE_SIZE), mapW / TILE_SIZE);
                oty = WrapTo((int32)floorf((float)(midY - win->th / 2) / TILE_SIZE), mapH / TILE_SIZE);
            }
        }
        winTex = FlatAt(*win, layer, otx, oty);
        // what the window holds after all (a run chosen above may still miss it after a recentring)
        for (unsigned i = 0; i < n; ++i) {
            RotoRun &r = sRotoRuns[i];
            if (r.flat && !whole)
                r.flat = WrapTo(r.box[0] - otx * TILE_SIZE, mapW) + (r.box[2] - r.box[0]) < win->tw
                         && WrapTo(r.box[1] - oty * TILE_SIZE, mapH) + (r.box[3] - r.box[1]) < win->th;
        }
    }

    const Batch b = LayerBatch(l, sLineTex, texW, texH, false);
    Batch fb;
    if (winTex) {
        memset(&fb, 0, sizeof(fb));
        fb.program = sSpanMode == 1 && !sRotoDiscard && sFlatOpaqueReady ? &sFlatOpaqueProg : &sFlatProg;
        if (!VitaDev::flatVert && sFlatOldP.a)
            fb.program = &sFlatOld;
        fb.blend   = Gxm::BLEND_OPAQUE;
        fb.tex[0]  = winTex;
        fb.tex[1]  = sPalTex;
        fb.tex[2]  = sLineTex;
        fb.uniA[0] = 1.0f / win->tw, fb.uniA[1] = 1.0f / win->th;
    }
    // the programs without discard for the stretches over opaque tiles (RotoLineSpans)
    Batch ob = b, ofb = fb;
    ob.program  = &sLayerOpaque;
    ofb.program = &sFlatOpaqueProg;
    // a layer few of whose lines were split stops trying for a while (the Special Stage 4+ ceiling: holes everywhere)
    static uint8 rest[LAYER_COUNT];
    const int32 index = (int32)(layer - tileLayers);
    bool split        = VitaDev::rotoSpans && sScale == 1 && sFlatOpaqueReady && b.program == &sLayer && index >= 0 && index < LAYER_COUNT;
    if (split && rest[index]) {
        --rest[index];
        split = false;
    }
    unsigned splitLines = 0;
    sLineSpanCount      = 0;
    for (unsigned i = 0; i < n; ++i) {
        const RotoRun &r    = sRotoRuns[i];
        const int16 clip[4] = { c.clip[0], (int16)r.y, c.clip[2], (int16)r.end };
        const bool flat     = r.flat && winTex;
        if (split && r.end - r.y == 1 && (!flat || fb.program == &sFlatProg) && RotoLineSpans(r, i, layer, c.clip[0], c.clip[2])) {
            ++splitLines;
            continue;
        }
        if (sScale > 1)
            CornerBox(r.flat && winTex ? fb : b, c.clip[0], (float)r.y, c.clip[2], (float)r.end, r.uv);
        else
            Box(r.flat && winTex ? fb : b, c.clip[0], (float)r.y, c.clip[2], (float)r.end, clip, c.clip[0], (float)r.y, r.a0, r.dx, r.dy, kNoBounds,
                kOpaque);
    }
    if (split && splitLines * 4 < n)
        rest[index] = 30; // (few of its lines split: the walk costs more than it gives)
    for (int32 pass = 0; pass < 2; ++pass) // the split lines' stretches: without discard first, then with it
        for (unsigned k = 0; k < sLineSpanCount; ++k) {
            const LineSpan &l = sLineSpans[k];
            if (l.opaque != (pass == 0))
                continue;
            const RotoRun &r    = sRotoRuns[l.run];
            const bool flat     = r.flat && winTex;
            const int16 clip[4] = { l.x0, (int16)r.y, l.x1, (int16)r.end };
            Box(flat ? (l.opaque ? ofb : fb) : (l.opaque ? ob : b), l.x0, (float)r.y, l.x1, (float)r.end, clip, c.clip[0], (float)r.y, r.a0, r.dx, r.dy,
                kNoBounds, kOpaque);
        }
}

// One quad for each run of lines (columns) that continue one another; scanline positions are 16.16.
// ---------------------------------------------------------------- waved layers

// A HSCROLL layer whose lines have each their own x (Lava Reef 1 in Encore Mode: LRZ1Setup deforms its four layers) went
// line by line through LayerSpans: a walk over the tiles and boxes of the layer program for every line. Instead it is read
// from its flat window (FlatWin, the rotozoom layers'), one box for all the lines that follow one another in the layer,
// each line's x in a texture (kWaveF).
const int32 kWaveMinPieces = 48; // bands of lines of one x and tile row: a layer with fewer is drawn as the others
const int32 kWaveStep      = 8;  // tiles the picture goes from the window's middle before the window moves: often and
                                 // little, as each move writes the tiles that enter
unsigned sWaveLayers; // drawn this way in the last frame

inline int32 WaveX(const ScanlineInfo &s, int32 layerW)
{
    const int32 x = FROM_FIXED(s.position.x);
    return x >= layerW ? x - layerW : x < 0 ? x + layerW : x;
}

// False: not such a layer (or no memory), LayerSpans draws it. In a depth frame the boxes whose tiles are all opaque go in
// the first pass, without discard, and the others in the frame's order.
bool EmitWave(const Cmd &c, const TileLayer *layer, const ScanlineInfo *scan)
{
    const int32 y1 = c.clip[1], y2 = c.clip[3];
    if (!sWaveReady || !VitaDev::layerWaves || !VitaDev::layerSpans || sWaveFailed || y1 < 0 || y2 > sGameH || y1 >= y2)
        return false;
    const int32 layerW = TILE_SIZE * layer->xsize, cols = 1 << layer->widthShift, rows = 1 << layer->heightShift;
    const int32 mapW = cols * TILE_SIZE, mapH = rows * TILE_SIZE;

    int32 pieces = 0, lowX = 1 << 30, highX = 0, prevX = 0, prevRow = 0;
    for (int32 y = y1; y < y2; ++y) {
        const int32 x = WaveX(scan[y - y1], layerW), row = WrapTo(FROM_FIXED(scan[y - y1].position.y), mapH);
        pieces += y == y1 || x != prevX || row != prevRow + 1 || !(row & (TILE_SIZE - 1));
        lowX = x < lowX ? x : lowX, highX = x > highX ? x : highX;
        prevX = x, prevRow = row;
    }
    // worth it: more than twice the bands that the tile rows alone make
    if (pieces < kWaveMinPieces || pieces < 2 * ((y2 - y1) / TILE_SIZE + 1))
        return false;
    // the window holds the lines: the map whole, or the part around them (not across the layer's edge)
    const bool wholeW = mapW <= kFlatMax && layerW == mapW, wholeH = mapH <= kFlatMax;
    const int32 firstRow = WrapTo(FROM_FIXED(scan[0].position.y), mapH), lines = y2 - y1;
    if (!wholeW && (highX + sGameW > layerW || highX + sGameW - lowX > kFlatMax - 2 * (kWaveStep + 1) * TILE_SIZE))
        return false;
    if (!wholeH)
        for (int32 y = y1; y < y2; ++y)
            if (FROM_FIXED(scan[y - y1].position.y) != FROM_FIXED(scan[0].position.y) + (y - y1))
                return false;

    // a window of its own or one that nobody used lately: taking another layer's every frame would write both every frame
    bool slot = false;
    for (const FlatWin &w : sFlat)
        slot = slot || w.layer < 0 || w.layer == (int32)(layer - tileLayers) || w.lastFrame + 2 < sFlatFrame;
    if (!slot)
        return false;

    uint8 *shift            = (uint8 *)Gxm::FrameAlloc(kLinesW, 128);
    SceGxmTexture *shiftTex = (SceGxmTexture *)Gxm::FrameAlloc(sizeof(SceGxmTexture));
    FlatWin *win            = shift && shiftTex ? Flat(layer) : NULL;
    if (!win) {
        sWaveFailed = true;
        DEV_LOG("gpurender: no memory for a waved layer");
        return false;
    }
    if (!win->blankEmpty) { // (it was a rotozoom layer's)
        win->blankEmpty = true;
        win->c[0].valid = win->c[1].valid = false;
    }
    const FlatCopy &cur = win->c[win->cur];
    auto origin         = [](bool whole, bool valid, int32 now, int32 middle, int32 size, int32 count) {
        if (whole)
            return 0;
        const int32 want = WrapTo(middle / TILE_SIZE - size / TILE_SIZE / 2, count);
        const int32 off  = RingDelta(now - want, count);
        return valid && off <= kWaveStep && off >= -kWaveStep ? now : want;
    };
    const int32 otx = origin(mapW <= kFlatMax, cur.valid, cur.otx, (lowX + highX + sGameW) / 2, win->tw, cols);
    const int32 oty = origin(wholeH, cur.valid, cur.oty, firstRow + lines / 2, win->th, rows);

    Batch b;
    memset(&b, 0, sizeof(b));
    b.program = sSpanMode == 1 ? &sWaveOpaqueProg : &sWaveProg;
    b.blend   = Gxm::BLEND_OPAQUE;
    b.tex[0]  = FlatAt(*win, layer, otx, oty);
    b.tex[1]  = sPalTex;
    b.tex[2]  = sLineTex;
    b.tex[3]  = shiftTex;
    b.uniA[0] = 1.0f / win->tw;
    b.uniA[1] = 1.0f / win->th;
    InitIndexTexture(shiftTex, shift, SCE_GXM_TEXTURE_FORMAT_U8_111R, kLinesW, 1, kLinesW);

    const float one[2] = { 1, 0 }, down[2] = { 0, 1 };
    const int16 full[4] = { 0, 0, (int16)sGameW, (int16)sGameH };
    int32 boxY = -1, boxBase = 0, boxRow = 0; // the open box: its first line, the x its shifts add to, its first row
    auto close = [&](int32 end) {
        if (boxY < 0)
            return;
        const float at[2] = { (float)(boxBase & (win->tw - 1)) + sHalf, (float)(boxRow & (win->th - 1)) + sHalf }; // (the middle of the texels)
        Box(b, 0, (float)boxY, (float)sGameW, (float)end, full, 0, (float)boxY, at, one, down, kNoBounds, kOpaque);
        boxY = -1;
    };
    // bands of lines in one tile row, following one another, their x within the shifts' range of the first one's
    for (int32 y = y1; y < y2;) {
        const int32 row = WrapTo(FROM_FIXED(scan[y - y1].position.y), mapH), first = WaveX(scan[y - y1], layerW);
        int32 end = y, low = first, high = first;
        while (end < y2 && (end == y || (row + end - y) & (TILE_SIZE - 1))) {
            const int32 x = WaveX(scan[end - y1], layerW);
            if (WrapTo(FROM_FIXED(scan[end - y1].position.y), mapH) != row + end - y || x - first > 100 || first - x > 100)
                break;
            low = x < low ? x : low, high = x > high ? x : high;
            ++end;
        }
        // its tiles: none, all opaque, or some of each
        bool empty = true, opaque = true;
        const uint16 *tiles = layer->layout + row / TILE_SIZE * cols;
        for (int32 t = low / TILE_SIZE; t <= (high + sGameW - 1) / TILE_SIZE; ++t) {
            const uint16 e = tiles[t % layer->xsize];
            if (e == 0xFFFF)
                opaque = false;
            else
                empty = false, opaque = opaque && sTileOpaque[e & 0x3FF];
        }
        if (empty || (sSpanMode && opaque != (sSpanMode == 1)))
            close(y);
        else {
            if (boxY >= 0 && (boxRow + y - boxY != row || low < boxBase || high > boxBase + 255))
                close(y);
            if (boxY < 0)
                boxY = y, boxBase = first - 128, boxRow = row;
            for (int32 l = y; l < end; ++l) shift[l] = (uint8)(WaveX(scan[l - y1], layerW) - boxBase);
        }
        y = end;
    }
    close(y2);
    sWaveLayers += sSpanMode != 1;
    return true;
}

void EmitLayer(const Cmd &c, const uint8 *arena)
{
    TileLayer *layer = (TileLayer *)(uintptr_t)c.p[0];
    if (!layer->xsize || !layer->ysize || ((VitaDev::skipLayerIndex >> (layer - tileLayers)) & 1))
        return;
    LayoutTex *l = Layout(layer);
    if (!l)
        return;
    const ScanlineInfo *scan = (const ScanlineInfo *)(arena + c.arena);
    const int32 layerW = TILE_SIZE * layer->xsize, layerH = TILE_SIZE * layer->ysize;
    const float texW = (float)(TILE_SIZE << layer->widthShift), texH = (float)(TILE_SIZE << layer->heightShift);
    const float screenW = (float)screens[0].pitch, screenH = (float)screens[0].size.y;
    const int16 full[4] = { 0, 0, (int16)screenW, (int16)screenH };
    const float one[2] = { 1, 0 }, down[2] = { 0, 1 };

    switch (c.kind) {
        case LAYER_HSCROLL: {
            if (EmitWave(c, layer, scan))
                break;
            // every line from screen x 0 to the pitch (the clip's x is not looked at); x wraps by the layer's width
            const Batch b = LayerBatch(l, sLineTex, (float)layerW, texH, true);
            int32 y       = c.clip[1];
            while (y < c.clip[3]) {
                const ScanlineInfo &s = scan[y - c.clip[1]];
                int32 tx              = FROM_FIXED(s.position.x);
                if (tx >= layerW)
                    tx -= layerW;
                else if (tx < 0)
                    tx += layerW;
                const int32 ty = FROM_FIXED(s.position.y);
                int32 end      = y + 1;
                while (end < c.clip[3]) {
                    const ScanlineInfo &n = scan[end - c.clip[1]];
                    int32 nx              = FROM_FIXED(n.position.x);
                    if (nx >= layerW)
                        nx -= layerW;
                    else if (nx < 0)
                        nx += layerW;
                    if (nx != tx || FROM_FIXED(n.position.y) != ty + (end - y))
                        break;
                    ++end;
                }
                LayerSpans(b, layer, layerW, (int32)texH, 0, y, (int32)screenW, end, tx, ty);
                y = end;
            }
            break;
        }

        case LAYER_VSCROLL: {
            // every column from screen y 0 down (the clip's y is not looked at); y wraps by the layer's height; the
            // whole layer in line 0's bank
            const Batch b = LayerBatch(l, &sConstLineTex[gfxLineBuffer[0] & 7], texW, (float)layerH, true);
            int32 x       = c.clip[0];
            while (x < c.clip[2]) {
                const ScanlineInfo &s = scan[x - c.clip[0]];
                int32 ty              = FROM_FIXED(s.position.y);
                if (ty >= layerH)
                    ty -= layerH;
                else if (ty < 0)
                    ty += layerH;
                const int32 tx = FROM_FIXED(s.position.x);
                int32 end      = x + 1;
                while (end < c.clip[2]) {
                    const ScanlineInfo &n = scan[end - c.clip[0]];
                    int32 ny              = FROM_FIXED(n.position.y);
                    if (ny >= layerH)
                        ny -= layerH;
                    else if (ny < 0)
                        ny += layerH;
                    if (ny != ty || FROM_FIXED(n.position.x) != tx + (end - x))
                        break;
                    ++end;
                }
                const float a0[2]   = { (float)tx, (float)ty };
                const int16 clip[4] = { (int16)x, 0, (int16)end, (int16)screenH };
                Box(b, (float)x, 0, (float)end, screenH, clip, (float)x, 0, a0, one, down, kNoBounds, kOpaque);
                x = end;
            }
            break;
        }

        case LAYER_ROTOZOOM: {
            // each line from the clip's left: position + n * deform (16.16), wrapped by the map's power-of-two size;
            // empty entries draw tile 0xFFF as the software does. Runs of lines that continue one another are one
            // box; the runs whose samples stay inside the layer's flat window read it (EmitRotoRuns).
            const float k = 1.0f / 65536.0f;
            unsigned n    = 0;
            int32 y       = c.clip[1];
            while (y < c.clip[3] && n < kMaxRotoRuns) {
                const ScanlineInfo &s = scan[y - c.clip[1]];
                RotoRun &r            = sRotoRuns[n++];
                int32 end             = y + 1;
                int32 stepX = 0, stepY = 0;
                if (end < c.clip[3]) {
                    const ScanlineInfo &nx = scan[end - c.clip[1]];
                    stepX = nx.position.x - s.position.x, stepY = nx.position.y - s.position.y;
                    while (end < c.clip[3]) {
                        const ScanlineInfo &m = scan[end - c.clip[1]];
                        const ScanlineInfo &q = scan[end - 1 - c.clip[1]];
                        if (m.deform.x != s.deform.x || m.deform.y != s.deform.y || m.position.x - q.position.x != stepX
                            || m.position.y - q.position.y != stepY)
                            break;
                        ++end;
                    }
                    if (end == y + 1)
                        stepX = stepY = 0; // (one line: no step)
                }
                r.y = y, r.end = end;
                r.a0[0] = s.position.x * k, r.a0[1] = s.position.y * k;
                r.dx[0] = s.deform.x * k, r.dx[1] = s.deform.y * k;
                r.dy[0] = stepX * k, r.dy[1] = stepY * k;
                y = end;
            }
            if (sScale > 1)
                RotoCorners(c, scan, n);
            EmitRotoRuns(c, layer, l, n, texW, texH);
            break;
        }

        case LAYER_BASIC: {
            // the clip's box in bank 0, each tile row at the x of its first line on screen, as the software: Press
            // Garden 1's far background has bands of their own speed, and it all moved at the top line's (#30)
            if (c.clip[0] >= c.clip[2] || c.clip[1] >= c.clip[3])
                break;
            const Batch b    = LayerBatch(l, &sConstLineTex[0], (float)layerW, (float)layerH, true);
            const int32 srcY = FROM_FIXED(scan[0].position.y);
            for (int32 y = c.clip[1]; y < c.clip[3];) {
                const int32 x = FROM_FIXED(scan[y - c.clip[1]].position.x);
                int32 end     = y;
                do end += TILE_SIZE - ((srcY + end - c.clip[1]) & (TILE_SIZE - 1));
                while (end < c.clip[3] && FROM_FIXED(scan[end - c.clip[1]].position.x) == x);
                end = end > c.clip[3] ? c.clip[3] : end;
                LayerSpans(b, layer, layerW, layerH, c.clip[0], y, c.clip[2], end, x + c.clip[0], srcY + y - c.clip[1]);
                y = end;
            }
            break;
        }
        default: break;
    }
    (void)full;
}

void EmitRect(const Cmd &c)
{
    const int32 *p = c.p;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[6], p[5], &blend, &a, &refuse))
        return;
    int32 x = p[0], y = p[1], w = p[2], h = p[3];
    if (!p[7]) {
        x = FROM_FIXED(x) - c.pos[0];
        y = FROM_FIXED(y) - c.pos[1];
        w = FROM_FIXED(w);
        h = FROM_FIXED(h);
    }
    uint8 color[4];
    Quantize((uint32)p[4], color);
    color[3] = a;
    ColorRect(blend, (float)x, (float)y, (float)(x + w), (float)(y + h), c.clip, color);
}

void EmitFill(const Cmd &c)
{
    const int32 *p = c.p;
    int32 aR = p[1] < 0 ? 0 : p[1] > 255 ? 255 : p[1];
    int32 aG = p[2] < 0 ? 0 : p[2] > 255 ? 255 : p[2];
    int32 aB = p[3] < 0 ? 0 : p[3] > 255 ? 255 : p[3];
    if (!(aR + aG + aB))
        return;
    uint8 rgb[3];
    Quantize((uint32)p[0], rgb);
    const int16 full[4] = { 0, 0, (int16)screens[0].pitch, (int16)screens[0].size.y };
    // dst * (1 - a) + colour * a, per channel: a multiply, then an add
    const uint8 keep[4] = { (uint8)(255 - aR), (uint8)(255 - aG), (uint8)(255 - aB), 255 };
    const uint8 add[4]  = { (uint8)(rgb[0] * aR / 255), (uint8)(rgb[1] * aG / 255), (uint8)(rgb[2] * aB / 255), 255 };
    ColorRect(Gxm::BLEND_MUL, 0, 0, full[2], full[3], full, keep);
    ColorRect(Gxm::BLEND_ONE_ONE, 0, 0, full[2], full[3], full, add);
}

void EmitFaces(const Cmd &c, const uint8 *arena, bool blended)
{
    const int32 *p = c.p;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[2], p[1], &blend, &a, &refuse))
        return;
    const Batch b   = ColorBatch(blend);
    const uint8 *at = arena + c.arena;
    const float k   = 1.0f / 65536.0f;
    float pts[64][2];
    uint8 colors[64][4];
    for (int32 f = 0; f < p[0]; ++f) {
        const int32 n = ((const int32 *)at)[0];
        const Vector2 *v;
        const uint32 *vc = NULL;
        uint8 flat[4];
        if (blended) {
            v  = (const Vector2 *)(at + 4);
            vc = (const uint32 *)(at + 4 + n * sizeof(Vector2));
            at += 4 + n * (sizeof(Vector2) + sizeof(uint32));
        }
        else {
            const int32 rgb = ((const int32 *)at)[1];
            Quantize((uint32)rgb, flat);
            flat[3] = a;
            v       = (const Vector2 *)(at + 8);
            at += 8 + n * sizeof(Vector2);
        }
        if (n < 3 || n > 64)
            continue;
        for (int32 i = 0; i < n; ++i) {
            pts[i][0] = v[i].x * k;
            pts[i][1] = v[i].y * k;
            if (vc) {
                Quantize(vc[i], colors[i]);
                colors[i][3] = a;
            }
            else
                memcpy(colors[i], flat, 4);
        }
        Polygon(b, pts, colors, n, c.clip);
        ++sStats.faces;
    }
}

// DrawCircle (inner radius 0: one fan) and DrawCircleOutline (a ring of quads), 16-64 steps by size.
void EmitRing(const Cmd &c, int32 x, int32 y, int32 inner, int32 outer, uint32 rgb, int32 alpha, int32 ink, bool screenRelative)
{
    if (outer <= 0 || inner >= outer)
        return;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(ink, alpha, &blend, &a, &refuse))
        return;
    if (!screenRelative) {
        x = FROM_FIXED(x) - c.pos[0];
        y = FROM_FIXED(y) - c.pos[1];
    }
    if (x + outer < c.clip[0] || x - outer >= c.clip[2] || y + outer < c.clip[1] || y - outer >= c.clip[3])
        return;
    static float sx[65], sy[65];
    static bool ready;
    if (!ready) {
        for (int32 i = 0; i <= 64; ++i) {
            sx[i] = cosf(i * (6.2831853f / 64));
            sy[i] = sinf(i * (6.2831853f / 64));
        }
        ready = true;
    }
    uint8 color[4];
    Quantize(rgb, color);
    color[3] = a;
    uint8 colors[64][4];
    for (int32 i = 0; i < 64; ++i) memcpy(colors[i], color, 4);
    const Batch b  = ColorBatch(blend);
    const int32 step = outer >= 48 ? 1 : outer >= 16 ? 2 : 4;
    const float cx = x + 0.5f, cy = y + 0.5f, ro = outer + 0.5f, ri = inner > 0 ? inner - 0.5f : 0.0f;
    float pts[64][2];
    if (ri <= 0) {
        int32 n = 0;
        for (int32 i = 0; i < 64; i += step, ++n) pts[n][0] = cx + ro * sx[i], pts[n][1] = cy + ro * sy[i];
        Polygon(b, pts, colors, n, c.clip);
        return;
    }
    for (int32 i = 0; i < 64; i += step) {
        const int32 k = i + step;
        pts[0][0] = cx + ro * sx[i], pts[0][1] = cy + ro * sy[i];
        pts[1][0] = cx + ro * sx[k], pts[1][1] = cy + ro * sy[k];
        pts[2][0] = cx + ri * sx[k], pts[2][1] = cy + ri * sy[k];
        pts[3][0] = cx + ri * sx[i], pts[3][1] = cy + ri * sy[i];
        Polygon(b, pts, colors, 4, c.clip);
    }
}

// DrawLine: the software's clipping, then one quad a pixel thick across the major axis.
void EmitLine(const Cmd &c)
{
    const int32 *p = c.p;
    Gxm::Blend blend;
    uint8 a;
    bool refuse;
    if (!Ink(p[6], p[5], &blend, &a, &refuse))
        return;
    int32 drawX1 = p[0], drawY1 = p[1], drawX2 = p[2], drawY2 = p[3];
    if (!p[7]) {
        drawX1 = FROM_FIXED(p[0]) - c.pos[0];
        drawY1 = FROM_FIXED(p[1]) - c.pos[1];
        drawX2 = FROM_FIXED(p[2]) - c.pos[0];
        drawY2 = FROM_FIXED(p[3]) - c.pos[1];
    }
    const int32 cx1 = c.clip[0], cy1 = c.clip[1], cx2 = c.clip[2], cy2 = c.clip[3];
    auto outcode = [&](int32 x, int32 y, bool strict) {
        int32 f = 0;
        if (strict ? x >= cx2 : x > cx2)
            f = 2;
        else if (x < cx1)
            f = 1;
        if (strict ? y >= cy2 : y > cy2)
            f |= 8;
        else if (y < cy1)
            f |= 4;
        return f;
    };
    int32 flags1 = outcode(drawX1, drawY1, true), flags2 = outcode(drawX2, drawY2, true);
    while (flags1 || flags2) {
        if (flags1 & flags2)
            return;
        const int32 curFlags = flags1 ? flags1 : flags2;
        int32 x = 0, y = 0;
        if (curFlags & 8) {
            int32 div = drawY2 - drawY1;
            if (!div)
                div = 1;
            x = drawX1 + ((drawX2 - drawX1) * (((cy2 - drawY1) << 8) / div) >> 8);
            y = cy2;
        }
        else if (curFlags & 4) {
            int32 div = drawY2 - drawY1;
            if (!div)
                div = 1;
            x = drawX1 + ((drawX2 - drawX1) * (((cy1 - drawY1) << 8) / div) >> 8);
            y = cy1;
        }
        else if (curFlags & 2) {
            int32 div = drawX2 - drawX1;
            if (!div)
                div = 1;
            x = cx2;
            y = drawY1 + ((drawY2 - drawY1) * (((cx2 - drawX1) << 8) / div) >> 8);
        }
        else if (curFlags & 1) {
            int32 div = drawX2 - drawX1;
            if (!div)
                div = 1;
            x = cx1;
            y = drawY1 + ((drawY2 - drawY1) * (((cx1 - drawX1) << 8) / div) >> 8);
        }
        if (curFlags == flags1)
            drawX1 = x, drawY1 = y, flags1 = outcode(x, y, false);
        else
            drawX2 = x, drawY2 = y, flags2 = outcode(x, y, false);
    }
    auto clampTo = [](int32 v, int32 lo, int32 hi) { return v > hi ? hi : v < lo ? lo : v; };
    drawX1 = clampTo(drawX1, cx1, cx2), drawY1 = clampTo(drawY1, cy1, cy2);
    drawX2 = clampTo(drawX2, cx1, cx2), drawY2 = clampTo(drawY2, cy1, cy2);

    float pts[4][2];
    if (abs(drawX2 - drawX1) >= abs(drawY2 - drawY1)) { // x-major: a pixel tall
        if (drawX2 < drawX1) {
            int32 t = drawX1;
            drawX1 = drawX2, drawX2 = t;
            t = drawY1, drawY1 = drawY2, drawY2 = t;
        }
        pts[0][0] = (float)drawX1, pts[0][1] = (float)drawY1;
        pts[1][0] = drawX2 + 1.0f, pts[1][1] = (float)drawY2;
        pts[2][0] = drawX2 + 1.0f, pts[2][1] = drawY2 + 1.0f;
        pts[3][0] = (float)drawX1, pts[3][1] = drawY1 + 1.0f;
    }
    else { // y-major: a pixel wide
        if (drawY2 < drawY1) {
            int32 t = drawX1;
            drawX1 = drawX2, drawX2 = t;
            t = drawY1, drawY1 = drawY2, drawY2 = t;
        }
        pts[0][0] = (float)drawX1, pts[0][1] = (float)drawY1;
        pts[1][0] = drawX1 + 1.0f, pts[1][1] = (float)drawY1;
        pts[2][0] = drawX2 + 1.0f, pts[2][1] = drawY2 + 1.0f;
        pts[3][0] = (float)drawX2, pts[3][1] = drawY2 + 1.0f;
    }
    uint8 color[4];
    Quantize((uint32)p[4], color);
    color[3] = a;
    const uint8 colors[4][4] = { { color[0], color[1], color[2], color[3] }, { color[0], color[1], color[2], color[3] },
                                 { color[0], color[1], color[2], color[3] }, { color[0], color[1], color[2], color[3] } };
    Polygon(ColorBatch(blend), pts, colors, 4, c.clip);
}

// A command's ink (INK_NONE for those without one).
int32 CmdInk(const Cmd &c)
{
    switch (c.type) {
        case CMD_RECT: return c.p[6];
        case CMD_SPRITE: return c.p[7];
        case CMD_ROTO: return c.p[12];
        case CMD_DEFORMED: return c.p[1];
        case CMD_FACES:
        case CMD_BLENDED_FACES: return c.p[2];
        case CMD_LINE: return c.p[6];
        case CMD_CIRCLE: return c.p[5];
        case CMD_CIRCLE_OUTLINE: return c.p[6];
        default: return INK_NONE;
    }
}

void BeginPictureScene(const Gxm::Target &target)
{
    Gxm::BeginScene(target);
    SceGxmContext *ctx = Gxm::Context();
    Gxm::SetViewport(0, 0, (float)sPictureW, (float)sPictureH);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, sPictureW - 1, sPictureH - 1);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
}

// Closes the scene (the picture goes to memory) and opens another on it whose stencil is 1 where the picture holds the
// mask colour.
void MakeStencil(const Gxm::Target &target)
{
    FlushBatch();
    Gxm::EndScene();
    BeginPictureScene(target);
    Batch b;
    memset(&b, 0, sizeof(b));
    b.program           = &sPictureCmp;
    b.blend             = Gxm::BLEND_NONE;
    b.tex[0]            = PointPicture();
    b.uniA[0]           = 1.0f / sPictureW;
    b.uniA[1]           = 1.0f / sPictureH;
    b.uniA[2]           = (float)sScale;
    b.stencil           = 3;
    const int16 full[4] = { 0, 0, (int16)sGameW, (int16)sGameH };
    const float one[2] = { 1, 0 }, down[2] = { 0, 1 };
    Box(b, 0, 0, (float)sGameW, (float)sGameH, full, 0, 0, kZero2, one, down, kNoBounds, kOpaque);
    FlushBatch();
    if (VitaDev::stencilView) {
        // debug: red where the stencil was set (the masked draws are skipped: Ink)
        static const uint8 red[4] = { 255, 0, 0, 255 };
        Batch r = ColorBatch(Gxm::BLEND_OPAQUE);
        r.stencil = 4;
        Box(r, 0, 0, (float)sGameW, (float)sGameH, full, 0, 0, kZero2, kZero2, kZero2, kNoBounds, red);
        FlushBatch();
    }
    sStencilStale = false;
    sPictureStale = false;
    ++sStencilCount;
}

// Before a tint draw: the picture so far to memory (the scene closed), a new scene on it, and this frame's copy of the
// tint table. The new scene's stencil is clear: a later masked draw makes it again.
void PrepareTint(const Gxm::Target &target)
{
    if (!sTintTable && tintLookupTable) {
        void *data         = Gxm::FrameAlloc(256 * 256 * 2, 128);
        SceGxmTexture *tex = (SceGxmTexture *)Gxm::FrameAlloc(sizeof(SceGxmTexture));
        if (data && tex) {
            memcpy(data, (const uint16 *)tintLookupTable, 256 * 256 * 2);
            InitIndexTexture(tex, data, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, 256, 256, 256 * 2);
            sTintTable = tex;
        }
        else
            sOutOfMemory = true;
    }
    if (!sPictureStale)
        return;
    FlushBatch();
    Gxm::EndScene();
    BeginPictureScene(target);
    sPictureStale = false;
    sStencilStale = true;
    ++sTintBreakCount;
}

// ---------------------------------------------------------------- 3D scenes (GpuScene3D: CMD_SCENE3D)
// The Special Stages' models as instances: every model's frames (x, y, z, nx / 4, ny / 4, nz / 4 as int16), colours
// and triangles sit in GPU memory, made once per scene content; the vertex program transforms, projects and lights
// them as the engine's S3D_SOLIDCOLOR_SCREEN / S3D_SOLIDCOLOR_SHADED_BLENDED(_SCREEN) modes do in fixed point
// (Scene3D.cpp), and a depth buffer replaces the software's face sort. The same scheme as the 3DS (CTR/GpuRender.cpp,
// scene3d.v.pica). In software the Special Stage spent ~13 ms a frame on the CPU on its ~4000 faces.
const char *const kScene3DV =
    "void main(float3 aPosA, float3 aNrmA, float3 aPosB, float3 aNrmB, float4 aColor,\n"
    "          uniform float4 uScreen, uniform float4 uWrow[3], uniform float4 uNrow, uniform float4 uLerp, uniform float4 uScr,\n"
    "          uniform float4 uOrtho, uniform float4 uBand, uniform float4 uLit, uniform float4 uDif, uniform float4 uDifs,\n"
    "          uniform float4 uSpcs, uniform float4 uColor,\n"
    "          out float4 oPos : POSITION, out half4 oColor : TEXCOORD2)\n"
    "{\n"
    "    float4 p = float4(aPosA * uLerp.y + aPosB * uLerp.x, 1.0f);\n"
    "    float3 nr = aNrmA * uLerp.y + aNrmB * uLerp.x;\n"
    "    float3 w = float3(dot(uWrow[0], p), dot(uWrow[1], p), dot(uWrow[2], p));\n"
    "    float h = uOrtho.y * w.z + uOrtho.x;\n"
    "    float px = uScr.x * w.x + uScr.z * h;\n"
    "    float py = uScr.y * w.y + uScr.w * h;\n"
    "    float z = uBand.x + uBand.y * clamp(w.z, uBand.z, uBand.w);\n"
    "    oPos = float4(px * uScreen.x + uScreen.z * h, py * uScreen.y + uScreen.w * h, z * h, h);\n"
    "    float n = dot(uNrow.xyz, nr);\n"
    "    float3 spec = clamp(uSpcs.rgb * (n * abs(n)), 0.0f, 255.0f);\n"
    "    float3 c = lerp(uColor.rgb, aColor.rgb * 255.0f, uColor.w);\n"
    "    float3 col = clamp(spec + c * (uLit.x * n + uDif.rgb) * uDifs.rgb, 0.0f, 255.0f);\n"
    "    oColor = (half4)float4(col * (1.0f / 255.0f), uLit.w);\n"
    "}\n";

struct Model3D {
    Gxm::Block mem; // one block: the frames' vertices, the colours, the triangles
    void *vtx, *col, *idx;
    unsigned vc, idxCount;
    bool tried, ok, colors;
    float radius; // the farthest vertex from the model's origin, any frame (model units)
};
Model3D sModels3D[MODEL_COUNT];
Gxm::Program sScene3D;
struct {
    const SceGxmProgramParameter *screen, *wrow, *nrow, *lerp, *scr, *ortho, *band, *lit, *dif, *difs, *spcs, *color;
} s3P;
bool s3Ready;
unsigned s3Count, s3Index; // CMD_SCENE3D in this frame's stream, and the next one's number

void FreeModels3D()
{
    for (int32 m = 0; m < MODEL_COUNT; ++m) {
        Gxm::Free(sModels3D[m].mem);
        sModels3D[m] = Model3D{};
    }
}

bool EnsureModel3D(unsigned m)
{
    Model3D &g = sModels3D[m];
    if (g.tried)
        return g.ok;
    g.tried               = true;
    const Model &md       = modelList[m];
    const unsigned frames = md.frameCount ? md.frameCount : 1, vc = md.vertCount;
    if (!md.vertices || !md.indices || !vc || !md.indexCount || (md.faceVertCount != 3 && md.faceVertCount != 4)) {
        DEV_LOG("gpu3d: model %u not drawable (vertices %u, indices %u, face size %u)", m, vc, (unsigned)md.indexCount, (unsigned)md.faceVertCount);
        return false;
    }
    const unsigned faces = md.indexCount / md.faceVertCount;
    g.idxCount          = faces * (md.faceVertCount == 4 ? 6 : 3);
    g.colors            = md.flags == 5 && md.colors; // MODEL_USENORMALS | MODEL_USECOLOURS: the software uses them
    const size_t vbytes = ((size_t)vc * frames * 12 + 15) & ~(size_t)15, cbytes = ((size_t)vc * 4 + 15) & ~(size_t)15;
    g.mem = Gxm::Alloc(Gxm::POOL_LPDDR, vbytes + cbytes + (size_t)g.idxCount * 2, SCE_GXM_MEMORY_ATTRIB_READ, "mania_model");
    if (!g.mem.cpu) {
        DEV_LOG("gpu3d: no memory for model %u", m);
        return false;
    }
    g.vtx    = g.mem.cpu;
    g.col    = (uint8 *)g.mem.cpu + vbytes;
    g.idx    = (uint8 *)g.mem.cpu + vbytes + cbytes;
    int16 *v = (int16 *)g.vtx;
    float r2 = 0;
    for (unsigned i = 0; i < vc * frames; ++i) {
        const ModelVertex &mv = md.vertices[i];
        v[i * 6 + 0] = (int16)mv.x, v[i * 6 + 1] = (int16)mv.y, v[i * 6 + 2] = (int16)mv.z;
        v[i * 6 + 3] = (int16)(mv.nx >> 2), v[i * 6 + 4] = (int16)(mv.ny >> 2), v[i * 6 + 5] = (int16)(mv.nz >> 2);
        const float d = (float)mv.x * mv.x + (float)mv.y * mv.y + (float)mv.z * mv.z;
        r2            = d > r2 ? d : r2;
    }
    g.radius = sqrtf(r2);
    uint8 *c = (uint8 *)g.col;
    for (unsigned i = 0; i < vc; ++i) {
        const uint32 rgb = g.colors ? md.colors[i].color : 0xFFFFFF;
        c[i * 4 + 0] = (uint8)(rgb >> 16), c[i * 4 + 1] = (uint8)(rgb >> 8), c[i * 4 + 2] = (uint8)rgb, c[i * 4 + 3] = 0xFF;
    }
    uint16 *o = (uint16 *)g.idx;
    for (unsigned e = 0; e < g.idxCount; ++e) {
        static const uint8 kQuad[6] = { 0, 1, 2, 0, 2, 3 };
        o[e] = md.faceVertCount == 3 ? md.indices[e] : md.indices[(e / 6) * 4 + kQuad[e % 6]];
    }
    g.vc = vc;
    g.ok = true;
    DEV_LOG("gpu3d: model %u on the GPU (%u x %u vertices, %u triangles)", m, vc, frames, g.idxCount / 3);
    return true;
}

bool InitScene3D()
{
    const Gxm::Attr attrs[] = {
        { "aPosA", SCE_GXM_ATTRIBUTE_FORMAT_S16, 3, 0, 0 }, { "aNrmA", SCE_GXM_ATTRIBUTE_FORMAT_S16, 3, 6, 0 },
        { "aPosB", SCE_GXM_ATTRIBUTE_FORMAT_S16, 3, 0, 1 }, { "aNrmB", SCE_GXM_ATTRIBUTE_FORMAT_S16, 3, 6, 1 },
        { "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 0, 2 },
    };
    const uint16_t strides[3] = { 12, 12, 4 };
    if (!Gxm::MakeProgramStreams(sScene3D, "scene3d", kScene3DV, kColorF, attrs, 5, strides, 3))
        return false;
    s3P.screen = Gxm::VertexParam(sScene3D, "uScreen");
    s3P.wrow   = Gxm::VertexParam(sScene3D, "uWrow");
    s3P.nrow   = Gxm::VertexParam(sScene3D, "uNrow");
    s3P.lerp   = Gxm::VertexParam(sScene3D, "uLerp");
    s3P.scr    = Gxm::VertexParam(sScene3D, "uScr");
    s3P.ortho  = Gxm::VertexParam(sScene3D, "uOrtho");
    s3P.band   = Gxm::VertexParam(sScene3D, "uBand");
    s3P.lit    = Gxm::VertexParam(sScene3D, "uLit");
    s3P.dif    = Gxm::VertexParam(sScene3D, "uDif");
    s3P.difs   = Gxm::VertexParam(sScene3D, "uDifs");
    s3P.spcs   = Gxm::VertexParam(sScene3D, "uSpcs");
    s3P.color  = Gxm::VertexParam(sScene3D, "uColor");
    return s3P.screen && s3P.wrow && s3P.nrow && s3P.lerp && s3P.scr && s3P.ortho && s3P.band && s3P.lit && s3P.dif && s3P.difs && s3P.spcs
           && s3P.color;
}

// Whether the scene can be drawn here (checked before anything of the frame is drawn).
bool Scene3DSupported(const Cmd &c, const uint8 *arena)
{
    const GpuScene3D::Head *h = (const GpuScene3D::Head *)(arena + c.arena);
    if (!s3Ready || (h->ink != INK_NONE && h->ink != INK_ALPHA && h->ink != INK_BLEND))
        return false;
    const GpuScene3D::Inst *in = (const GpuScene3D::Inst *)(h + 1);
    for (int32 i = 0; i < h->count; ++i)
        if (in[i].model < 0 || in[i].model >= MODEL_COUNT || !EnsureModel3D((unsigned)in[i].model))
            return false;
    return true;
}

// Depth: each scene of the frame gets its own slice of the depth range, later scenes nearer (the order between scenes and
// the 2D around them stays the software's; inside a scene the depth test replaces the face sort). The slice spans the
// scene's own depth: its instances' Z +- their models' reach.
void EmitScene3D(const Cmd &c, const uint8 *arena)
{
    FlushBatch();
    const GpuScene3D::Head *h  = (const GpuScene3D::Head *)(arena + c.arena);
    const GpuScene3D::Inst *in = (const GpuScene3D::Inst *)(h + 1);
    const unsigned k           = s3Index++;
    if (h->count <= 0)
        return;
    const bool ortho  = h->drawMode == S3D_SOLIDCOLOR_SHADED_BLENDED;
    const bool shaded = h->drawMode == S3D_SOLIDCOLOR_SHADED_BLENDED_SCREEN || ortho;
    float zmin = 1e30f, zmax = -1e30f;
    for (int32 i = 0; i < h->count; ++i) {
        const float sx = in[i].world[8] / 256.0f, sy = in[i].world[9] / 256.0f, sz = in[i].world[10] / 256.0f;
        const float reach = sModels3D[in[i].model].radius * sqrtf(sx * sx + sy * sy + sz * sz), z = (float)in[i].world[11];
        zmin              = z - reach < zmin ? z - reach : zmin;
        zmax              = z + reach > zmax ? z + reach : zmax;
    }
    zmin = zmin < 1.0f && !ortho ? 1.0f : zmin;
    zmax = zmax < zmin + 1.0f ? zmin + 1.0f : zmax;
    // depth (0 near .. 1 far, cleared to 1) of this scene: [lo, lo + width], nearer Z lower; as clip z: 2 d - 1
    const unsigned n  = s3Count ? s3Count : 1;
    const float width = 0.998f / (float)n, lo = (float)(n - 1 - (k < n ? k : n - 1)) * width;
    const float slope = width / (zmax - zmin);
    float band[4]     = { 2.0f * (lo - slope * zmin) - 1.0f, 2.0f * slope, zmin, zmax };

    const float alpha = h->ink == INK_NONE ? 1.0f : h->ink == INK_BLEND ? 0.5f : (h->alpha > 0xFF ? 0xFF : h->alpha < 0 ? 0 : h->alpha) / 255.0f;
    float screen[4]   = { 2.0f / sGameW, -2.0f / sGameH, -1.0f, 1.0f };
    float scr[4], orth[4], lit[4], dif[4], difs[4], spcs[4];
    if (ortho) {
        scr[0] = scr[1] = 1.0f / 256, scr[2] = -(float)h->posX, scr[3] = -(float)h->posY;
        orth[0] = 1, orth[1] = 0;
    }
    else {
        scr[0] = (float)(1 << h->projX), scr[1] = -(float)(1 << h->projY), scr[2] = (float)h->centerX, scr[3] = (float)h->centerY;
        orth[0] = 0, orth[1] = 1;
    }
    orth[2] = orth[3] = 0;
    if (shaded) {
        lit[0] = 1.0f / 1024;
        for (int32 i = 0; i < 3; ++i) {
            dif[i]  = (float)h->diffuse[i];
            difs[i] = 1.0f / (float)(1 << h->diffuseIntensity[i]);
            spcs[i] = 1.0f / (1024.0f * (float)(1 << h->specularIntensity[i]));
        }
    }
    else {
        lit[0] = 0;
        for (int32 i = 0; i < 3; ++i) dif[i] = difs[i] = 1, spcs[i] = 0;
    }
    lit[1] = lit[2] = 0, lit[3] = alpha;
    dif[3] = difs[3] = spcs[3] = 0;

    SceGxmContext *ctx = Gxm::Context();
    SceGxmFragmentProgram *fragment = Gxm::Fragment(sScene3D, Gxm::BLEND_ALPHA);
    if (!fragment)
        return;
    sceGxmSetVertexProgram(ctx, sScene3D.vertex);
    sceGxmSetFragmentProgram(ctx, fragment);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
    // the scene's clip (DrawFace clips to it in software)
    const int32 x0 = c.clip[0] < 0 ? 0 : c.clip[0], y0 = c.clip[1] < 0 ? 0 : c.clip[1];
    const int32 x1 = c.clip[2] > sGameW ? sGameW : c.clip[2], y1 = c.clip[3] > sGameH ? sGameH : c.clip[3];
    const bool clipped = x0 > 0 || y0 > 0 || x1 < sGameW || y1 < sGameH;
    if (x1 <= x0 || y1 <= y0)
        goto restore;
    if (clipped)
        sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, x0 * sScale, y0 * sScale, x1 * sScale - 1, y1 * sScale - 1);

    for (int32 i = 0; i < h->count; ++i) {
        const GpuScene3D::Inst &m = in[i];
        const Model3D &g          = sModels3D[m.model];
        void *buffer              = NULL;
        sceGxmReserveVertexDefaultUniformBuffer(ctx, &buffer);
        float wrow[12], nrow[4], lerp[4], color[4];
        for (int32 r = 0; r < 3; ++r) {
            wrow[r * 4 + 0] = m.world[r * 4 + 0] / 256.0f, wrow[r * 4 + 1] = m.world[r * 4 + 1] / 256.0f;
            wrow[r * 4 + 2] = m.world[r * 4 + 2] / 256.0f, wrow[r * 4 + 3] = (float)m.world[r * 4 + 3];
        }
        nrow[0] = m.normal[3] * 4 / 256.0f, nrow[1] = m.normal[4] * 4 / 256.0f, nrow[2] = m.normal[5] * 4 / 256.0f, nrow[3] = 0;
        const float t = m.animated ? m.timer / 256.0f : 0.0f;
        lerp[0] = t, lerp[1] = 1.0f - t, lerp[2] = lerp[3] = 0;
        color[0] = (float)((m.color >> 16) & 0xFF), color[1] = (float)((m.color >> 8) & 0xFF), color[2] = (float)(m.color & 0xFF);
        color[3] = g.colors ? 1.0f : 0.0f;
        sceGxmSetUniformDataF(buffer, s3P.screen, 0, 4, screen);
        sceGxmSetUniformDataF(buffer, s3P.wrow, 0, 12, wrow);
        sceGxmSetUniformDataF(buffer, s3P.nrow, 0, 4, nrow);
        sceGxmSetUniformDataF(buffer, s3P.lerp, 0, 4, lerp);
        sceGxmSetUniformDataF(buffer, s3P.scr, 0, 4, scr);
        sceGxmSetUniformDataF(buffer, s3P.ortho, 0, 4, orth);
        sceGxmSetUniformDataF(buffer, s3P.band, 0, 4, band);
        sceGxmSetUniformDataF(buffer, s3P.lit, 0, 4, lit);
        sceGxmSetUniformDataF(buffer, s3P.dif, 0, 4, dif);
        sceGxmSetUniformDataF(buffer, s3P.difs, 0, 4, difs);
        sceGxmSetUniformDataF(buffer, s3P.spcs, 0, 4, spcs);
        sceGxmSetUniformDataF(buffer, s3P.color, 0, 4, color);
        const unsigned fa = m.animated ? (unsigned)m.frameA : 0, fb = m.animated ? (unsigned)m.frameB : 0;
        sceGxmSetVertexStream(ctx, 0, (uint8 *)g.vtx + (size_t)fa * g.vc * 12);
        sceGxmSetVertexStream(ctx, 1, (uint8 *)g.vtx + (size_t)fb * g.vc * 12);
        sceGxmSetVertexStream(ctx, 2, g.col);
        sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, g.idx, g.idxCount);
        sStats.faces += g.idxCount / 3;
    }
    if (clipped)
        sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, sPictureW - 1, sPictureH - 1);
restore:
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    ++sStats.batches;
}

// Whether the GPU path draws every command of the stream (before anything is drawn).
bool Supported(const Stream &s)
{
    for (unsigned i = 0; i < s.count; ++i) {
        const Cmd &c = s.cmds[i];
        int32 ink    = INK_NONE;
        switch (c.type) {
            case CMD_LINEBUF:
            case CMD_PALETTE:
            case CMD_FILL:
            case CMD_LAYER: continue;
            case CMD_RECT: ink = c.p[6]; break;
            case CMD_SPRITE: ink = c.p[7]; break;
            case CMD_ROTO:
                ink = c.p[12];
                if (c.p[10] != FLIP_NONE && c.p[10] != FLIP_X) {
                    sReason = GpuRender::REASON_UNSUPPORTED;
                    sReasonName = "ROTO FLIP Y";
                    return false;
                }
                break;
            case CMD_DEFORMED: ink = c.p[1]; break;
            case CMD_FACES:
            case CMD_BLENDED_FACES: ink = c.p[2]; break;
            case CMD_LINE: ink = c.p[6]; break;
            case CMD_CIRCLE: ink = c.p[5]; break;
            case CMD_CIRCLE_OUTLINE: ink = c.p[6]; break;
            case CMD_SCENE3D:
                if (!Scene3DSupported(c, s.arena)) {
                    sReason     = GpuRender::REASON_UNSUPPORTED;
                    sReasonName = "SCENE3D";
                    snprintf(sRefusal, sizeof(sRefusal), "#%u scene 3D", i);
                    return false;
                }
                ++s3Count;
                continue;
            default:
                sReason          = GpuRender::REASON_UNSUPPORTED;
                sStats.unsupportedCmd = c.type;
                sReasonName      = c.type == CMD_LINE ? "LINE" : c.type == CMD_CIRCLE ? "CIRCLE" : c.type == CMD_CIRCLE_OUTLINE ? "CIRCLE OUTLINE"
                                   : c.type == CMD_SCENE3D ? "SCENE3D" : c.type == CMD_FACE ? "FACE" : "UNSUPPORTED";
                snprintf(sRefusal, sizeof(sRefusal), "#%u type %u", i, (unsigned)c.type);
                return false;
        }
        const bool tintOk = sTintReady && (c.type == CMD_RECT || c.type == CMD_CIRCLE || c.type == CMD_CIRCLE_OUTLINE);
        if ((ink == INK_TINT && !tintOk) || (!sMaskReady && (ink == INK_MASKED || ink == INK_UNMASKED))) {
            sReason     = GpuRender::REASON_INK;
            sReasonName = ink == INK_TINT ? "INK TINT" : ink == INK_MASKED ? "INK MASKED" : "INK UNMASKED";
            snprintf(sRefusal, sizeof(sRefusal), "#%u type %u ink %d", i, (unsigned)c.type, (int)ink);
            return false;
        }
    }
    return true;
}

// The 8 banks as a 256x8 RGBA texture in this frame's memory.
SceGxmTexture *PaletteTexture(const uint16 (*pal)[256])
{
    uint32 *data = (uint32 *)Gxm::FrameAlloc(256 * PALETTE_BANK_COUNT * 4, 128);
    SceGxmTexture *tex = (SceGxmTexture *)Gxm::FrameAlloc(sizeof(SceGxmTexture));
    if (!data || !tex)
        return NULL;
    for (int32 b = 0; b < PALETTE_BANK_COUNT; ++b)
        for (int32 i = 0; i < 256; ++i) {
            const uint16 c          = pal[b][i];
            data[b * 256 + i] = 0xFF000000u | ((uint32)Expand5(c & 31) << 16) | ((uint32)Expand6((c >> 5) & 63) << 8) | Expand5(c >> 11);
        }
    InitIndexTexture(tex, data, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 256, PALETTE_BANK_COUNT, 256 * 4);
    return tex;
}

SceGxmTexture *LineTexture(const uint8 *banks)
{
    uint8 *data        = (uint8 *)Gxm::FrameAlloc(kLinesW, 128);
    SceGxmTexture *tex = (SceGxmTexture *)Gxm::FrameAlloc(sizeof(SceGxmTexture));
    if (!data || !tex)
        return NULL;
    memset(data, 0, kLinesW);
    for (int32 i = 0; i < SCREEN_YMAX; ++i) data[i] = banks[i] & 7;
    InitIndexTexture(tex, data, SCE_GXM_TEXTURE_FORMAT_U8_111R, kLinesW, 1, kLinesW);
    return tex;
}

Gxm::Program *ProgramFor(const char *name, Gxm::Program &program, Params &params, const char *fragment, const char *vertex = kVertex)
{
    const Gxm::Attr attrs[] = {
        { "aPos", SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0 },
        { "aUv", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 12 },
        { "aBounds", SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 20 },
        { "aColor", SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 36 },
    };
    if (!Gxm::MakeProgram(program, name, vertex, fragment, attrs, 4, sizeof(Vertex)))
        return NULL;
    params.screen = Gxm::VertexParam(program, "uScreen");
    params.a      = NULL;
    params.b      = NULL;
    params.mask   = NULL;
    params.vert   = NULL;
    return params.screen ? &program : NULL;
}

} // namespace

// ---------------------------------------------------------------- public

bool GpuRender::VitaReady() { return sReady; }

bool GpuRender::VitaInit()
{
    if (sReady)
        return true;
    if (!ProgramFor("sheet", sSheet, sSheetP, kSheetF) || !ProgramFor("layer", sLayer, sLayerP, kLayerF) || !ProgramFor("color", sColor, sColorP, kColorF))
        return false;
    sSheetP.a = Gxm::FragmentParam(sSheet, "uSheet");
    sLayerP.a = Gxm::FragmentParam(sLayer, "uWrap");
    sLayerP.b = Gxm::FragmentParam(sLayer, "uLayout");
    if (!sSheetP.a || !sLayerP.a || !sLayerP.b) {
        DEV_LOG("gpurender: uniforms not found");
        return false;
    }
    // the opaque tiles' program: optional (without it no depth frames)
    if (ProgramFor("layeropaque", sLayerOpaque, sLayerOpaqueP, kLayerOpaqueF)) {
        sLayerOpaqueP.a   = Gxm::FragmentParam(sLayerOpaque, "uWrap");
        sLayerOpaqueP.b   = Gxm::FragmentParam(sLayerOpaque, "uLayout");
        sLayerOpaqueReady = sLayerOpaqueP.a && sLayerOpaqueP.b;
    }
    memset(sOpaqueDirty, 0xFF, sizeof(sOpaqueDirty));
    // the tile quads' programs: optional (without them the layers draw as layer boxes)
    sTileReady = ProgramFor("tile", sTile, sTileP, kTileF) && ProgramFor("tileopaque", sTileOpaqueProg, sTileOpaqueProgP, kTileOpaqueF);
    sTileVReady = sTileReady && ProgramFor("tilev", sTileV, sTileVP, kTileVF, kTileV)
                  && ProgramFor("tileopaquev", sTileOpaqueV, sTileOpaqueVP, kTileOpaqueVF, kTileV);
    if (ProgramFor("wave", sWaveProg, sWaveProgP, kWaveF, kWaveV)
        && ProgramFor("waveopaque", sWaveOpaqueProg, sWaveOpaqueProgP, kWaveOpaqueF, kWaveV)) {
        sWaveProgP.vert       = Gxm::VertexParam(sWaveProg, "uWinV");
        sWaveOpaqueProgP.vert = Gxm::VertexParam(sWaveOpaqueProg, "uWinV");
        sWaveReady            = sWaveProgP.vert && sWaveOpaqueProgP.vert;
    }
    DEV_LOG("gpurender: tile quads %s", sTileReady ? "ready" : "off (no program)");
    // the rotozoom layers' flat windows: optional too
    if (ProgramFor("flat", sFlatProg, sFlatProgP, kFlatF, kFlatV)) {
        sFlatProgP.vert = Gxm::VertexParam(sFlatProg, "uWinV");
        sFlatReady      = sFlatProgP.vert != NULL;
    }
    if (ProgramFor("flatopaque", sFlatOpaqueProg, sFlatOpaqueProgP, kFlatOpaqueF, kFlatV)) {
        sFlatOpaqueProgP.vert = Gxm::VertexParam(sFlatOpaqueProg, "uWinV");
        sFlatOpaqueReady      = sFlatOpaqueProgP.vert != NULL;
    }
    if (ProgramFor("flatold", sFlatOld, sFlatOldP, kFlatOldF))
        sFlatOldP.a = Gxm::FragmentParam(sFlatOld, "uWin");
    DEV_LOG("gpurender: flat windows %s", sFlatReady ? "ready" : "off (no program)");
    // the deformed sprites in one box: optional (without it a box a line)
    if (ProgramFor("deform", sDeformProg, sDeformProgP, kDeformF)) {
        sDeformProgP.a = Gxm::FragmentParam(sDeformProg, "uSheet");
        sDeformReady   = sDeformProgP.a != NULL;
    }
    if (sDeformReady && ProgramFor("deformsolid", sDeformSolidProg, sDeformSolidProgP, kDeformSolidF)) {
        sDeformSolidProgP.a = Gxm::FragmentParam(sDeformSolidProg, "uSheet");
        sDeformSolidReady   = sDeformSolidProgP.a != NULL;
    }
    DEV_LOG("gpurender: deformed sprites %s", sDeformReady ? "in one box" : "a box a line (no program)");
    // the masked inks' compare program: optional (without it masked frames go to the software renderer)
    if (ProgramFor("picturecmp", sPictureCmp, sPictureCmpP, kPictureCmpF)) {
        sPictureCmpP.a    = Gxm::FragmentParam(sPictureCmp, "uInv");
        sPictureCmpP.mask = Gxm::FragmentParam(sPictureCmp, "uMask");
        sMaskReady        = sPictureCmpP.a && sPictureCmpP.mask;
    }
    DEV_LOG("gpurender: masked inks %s", sMaskReady ? "on the GPU" : "in software (no compare program)");
    // the tint program: optional too
    if (ProgramFor("picturetint", sPictureTint, sPictureTintP, kPictureTintF)) {
        sPictureTintP.a = Gxm::FragmentParam(sPictureTint, "uInv");
        sTintReady      = sPictureTintP.a != NULL;
    }
    DEV_LOG("gpurender: tint ink %s", sTintReady ? "on the GPU" : "in software (no tint program)");
    s3Ready = InitScene3D();
    DEV_LOG("gpurender: 3D scenes %s", s3Ready ? "on the GPU" : "in software (no program)");

    // the picture: as wide as the screens (up to the widest scaling's 960), a 32-pixel aligned stride
    sPictureW = sGameW = screens[0].size.x;
    sPictureH = sGameH = screens[0].size.y;
    sPictureStride = (kPictureMaxW + 31) & ~31;
    sPictureMem    = Gxm::Alloc(Gxm::POOL_CDRAM, (size_t)sPictureStride * kPictureMaxH * 4, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE,
                                "mania_picture");
    if (!sPictureMem.cpu)
        return false;
    memset(sPictureMem.cpu, 0, (size_t)sPictureStride * kPictureMaxH * 4);
    if (!SetPictureSize(sPictureW, sPictureH, 1))
        return false;
    {
        const int32 stride = (kUiW + 31) & ~31;
        sUiMem             = Gxm::Alloc(Gxm::POOL_CDRAM, (size_t)stride * kUiH * 4, SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE, "mania_ui");
        if (sUiMem.cpu) {
            memset(sUiMem.cpu, 0, (size_t)stride * kUiH * 4);
            sceGxmColorSurfaceInit(&sUiSurface, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, kUiW, kUiH, stride, sUiMem.cpu);
            sceGxmTextureInitLinearStrided(&sUiTex, sUiMem.cpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, kUiW, kUiH, stride * 4);
            sUiReady = Gxm::RenderTarget(kUiW, kUiH) != NULL;
        }
        DEV_LOG("gpurender: UI layer %s", sUiReady ? "ready" : "not available");
    }

    for (int32 c = 0; c < 2; ++c) {
        sTiles[c].block = Gxm::Alloc(Gxm::POOL_LPDDR, 1024 * 1024, SCE_GXM_MEMORY_ATTRIB_READ, "mania_tileset");
        if (!sTiles[c].block.cpu)
            return false;
        memset(sTiles[c].block.cpu, 0, 1024 * 1024);
        SceGxmTexture *tex = &sTiles[c].tex;
        sceGxmTextureInitTiled(tex, sTiles[c].block.cpu, SCE_GXM_TEXTURE_FORMAT_U8_111R, 1024, 1024, 1);
        sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        memset(sTiles[c].dirty, 0xFF, sizeof(sTiles[c].dirty));
    }

    sConstLines = Gxm::Alloc(Gxm::POOL_LPDDR, kLinesW * PALETTE_BANK_COUNT, SCE_GXM_MEMORY_ATTRIB_READ, "mania_lines");
    if (!sConstLines.cpu)
        return false;
    for (int32 b = 0; b < PALETTE_BANK_COUNT; ++b) {
        uint8 *row = (uint8 *)sConstLines.cpu + b * kLinesW;
        memset(row, b, kLinesW);
        InitIndexTexture(&sConstLineTex[b], row, SCE_GXM_TEXTURE_FORMAT_U8_111R, kLinesW, 1, kLinesW);
    }
    sReady = true;
    DEV_LOG("gpurender: ready, picture %dx%d", sPictureW, sPictureH);
    return true;
}

SceGxmTexture *GpuRender::VitaPicture() { return &sPictureTex; }

void GpuRender::VitaPictureSize(int32 *w, int32 *h) { *w = sPictureW, *h = sPictureH; }

SceGxmTexture *GpuRender::VitaUiPicture() { return sUiDrawn ? &sUiTex : NULL; }

void GpuRender::VitaUiFade(float keep[3], float add[3])
{
    for (int32 k = 0; k < 3; ++k) keep[k] = sUiKeep[k], add[k] = sUiAdd[k];
}

void GpuRender::VitaReadPicture(uint16 *out, int32 pitch)
{
    const uint32 *src = (const uint32 *)sPictureMem.cpu;
    for (int32 y = 0; y < sGameH; ++y)
        for (int32 x = 0; x < sGameW; ++x) {
            const uint32 c   = src[y * sScale * sPictureStride + x * sScale]; // (a larger picture: one pixel of each game pixel)
            out[y * pitch + x] = (uint16)(((c & 0xF8) << 8) | ((c >> 5) & 0x7E0) | ((c >> 19) & 0x1F));
        }
}

// The UI layer: the commands marked `ui`, in their order, on a 424x240 game (sGameW/H) cleared to transparent. The palette
// and line-bank commands are followed through the whole stream (the stage's change them too). Masked and tint inks need
// the picture under them: none of the UI layer's draws use them (a tint over the whole screen is the stage's: GpuFrame).
void RenderUi(const GpuFrame::Stream &stream)
{
    if (!sUiReady)
        return;
    const int32 gameW = sGameW, gameH = sGameH, scale = sScale;
    const float half = sHalf;
    sGameW = kUiW, sGameH = kUiH, sScale = 1, sHalf = 0.5f;
    Gxm::Target t;
    t.color  = &sUiSurface;
    t.depth  = Gxm::DepthSurface();
    t.width  = kUiW;
    t.height = kUiH;
    Gxm::BeginScene(t);
    SceGxmContext *ctx = Gxm::Context();
    Gxm::SetViewport(0, 0, (float)kUiW, (float)kUiH);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, kUiW - 1, kUiH - 1);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sDepth = 0.5f, sSpanMode = 0, sInkMask = 0, sInkTint = false;
    const int16 full[4]  = { 0, 0, (int16)kUiW, (int16)kUiH };
    const uint8 clear[4] = { 0, 0, 0, 0 };
    ColorRect(Gxm::BLEND_OPAQUE, 0, 0, (float)kUiW, (float)kUiH, full, clear);
    static bool loggedInk;
    for (int32 k = 0; k < 3; ++k) sUiKeep[k] = 1.0f, sUiAdd[k] = 0.0f;
    for (unsigned i = 0; i < stream.count && !sOutOfMemory; ++i) {
        const Cmd &c = stream.cmds[i];
        if (c.type == CMD_FILL && c.kind == 1) {
            // a screen fill of the UI classes (drawn on the stage by the main pass): dst * (1 - a) + colour * a
            uint8 rgb[3];
            Quantize((uint32)c.p[0], rgb);
            for (int32 k = 0; k < 3; ++k) {
                const int32 a  = c.p[1 + k] < 0 ? 0 : c.p[1 + k] > 255 ? 255 : c.p[1 + k];
                const float af = a / 255.0f;
                sUiKeep[k] *= 1.0f - af;
                sUiAdd[k] = sUiAdd[k] * (1.0f - af) + rgb[k] / 255.0f * af;
            }
            continue;
        }
        if (c.type == CMD_LINEBUF || c.type == CMD_PALETTE) {
            SceGxmTexture *tex = c.type == CMD_LINEBUF ? LineTexture(stream.arena + c.arena)
                                                       : PaletteTexture((const uint16(*)[256])(stream.arena + c.arena));
            if (!tex)
                sOutOfMemory = true;
            else if (c.type == CMD_LINEBUF)
                sLineTex = tex, sLineData = stream.arena + c.arena;
            else
                sPalTex = tex, sPalData = (const uint16(*)[256])(stream.arena + c.arena);
            continue;
        }
        if (!c.ui)
            continue;
        const int32 ink = CmdInk(c);
        if (ink == INK_MASKED || ink == INK_UNMASKED || ink == INK_TINT) {
            if (!loggedInk) {
                loggedInk = true;
                DEV_LOG("gpurender: UI layer: command type %d with ink %d not drawn", (int)c.type, (int)ink);
            }
            continue;
        }
        sInkMask = 0, sInkTint = false;
        switch (c.type) {
            case CMD_FILL: EmitFill(c); break;
            case CMD_RECT: EmitRect(c); break;
            case CMD_SPRITE: EmitSprite(c); break;
            case CMD_ROTO: EmitRoto(c); break;
            case CMD_DEFORMED: EmitDeformed(c, stream.arena); break;
            case CMD_FACES: EmitFaces(c, stream.arena, false); break;
            case CMD_BLENDED_FACES: EmitFaces(c, stream.arena, true); break;
            case CMD_LINE: EmitLine(c); break;
            case CMD_CIRCLE: EmitRing(c, c.p[0], c.p[1], 0, c.p[2], (uint32)c.p[3], c.p[4], c.p[5], c.p[6] != 0); break;
            case CMD_CIRCLE_OUTLINE: EmitRing(c, c.p[0], c.p[1], c.p[2], c.p[3], (uint32)c.p[4], c.p[5], c.p[6], c.p[7] != 0); break;
            default: break;
        }
    }
    FlushBatch();
    Gxm::EndScene();
    sGameW = gameW, sGameH = gameH, sScale = scale, sHalf = half;
    sUiDrawn = !sOutOfMemory;
}

bool GpuRender::Render(const GpuFrame::Stream &stream)
{
    sReason     = REASON_OK;
    sReasonName = NULL;
    if (!sReady) {
        sReason     = REASON_NO_GPU;
        sReasonName = "NO GPU";
        return false;
    }
    int32 scale = Port::pictureScale < 1 ? 1 : Port::pictureScale;
    if (screens[0].size.x * scale > kPictureMaxW || screens[0].size.y * scale > kPictureMaxH)
        scale = 1;
    if ((screens[0].size.x != sGameW || screens[0].size.y != sGameH || scale != sScale)
        && !SetPictureSize(screens[0].size.x, screens[0].size.y, scale)) {
        sReason     = REASON_NO_GPU;
        sReasonName = "PICTURE SIZE";
        return false;
    }
    // (before Supported: it makes the 3D models of the new content)
    if (sContentVersion != GpuFrame::contentVersion) {
        sContentVersion = GpuFrame::contentVersion;
        DropContent();
    }
    s3Count = s3Index = 0;
    if (!Supported(stream))
        return false;

    // the tile-map rows the engine wrote since the last frame are stale in both copies of every map
    for (int32 i = 0; i < LAYER_COUNT; ++i) {
        if (layoutDirtyLo[i] >= layoutDirtyHi[i])
            continue;
        LayoutTex &l = sLayouts[i];
        for (int32 c = 0; c < 2; ++c) {
            l.dirtyLo[c] = layoutDirtyLo[i] < l.dirtyLo[c] ? layoutDirtyLo[i] : l.dirtyLo[c];
            l.dirtyHi[c] = layoutDirtyHi[i] > l.dirtyHi[c] ? layoutDirtyHi[i] : l.dirtyHi[c];
        }
        FlatRowsChanged(i, layoutDirtyLo[i], layoutDirtyHi[i]);
        RotoRowsChanged(i, layoutDirtyLo[i], layoutDirtyHi[i]);
        layoutDirtyLo[i] = 1 << 16;
        layoutDirtyHi[i] = 0;
    }

    // this frame's vertex and index memory
    sVertCap  = 64000; // (tile quads: up to ~2000 a screen-filling layer at 960x544)
    sIndexCap = 96000;
    sVerts    = (Vertex *)Gxm::FrameAlloc(sVertCap * sizeof(Vertex), 64);
    sIndices  = (uint16 *)Gxm::FrameAlloc(sIndexCap * sizeof(uint16), 64);
    if (!sVerts || !sIndices) {
        sReason     = REASON_QUAD_LIMIT;
        sReasonName = "NO MEMORY";
        return false;
    }
    sVertUsed = sIndexUsed = 0;
    sBatchOpen             = false;
    sOutOfMemory           = false;
    sStats.batches = sStats.faces = 0;
    sDepth = 0.5f, sSpanMode = 0;
    ++sFlatFrame;

    sTilesTex = Tileset();
    sPalData  = stream.basePalette ? stream.basePalette : (const uint16(*)[256])fullPalette;
    sLineData = gfxLineBuffer;
    sPalTex   = PaletteTexture(sPalData);
    sLineTex  = LineTexture(gfxLineBuffer);
    if (!sPalTex || !sLineTex) {
        sReason     = REASON_QUAD_LIMIT;
        sReasonName = "NO MEMORY";
        return false;
    }

    SceGxmTexture *const startPal = sPalTex, *const startLines = sLineTex;
    const uint16(*const startPalData)[256] = sPalData;
    const uint8 *const startLineData       = sLineData;
    bool hasUi                             = false;

    sWaveLayers = 0;
    Gxm::Target target;
    target.color  = &sPictureSurface;
    target.depth  = Gxm::DepthSurface(); // the stencil of mask frames; cleared at every scene start
    target.width  = sPictureW;
    target.height = sPictureH;
    BeginPictureScene(target);
    sStencilStale = true;
    sPictureStale = true;
    sTintTable    = NULL;

    // A depth frame. Opaque tiles were most of the layers' pixels and every layer pixel runs the layer program (four
    // texture reads): with depth the GPU shades only the nearest opaque one, and drops the farther tiles and sprites.
    // Only the commands before the first masked or tint ink or 3D scene take part (depthEnd); the layers after it draw all
    // their tiles, with no depth test. A masked or tint ink closes the scene to read the picture, which must then hold just what was
    // drawn before it, and the new scene has no depth (Studiopolis' screens come after all its layers). The 3D scenes
    // keep depths 0 .. 0.998 (EmitScene3D); the commands' depths are above, so the first scene draws over all of them,
    // and EmitScene3D leaves the depth test off (the Special Stage's sky and clouds come before its models).
    SceGxmTexture *cmdTex[256]; // the line banks and palettes of the frame, made by the first pass
    unsigned texCount = 0, texUsed = 0, depthEnd = stream.count;
    bool depthFrame = VitaDev::layerDepth && VitaDev::layerSpans && VitaDev::drawLayers && sLayerOpaqueReady;
    for (unsigned i = 0; i < stream.count && depthFrame; ++i) {
        const Cmd &c    = stream.cmds[i];
        const int32 ink = CmdInk(c);
        if (!c.ui && (c.type == CMD_SCENE3D || ink == INK_MASKED || ink == INK_UNMASKED || ink == INK_TINT) && depthEnd == stream.count)
            depthEnd = i;
        else if ((c.type == CMD_LINEBUF || c.type == CMD_PALETTE) && ++texCount > 256)
            depthFrame = false;
    }
    if (!depthEnd)
        depthFrame = false;
    const float depthStep = 0.004f / (float)(stream.count + 1); // clip z 1 - 0.004 .. 1: depth 0.998 .. 1
    if (depthFrame) {
        SceGxmContext *ctx = Gxm::Context();
        sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS);
        sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
        SceGxmTexture *pal = sPalTex, *lines = sLineTex;
        const uint16(*palData)[256] = sPalData;
        const uint8 *lineData       = sLineData;
        texCount           = 0;
        struct First {
            unsigned cmd;
            SceGxmTexture *lines, *pal;
            const uint8 *lineData;
            const uint16 (*palData)[256];
        };
        const unsigned kFirstMax = 256; // (a layer is a command a frame: at most LAYER_COUNT)
        First first[kFirstMax];
        unsigned firstCount = 0;
        sSpanMode          = 1;
        for (unsigned i = 0; i < stream.count && !sOutOfMemory; ++i) {
            const Cmd &c = stream.cmds[i];
            if (c.type == CMD_LINEBUF || c.type == CMD_PALETTE) {
                SceGxmTexture *t = c.type == CMD_LINEBUF ? LineTexture(stream.arena + c.arena)
                                                         : PaletteTexture((const uint16(*)[256])(stream.arena + c.arena));
                cmdTex[texCount++] = t;
                if (!t)
                    sOutOfMemory = true;
                else if (c.type == CMD_LINEBUF)
                    sLineTex = t, sLineData = stream.arena + c.arena;
                else
                    sPalTex = t, sPalData = (const uint16(*)[256])(stream.arena + c.arena);
            }
            else if (c.type == CMD_LAYER && i < depthEnd
                     && (c.kind == LAYER_HSCROLL || c.kind == LAYER_BASIC || (c.kind == LAYER_ROTOZOOM && VitaDev::rotoDepth))) {
                // drawn after this loop: the rotozoom layers first (their discards settle before the tiles they
                // cover arrive), then the others
                if (firstCount < kFirstMax)
                    first[firstCount++] = { i, sLineTex, sPalTex, sLineData, sPalData };
            }
        }
        for (int32 roto = 1; roto >= 0; --roto)
            for (unsigned k = 0; k < firstCount; ++k) {
                const Cmd &c = stream.cmds[first[k].cmd];
                if ((c.kind == LAYER_ROTOZOOM) != (roto != 0))
                    continue;
                sLineTex = first[k].lines, sPalTex = first[k].pal;
                sLineData = first[k].lineData, sPalData = first[k].palData;
                sDepth       = 1.0f - (float)(first[k].cmd + 1) * depthStep;
                sRotoDiscard = roto && !RotoOpaque(c)
                               && !((VitaDev::forceOpaque >> ((const TileLayer *)(uintptr_t)c.p[0] - tileLayers)) & 1); // (debug)
                EmitLayer(c, stream.arena);
                sRotoDiscard = false;
            }
        FlushBatch();
        if (VitaDev::cmdStats)
            VitaDev::Log("cmdstats: first pass: quads %u, batches %u", sVertUsed / 4, sStats.batches);
        sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        sPalTex = pal, sLineTex = lines;
        sPalData = palData, sLineData = lineData;
        sSpanMode = 2;
    }
    static int32 lastDepthFrame = -1;
    const int32 depthState      = !depthFrame ? 0 : depthEnd < stream.count ? 1 : 2;
    if (lastDepthFrame != depthState) {
        lastDepthFrame = depthState;
        DEV_LOG("gpurender: depth frames %s", depthState == 2 ? "on" : depthState ? "on up to a masked ink" : "off");
    }

    const unsigned stencilsBefore = sStencilCount, tintBefore = sTintBreakCount;
    unsigned byType[CMD_TYPES_MAX] = {}, byInk[8] = {}, byKind[8] = {};
    for (unsigned i = 0; i < stream.count && !sOutOfMemory; ++i) {
        const Cmd &c = stream.cmds[i];
        sInkMask     = 0;
        sInkTint     = false; // (a fill sets no ink: after a tint draw it was drawn as one)
        if (c.ui && c.type != CMD_LINEBUF && c.type != CMD_PALETTE) {
            hasUi = true; // (RenderUi)
            continue;
        }
        if (VitaDev::cmdStats) {
            if (c.type == CMD_LAYER || c.type == CMD_SCENE3D)
                VitaDev::Log("cmdstats: command %u type %d kind %d layer %d, roto opaque %d (%d transparent entries)", i, (int)c.type, (int)c.kind,
                             c.type == CMD_LAYER ? (int)((const TileLayer *)(uintptr_t)c.p[0] - tileLayers) : -1,
                             c.type == CMD_LAYER && c.kind == LAYER_ROTOZOOM ? (int)RotoOpaque(c) : -1,
                             c.type == CMD_LAYER ? sRotoOpacity[(const TileLayer *)(uintptr_t)c.p[0] - tileLayers].total : -1);
            ++byType[c.type < CMD_TYPES_MAX ? c.type : 0];
            ++byInk[CmdInk(c) & 7];
            if (c.type == CMD_LAYER)
                ++byKind[c.kind & 7];
        }
        if (depthFrame) {
            sDepth = 1.0f - (float)(i + 1) * depthStep;
            if (i == depthEnd)
                sSpanMode = 0; // (MakeStencil's new scene and EmitScene3D turn the depth test off)
        }
        const int32 ink = CmdInk(c);
        if (sMaskReady) {
            if (ink == INK_MASKED || ink == INK_UNMASKED) {
                if (sStencilStale && !((VitaDev::skipCmdTypes >> 31) & 1)) // (debug: skipcmds bit 31, no stencil)
                    MakeStencil(target);
            }
            else if (c.type != CMD_LINEBUF && c.type != CMD_PALETTE)
                sStencilStale = true;
        }
        if (ink == INK_TINT && sTintReady)
            PrepareTint(target);
        if (c.type != CMD_LINEBUF && c.type != CMD_PALETTE)
            sPictureStale = true;
        if ((VitaDev::skipCmdTypes >> c.type) & 1)
            continue;
        switch (c.type) {
            case CMD_LINEBUF: {
                SceGxmTexture *t = depthFrame ? cmdTex[texUsed++] : LineTexture(stream.arena + c.arena);
                if (t)
                    sLineTex = t, sLineData = stream.arena + c.arena;
                else
                    sOutOfMemory = true;
                break;
            }
            case CMD_PALETTE: {
                SceGxmTexture *t = depthFrame ? cmdTex[texUsed++] : PaletteTexture((const uint16(*)[256])(stream.arena + c.arena));
                if (t)
                    sPalTex = t, sPalData = (const uint16(*)[256])(stream.arena + c.arena);
                else
                    sOutOfMemory = true;
                break;
            }
            case CMD_FILL: EmitFill(c); break;
            case CMD_RECT: EmitRect(c); break;
            case CMD_SPRITE:
                if (VitaDev::drawSprites)
                    EmitSprite(c);
                break;
            case CMD_ROTO: EmitRoto(c); break;
            case CMD_DEFORMED: EmitDeformed(c, stream.arena); break;
            case CMD_LAYER:
                if (depthFrame && c.kind == LAYER_ROTOZOOM && i < depthEnd && VitaDev::rotoDepth)
                    break; // (drawn in the first pass)
                if (VitaDev::drawLayers && !((VitaDev::skipLayerKinds >> c.kind) & 1))
                    EmitLayer(c, stream.arena);
                break;
            case CMD_FACES: EmitFaces(c, stream.arena, false); break;
            case CMD_BLENDED_FACES: EmitFaces(c, stream.arena, true); break;
            case CMD_LINE: EmitLine(c); break;
            case CMD_SCENE3D: EmitScene3D(c, stream.arena); break;
            case CMD_CIRCLE: EmitRing(c, c.p[0], c.p[1], 0, c.p[2], (uint32)c.p[3], c.p[4], c.p[5], c.p[6] != 0); break;
            case CMD_CIRCLE_OUTLINE: EmitRing(c, c.p[0], c.p[1], c.p[2], c.p[3], (uint32)c.p[4], c.p[5], c.p[6], c.p[7] != 0); break;
            default: break;
        }
        if (VitaDev::cmdStats && c.type == CMD_LAYER)
            VitaDev::Log("cmdstats: after command %u: quads %u, batches %u", i, sVertUsed / 4, sStats.batches);
    }
    if (VitaDev::testFill) {
        // debug: full-picture colour boxes over the frame, opaque (low byte) and blended (next byte): the fill's cost
        FlushBatch();
        SceGxmContext *ctx = Gxm::Context();
        sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        const int16 full[4] = { 0, 0, (int16)sGameW, (int16)sGameH };
        for (int32 k = 0; k < 2; ++k) {
            Batch fb;
            memset(&fb, 0, sizeof(fb));
            fb.program         = &sColor;
            fb.blend           = k ? Gxm::BLEND_ALPHA : Gxm::BLEND_OPAQUE;
            const uint8 col[4] = { (uint8)(k ? 255 : 40), 40, 40, (uint8)(k ? 8 : 255) };
            for (int32 n = (VitaDev::testFill >> (8 * k)) & 0xFF; n > 0; --n)
                Box(fb, 0, 0, full[2], full[3], full, 0, 0, kZero2, kZero2, kZero2, kNoBounds, col);
        }
    }
    FlushBatch();
    Gxm::EndScene();
    sUiDrawn = false;
    if (hasUi && !sOutOfMemory) {
        sPalTex = startPal, sLineTex = startLines, sPalData = startPalData, sLineData = startLineData;
        RenderUi(stream);
    }
    if (VitaDev::cmdStats) {
        VitaDev::cmdStats = false;
        VitaDev::DumpLayers();
        VitaDev::Log("cmdstats: scene folder %s", sceneInfo.listData[sceneInfo.listPos].folder);
        for (int32 l = 0; l < LAYER_COUNT; ++l) {
            const TileLayer &t = tileLayers[l];
            if (t.layout && t.xsize && t.ysize)
                VitaDev::Log("cmdstats: layer %d type %d %dx%d tiles, group %d, parallax y %d, scroll %d speed %d, %d scroll infos, callback %d",
                             (int)l, (int)t.type, (int)t.xsize, (int)t.ysize, (int)t.drawGroup[0], (int)t.parallaxFactor, (int)t.scrollPos,
                             (int)t.scrollSpeed, (int)t.scrollInfoCount, t.scanlineCallback != NULL);
        }
        char t[160];
        int n = 0;
        for (unsigned k = 0; k < CMD_TYPES_MAX; ++k)
            n += snprintf(t + n, sizeof(t) - n, " %u", byType[k]);
        VitaDev::Log("cmdstats: %u commands, by type%s; ink %u %u %u %u %u %u %u %u; layer kinds %u %u %u %u; stencils %u, tint breaks %u, "
                     "quads %u, batches %u, depth frame %d up to %u, waved layers %u",
                     stream.count, t, byInk[0], byInk[1], byInk[2], byInk[3], byInk[4], byInk[5], byInk[6], byInk[7], byKind[0], byKind[1],
                     byKind[2], byKind[3], sStencilCount - stencilsBefore, sTintBreakCount - tintBefore, sVertUsed / 4, sStats.batches, (int)depthFrame, depthEnd, sWaveLayers);
    }
    sDepth       = 0.5f;
    sSpanMode    = 0;
    sStats.quads = sVertUsed / 4;
    if (sOutOfMemory) {
        sReason     = REASON_QUAD_LIMIT;
        sReasonName = "QUAD LIMIT";
        return false; // the picture is half drawn: the software replays the frame and that is shown instead
    }
    return true;
}

const GpuRender::Stats &GpuRender::GetStats()
{
    sStats.reason = sReason;
    return sStats;
}

const char *GpuRender::ReasonName() { return sReasonName; }
const char *GpuRender::LastRefusal() { return sRefusal; }

#endif
