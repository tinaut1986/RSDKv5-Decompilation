
uint8 AudioDevice::contextInitialized;

SDL_AudioDeviceID AudioDevice::device;
SDL_AudioSpec AudioDevice::deviceSpec;

SDL_Thread *AudioDevice::streamThread;
SDL_sem *AudioDevice::streamSignal;
SDL_mutex *AudioDevice::streamMutex;
ChannelInfo *AudioDevice::streamChannel;
uint32 AudioDevice::streamAsked, AudioDevice::streamServed;
bool32 AudioDevice::streamQuit;

bool32 AudioDevice::Init()
{
    SDL_InitSubSystem(SDL_INIT_AUDIO);
    if (!contextInitialized) {
        contextInitialized = true;
        InitAudioChannels();
    }
    StartStreamThread();

    SDL_AudioSpec want;
    want.freq     = AUDIO_FREQUENCY;
    want.format   = AUDIO_F32SYS;
    want.samples  = MIX_BUFFER_SIZE / AUDIO_CHANNELS;
    want.channels = AUDIO_CHANNELS;
    want.callback = AudioCallback;

    audioState = false;
    if ((device = SDL_OpenAudioDevice(nullptr, 0, &want, &deviceSpec, SDL_AUDIO_ALLOW_SAMPLES_CHANGE)) > 0) {
        SDL_PauseAudioDevice(device, SDL_FALSE);
        audioState = true;
    }
    else {
        PrintLog(PRINT_NORMAL, "ERROR: Unable to open audio device!");
        PrintLog(PRINT_NORMAL, "ERROR: %s", SDL_GetError());
    }

    return true;
}

void AudioDevice::Release()
{
    SDL_PauseAudioDevice(device, SDL_TRUE);
    StopStreamThread();

    LockAudioDevice();
    AudioDeviceBase::Release();
    UnlockAudioDevice();

    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void AudioDevice::InitAudioChannels()
{
    AudioDeviceBase::InitAudioChannels();
}

void AudioDevice::StartStreamThread()
{
    if (streamThread)
        return;

    if (!streamMutex)
        streamMutex = SDL_CreateMutex();
    if (!streamSignal)
        streamSignal = SDL_CreateSemaphore(0);

    streamQuit = false;
    if (streamMutex && streamSignal)
        streamThread = SDL_CreateThread(StreamThread, "LoadStream", NULL);
    if (!streamThread)
        PrintLog(PRINT_NORMAL, "ERROR: no music thread, loading without it: %s", SDL_GetError());
}

void AudioDevice::StopStreamThread()
{
    if (!streamThread)
        return;

    LockAudioDevice();
    streamQuit = true;
    UnlockAudioDevice();
    SDL_SemPost(streamSignal);
    SDL_WaitThread(streamThread, NULL);
    streamThread = NULL;
}

// Called by PlayStream with the device locked, the channel in CHANNEL_LOADING_STREAM and the file's name set.
void AudioDevice::HandleStreamLoad(ChannelInfo *channel, bool32 async)
{
    ++streamAsked;
    streamChannel = channel;

    if (async && streamThread) {
        SDL_SemPost(streamSignal);
        return;
    }

    streamServed = streamAsked; // nothing left for the thread
    if (streamMutex)
        SDL_LockMutex(streamMutex);
    channel->state = CHANNEL_LOADING_STREAM; // a load the thread was in the middle of may have changed it
    LoadStream(channel);
    if (streamMutex)
        SDL_UnlockMutex(streamMutex);
}

int32 AudioDevice::StreamThread(void *data)
{
    (void)data; // Unused

    while (SDL_SemWait(streamSignal) == 0) {
        // Until nothing newer was asked for: a load asked for during another one replaces it.
        while (true) {
            LockAudioDevice();
            const bool32 quit   = streamQuit;
            const bool32 wanted = !quit && streamServed != streamAsked;
            ChannelInfo *channel = streamChannel;
            if (wanted) {
                streamServed       = streamAsked;
                channel->state     = CHANNEL_LOADING_STREAM; // the load it replaces left it playing, or idle
                channel->soundID   = 0xFF;
                channel->bufferPos = 0;
            }
            UnlockAudioDevice();

            if (quit)
                return 0;
            if (!wanted)
                break;

            SDL_LockMutex(streamMutex);
            LoadStream(channel);
            SDL_UnlockMutex(streamMutex);
        }
    }

    return 0;
}

void AudioDevice::AudioCallback(void *data, uint8 *stream, int32 len)
{
    (void)data; // Unused

    AudioDevice::ProcessAudioMixing(stream, len / sizeof(SAMPLE_FORMAT));
}
