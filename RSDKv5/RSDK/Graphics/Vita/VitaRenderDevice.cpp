// Included by Graphics/Drawing.cpp (RETRO_RENDERDEVICE_VITA).

#include "RSDK/Graphics/CTR/GpuFrame.hpp"
#include "RSDK/Graphics/Vita/GpuRenderVita.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Net/NetPlay.hpp"

#include <psp2/display.h>
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>


unsigned long long RenderDevice::targetFreq = 0;
unsigned long long RenderDevice::curTicks   = 0;
unsigned long long RenderDevice::prevTicks  = 0; // the next pass's time (UpdateFPSCap)
static bool sSkipThisPass;
static int32 sSkipRun;
static unsigned sSkipped; // passes not drawn in the perf line's window

namespace
{

// The game's picture: as wide as the screen's aspect asks at 240 lines (960x544 -> 424x240), as the SDL2 device chose;
// the pixel-perfect scalings with WIDE VIEW ON make the stages larger (Port::GameSize: 960x544 shown 1:1, 480x272 shown
// 2x); with WIDE VIEW OFF the 424x240 picture is shown 1:1 or 2x in the middle (Port::PictureRect).
const int32 kGameW = 424;
const int32 kGameH = SCREEN_YSIZE;

bool sGpu; // the shader programs are there: the GPU draws and presents

// ---- GPU presentation: a textured quad over the display, sampled "sharp bilinear" (whole texels, a one-pixel blend
// at their edges) so the 2.26x scale keeps the pixels even.
const char *const kPresentV = "void main(float2 aPos, float2 aUv, out float4 oPos : POSITION, out float2 oUv : TEXCOORD0)\n"
                              "{\n"
                              "    oPos = float4(aPos, 0.5f, 1.0f);\n"
                              "    oUv  = aUv;\n"
                              "}\n";
const char *const kPresentF = "half4 main(float2 vUv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, uniform float4 uSize, uniform float4 uSharp,\n"
                              "            uniform float4 uMul) : COLOR\n"
                              "{\n"
                              "    if (any(vUv < 0.0f) || any(vUv > 1.0f))\n"
                              "        return half4(0, 0, 0, 1);\n"
                              "    float2 t = vUv * uSize.xy - 0.5f;\n"
                              "    float2 i = floor(t);\n"
                              "    float2 f = clamp((t - i - 0.5f) * uSharp.xy + 0.5f, 0.0f, 1.0f);\n"
                              "    half4 c = tex2D(tex, (i + f + 0.5f) * uSize.zw);\n"
                              "    return half4(c.rgb * (half3)uMul.rgb, 1);\n"
                              "}\n";

// The picture at 1:1 or 2:1 (the PIXEL PERFECT scalings on a stage): a plain copy, point sampled. The sharp-bilinear
// program cost 3.6 ms of GPU time a frame at 960x544 (its arithmetic, not the filtering), this one ~0.6 ms.
const char *const kCopyF = "half4 main(float2 vUv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, uniform float4 uMul) : COLOR\n"
                           "{\n"
                           "    return half4(tex2D(tex, vUv).rgb * (half3)uMul.rgb, 1);\n"
                           "}\n";

// Video frames: the decoder's Y, U and V planes as three 8-bit textures (chroma at its own size, filtered), converted
// here with the BT.601 numbers the CPU conversion uses.
const char *const kYuvF = "float4 main(float2 vUv : TEXCOORD0, uniform sampler2D texY : TEXUNIT0, uniform sampler2D texU : TEXUNIT1,\n"
                          "            uniform sampler2D texV : TEXUNIT2, uniform float4 uMul) : COLOR\n"
                          "{\n"
                          "    float y = tex2D(texY, vUv).x * 1.1640625f - 0.0730392f;\n"
                          "    float u = tex2D(texU, vUv).x - 0.5019608f;\n"
                          "    float v = tex2D(texV, vUv).x - 0.5019608f;\n"
                          "    float3 c = float3(y + 1.59765625f * v, y - 0.390625f * u - 0.8125f * v, y + 2.015625f * u);\n"
                          "    return float4(saturate(c) * uMul.rgb, 1.0f);\n"
                          "}\n";

// The pause menu, the loading box and the FPS counter (VitaUi's 480x272 canvas) over the picture, 2x, blended.
const char *const kOverlayF = "half4 main(float2 vUv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0) : COLOR\n"
                              "{\n"
                              "    return (half4)tex2D(tex, vUv);\n"
                              "}\n";

// PIXEL PERFECT's UI layer (the pause menu at 424x240, GpuRender::VitaUiPicture) over the picture: the sharp-bilinear
// scale of the menus, blended. The layer is transparent black around what is drawn, so a filtered texel holds the colour
// times its coverage: divided back, BLEND_ALPHA lays it at that coverage without a dark edge. uMul and uAdd: the dimming and
// the screen fills among the layer's commands (GpuRender::VitaUiFade).
const char *const kUiF = "half4 main(float2 vUv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, uniform float4 uSize, uniform float4 uSharp,\n"
                         "            uniform float4 uMul, uniform float4 uAdd) : COLOR\n"
                         "{\n"
                         "    float2 t = vUv * uSize.xy - 0.5f;\n"
                         "    float2 i = floor(t);\n"
                         "    float2 f = clamp((t - i - 0.5f) * uSharp.xy + 0.5f, 0.0f, 1.0f);\n"
                         "    half4 c = tex2D(tex, (i + f + 0.5f) * uSize.zw);\n"
                         "    return half4(c.rgb / max(c.a, (half)0.004f) * (half3)uMul.rgb + (half3)uAdd.rgb, c.a);\n"
                         "}\n";

struct PresentVertex {
    float x, y, u, v;
};

RSDK::Gxm::Program sPresent, sYuv, sOverlay, sCopy, sUi;
const SceGxmProgramParameter *sUiSize, *sUiSharp, *sUiMul, *sUiAdd;
bool sUiReady;
const SceGxmProgramParameter *sPresentSize, *sPresentSharp, *sPresentMul, *sYuvMul;
bool sYuvReady, sOverlayReady, sCopyReady;
const SceGxmProgramParameter *sCopyMul;
bool sLastGpu;    // the last game frame was drawn by the GPU (its picture is still in GpuRender's target)
bool perfRestart; // the 5 s perf window starts again after the menu or a load (their time is no game frame's)

// A full-screen image or a video frame (screenCount 0): two pictures, one written while the other may still be read.
struct Picture {
    RSDK::Gxm::Block block;
    int32 w = 0, h = 0;
    uint32 lastUse = 0; // the frame that last presented it
    // a video frame for the GPU: three planes in the block (Y, then U and V of cw x ch), strides in bytes
    bool yuv          = false;
    int32 cw = 0, ch = 0, strideY = 0, strideC = 0;
    size_t offU = 0, offV = 0;
};
Picture sPic[2];
int32 sPicShown = -1;

// ---- the CPU's own presentation (no programs): two display buffers written by the CPU.
void *sCpuBuffer[2];
int32 sCpuBack;

bool InitCpuDisplay()
{
    for (int32 i = 0; i < 2; ++i) {
        const SceUID uid = sceKernelAllocMemBlock("mania_cpu_display", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 2 * 1024 * 1024, NULL);
        if (uid < 0)
            return false;
        sceKernelGetMemBlockBase(uid, &sCpuBuffer[i]);
        memset(sCpuBuffer[i], 0, RSDK::Gxm::DISPLAY_W * RSDK::Gxm::DISPLAY_H * 4);
    }
    return true;
}

// Nearest-neighbour scale of an RGB565 picture to the whole screen.
void CpuPresent565(const uint16 *src, int32 w, int32 h, int32 pitch, float dim)
{
    if (!sCpuBuffer[0])
        return;
    uint32 *dst = (uint32 *)sCpuBuffer[sCpuBack];
    static int32 mapX[RSDK::Gxm::DISPLAY_W];
    for (int32 x = 0; x < RSDK::Gxm::DISPLAY_W; ++x) mapX[x] = x * w / RSDK::Gxm::DISPLAY_W;
    const uint32 mul = (uint32)(dim * 256.0f);
    for (int32 y = 0; y < RSDK::Gxm::DISPLAY_H; ++y) {
        const uint16 *row = src + (y * h / RSDK::Gxm::DISPLAY_H) * pitch;
        uint32 *out       = dst + y * RSDK::Gxm::DISPLAY_W;
        for (int32 x = 0; x < RSDK::Gxm::DISPLAY_W; ++x) {
            const uint16 p = row[mapX[x]];
            uint32 r = ((p >> 11) << 3) | (p >> 13), g = (((p >> 5) & 63) << 2) | ((p >> 9) & 3), b = ((p & 31) << 3) | ((p >> 2) & 7);
            if (mul < 256)
                r = r * mul >> 8, g = g * mul >> 8, b = b * mul >> 8;
            out[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }
    SceDisplayFrameBuf frame;
    memset(&frame, 0, sizeof(frame));
    frame.size        = sizeof(frame);
    frame.base        = dst;
    frame.pitch       = RSDK::Gxm::DISPLAY_W;
    frame.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    frame.width       = RSDK::Gxm::DISPLAY_W;
    frame.height      = RSDK::Gxm::DISPLAY_H;
    sceDisplaySetFrameBuf(&frame, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitVblankStart();
    sCpuBack ^= 1;
}

bool InitPresent()
{
    const RSDK::Gxm::Attr attrs[] = { { "aPos", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0 }, { "aUv", SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 8 } };
    if (!RSDK::Gxm::MakeProgram(sPresent, "present", kPresentV, kPresentF, attrs, 2, sizeof(PresentVertex)))
        return false;
    sPresentSize  = RSDK::Gxm::FragmentParam(sPresent, "uSize");
    sPresentSharp = RSDK::Gxm::FragmentParam(sPresent, "uSharp");
    sPresentMul   = RSDK::Gxm::FragmentParam(sPresent, "uMul");
    if (RSDK::Gxm::MakeProgram(sYuv, "yuv", kPresentV, kYuvF, attrs, 2, sizeof(PresentVertex))) {
        sYuvMul   = RSDK::Gxm::FragmentParam(sYuv, "uMul");
        sYuvReady = sYuvMul != NULL;
    }
    sOverlayReady = RSDK::Gxm::MakeProgram(sOverlay, "overlay", kPresentV, kOverlayF, attrs, 2, sizeof(PresentVertex));
    if (RSDK::Gxm::MakeProgram(sCopy, "copy", kPresentV, kCopyF, attrs, 2, sizeof(PresentVertex))) {
        sCopyMul   = RSDK::Gxm::FragmentParam(sCopy, "uMul");
        sCopyReady = sCopyMul != NULL;
    }
    if (RSDK::Gxm::MakeProgram(sUi, "ui", kPresentV, kUiF, attrs, 2, sizeof(PresentVertex))) {
        sUiSize  = RSDK::Gxm::FragmentParam(sUi, "uSize");
        sUiSharp = RSDK::Gxm::FragmentParam(sUi, "uSharp");
        sUiMul   = RSDK::Gxm::FragmentParam(sUi, "uMul");
        sUiAdd   = RSDK::Gxm::FragmentParam(sUi, "uAdd");
        sUiReady = sUiSize && sUiSharp && sUiMul && sUiAdd;
    }
    return sPresentSize && sPresentSharp && sPresentMul;
}

// `tex` (w x h texels) over the whole display. `sharp`: the sharp-bilinear scale, else plain bilinear.
void PresentTexture(SceGxmTexture *tex, int32 w, int32 h, bool sharp, float dim, SceGxmTexture *texU = NULL, SceGxmTexture *texV = NULL)
{
    using namespace RSDK;
    SceGxmContext *ctx = Gxm::Context();
    PresentVertex *v   = (PresentVertex *)Gxm::FrameAlloc(4 * sizeof(PresentVertex) + 4 * sizeof(uint16));
    if (!v)
        return;
    // the pixel-perfect scalings: the picture at 1x or 2x in the middle, black around it (the texture coordinates go past
    // the picture there; the program paints them black). By the game's size, not the texture's (the pinball's is 2x).
    float u0 = 0.f, v0 = 0.f, u1 = 1.f, v1 = 1.f;
    int32 px = 0, py = 0, pw = Gxm::DISPLAY_W, ph = Gxm::DISPLAY_H;
    if (sharp)
        Port::PictureRect(&px, &py, &pw, &ph);
    const bool k      = sharp && Port::WholeScale(screens[0].size.x, screens[0].size.y) != 0;
    const bool border = pw != Gxm::DISPLAY_W || ph != Gxm::DISPLAY_H; // (a netplay match's 400x240 has one at any scaling)
    if (k || border) {
        const float dw = (float)pw, dh = (float)ph;
        const float x0 = (float)px, y0 = (float)py;
        u0 = -x0 / dw, u1 = (Gxm::DISPLAY_W - x0) / dw;
        v0 = -y0 / dh, v1 = (Gxm::DISPLAY_H - y0) / dh;
    }
    v[0] = { -1.f, 1.f, u0, v0 };
    v[1] = { 1.f, 1.f, u1, v0 };
    v[2] = { -1.f, -1.f, u0, v1 };
    v[3] = { 1.f, -1.f, u1, v1 };
    uint16 *idx = (uint16 *)(v + 4);
    for (uint16 i = 0; i < 4; ++i) idx[i] = i;

    SceGxmTexture *texs[3] = { tex, texU, texV };
    for (SceGxmTexture *t : texs) {
        if (!t)
            continue;
        sceGxmTextureSetMinFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetMagFilter(t, SCE_GXM_TEXTURE_FILTER_LINEAR);
        sceGxmTextureSetUAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(t, SCE_GXM_TEXTURE_ADDR_CLAMP);
    }

    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, Gxm::DISPLAY_W - 1, Gxm::DISPLAY_H - 1);
    Gxm::SetViewport(0, 0, Gxm::DISPLAY_W, Gxm::DISPLAY_H);
    void *buffer = NULL;
    if (texU) {
        sceGxmSetVertexProgram(ctx, sYuv.vertex);
        sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sYuv, Gxm::BLEND_OPAQUE));
        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
        const float mul[4] = { dim, dim, dim, 1.0f };
        sceGxmSetUniformDataF(buffer, sYuvMul, 0, 4, mul);
        for (int32 i = 0; i < 3; ++i) sceGxmSetFragmentTexture(ctx, i, texs[i]);
        sceGxmSetVertexStream(ctx, 0, v);
        sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, idx, 4);
        return;
    }
    // the plain copy only where the picture covers the display: it has no black around (the shipped programs are
    // compiled on the console, so WIDE VIEW OFF's border is the sharp-bilinear program's, at nearest)
    const bool whole = k && pw == Gxm::DISPLAY_W && ph == Gxm::DISPLAY_H;
    if (whole && sCopyReady) {
        sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmSetVertexProgram(ctx, sCopy.vertex);
        sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sCopy, Gxm::BLEND_OPAQUE));
        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
        const float mul[4] = { dim, dim, dim, 1.0f };
        sceGxmSetUniformDataF(buffer, sCopyMul, 0, 4, mul);
        sceGxmSetFragmentTexture(ctx, 0, tex);
        sceGxmSetVertexStream(ctx, 0, v);
        sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, idx, 4);
        return;
    }
    sceGxmSetVertexProgram(ctx, sPresent.vertex);
    sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sPresent, Gxm::BLEND_OPAQUE));
    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
    const float size[4]  = { (float)w, (float)h, 1.0f / w, 1.0f / h };
    // texels per screen pixel inverted: screen pixels per texel (a big value = hard edges; 1 = plain bilinear).
    // OPTIONS > SCALING picks it for the game's picture: SHARP, SMOOTH (bilinear) or PIXEL (nearest, hard edges).
    float sx = 1.0f, sy = 1.0f;
    // (the pixel-perfect scalings: whole pixels on a stage, SHARP on the other scenes)
    if (sharp && (Port::scale == 0 || (Port::scale >= Port::SCALE_PERFECT && !k)))
        sx = (float)pw / w, sy = (float)ph / h;
    else if (sharp && Port::scale >= 2)
        sx = sy = 64.0f; // nearest
    const float sharpness[4] = { sx, sy, 0, 0 };
    const float mul[4]   = { dim, dim, dim, 1.0f };
    sceGxmSetUniformDataF(buffer, sPresentSize, 0, 4, size);
    sceGxmSetUniformDataF(buffer, sPresentSharp, 0, 4, sharpness);
    sceGxmSetUniformDataF(buffer, sPresentMul, 0, 4, mul);
    sceGxmSetFragmentTexture(ctx, 0, tex);
    sceGxmSetVertexStream(ctx, 0, v);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, idx, 4);
}

// The software framebuffer as this frame's texture (copied into the frame's scratch memory).
bool SoftwareTexture(SceGxmTexture *tex)
{
    using namespace RSDK;
    const int32 w = screens[0].size.x, h = screens[0].size.y;
    const int32 stride = (w + 7) & ~7;
    uint16 *data       = (uint16 *)Gxm::FrameAlloc((size_t)stride * h * 2, 128);
    if (!data)
        return false;
    const uint16 *src = screens[viewScreen].frameBuffer;
    for (int32 y = 0; y < h; ++y) memcpy(data + y * stride, src + y * screens[viewScreen].pitch, w * 2);
    sceGxmTextureInitLinearStrided(tex, data, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, w, h, stride * 2);
    return true;
}

// VitaUi's canvas over the whole display, when something is on it.
void PresentOverlay()
{
    using namespace RSDK;
    if (!sOverlayReady)
        return;
    SceGxmTexture *tex = VitaUi::Overlay(Gxm::Submitted() + 1);
    if (!tex)
        return;
    SceGxmContext *ctx = Gxm::Context();
    PresentVertex *v   = (PresentVertex *)Gxm::FrameAlloc(4 * sizeof(PresentVertex) + 4 * sizeof(uint16));
    if (!v)
        return;
    // only the rows that hold something (the canvas is the display's size)
    int lo = 0, hi = Gxm::DISPLAY_H;
    VitaUi::OverlayRows(&lo, &hi);
    lo = lo < 0 ? 0 : lo, hi = hi > Gxm::DISPLAY_H ? Gxm::DISPLAY_H : hi;
    if (lo >= hi)
        return;
    const float t0 = (float)lo / Gxm::DISPLAY_H, t1 = (float)hi / Gxm::DISPLAY_H;
    const float y0 = 1.f - 2.f * t0, y1 = 1.f - 2.f * t1;
    v[0]        = { -1.f, y0, 0.f, t0 };
    v[1]        = { 1.f, y0, 1.f, t0 };
    v[2]        = { -1.f, y1, 0.f, t1 };
    v[3]        = { 1.f, y1, 1.f, t1 };
    uint16 *idx = (uint16 *)(v + 4);
    for (uint16 i = 0; i < 4; ++i) idx[i] = i;
    sceGxmSetVertexProgram(ctx, sOverlay.vertex);
    sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sOverlay, Gxm::BLEND_ALPHA));
    sceGxmSetFragmentTexture(ctx, 0, tex);
    sceGxmSetVertexStream(ctx, 0, v);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, idx, 4);
}

void PresentPicture(Picture &p, float dim);

// The UI layer over the whole display (sharp-bilinear, as the menus), blended.
void PresentUi(SceGxmTexture *tex, float dim)
{
    using namespace RSDK;
    if (!sUiReady || !tex)
        return;
    SceGxmContext *ctx = Gxm::Context();
    PresentVertex *v   = (PresentVertex *)Gxm::FrameAlloc(4 * sizeof(PresentVertex) + 4 * sizeof(uint16));
    if (!v)
        return;
    v[0]        = { -1.f, 1.f, 0.f, 0.f };
    v[1]        = { 1.f, 1.f, 1.f, 0.f };
    v[2]        = { -1.f, -1.f, 0.f, 1.f };
    v[3]        = { 1.f, -1.f, 1.f, 1.f };
    uint16 *idx = (uint16 *)(v + 4);
    for (uint16 i = 0; i < 4; ++i) idx[i] = i;
    const int32 w = sceGxmTextureGetWidth(tex), h = sceGxmTextureGetHeight(tex);
    sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmSetVertexProgram(ctx, sUi.vertex);
    sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sUi, Gxm::BLEND_ALPHA));
    void *buffer = NULL;
    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
    const float size[4]  = { (float)w, (float)h, 1.0f / w, 1.0f / h };
    const float sharp[4] = { (float)Gxm::DISPLAY_W / w, (float)Gxm::DISPLAY_H / h, 0, 0 };
    float keep[3], add[3];
    GpuRender::VitaUiFade(keep, add);
    const float mul[4]  = { dim * keep[0], dim * keep[1], dim * keep[2], 1.0f };
    const float addv[4] = { dim * add[0], dim * add[1], dim * add[2], 0.0f };
    sceGxmSetUniformDataF(buffer, sUiSize, 0, 4, size);
    sceGxmSetUniformDataF(buffer, sUiSharp, 0, 4, sharp);
    sceGxmSetUniformDataF(buffer, sUiMul, 0, 4, mul);
    sceGxmSetUniformDataF(buffer, sUiAdd, 0, 4, addv);
    sceGxmSetFragmentTexture(ctx, 0, tex);
    sceGxmSetVertexStream(ctx, 0, v);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, idx, 4);
}

// The game's last picture (the GPU's, the software one, or a full-screen picture or video frame) and the overlay,
// in an open display scene.
void PresentGame(bool drawnByGpu, float dim)
{
    using namespace RSDK;
    SceGxmTexture tex;
    if (videoSettings.screenCount == 0) {
        if (sPicShown >= 0)
            PresentPicture(sPic[sPicShown], dim);
    }
    else if (drawnByGpu) {
        if (VitaDev::showPicture) {
            int32 w = 0, h = 0;
            GpuRender::VitaPictureSize(&w, &h);
            PresentTexture(GpuRender::VitaPicture(), w, h, true, dim);
            PresentUi(GpuRender::VitaUiPicture(), dim);
        }
    }
    else if (SoftwareTexture(&tex))
        PresentTexture(&tex, screens[0].size.x, screens[0].size.y, true, dim);
    if (VitaDev::showOverlay)
        PresentOverlay();
}

// A picture slot at least w x h (RGBA), waited for if the GPU may still read it.
Picture *PictureSlot(int32 w, int32 h, size_t needBytes = 0)
{
    using namespace RSDK;
    const int32 slot = sPicShown == 0 ? 1 : 0;
    Picture &p       = sPic[slot];
    Gxm::WaitCompleted(p.lastUse);
    const size_t bytes = needBytes ? needBytes : (size_t)((w + 7) & ~7) * h * 4;
    if (p.block.size < bytes) {
        Gxm::Free(p.block);
        p.block = Gxm::Alloc(Gxm::POOL_LPDDR, bytes, SCE_GXM_MEMORY_ATTRIB_READ, "mania_picture");
        if (!p.block.cpu)
            return NULL;
    }
    p.w = w, p.h = h;
    p.yuv = false;
    return &p;
}

void ShowPicture(Picture *p) { sPicShown = (int32)(p - sPic); }

void PresentPicture(Picture &p, float dim)
{
    using namespace RSDK;
    SceGxmTexture tex;
    if (p.yuv) {
        SceGxmTexture texU, texV;
        uint8 *base = (uint8 *)p.block.cpu;
        sceGxmTextureInitLinearStrided(&tex, base, SCE_GXM_TEXTURE_FORMAT_U8_111R, p.w, p.h, p.strideY);
        sceGxmTextureInitLinearStrided(&texU, base + p.offU, SCE_GXM_TEXTURE_FORMAT_U8_111R, p.cw, p.ch, p.strideC);
        sceGxmTextureInitLinearStrided(&texV, base + p.offV, SCE_GXM_TEXTURE_FORMAT_U8_111R, p.cw, p.ch, p.strideC);
        PresentTexture(&tex, p.w, p.h, false, dim, &texU, &texV);
    }
    else {
        sceGxmTextureInitLinear(&tex, p.block.cpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, p.w, p.h, 0);
        PresentTexture(&tex, p.w, p.h, false, dim);
    }
    p.lastUse = Gxm::Submitted() + 1;
}

inline uint8 Clamp8(int32 v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8)v; }

void SetYUV(int32 width, int32 height, const uint8 *yPlane, const uint8 *uPlane, const uint8 *vPlane, int32 strideY, int32 strideU, int32 strideV,
            int32 shiftX, int32 shiftY)
{
    if (sGpu && sYuvReady) {
        // the planes as they are (the GPU converts): rows copied into the picture's block
        const int32 cw = (width + (1 << shiftX) - 1) >> shiftX, ch = (height + (1 << shiftY) - 1) >> shiftY;
        const int32 sY = (width + 15) & ~15, sC = (cw + 15) & ~15;
        const size_t offU = ((size_t)sY * height + 255) & ~(size_t)255, offV = (offU + (size_t)sC * ch + 255) & ~(size_t)255;
        Picture *p = PictureSlot(width, height, offV + (size_t)sC * ch);
        if (!p)
            return;
        uint8 *base = (uint8 *)p->block.cpu;
        for (int32 y = 0; y < height; ++y) memcpy(base + (size_t)y * sY, yPlane + y * strideY, width);
        for (int32 y = 0; y < ch; ++y) {
            memcpy(base + offU + (size_t)y * sC, uPlane + y * strideU, cw);
            memcpy(base + offV + (size_t)y * sC, vPlane + y * strideV, cw);
        }
        p->yuv = true, p->cw = cw, p->ch = ch, p->strideY = sY, p->strideC = sC, p->offU = offU, p->offV = offV;
        ShowPicture(p);
        return;
    }
    Picture *p = PictureSlot(width, height);
    if (!p)
        return;
    const int32 stride = (width + 7) & ~7;
    uint32 *out        = (uint32 *)p->block.cpu;
    for (int32 y = 0; y < height; ++y) {
        const uint8 *Y = yPlane + y * strideY;
        const uint8 *U = uPlane + (y >> shiftY) * strideU;
        const uint8 *V = vPlane + (y >> shiftY) * strideV;
        uint32 *row    = out + y * stride;
        for (int32 x = 0; x < width; ++x) {
            const int32 c = (Y[x] - 16) * 298, d = U[x >> shiftX] - 128, e = V[x >> shiftX] - 128;
            const uint8 r = Clamp8((c + 409 * e + 128) >> 8);
            const uint8 g = Clamp8((c - 100 * d - 208 * e + 128) >> 8);
            const uint8 b = Clamp8((c + 516 * d + 128) >> 8);
            row[x]        = 0xFF000000u | ((uint32)b << 16) | ((uint32)g << 8) | r;
        }
    }
    ShowPicture(p);
}

} // namespace

// VitaUi.hpp: one display frame from outside the main loop's flip (the loading box, the boot's question).
void RSDK::VitaPresentHold(float dim)
{
    if (!sGpu)
        return;
    perfRestart = true;
    Gxm::BeginScene(Gxm::DisplayTarget());
    PresentGame(sLastGpu, dim);
    Gxm::EndDisplayScene();
    VitaUi::FrameShown();
}

// Every screen at the size the scaling and the scene ask for (Port::GameSize), when it is not that already.
static void ApplyGameSize()
{
    int32 w, h;
    Port::GameSize(&w, &h);
    h &= 0xFFF0; // as SetScreenSize does: 362 (WIDE VIEW) is 352, and compared as 362 it was set again every frame
    if (screens[0].size.x == w && screens[0].size.y == h)
        return;
    const int32 oldX = screens[0].center.x, oldY = screens[0].center.y;
    for (int32 s = 0; s < SCREEN_COUNT; ++s) SetScreenSize(s, (uint16)w, (uint16)h);
    // The cameras the game added with the screen's centre as their range (Player.c) take the new one; the game's own
    // camera entities are moved in TallScreen.c.
    for (int32 c = 0; c < cameraCount; ++c)
        if (cameras[c].offset.x == oldX << 16 && cameras[c].offset.y == oldY << 16) {
            cameras[c].offset.x = screens[0].center.x << 16;
            cameras[c].offset.y = screens[0].center.y << 16;
        }
    RenderDevice::pixelSize.x = (float)w;
    RenderDevice::pixelSize.y = (float)h;
    DEV_LOG("render device: game picture %dx%d", w, h);
}

bool RenderDevice::Init()
{
    // The rear touchpad would press things by accident while holding the console.
    // The clocks homebrew games run at (the system starts apps at 333 MHz CPU, 111 MHz GPU).
    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);
    SDL_setenv("VITA_DISABLE_TOUCH_BACK", "1", 1);
    SDL_InitSubSystem(SDL_INIT_EVENTS);

    videoSettings.windowed     = false;
    videoSettings.windowWidth  = Gxm::DISPLAY_W;
    videoSettings.windowHeight = Gxm::DISPLAY_H;
    videoSettings.shaderSupport = false;

    // One entry per line, and per column for vertical-scroll layers (as wide as the screen).
    const int32 scanlineCount = SCREEN_XMAX; // (any game width)
    scanlines                 = (ScanlineInfo *)malloc(scanlineCount * sizeof(ScanlineInfo));
    if (!scanlines)
        return false;
    memset(scanlines, 0, scanlineCount * sizeof(ScanlineInfo));

    for (int32 s = 0; s < SCREEN_COUNT; ++s) {
        screens[s].size.y = kGameH;
        memset(&screens[s].frameBuffer, 0, sizeof(screens[s].frameBuffer));
    }
    ApplyGameSize();
    pixelSize.x = screens[0].size.x;
    pixelSize.y = screens[0].size.y;

    engine.inFocus            = 1;
    videoSettings.windowState = WINDOWSTATE_ACTIVE;
    videoSettings.dimMax      = 1.0;
    videoSettings.dimPercent  = 1.0;

    sGpu = Gxm::Init() && InitPresent() && GpuRender::VitaInit();
    DEV_LOG("render device: %s", sGpu ? "GPU (SceGxm)" : "CPU (no shader programs)");
    if (!sGpu) {
        VitaDev::gpu = false;
        if (!InitCpuDisplay())
            return false;
    }

    if (!AudioDevice::Init())
        return false;
    InitInputDevices();
    return true;
}

void RenderDevice::CopyFrameBuffer() {}

void RenderDevice::FlipScreen()
{
    if (windowRefreshDelay > 0) {
        windowRefreshDelay--;
        return;
    }

    const bool paused = VitaUi::Paused(); // SELECT's menu: the last picture, dimmed, under it; no timings
    if (paused && sGpu) {
        perfRestart = true;
        Gxm::BeginScene(Gxm::DisplayTarget());
        PresentGame(sLastGpu, 0.45f * videoSettings.dimMax * videoSettings.dimPercent);
        Gxm::EndDisplayScene();
        VitaUi::FrameShown();
        return;
    }
    if (sSkipThisPass) {
        // OPTIONS > FRAME SKIP: the pass drew nothing (ProcessObjectDrawLists); the last picture stays on screen
        GpuFrame::Present();
        ApplyGameSize();
        ++sSkipped;
        VitaUi::FrameShown(false);
        return;
    }
    const bool shot      = VitaDev::Poll();
    const uint64_t flipStart = sceKernelGetProcessTimeWide();
    static uint64_t lastFlipEnd, sumGame, sumPresent, sumEnd; // dev timings (us, the 5 s window)
    if (perfRestart)
        lastFlipEnd = 0;
    if (lastFlipEnd)
        sumGame += flipStart - lastFlipEnd;
    const bool drawnByGpu = GpuFrame::Present(); // the frame's recorded commands: into the GPU's picture, or replayed
    const uint64_t presentEnd = sceKernelGetProcessTimeWide();
    sumPresent += presentEnd - flipStart;
    const float dim      = videoSettings.dimMax * videoSettings.dimPercent;
    // Every 5 s to the log: frames shown a second, how many the GPU drew, the last refusal, the scene.
    {
        static uint64_t since;
        static unsigned frames, gpuFrames;
        static const char *whys[6];
        static unsigned whyCount[6];
        const uint64_t now = sceKernelGetProcessTimeWide();
        if (!since || perfRestart) {
            since  = now;
            frames = gpuFrames = 0;
            sumGame = sumPresent = sumEnd = 0;
            memset(whys, 0, sizeof(whys));
            memset(whyCount, 0, sizeof(whyCount));
            perfRestart = false;
        }
        ++frames;
        if (drawnByGpu)
            ++gpuFrames;
        else if (const char *why = GpuFrame::LastWhy()) { // static strings: the pointer is the key
            int32 k = 0;
            while (k < 6 && whys[k] && whys[k] != why) ++k;
            if (k < 6) {
                whys[k] = why;
                ++whyCount[k];
            }
        }
        if (now - since >= 5000000) {
            SceneListEntry *entry = sceneInfo.listData ? &sceneInfo.listData[sceneInfo.listPos] : NULL;
            char refused[160] = "-";
            int32 at = 0;
            for (int32 k = 0; k < 6 && whys[k]; ++k)
                at += snprintf(refused + at, sizeof(refused) - at, "%s%s x%u", k ? ", " : "", whys[k], whyCount[k]);
            char line[512];
            const unsigned long long *st = VitaDev::stageUs;
            snprintf(line, sizeof(line),
                     "%.1f fps (+%.1f not drawn), %u of %u frames on the GPU (refused: %s), scene %s; ms a frame: game %.2f (update %.2f, draw %.2f: 3D models %.2f, "
                     "3D scenes %.2f, sort %.2f; %llu faces in %llu scenes, modes %llx), present %.2f, gpu wait+flip %.2f; gpu %.2f + show %.2f (gputime %d, %d MHz, scale %d); debug files %.1f ms in all",
                     frames * 1e6 / (double)(now - since), sSkipped * 1e6 / (double)(now - since), gpuFrames, frames, refused, entry ? entry->name : "-", sumGame / 1000.0 / frames,
                     st[VitaDev::STAGE_UPDATE] / 1000.0 / frames, st[VitaDev::STAGE_DRAW] / 1000.0 / frames, st[VitaDev::STAGE_ADDMODEL] / 1000.0 / frames,
                     st[VitaDev::STAGE_SCENE3D] / 1000.0 / frames, st[VitaDev::STAGE_SORT3D] / 1000.0 / frames, VitaDev::faces3D / frames, VitaDev::scenes3D / frames, VitaDev::modes3D, sumPresent / 1000.0 / frames, sumEnd / 1000.0 / frames,
                     st[VitaDev::STAGE_GPU] / 1000.0 / frames, st[VitaDev::STAGE_GPUSHOW] / 1000.0 / frames, (int)VitaDev::gpuTime, scePowerGetGpuClockFrequency(),
                     Port::scale, st[VitaDev::STAGE_POLL] / 1000.0);
            memset(VitaDev::stageUs, 0, sizeof(VitaDev::stageUs));
            VitaDev::faces3D = VitaDev::scenes3D = VitaDev::modes3D = 0;
            VitaDev::Log("perf: %s", line);
            VitaUi::SetPerfLine(line);
            memset(whys, 0, sizeof(whys));
            memset(whyCount, 0, sizeof(whyCount));
            sumGame = sumPresent = sumEnd = 0;
            sSkipped = 0;
            since  = now;
            frames = gpuFrames = 0;
        }
    }

    if (!sGpu) {
        if (videoSettings.screenCount == 0 && sPicShown >= 0) {
            // a picture: shown through a 565 copy (rare: videos without the GPU)
            static uint16 *pic565;
            if (!pic565)
                pic565 = (uint16 *)malloc(kGameW * kGameH * 2);
            const Picture &p = sPic[sPicShown];
            if (pic565) {
                const int32 stride = (p.w + 7) & ~7;
                for (int32 y = 0; y < kGameH; ++y)
                    for (int32 x = 0; x < kGameW; ++x) {
                        const uint32 c         = ((const uint32 *)p.block.cpu)[(y * p.h / kGameH) * stride + x * p.w / kGameW];
                        pic565[y * kGameW + x] = (uint16)(((c & 0xF8) << 8) | ((c >> 5) & 0x7E0) | ((c >> 19) & 0x1F));
                    }
                CpuPresent565(pic565, kGameW, kGameH, kGameW, dim);
            }
        }
        else
            CpuPresent565(screens[viewScreen].frameBuffer, screens[0].size.x, screens[0].size.y, screens[0].pitch, dim);
        if (shot)
            VitaDev::WriteShot(screens[viewScreen].frameBuffer, screens[0].size.x, screens[0].size.y, screens[0].pitch);
        lastFlipEnd = sceKernelGetProcessTimeWide();
        return;
    }

    sLastGpu = drawnByGpu;
    Gxm::BeginScene(Gxm::DisplayTarget());
    PresentGame(drawnByGpu, dim);
    VitaUi::FrameShown(true, (unsigned)(presentEnd - flipStart));
    const uint64_t endStart = sceKernelGetProcessTimeWide();
    Gxm::EndDisplayScene();
    lastFlipEnd = sceKernelGetProcessTimeWide();
    sumEnd += lastFlipEnd - endStart;

    if (shot) {
        if (drawnByGpu) {
            static uint16 *pic;
            if (!pic)
                pic = (uint16 *)malloc(Gxm::DISPLAY_W * Gxm::DISPLAY_H * 2);
            if (pic) {
                Gxm::Finish();
                GpuRender::VitaReadPicture(pic, screens[0].size.x);
                VitaDev::WriteShot(pic, screens[0].size.x, screens[0].size.y, screens[0].size.x);
            }
        }
        else
            VitaDev::WriteShot(screens[viewScreen].frameBuffer, screens[0].size.x, screens[0].size.y, screens[0].pitch);
    }

    // OPTIONS > SCALING changed the game's size: from the next frame on (the game reads the screen size every frame)
    ApplyGameSize();
}

// Whether a scene takes the PIXEL PERFECT view (wider than 424x240): the stages, special stages and the cutscenes that
// are stages. The rest were made for 424x240 and repeat their layers to fill a larger screen (Blue Spheres' globe, Puyo
// Puyo, D.A. Garden, Try Again, the pinball): they stay 424x240, scaled, as the menus do.
static bool TakesWideView(const char *category, const char *scene)
{
    static const char *const kStages[] = { "Mania Mode", "Encore Mode", "Special Stage", "Media Demo" };
    for (const char *c : kStages)
        if (!strcmp(category, c))
            return true;
    return !strcmp(category, "Cutscenes") && strncmp(scene, "Try Again", 9) != 0;
}

// A scene starts loading: its size, before its objects are made (they may read the screen size when they start).
void RenderDevice::SceneLoading()
{
    // the category that holds the scene, not activeCategory: a soft reset (the pinball reached by a debug jump) loads
    // the Logos with activeCategory still on another category, and they took the wide view (half the screen repeated)
    const SceneListInfo *cat = NULL;
    for (int32 c = 0; c < sceneInfo.categoryCount; ++c)
        if (sceneInfo.listPos >= sceneInfo.listCategory[c].sceneOffsetStart && sceneInfo.listPos <= sceneInfo.listCategory[c].sceneOffsetEnd)
            cat = &sceneInfo.listCategory[c];
    // (a netplay match has the 3DS's view on both consoles: Port::GameSize)
    Port::stageView          = !NetPlay::Playing() && cat && TakesWideView(cat->name, sceneInfo.listData[sceneInfo.listPos].name);
    // the pinball's table (two rotozoom layers in perspective) and its 3D models at twice the game's size: sharp lines
    // and edges instead of 424x240 scaled up (its sprites stay whole game pixels)
    Port::pictureScale = !NetPlay::Playing() && !strcmp(sceneInfo.listData[sceneInfo.listPos].folder, "Pinball") ? 2 : 1;
    ApplyGameSize();
}

void RenderDevice::Release(bool32 isRefresh)
{
    if (!isRefresh) {
        Gxm::Shutdown();
        if (scanlines)
            free(scanlines);
        scanlines = NULL;
        SDL_QuitSubSystem(SDL_INIT_EVENTS);
    }
}

void RenderDevice::RefreshWindow() {}

void RenderDevice::GetWindowSize(int32 *width, int32 *height)
{
    if (width)
        *width = Gxm::DISPLAY_W;
    if (height)
        *height = Gxm::DISPLAY_H;
}

bool RenderDevice::InitShaders()
{
    for (int32 s = 0; s < SHADER_COUNT; ++s) shaderList[s].linear = true;
    shaderCount            = 1;
    videoSettings.shaderID = 0;
    return true;
}

void RenderDevice::LoadShader(const char *fileName, bool32 linear) {}

void RenderDevice::InitFPSCap()
{
    targetFreq = 1000000ull / videoSettings.refreshRate;
    curTicks   = 0;
    prevTicks  = 0;
}

// prevTicks is the next pass's time. A pass on time (or any pass with FRAME SKIP off) puts the next one a tick after its
// start, as the engine does. With FRAME SKIP on, a pass that starts over half a tick late (the GPU kept the last one past
// a refresh) is not drawn, and the next one is due a tick after this one was: the logic catches up to 60 passes a second
// while the picture drops to 30 or 20. At most two passes in a row are skipped; a long stall (a load) is not caught up.
bool RenderDevice::CheckFPSCap()
{
    curTicks = sceKernelGetProcessTimeWide();
    return curTicks >= prevTicks;
}

void RenderDevice::UpdateFPSCap()
{
    const unsigned long long late = curTicks > prevTicks ? curTicks - prevTicks : 0;
    // (a netplay match always catches up: the other console waits for this one's passes)
    sSkipThisPass = (Port::frameSkip || NetPlay::Playing()) && prevTicks && late > targetFreq / 2 && late < 4 * targetFreq && sSkipRun < 2;
    if (sSkipThisPass) {
        ++sSkipRun;
        prevTicks += targetFreq;
    }
    else {
        sSkipRun  = 0;
        prevTicks = curTicks + targetFreq;
    }
}

// Netplay: this console runs ahead of the other one; its passes come this much later from now on.
void RenderDevice::HoldPass(uint64 us) { prevTicks += us; }

bool RenderDevice::CheckForFrameSkip() { return sSkipThisPass; }

bool RenderDevice::ProcessEvents()
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        switch (event.type) {
            case SDL_CONTROLLERDEVICEADDED: {
                SDL_GameController *controller = SDL_GameControllerOpen(event.cdevice.which);
                if (controller) {
                    uint32 id;
                    char idBuffer[0x20];
                    sprintf_s(idBuffer, sizeof(idBuffer), "SDLDevice%d", SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)));
                    GenerateHashCRC(&id, idBuffer);
                    if (SKU::InitSDL2InputDevice(id, controller) == NULL)
                        SDL_GameControllerClose(controller);
                }
                break;
            }

            case SDL_CONTROLLERDEVICEREMOVED: {
                uint32 id;
                char idBuffer[0x20];
                sprintf_s(idBuffer, sizeof(idBuffer), "SDLDevice%d", event.cdevice.which);
                GenerateHashCRC(&id, idBuffer);
                RemoveInputDevice(InputDeviceFromID(id));
                break;
            }

            case SDL_QUIT:
            case SDL_APP_TERMINATING: isRunning = false; break;
        }
        if (!isRunning)
            return false;
    }
    return isRunning;
}

void RenderDevice::SetupImageTexture(int32 width, int32 height, uint8 *imagePixels)
{
    // 32-bit ARGB (the PNG decoder's): as bytes B, G, R, A, swapped into the RGBA order the pictures use.
    Picture *p = PictureSlot(width, height);
    if (!p)
        return;
    const int32 stride = (width + 7) & ~7;
    const uint32 *src  = (const uint32 *)imagePixels;
    uint32 *out        = (uint32 *)p->block.cpu;
    for (int32 y = 0; y < height; ++y)
        for (int32 x = 0; x < width; ++x) {
            const uint32 c         = src[y * width + x];
            out[y * stride + x] = 0xFF000000u | ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
        }
    ShowPicture(p);
}

void RenderDevice::SetupVideoTexture_YUV420(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                            int32 strideV)
{
    SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 1, 1);
}

void RenderDevice::SetupVideoTexture_YUV422(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                            int32 strideV)
{
    SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 1, 0);
}

void RenderDevice::SetupVideoTexture_YUV444(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                            int32 strideV)
{
    SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 0, 0);
}
