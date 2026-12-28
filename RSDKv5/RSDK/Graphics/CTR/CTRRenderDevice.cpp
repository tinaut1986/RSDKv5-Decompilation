#define SCREEN_XSIZE_3DS (400)
#define SCREEN_YSIZE_3DS (240)

#define SCREEN_REFRESH (59.94f)
#include "RSDK/Dev/CTR/BottomUi.hpp"
#include "RSDK/Graphics/CTR/VideoFrame.hpp"
#include "RSDK/Graphics/CTR/GpuRender.hpp"

using namespace RSDK;



bool RenderDevice::Init()
{
  gfxInitDefault();
  consoleInit(GFX_BOTTOM, NULL);
  // The console draws into one fixed buffer: with the bottom screen double-buffered every swap shows the
  // other (empty) one, and in GPU presentation mode, where nothing swaps it, the text stayed half missing.
  gfxSetDoubleBuffering(GFX_BOTTOM, false);

  if (printToConsole) {
    // dummy out later maybe possibly
    printf("RSDKv5 3DS: RenderDevice init\n");
    printf("The programmer has a nap. Hold out!\nProgrammer!\n");
  }

  gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
  gfxSetDoubleBuffering(GFX_TOP, true);

  // One entry per line, and per column for vertical-scroll layers and their callbacks: as many as the screen is wide,
  // as the PC render devices allocate it (max of width and height). With 240 the tower of Stardust Speedway 2
  // (SSZ2Setup_Scanline_BGTower, columns past the centre) wrote over the next heap chunk and the game crashed.
  const int32 scanlineCount = SCREEN_XSIZE_3DS > SCREEN_YSIZE_3DS ? SCREEN_XSIZE_3DS : SCREEN_YSIZE_3DS;
  scanlines = (ScanlineInfo*) malloc(scanlineCount * sizeof(ScanlineInfo));
  if (!scanlines)
    return false;
  memset(scanlines, 0, scanlineCount * sizeof(ScanlineInfo));

  engine.inFocus = 1;
  videoSettings.windowState = WINDOWSTATE_ACTIVE;
  videoSettings.dimMax = 1.0;
  videoSettings.dimPercent = 1.0;

  RSDK::SetScreenSize(0, SCREEN_XSIZE_3DS, SCREEN_YSIZE_3DS);

  memset(screens[0].frameBuffer, 0, SCREEN_XSIZE_3DS * SCREEN_YSIZE_3DS * sizeof(uint16));

  InitInputDevices();
  if (!AudioDevice::Init())
    return false;

  return true;
}

void RenderDevice::CopyFrameBuffer()
{
  return;
}

// The top screen's framebuffer is column-major and upside down: dst[x * 240 + (239 - y)] = src[y * pitch + x].
// Done in 8x8 tiles so every source row is read in short runs from cache and every destination column
// is written as four 32-bit words instead of eight scattered halfwords (the plain double loop took
// ~9 ms on an Old 3DS, more than half of what a frame may cost).
static void TransposeToFramebuffer(const u16 *src, int pitch, u16 *dst)
{
  for (int yb = 0; yb < SCREEN_YSIZE_3DS; yb += 8) {
    for (int xb = 0; xb < SCREEN_XSIZE_3DS; xb += 8) {
      const u16 *s0 = src + yb * pitch + xb;
      for (int xx = 0; xx < 8; xx++) {
        u32 *d = (u32 *)(dst + (xb + xx) * SCREEN_YSIZE_3DS + (SCREEN_YSIZE_3DS - 8 - yb));
        const u16 *s = s0 + xx;
        d[0] = (u32)s[7 * pitch] | ((u32)s[6 * pitch] << 16);
        d[1] = (u32)s[5 * pitch] | ((u32)s[4 * pitch] << 16);
        d[2] = (u32)s[3 * pitch] | ((u32)s[2 * pitch] << 16);
        d[3] = (u32)s[1 * pitch] | ((u32)s[0] << 16);
      }
    }
  }
}

// When the picture just sent will be complete (UpdateFPSCap's alignment with the refresh).
static void NotePictureDone();

// https://github.com/JeffRuLz/Sonic-1-2-2013-Decompilation/blob/main/RSDKv4/3ds/3ds.cpp#L141
void RenderDevice::FlipScreen()
{
  const bool drawnByGpu = GpuFrame::Present(); // execute the frame's recorded draw commands
  const u16 *src = screens[viewScreen].frameBuffer;
  u16 *dst = (uint16*) gfxGetFramebuffer(GFX_TOP, GFX_LEFT, 0, 0);

  if (drawnByGpu)
    NotePictureDone();

  if (!CheckForFrameSkip()) {
    // A pass that drew nothing (a scene load was asked for: the draw lists are not run) leaves the screen as it is. The
    // software frame buffer still holds the last frame the CPU drew, maybe minutes old, and presented here it stayed
    // up for the whole load (issue #33).
    const bool keep = !drawnByGpu && GpuFrame::NothingDrawn();
    if (!drawnByGpu && !keep)
      BottomUi::DrawTopOverlaySoft(screens[viewScreen].frameBuffer, screens[viewScreen].pitch); // OPTIONS > SHOW FPS
    switch (videoSettings.screenCount) {
      default:
      case 0: {
        // A video or a full-screen image (VideoFrame.cpp); the image fades with dimMax. Through the GPU only when the
        // picture changed (a video's 24-30 new frames a second, not 60 copies): the screen keeps the last one.
        static u32 shownVersion = ~0u;
        static float shownDim   = -1.0f;
        const u16 *pic = VideoFrame::Picture(videoSettings.dimMax);
        if (!pic)
          break;
        if (DEV_SW_GPUPRESENT && (C3DPresent::Ready() || C3DPresent::Init())) {
          if (VideoFrame::Version() != shownVersion || videoSettings.dimMax != shownDim) {
            C3DPresent::SetStereo(false, true);
            C3DPresent::Present(pic, VideoFrame::W);
            shownVersion = VideoFrame::Version();
            shownDim     = videoSettings.dimMax;
          }
        }
        else
          TransposeToFramebuffer(pic, VideoFrame::W, dst);
        break;
      }
      // A split screen (Competition, only reached over netplay): this console's own player, whole (viewScreen)
      case 1:
      case 2:
      case 3:
      case 4:
        VideoFrame::Release(); // nothing to do unless a video or an image was just up
        if (drawnByGpu || keep) {
          // already on screen
        }
        else if (DEV_SW_GPUPRESENT && (C3DPresent::Ready() || C3DPresent::Init()))
          C3DPresent::Present(src, screens[viewScreen].pitch);
        else if (DEV_SW_FLIPCOPY)
          TransposeToFramebuffer(src, screens[viewScreen].pitch, dst);
        break;
    }

    if (!(drawnByGpu || (DEV_SW_GPUPRESENT && C3DPresent::Ready()))) {
      C3DPresent::SetStereo(false); // the CPU copy fills the left eye only
      gfxFlushBuffers();
      gfxScreenSwapBuffers(GFX_TOP, false); // the left picture for both eyes
      gfxScreenSwapBuffers(GFX_BOTTOM, false);
    }
    DEV_NOTE_FRAME(drawnByGpu ? NULL : GpuFrame::LastWhy());
    if (DEV_SW_VBLANK)
      gspWaitForVBlank();
  }
}

void RenderDevice::Release(bool32 isRefresh)
{
  if (scanlines)
    free(scanlines);

  if (!isRefresh) {
    C3DPresent::ShutdownCore();
    DEV_LOG("exit: citro3d shut down");
    gfxExit();
    DEV_LOG("exit: gfx shut down");
  }
}

void RenderDevice::RefreshWindow()
{

}

// Videos and full-screen images become the top screen's RGB565 picture (VideoFrame.cpp: Y2R or the CPU), shown by
// FlipScreen while screenCount is 0.
void RenderDevice::SetupImageTexture(int32 width, int32 height, uint8* imagePixels)
{
  VideoFrame::SetImage(width, height, (const uint32 *)imagePixels);
}

void RenderDevice::SetupVideoTexture_YUV420(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY,
                                            int32 strideU, int32 strideV)
{
  VideoFrame::SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 1, 1);
}

void RenderDevice::SetupVideoTexture_YUV422(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY,
                                            int32 strideU, int32 strideV)
{
  VideoFrame::SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 1, 0);
}

void RenderDevice::SetupVideoTexture_YUV444(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY,
                                            int32 strideU, int32 strideV)
{
  VideoFrame::SetYUV(width, height, yPlane, uPlane, vPlane, strideY, strideU, strideV, 0, 0);
}

bool RenderDevice::ProcessEvents()
{
  return true;
}

// TODO: re-use the frame limiter @JeffRuLz implemented with the CD port
void RenderDevice::InitFPSCap()
{
  return;
}

bool RenderDevice::CheckFPSCap()
{
  return true;
}

// Frame pacing. The logic runs one tick per main-loop pass and a drawn frame ends in a vblank
// wait, so a pass that costs more than one refresh (16.7 ms) slows the whole game down. Instead the
// passes are scheduled against the real clock: when one starts more than a tick late, its drawing
// and screen flip are skipped (the logic is only a few ms), which lets the logic catch up and keeps
// the game at full speed while the picture drops to 30 or 20 fps. At most two passes in a row are
// skipped, and a long stall (loading, pause) resets the schedule instead of fast-forwarding.
static const u64 TICKS_PER_FRAME = 4481136ULL; // the 3DS refresh: 268111856 / 4481136 = 59.83 Hz
static u64 sNextTick;
static int sSkipRun;
static bool sSkipThisPass;

// The passes' place in the refresh. The clock above has the screen's very rate, so wherever a load leaves the passes in
// the refresh they stay. When that place has the pictures complete right around the vblank, the ones a little late are
// shown a refresh later and the one before them twice: judder at 60 pictures drawn a second, on some loads and not on
// others (issue #44: 8 repeated pictures a second in the main menu of an Old 2DS). So the passes are moved, a little
// each, until the pictures are complete halfway between two vblanks, as far from both as can be.
static volatile u64 sVblankAt; // one vblank's time, taken once a second: the others are whole refreshes away
static float sDoneX, sDoneY;   // the pictures' places in the refresh, added up as points on a circle
static int sDoneCount;
static const float TWO_PI = 6.2831853f;
static s64 sShift;             // ticks left to move the passes (+: later)
#if MANIA_DEV_TOOLS
bool ctrPaceAlign = true; // SITE SET pacealign
float ctrPaceOff;          // the last measure (SITE PACE)
#else
static const bool ctrPaceAlign = true;
#endif

static void VblankThread(void *)
{
  while (true) {
    gspWaitForVBlank0();
    sVblankAt = svcGetSystemTick();
    svcSleepThread(1000000000LL);
  }
}

static void NotePictureDone()
{
  if (!sVblankAt || sShift)
    return;
  // The GPU starts on the picture now; its drawing time is the last picture's, plus the copy to the frame buffer.
  const u64 done    = svcGetSystemTick() + (u64)((GpuRender::GetStats().gpuDrawMs + 1.0f) * (SYSCLOCK_ARM11 / 1000));
  const float angle = (float)((done - sVblankAt) % TICKS_PER_FRAME) * (TWO_PI / TICKS_PER_FRAME);
  sDoneX += cosf(angle);
  sDoneY += sinf(angle);
  if (++sDoneCount < 30)
    return;
  // How far the pictures' mean place is from the middle of the refresh (-0.5 .. 0.5 of it)
  const float off = atan2f(-sDoneY, -sDoneX) / TWO_PI;
#if MANIA_DEV_TOOLS
  ctrPaceOff = off;
#endif
  if (ctrPaceAlign && fabsf(off) > 0.12f)
    sShift = (s64)(-off * TICKS_PER_FRAME);
  sDoneX = sDoneY = 0.0f;
  sDoneCount = 0;
}

#if MANIA_DEV_TOOLS
// SITE PACE: what the top screen really shows. A thread wakes at each vblank and looks which frame buffer the LCD
// reads: the same one as the vblank before is a picture shown twice, which the fps (pictures drawn) does not tell.
volatile u32 ctrPaceVblanks, ctrPaceRepeats, ctrPaceMaxRun;
volatile u64 ctrPaceVblankAt; // the last vblank
volatile int ctrPacePhase = -1; // where in the refresh the passes start (%), asked for; -1: wherever they are
volatile int ctrPacePhaseNow;
static void PaceThread(void *)
{
  u32 last = 0, run = 0;
  while (true) {
    gspWaitForVBlank0();
    ctrPaceVblankAt = svcGetSystemTick();
    svcSleepThread(1500000); // the GSP module has written the registers
    u32 sel = 0, addr[2] = { 0, 0 };
    GSPGPU_ReadHWRegs(0x400478, &sel, 4);
    GSPGPU_ReadHWRegs(0x400468, addr, 8);
    const u32 shown = addr[sel & 1];
    ++ctrPaceVblanks;
    if (shown == last) {
      ++ctrPaceRepeats;
      if (++run > ctrPaceMaxRun)
        ctrPaceMaxRun = run;
    }
    else
      run = 0;
    last = shown;
  }
}
#endif

void RenderDevice::UpdateFPSCap()
{
#if MANIA_DEV_TOOLS
  static bool paceUp;
  if (!paceUp) {
    paceUp = true;
    threadCreate(PaceThread, NULL, 4096, 0x18, 0, true);
  }
#endif
  static bool started;
  if (!started) {
    started = true;
    threadCreate(VblankThread, NULL, 4096, 0x18, 0, true);
  }
  u64 now = svcGetSystemTick();
  if (sNextTick == 0 || now > sNextTick + 4 * TICKS_PER_FRAME) {
    sNextTick = now;
    sSkipRun = 0;
  }
  // Early: wait for this pass's moment. The clock, not a vblank wait after the flip, sets the rhythm: a
  // pass that skipped its drawing used to skip the wait too, which shifted every later pass against the
  // vblank and made the drawn ones wait two (the picture ran at half rate while the logic ran at 60).
  if (now + SYSCLOCK_ARM11 / 2000 < sNextTick) {
    const u64 start = now;
    // Sleep most of it, leave about half a millisecond to spin on.
    const u64 sleepTicks = sNextTick - now - SYSCLOCK_ARM11 / 2000;
    svcSleepThread((s64)(sleepTicks * 1000000000ULL / SYSCLOCK_ARM11));
    while (svcGetSystemTick() < sNextTick) {
    }
    now = svcGetSystemTick();
    if (sShift) { // the next pass a little earlier or later: 1 % of a refresh each, and only when there is time to spare
      const s64 most = TICKS_PER_FRAME / 100, step = sShift > most ? most : sShift < -most ? -most : sShift;
      sNextTick += step;
      sShift -= step;
    }
#if MANIA_DEV_TOOLS
    DevTools::StageAdd(DevTools::STAGE_WAIT, now - start);
#else
    (void)start;
#endif
  }
  const u64 late = now > sNextTick ? now - sNextTick : 0;
  static unsigned pass;
  ++pass;
  // LOCK 30: every other pass is not drawn (the logic keeps its 60 ticks); otherwise a late pass may be skipped.
  sSkipThisPass = DEV_SW_LOCK30 ? (pass & 1) != 0 : DEV_SW_FRAMESKIP && late > TICKS_PER_FRAME && sSkipRun < DEV_SW_MAXSKIP;
  sSkipRun = sSkipThisPass ? sSkipRun + 1 : 0;
  if (sSkipThisPass)
    DEV_COUNT_SKIP();
  sNextTick += TICKS_PER_FRAME;
#if MANIA_DEV_TOOLS
  if (ctrPaceVblankAt) {
    if (ctrPacePhase >= 0) {
      const u64 want = ctrPaceVblankAt + TICKS_PER_FRAME * ctrPacePhase / 100; // the next such moment
      sNextTick = want + (sNextTick > want ? (sNextTick - want + TICKS_PER_FRAME / 2) / TICKS_PER_FRAME * TICKS_PER_FRAME : 0);
      ctrPacePhase = -1;
    }
    ctrPacePhaseNow = (int)((sNextTick + 8 * TICKS_PER_FRAME - ctrPaceVblankAt) % TICKS_PER_FRAME * 100 / TICKS_PER_FRAME);
  }
#endif
}

// Netplay: this console runs ahead of the other one; its passes come this much later from now on.
void RenderDevice::HoldPass(uint64 ticks)
{
  sNextTick += ticks;
}

bool RenderDevice::CheckForFrameSkip()
{
  return sSkipThisPass;
}

// NOTE: shaders likely won't ever be supported by the 3DS port; given
// that the Retro Engine's internal resolution matches that of the 3DS's 
// screen, they probably wouldn't look too great if implemented anyways
void RenderDevice::LoadShader(const char* fileName, bool32 linear)
{
  return;
}

bool RenderDevice::InitShaders()
{
  return true;
}

bool RenderDevice::SetupRendering()
{
  // is anything even really needed here?
  return true;
}

void RenderDevice::InitVertexBuffer()
{
  // TODO: is this needed, since the buffer is copied to the screen in SW?
  return;
}

bool RenderDevice::InitGraphicsAPI()
{
  // TODO: implement, if needed 
  return true;
}

void RenderDevice::GetDisplays()
{
  // TODO: implement, if needed
  return;
}

void RenderDevice::GetWindowSize(int32* width, int32* height) {
  if (width)
    *width = 400;

  if (height)
    *height = 240;
}
