#define LockAudioDevice() SDL_LockAudioDevice(AudioDevice::device)
#define UnlockAudioDevice() SDL_UnlockAudioDevice(AudioDevice::device)

namespace RSDK
{
class AudioDevice : public AudioDeviceBase
{
public:
    static SDL_AudioDeviceID device;

    static bool32 Init();
    static void Release();

    static void FrameInit() {}

    static void HandleStreamLoad(ChannelInfo *channel, bool32 async);

private:
    static SDL_AudioSpec deviceSpec;

    static uint8 contextInitialized;

    static void InitAudioChannels();

    static void AudioCallback(void *data, uint8 *stream, int32 len);

    // One thread loads the music for as long as the device is open. A thread per load was never waited for: on the Vita
    // SDL only deletes a thread in SDL_WaitThread (SDL_DetachThread does nothing), so each one stayed, and once no more
    // could be made the channel stayed in CHANNEL_LOADING_STREAM: no music until the game was restarted (issue #32).
    static SDL_Thread *streamThread;
    static SDL_sem *streamSignal;  // a load asked for, or the thread told to end
    static SDL_mutex *streamMutex; // held while LoadStream runs: one load at a time
    static ChannelInfo *streamChannel;
    static uint32 streamAsked, streamServed; // loads asked for / the last one taken; under the device's lock
    static bool32 streamQuit;                // the same

    static int32 StreamThread(void *data);
    static void StartStreamThread();
    static void StopStreamThread();
};
} // namespace RSDK