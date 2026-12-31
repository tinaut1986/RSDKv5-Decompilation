#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/CTR/VideoFiles.hpp"

#if RETRO_PLATFORM == RETRO_3DS

#include <3ds.h>
#include <sys/stat.h>
#include <stdio.h>

using namespace RSDK;

namespace
{

// Data/Video/ files the game plays: TitleSetup (the intro) and the Ending scenes' UIVideo objects
const char *const kVideos[] = { "Mania.ogv",     "BadSonic.ogv", "BadSonic2.ogv", "BadTails.ogv", "BadKnux.ogv",
                                "BadMighty.ogv", "BadRay.ogv",   "BadEnd.ogv",    "MREnd.ogv",    "GoodEnd.ogv" };
const int kVideoCount = (int)(sizeof(kVideos) / sizeof(kVideos[0]));

volatile int sConverted = -1;
volatile bool sCounting;

// Ten files looked up on the SD card: 86 to 138 ms on an Old 2DS. Done by the main loop every 5 s, it stopped the game for
// that long while OPTIONS was open (issue #55).
void CountThread(void *)
{
    int n = 0;
    for (int i = 0; i < kVideoCount; ++i) {
        char path[0x100];
        snprintf(path, sizeof(path), "%sVideo/%s", SKU::userFileDir, kVideos[i]);
        struct stat st;
        n += stat(path, &st) == 0 && st.st_size > 0;
    }
    sConverted = n;
    sCounting  = false;
}

} // namespace

int VideoFiles::Count() { return kVideoCount; }

int VideoFiles::Converted()
{
    // The open tab asks four times a second: a gap means that it was just opened, and the files are counted again (they
    // may come from a PC or over FTP).
    static u64 asked;
    const u64 now     = svcGetSystemTick();
    const bool opened = !asked || now - asked > 2ULL * SYSCLOCK_ARM11;
    asked             = now;
    if ((opened || sConverted < 0) && !sCounting) {
        sCounting = true;
        s32 prio  = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        if (!threadCreate(CountThread, NULL, 8192, prio < 0x3F ? prio + 1 : 0x3F, 0, true))
            sCounting = false;
    }
    return sConverted;
}

#endif // RETRO_PLATFORM == RETRO_3DS
