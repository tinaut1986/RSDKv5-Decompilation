// Memory Trap: a test title for the "New 3DS starts the game in 64 MB" bug (#18, ../legend-of-doom-3ds#27).
//
// Its exheader asks for the Old 3DS's 64 MB mode (SystemModeExt Legacy) and depends on a system module that does not
// exist. Luma3DS's PM (sysmodules/pm, launch.c, launchTitleImpl) lowers the application memory limit to 64 MB for a
// Legacy title before it loads it, then the missing dependency fails: PM terminates the process and returns the error,
// and the limit is only put back when a title that actually ran quits (process_monitor.c, cleanupProcess). So after
// trying to open this title, a title asking for 124 MB (Sonic Mania 3DS) should start in 64 MB until the console is
// turned off and on. New 3DS family only: on an Old 3DS / 2DS PM does not touch the limit.
//
// Result on the New 3DS (2026-11-30): the launch never returns. From HOME the console stays on the Nintendo 3DS logo,
// from NSA (an application jump) on a black screen; only powering off gets out, and that resets the limit. PM
// launches applications asynchronously and NS never hears of the failure. Kept as a record; it reproduces nothing.
//
// This code never runs when the trap works. If it does run, the dependency did not fail and the test says nothing.
#include <3ds.h>
#include <stdio.h>

int main(void)
{
    gfxInitDefault();
    consoleInit(GFX_TOP, NULL);
    printf("\n Memory Trap\n\n");
    printf(" This screen should never appear.\n");
    printf(" The missing dependency did not stop\n the launch, so the trap did nothing.\n\n");
    printf(" Application memory: %lu MB\n\n", (unsigned long)(osGetMemRegionSize(MEMREGION_APPLICATION) >> 20));
    printf(" Press START to leave.\n");
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    gfxExit();
    return 0;
}
