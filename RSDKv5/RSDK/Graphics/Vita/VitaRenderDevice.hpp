// The PS Vita's render device: SceGxm (Graphics/Vita/VitaGxm), SDL2 only for audio, input and events.
//
// Every frame is recorded (GpuFrame) and drawn by GpuRender (Graphics/Vita/GpuRender.cpp) into a 424x240 picture,
// or replayed into the software framebuffer when the GPU renderer refuses it; either picture is then scaled to the
// 960x544 screen. Without the shader programs (no compiled ones in the VPK or the data folder, and no system shader
// compiler) everything is drawn by the software renderer and the CPU copies it to the screen.

using ShaderEntry = ShaderEntryBase;

class RenderDevice : public RenderDeviceBase
{
public:
    struct WindowInfo {
        union {
            uint32 width;
            uint32 height;
            uint32 refresh_rate;
        } * displays;
    };

    static WindowInfo displayInfo;

    static bool Init();
    static void CopyFrameBuffer();
    static void FlipScreen();
    static void Release(bool32 isRefresh);

    static void RefreshWindow();

    static void SetupImageTexture(int32 width, int32 height, uint8 *imagePixels);
    static void SetupVideoTexture_YUV420(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                         int32 strideV);
    static void SetupVideoTexture_YUV422(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                         int32 strideV);
    static void SetupVideoTexture_YUV444(int32 width, int32 height, uint8 *yPlane, uint8 *uPlane, uint8 *vPlane, int32 strideY, int32 strideU,
                                         int32 strideV);

    static bool ProcessEvents();
    static void SceneLoading(); // a scene starts loading: the screen size for it (OPTIONS > SCALING)

    static void InitFPSCap();
    static bool CheckFPSCap();
    static void UpdateFPSCap();
    static void HoldPass(uint64 us); // netplay: the next pass, that much later
    static bool CheckForFrameSkip(); // OPTIONS > FRAME SKIP: this pass is not drawn

    static void GetWindowSize(int32 *width, int32 *height);

    static bool InitShaders();
    static void LoadShader(const char *fileName, bool32 linear);

    static inline void ShowCursor(bool32 shown) {}
    static inline bool GetCursorPos(Vector2 *pos) { return false; }
    static inline void SetWindowTitle() {}

private:
    static unsigned long long targetFreq;
    static unsigned long long curTicks;
    static unsigned long long prevTicks;
};
