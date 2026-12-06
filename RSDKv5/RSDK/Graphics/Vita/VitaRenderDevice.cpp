// Included by Graphics/Drawing.cpp (RETRO_RENDERDEVICE_VITA).

#include "RSDK/Graphics/CTR/GpuFrame.hpp"
#include "RSDK/Graphics/Vita/GpuRenderVita.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"

#include <psp2/display.h>
#include <psp2/power.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>


unsigned long long RenderDevice::targetFreq = 0;
unsigned long long RenderDevice::curTicks   = 0;
unsigned long long RenderDevice::prevTicks  = 0;

namespace
{

// The game's picture: as wide as the screen's aspect asks at 240 lines (960x544 -> 424x240), as the SDL2 device chose.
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
const char *const kPresentF = "float4 main(float2 vUv : TEXCOORD0, uniform sampler2D tex : TEXUNIT0, uniform float4 uSize, uniform float4 uSharp,\n"
                              "            uniform float4 uMul) : COLOR\n"
                              "{\n"
                              "    float2 t = vUv * uSize.xy - 0.5f;\n"
                              "    float2 i = floor(t);\n"
                              "    float2 f = clamp((t - i - 0.5f) * uSharp.xy + 0.5f, 0.0f, 1.0f);\n"
                              "    float4 c = tex2D(tex, (i + f + 0.5f) * uSize.zw);\n"
                              "    return float4(c.rgb * uMul.rgb, 1.0f);\n"
                              "}\n";

struct PresentVertex {
    float x, y, u, v;
};

RSDK::Gxm::Program sPresent;
const SceGxmProgramParameter *sPresentSize, *sPresentSharp, *sPresentMul;

// A full-screen image or a video frame (screenCount 0): two pictures, one written while the other may still be read.
struct Picture {
    RSDK::Gxm::Block block;
    int32 w = 0, h = 0;
    uint32 lastUse = 0; // the frame that last presented it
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
    return sPresentSize && sPresentSharp && sPresentMul;
}

// `tex` (w x h texels) over the whole display. `sharp`: the sharp-bilinear scale, else plain bilinear.
void PresentTexture(SceGxmTexture *tex, int32 w, int32 h, bool sharp, float dim)
{
    using namespace RSDK;
    SceGxmContext *ctx = Gxm::Context();
    PresentVertex *v   = (PresentVertex *)Gxm::FrameAlloc(4 * sizeof(PresentVertex) + 4 * sizeof(uint16));
    if (!v)
        return;
    v[0] = { -1.f, 1.f, 0.f, 0.f };
    v[1] = { 1.f, 1.f, 1.f, 0.f };
    v[2] = { -1.f, -1.f, 0.f, 1.f };
    v[3] = { 1.f, -1.f, 1.f, 1.f };
    uint16 *idx = (uint16 *)(v + 4);
    for (uint16 i = 0; i < 4; ++i) idx[i] = i;

    sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);

    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, Gxm::DISPLAY_W - 1, Gxm::DISPLAY_H - 1);
    Gxm::SetViewport(0, 0, Gxm::DISPLAY_W, Gxm::DISPLAY_H);
    sceGxmSetVertexProgram(ctx, sPresent.vertex);
    sceGxmSetFragmentProgram(ctx, Gxm::Fragment(sPresent, Gxm::BLEND_OPAQUE));
    void *buffer = NULL;
    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &buffer);
    const float size[4]  = { (float)w, (float)h, 1.0f / w, 1.0f / h };
    // texels per screen pixel inverted: screen pixels per texel (a big value = hard edges; 1 = plain bilinear)
    const float sharpness[4] = { sharp ? (float)Gxm::DISPLAY_W / w : 1.0f, sharp ? (float)Gxm::DISPLAY_H / h : 1.0f, 0, 0 };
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
    const int32 w = screens[0].size.x, h = SCREEN_YSIZE;
    const int32 stride = (w + 7) & ~7;
    uint16 *data       = (uint16 *)Gxm::FrameAlloc((size_t)stride * h * 2, 128);
    if (!data)
        return false;
    const uint16 *src = screens[0].frameBuffer;
    for (int32 y = 0; y < h; ++y) memcpy(data + y * stride, src + y * screens[0].pitch, w * 2);
    sceGxmTextureInitLinearStrided(tex, data, SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB, w, h, stride * 2);
    return true;
}

// A picture slot at least w x h (RGBA), waited for if the GPU may still read it.
Picture *PictureSlot(int32 w, int32 h)
{
    using namespace RSDK;
    const int32 slot = sPicShown == 0 ? 1 : 0;
    Picture &p       = sPic[slot];
    Gxm::WaitCompleted(p.lastUse);
    const size_t bytes = (size_t)((w + 7) & ~7) * h * 4;
    if (p.block.size < bytes) {
        Gxm::Free(p.block);
        p.block = Gxm::Alloc(Gxm::POOL_LPDDR, bytes, SCE_GXM_MEMORY_ATTRIB_READ, "mania_picture");
        if (!p.block.cpu)
            return NULL;
    }
    p.w = w, p.h = h;
    return &p;
}

void ShowPicture(Picture *p) { sPicShown = (int32)(p - sPic); }

inline uint8 Clamp8(int32 v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8)v; }

void SetYUV(int32 width, int32 height, const uint8 *yPlane, const uint8 *uPlane, const uint8 *vPlane, int32 strideY, int32 strideU, int32 strideV,
            int32 shiftX, int32 shiftY)
{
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
    const int32 scanlineCount = kGameW > SCREEN_YSIZE ? kGameW : SCREEN_YSIZE;
    scanlines                 = (ScanlineInfo *)malloc(scanlineCount * sizeof(ScanlineInfo));
    if (!scanlines)
        return false;
    memset(scanlines, 0, scanlineCount * sizeof(ScanlineInfo));

    for (int32 s = 0; s < SCREEN_COUNT; ++s) {
        screens[s].size.y = kGameH;
        memset(&screens[s].frameBuffer, 0, sizeof(screens[s].frameBuffer));
        SetScreenSize(s, kGameW, kGameH);
    }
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

    const bool shot      = VitaDev::Poll();
    const uint64_t flipStart = sceKernelGetProcessTimeWide();
    static uint64_t lastFlipEnd, sumGame, sumPresent, sumEnd; // dev timings (us, the 5 s window)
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
        static const char *lastWhy;
        const uint64_t now = sceKernelGetProcessTimeWide();
        if (!since)
            since = now;
        ++frames;
        if (drawnByGpu)
            ++gpuFrames;
        else if (GpuFrame::LastWhy())
            lastWhy = GpuFrame::LastWhy();
        if (now - since >= 5000000) {
            SceneListEntry *entry = sceneInfo.listData ? &sceneInfo.listData[sceneInfo.listPos] : NULL;
            VitaDev::Log("perf: %.1f fps, %u of %u frames on the GPU, last refusal %s, scene %s; ms a frame: game %.2f, present %.2f, gpu wait+flip %.2f",
                         frames * 1e6 / (double)(now - since), gpuFrames, frames, lastWhy ? lastWhy : "-", entry ? entry->name : "-",
                         sumGame / 1000.0 / frames, sumPresent / 1000.0 / frames, sumEnd / 1000.0 / frames);
            sumGame = sumPresent = sumEnd = 0;
            since  = now;
            frames = gpuFrames = 0;
            lastWhy            = NULL;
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
            CpuPresent565(screens[0].frameBuffer, screens[0].size.x, SCREEN_YSIZE, screens[0].pitch, dim);
        if (shot)
            VitaDev::WriteShot(screens[0].frameBuffer, screens[0].size.x, SCREEN_YSIZE, screens[0].pitch);
        lastFlipEnd = sceKernelGetProcessTimeWide();
        return;
    }

    Gxm::BeginScene(Gxm::DisplayTarget());
    SceGxmTexture tex;
    if (videoSettings.screenCount == 0) {
        if (sPicShown >= 0) {
            Picture &p = sPic[sPicShown];
            sceGxmTextureInitLinear(&tex, p.block.cpu, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, p.w, p.h, 0);
            PresentTexture(&tex, p.w, p.h, false, dim);
            p.lastUse = Gxm::Submitted() + 1;
        }
    }
    else if (drawnByGpu)
        PresentTexture(GpuRender::VitaPicture(), screens[0].size.x, SCREEN_YSIZE, true, dim);
    else if (SoftwareTexture(&tex))
        PresentTexture(&tex, screens[0].size.x, SCREEN_YSIZE, true, dim);
    const uint64_t endStart = sceKernelGetProcessTimeWide();
    Gxm::EndDisplayScene();
    lastFlipEnd = sceKernelGetProcessTimeWide();
    sumEnd += lastFlipEnd - endStart;

    if (shot) {
        if (drawnByGpu) {
            static uint16 *pic;
            if (!pic)
                pic = (uint16 *)malloc(kGameW * kGameH * 2);
            if (pic) {
                Gxm::Finish();
                GpuRender::VitaReadPicture(pic, kGameW);
                VitaDev::WriteShot(pic, screens[0].size.x, SCREEN_YSIZE, kGameW);
            }
        }
        else
            VitaDev::WriteShot(screens[0].frameBuffer, screens[0].size.x, SCREEN_YSIZE, screens[0].pitch);
    }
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

bool RenderDevice::CheckFPSCap()
{
    curTicks = sceKernelGetProcessTimeWide();
    return curTicks >= prevTicks + targetFreq;
}

void RenderDevice::UpdateFPSCap() { prevTicks = curTicks; }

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
