#ifndef VIDEO_H
#define VIDEO_H

namespace RSDK
{

struct VideoManager {
    static FileInfo file;

    static ogg_sync_state oy;
    static ogg_page og;
    static ogg_stream_state vo;
    static ogg_stream_state to;
    static ogg_packet op;
    static th_info ti;
    static th_comment tc;
    static th_dec_ctx *td;
    static th_setup_info *ts;

    static th_pixel_fmt pixelFormat;
    static ogg_int64_t granulePos;
    static bool32 initializing;
};

bool32 LoadVideo(const char *filename, double startDelay, bool32 (*skipCallback)());
void ProcessVideo();
#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA
void StopVideo(); // the video on the screen, if any, ends now
void StopFullScreen(); // that and its sound, or the full-screen image: before a jump to a scene (Port::LoadScene)
#endif

} // namespace RSDK

#endif // VIDEO_H
