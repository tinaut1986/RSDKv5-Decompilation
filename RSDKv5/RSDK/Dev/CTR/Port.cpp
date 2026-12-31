#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include "RSDK/Dev/CTR/Port.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/BottomUi.hpp"
#include "RSDK/Dev/CTR/Updater.hpp"
#include "RSDK/Dev/CTR/PortText.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"

#if RETRO_PLATFORM == RETRO_3DS

#include <3ds.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

using namespace RSDK;

bool Port::frameSkip  = true;
bool Port::lock30     = false;
bool Port::gpu        = true;
int Port::fps         = 0;
int Port::hud         = 1;
int Port::tab         = 0;
bool Port::autoUpdate = true;
bool Port::betas      = false;
int Port::theme       = 0;
int Port::accent      = 0;
int Port::depth3d     = 2;
bool Port::plus       = false;
bool Port::plusAsked  = false;
int Port::achNotice   = 1;
bool Port::achSound   = true;
bool Port::extras     = false;
bool Port::immortal   = false;
bool Port::airJump    = false;
bool Port::ssSpeed    = false;
bool Port::hiddenBoxes = false;
int Port::character    = Port::CHAR_DEFAULT;
bool Port::cameraAhead = false;
bool Port::loadIcon    = false;
bool Port::bottomOff   = false;

// One file for the port, the dev tools' switches in it too (DevTools::SaveSwitches). The game's own Settings.ini
// (language, video, sound) is the engine's and stays apart; dev-settings.ini is where these lived before: read once.
static const char *kSettings    = "sdmc:/3ds/Sonic Mania 3DS/port-settings.ini";
static const char *kDevSettings = "sdmc:/3ds/Sonic Mania 3DS/dev-settings.ini";

static bool ReadSettings(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char key[24];
    int v;
    while (fscanf(f, " %23[^=]=%d", key, &v) == 2) {
        if (!strcmp(key, "frameskip"))
            Port::frameSkip = v != 0;
        else if (!strcmp(key, "lock30"))
            Port::lock30 = v != 0;
        else if (!strcmp(key, "gpumode"))
            Port::gpu = v != 0;
        else if (!strcmp(key, "fps"))
            Port::fps = v < 0 || v > 4 ? 0 : v;
        else if (!strcmp(key, "hud"))
            Port::hud = v < 0 || v > 2 ? 1 : v;
        else if (!strcmp(key, "tab"))
            Port::tab = v < 0 || v > 7 ? 0 : v;
        else if (!strcmp(key, "autoupdate"))
            Port::autoUpdate = v != 0;
        else if (!strcmp(key, "betas"))
            Port::betas = v != 0;
        else if (!strcmp(key, "theme")) { // before "look" and "accent": one list of ten (MANIA, MANIA OUTLINE, CLASSIC,
                                          // SONIC, KNUCKLES, SUPER SONIC, GREEN HILL, MANIA MENU, PAUSE, MAIN MENU)
            static const signed char kLook[10] = { 0, 0, 0, 0, 0, 0, 0, 1, 2, 3 }, kAccent[10] = { 0, 0, 5, 1, 2, 3, 4, 0, 0, 0 };
            if (v >= 0 && v < 10)
                Port::theme = kLook[v], Port::accent = kAccent[v];
        }
        else if (!strcmp(key, "look"))
            Port::theme = v < 0 || v > 3 ? 0 : v;
        else if (!strcmp(key, "accent"))
            Port::accent = v < 0 || v > 5 ? 0 : v;
        else if (!strcmp(key, "depth3d"))
            Port::depth3d = v < 0 || v > 4 ? 2 : v;
        else if (!strcmp(key, "plus"))
            Port::plus = v != 0;
        else if (!strcmp(key, "plusasked"))
            Port::plusAsked = v != 0;
        else if (!strcmp(key, "achnotice"))
            Port::achNotice = v < 0 || v > 2 ? 1 : v;
        else if (!strcmp(key, "achsound"))
            Port::achSound = v != 0;
        else if (!strcmp(key, "extras"))
            Port::extras = v != 0;
        else if (!strcmp(key, "immortal"))
            Port::immortal = v != 0;
        else if (!strcmp(key, "airjump"))
            Port::airJump = v != 0;
        else if (!strcmp(key, "ssspeed"))
            Port::ssSpeed = v != 0;
        else if (!strcmp(key, "hiddenboxes"))
            Port::hiddenBoxes = v != 0;
        else if (!strcmp(key, "character"))
            Port::character = v < 0 || v >= Port::CHAR_COUNT ? Port::CHAR_DEFAULT : v;
        else if (!strcmp(key, "camera"))
            Port::cameraAhead = v != 0;
        else if (!strcmp(key, "loading"))
            Port::loadIcon = v != 0;
        else if (!strcmp(key, "bottomoff"))
            Port::bottomOff = v != 0;
    }
    fclose(f);
    return true;
}

void Port::Load()
{
    if (!ReadSettings(kSettings))
        ReadSettings(kDevSettings);
    SetExtras(extras); // IMMORTAL and AIR JUMP count only with EXTRAS on
}

// The file is written by a thread of its own: a write to the SD from the game's thread held the frame 60-170 ms on the
// New 3DS (more in a stage, the music reading the SD too), and a slow or full card can take seconds (#26: a tab change
// froze the game). Save takes a snapshot of the text; the thread writes the latest one; Flush waits for it at exit.
static char sSaveText[1024];
static char sSaveBusy[1024];
static bool sSavePending, sSaveStop;
static LightLock sSaveLock;
static LightEvent sSaveEvent;
static Thread sSaveThread;

static void WriteSettings(const char *text)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/Sonic Mania 3DS", 0777);
    FILE *f = fopen(kSettings, "w");
    if (!f)
        return;
    fputs(text, f);
    fclose(f);
}

static void SaveThread(void *)
{
    for (;;) {
        LightEvent_Wait(&sSaveEvent);
        LightLock_Lock(&sSaveLock);
        const bool pending = sSavePending, stop = sSaveStop;
        if (pending)
            memcpy(sSaveBusy, sSaveText, sizeof(sSaveBusy));
        LightLock_Unlock(&sSaveLock);
        if (pending)
            WriteSettings(sSaveBusy);
        LightLock_Lock(&sSaveLock);
        if (pending && !memcmp(sSaveBusy, sSaveText, sizeof(sSaveBusy)))
            sSavePending = false; // a Save during the write left another snapshot: written on the next turn
        const bool again = sSavePending;
        LightLock_Unlock(&sSaveLock);
        if (again)
            LightEvent_Signal(&sSaveEvent);
        else if (stop)
            return;
    }
}

void Port::Save()
{
    char text[sizeof(sSaveText)];
    int n = snprintf(text, sizeof(text),
                     "frameskip=%d\nlock30=%d\ngpumode=%d\nfps=%d\nhud=%d\ntab=%d\nautoupdate=%d\nbetas=%d\nlook=%d\naccent=%d\nplus=%d\nplusasked=%d\n"
                     "achnotice=%d\nachsound=%d\ndepth3d=%d\nextras=%d\nimmortal=%d\nairjump=%d\nssspeed=%d\nhiddenboxes=%d\ncamera=%d\ncharacter=%d\nloading=%d\nbottomoff=%d\n",
                     (int)frameSkip, (int)lock30, (int)GpuMode(), fps, hud, tab, (int)autoUpdate, (int)betas, theme, accent, (int)plus,
                     (int)plusAsked, achNotice, (int)achSound, depth3d, (int)extras, (int)(extras && immortal), (int)(extras && airJump),
                     (int)(extras && ssSpeed), (int)(extras && hiddenBoxes),
                     (int)cameraAhead, extras ? character : 0, (int)loadIcon, (int)bottomOff);
#if MANIA_DEV_TOOLS
    if (n > 0 && n < (int)sizeof(text))
        DevTools::SaveSwitches(text + n, sizeof(text) - n);
#else
    (void)n;
#endif
    if (!sSaveThread) {
        LightLock_Init(&sSaveLock);
        LightEvent_Init(&sSaveEvent, RESET_ONESHOT);
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        sSaveThread = threadCreate(SaveThread, NULL, 16 * 1024, prio + 1 < 0x3F ? prio + 1 : 0x3F, -2, false);
        if (!sSaveThread) { // no thread: as before, on the spot
            WriteSettings(text);
            return;
        }
    }
    LightLock_Lock(&sSaveLock);
    memcpy(sSaveText, text, sizeof(text));
    sSavePending = true;
    LightLock_Unlock(&sSaveLock);
    LightEvent_Signal(&sSaveEvent);
}

void Port::Flush()
{
    if (!sSaveThread)
        return;
    LightLock_Lock(&sSaveLock);
    sSaveStop = true;
    LightLock_Unlock(&sSaveLock);
    LightEvent_Signal(&sSaveEvent);
    threadJoin(sSaveThread, U64_MAX);
    threadFree(sSaveThread);
    sSaveThread = NULL;
}

// ---------------------------------------------------------------- EXTRAS

void Port::SetExtras(bool on)
{
    extras = on;
    if (!on)
        immortal = airJump = ssSpeed = hiddenBoxes = false, character = CHAR_DEFAULT;
}

int Port_HasSecondPad(void) { return 0; }

void Port::ApplyExtras()
{
    if (NetPlay::Playing()) // a match is the same game on both consoles
        return;
    PortGame_Immortal(immortal);
    PortGame_AirJump(airJump);
    PortGame_ssSpeed = ssSpeed; // read by GameInfo.c's Port_UFO_HUD_Update
    PortGame_hiddenBoxes = hiddenBoxes; // read by GameInfo.c's HiddenBoxes
    PortGame_Character(character > CHAR_DEFAULT && character < CHAR_COUNT ? 1 << (character - 1) : 0);
    PortGame_cameraAhead = cameraAhead; // OPTIONS > CAMERA, read by PortGame_Tick
}

void Port::LoadScene(int category, int scene)
{
    if (NetPlay::Playing())
        return;
    if (category < 0 || category >= sceneInfo.categoryCount || scene < 0 || scene >= sceneInfo.listCategory[category].sceneCount)
        return;
    StopFullScreen();
    // The game stops its sound before it leaves a stage; a scene with no music of its own kept the last one's
    for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch) StopChannel(ch);
    const SceneListInfo *l   = &sceneInfo.listCategory[category];
    sceneInfo.activeCategory = (uint8)category;
    sceneInfo.listPos        = (uint16)(l->sceneOffsetStart + scene);
    sceneInfo.state          = ENGINESTATE_LOAD;
    PortGame_SceneMode(l->name); // the game mode follows the category (Encore Mode -> Encore), as the menus set it
}

// The intro is not a scene: the title screen plays it after waiting (TitleSetup_State_FadeToVideo). This does the same:
// the title scene is loaded again (it runs once the video ends), the music starts and the video plays over it, A, B
// or START skipping it. The title alternates the two musics; altMusic is the other one, IntroTee.ogg, which starts
// 1.8 s before the video.
static bool32 IntroSkip()
{
    const ControllerState &c = controller[CONT_ANY];
    if (!c.keyA.press && !c.keyB.press && !c.keyStart.press)
        return false;
    for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch)
        if (channels[ch].state == CHANNEL_STREAM)
            StopChannel(ch);
    return true;
}

void Port::PlayIntro(bool altMusic)
{
    if (NetPlay::Playing())
        return;
    for (int c = 0; c < sceneInfo.categoryCount; ++c) {
        const SceneListInfo *l = &sceneInfo.listCategory[c];
        for (int s = 0; s < l->sceneCount; ++s) {
            if (strcasecmp(sceneInfo.listData[l->sceneOffsetStart + s].name, "Title Screen"))
                continue;
            for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch)
                if (channels[ch].state == CHANNEL_STREAM)
                    StopChannel(ch);
            LoadScene(c, s);
            PlayStream(altMusic ? "IntroTee.ogg" : "IntroHP.ogg", 0, 0, 0, false);
            LoadVideo("Mania.ogv", altMusic ? 1.8 : 0.0, IntroSkip);
            return;
        }
    }
}

// ---------------------------------------------------------------- Sonic Mania Plus

bool Port::DataHasPlus()
{
    // Mighty's sprites are only in the data of the Plus version (1.06), which the PC versions all get; owning the DLC
    // is another matter, which the data cannot tell: the question says so.
    FileInfo info;
    InitFileInfo(&info);
    if (!LoadFile(&info, "Data/Sprites/Players/Mighty.bin", FMODE_RB))
        return false;
    CloseFile(&info);
    return true;
}

// Reopening the game from HOME keeps the smaller mode, only powering the console off and on restores it (seen in
// ../legend-of-doom-3ds as a New 3DS in 64 MB instead of 124), and the engine runs out of memory at startup: a black
// top screen and a bottom screen that answers nothing. Each model against its own mode: 124 MB on the New 3DS family,
// 80 MB on the Old 3DS / 2DS. Dev builds show it once when force-low-memory.txt is in the data folder.
//
// Why a console ends up in the smaller mode is not known yet. Luma3DS's PM (sysmodules/pm, launch.c) lowers the
// application's memory limit for a "Legacy" title (64 MB for most homebrew CIAs, the Homebrew Launcher's hosts, the
// system's own apps) before it loads it, and puts it back (process_monitor.c, cleanupProcess) only when that title has
// become the running application and then quits. A title asking for 124 MB never sets the limit, it takes what is
// there: a Legacy launch that fails between the two would leave every later title in 64 MB until a restart, which
// fits what is seen (exactly 64 MB, not the 80 of this RSF's old mode; reopening from HOME does not help). Unproven:
// MemoryReport's FROM and LIMIT are there to tell the cases apart.
const char *Port::MemoryReport()
{
    static char report[96];
    if (report[0])
        return report;
    s64 limit = 0;
    Handle reslimit = 0;
    if (R_SUCCEEDED(svcGetResourceLimit(&reslimit, CUR_PROCESS_HANDLE))) {
        ResourceLimitType type = RESLIMIT_COMMIT;
        svcGetResourceLimitLimitValues(&limit, reslimit, &type, 1);
        svcCloseHandle(reslimit);
    }
    // An application jump (libctru's chainloader, FBI's "Launch title", the updater's restart) hands over an argument
    // with the sender's title ID; a launch from HOME normally none.
    static u8 param[0x300];
    u8 hmac[0x20];
    u64 sender    = 0;
    bool received = false;
    char from[20] = "NONE";
    if (R_SUCCEEDED(APT_ReceiveDeliverArg(param, sizeof(param), hmac, &sender, &received)) && received)
        snprintf(from, sizeof(from), "%016llX", (unsigned long long)sender);
    snprintf(report, sizeof(report), "MEM %u MB, LIMIT %u MB, TYPE %u, FROM %s", (unsigned)(osGetMemRegionSize(MEMREGION_APPLICATION) >> 20),
             (unsigned)(limit >> 20), (unsigned)OS_KernelConfig->app_memtype, from);
    return report;
}

bool Port::LowMemoryStop(bool storageFailed)
{
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    const u32 expected = (isNew ? 124u : 80u) << 20;
    const u32 actual   = osGetMemRegionSize(MEMREGION_APPLICATION);
    const bool smaller = actual < expected;
    bool low           = smaller || storageFailed;
#if MANIA_DEV_TOOLS
    if (FILE *forced = fopen("sdmc:/3ds/Sonic Mania 3DS/force-low-memory.txt", "rb")) {
        fclose(forced);
        remove("sdmc:/3ds/Sonic Mania 3DS/force-low-memory.txt");
        low = true;
    }
#endif
    if (!low)
        return false;
    char mode[200];
    if (smaller)
        snprintf(mode, sizeof(mode), Tr("THE CONSOLE STARTED THE GAME IN ITS %u MB MODE INSTEAD OF %u MB."), (unsigned)(actual >> 20),
                 (unsigned)(expected >> 20));
    else
        snprintf(mode, sizeof(mode), "%s", Tr("THE GAME COULD NOT RESERVE ITS MEMORY."));
    // The report as the last line: a photo of this screen says what the console did (see MemoryReport). Started from
    // the Homebrew Launcher the title is the launcher's host: no restart into it, only the old advice.
    if (envIsHomebrew()) {
        const char *lines[3] = { mode, Tr("TURN THE CONSOLE OFF AND ON, THEN OPEN THE GAME AGAIN."), MemoryReport() };
        BottomUi::Ask(Tr("NOT ENOUGH MEMORY"), lines, 3, Tr("EXIT"), NULL);
        return true;
    }
    const char *lines[3] = { mode, Tr("RESTART RESTARTS THE CONSOLE STRAIGHT INTO THE GAME, WITH ITS FULL MEMORY."), MemoryReport() };
    // RESTART by itself after a few seconds (the player only has to wait); EXIT stops it
    if (BottomUi::Ask(Tr("NOT ENOUGH MEMORY"), lines, 3, Tr("RESTART"), Tr("EXIT"), NULL, 5) != 1)
        return true;
    const Result res = RebootIntoGame();
    char code[120];
    snprintf(code, sizeof(code), "NS %08lX, %s", (unsigned long)res, MemoryReport());
    const char *failed[3] = { Tr("THE CONSOLE COULD NOT RESTART."), Tr("TURN THE CONSOLE OFF AND ON, THEN OPEN THE GAME AGAIN."), code };
    BottomUi::Ask(Tr("NOT ENOUGH MEMORY"), failed, 3, Tr("EXIT"), NULL);
    return true;
}

// The console restarted into this title with the model's memory type (6 = 124 MB New 3DS, 3 = 80 MB Old 3DS / 2DS),
// as HOME does for a game that needs another mode: changing the memory split needs the firmware launched again, which
// also clears the limit Luma's PM leaves lowered on a New 3DS. Called with the screens and the audio up: NS's restart
// terminates every process, this one too. Returns only when the restart did not happen (the Result says why).
Result Port::RebootIntoGame()
{
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    u64 title  = 0;
    Result res = APT_GetProgramID(&title);
    if (R_SUCCEEDED(res))
        res = nsInit();
    if (R_FAILED(res))
        return res;
    res = NS_RebootToTitle(MEDIATYPE_SD, title, isNew ? 6 : 3);
    nsExit();
    if (R_FAILED(res))
        return res;
    // NS takes the console down from here; wait for it rather than run on (10 s at most)
    for (int i = 0; i < 100; ++i)
        svcSleepThread(100000000LL);
    return MAKERESULT(RL_PERMANENT, RS_CANCELED, RM_APPLICATION, RD_TIMEOUT);
}

void Port::LeaveWithoutHome()
{
    // APT answers "not found" (C880CFFA) while HOME is not running
    bool home  = true;
    Result res = APT_GetAppletInfo(APPID_HOMEMENU, NULL, NULL, &home, NULL, NULL);
    const bool notFound = R_FAILED(res) && R_DESCRIPTION(res) == RD_NOT_FOUND;
    DEV_LOG("exit: HOME running=%d (%08lX)", (int)(home && !notFound), (unsigned long)res);
    if (!notFound && (R_FAILED(res) || home))
        return;
    res = APT_HardwareResetAsync();
    DEV_LOG("exit: console restart asked (%08lX)", (unsigned long)res);
    if (R_FAILED(res)) {
        if (R_SUCCEEDED(res = nsInit()))
            res = NS_RebootSystem();
        DEV_LOG("exit: console restart asked to NS (%08lX)", (unsigned long)res);
        if (R_FAILED(res))
            return;
    }
    // the console goes down from here; wait for it rather than run on (10 s at most)
    for (int i = 0; i < 100; ++i)
        svcSleepThread(100000000LL);
}

void Port::OfferPlus()
{
    if (plusAsked || plus || !BottomUi::Ready() || !DataHasPlus())
        return;
    const char *lines[] = { Tr("THE GAME DATA HAS THE PLUS CONTENT: MIGHTY, RAY AND ENCORE MODE."),
                            Tr("TURN IT ON ONLY IF YOU OWN SONIC MANIA PLUS."), Tr("YOU CAN CHANGE IT IN OPTIONS > PLUS.") };
    const int answer = BottomUi::Ask(Tr("SONIC MANIA PLUS"), lines, 3, Tr("TURN ON"), Tr("LEAVE OFF"));
    if (answer < 0)
        return; // closed from HOME: ask again next time
    plus      = answer == 1;
    plusAsked = true;
    Save();
}

void Port::ApplyPlus()
{
#if RETRO_REV02
    if (SKU::userCore)
        SKU::userCore->values[0] = plus;
#endif
}

bool Port::PlusApplied()
{
#if RETRO_REV02
    return SKU::userCore && SKU::userCore->values[0];
#else
    return false;
#endif
}

bool Port::GpuMode()
{
#if MANIA_DEV_TOOLS
    return DevTools::GpuMode();
#else
    return gpu;
#endif
}

void Port::SetGpuMode(bool on)
{
#if MANIA_DEV_TOOLS
    DevTools::SetGpuMode(on);
#endif
    gpu = on;
}

bool Port::HideHud(uint16 classID)
{
    if (NetPlay::Playing()) // the HUD's Draw is part of the game (what it does must happen on both consoles)
        return false;
    if (hud == 0 || (hud == 1 && (tab != 0 || bottomOff))) // tab 0: GAME, which shows what the HUD shows (unless turned off)
        return false;
    PortGame_hudPrompts = hud == 1; // AUTO hides the numbers only; HIDDEN everything
    // The HUD's stage class ID, looked up again when the stage's class list changes.
    static uint32 hudHash[4];
    static bool hashed;
    static const void *seenList;
    static int32 seenCount = -1;
    static int hudID       = -1;
    if (!hashed) {
        GEN_HASH_MD5("HUD", hudHash);
        hashed = true;
    }
    if (seenList != (const void *)stageObjectIDs || seenCount != sceneInfo.classCount || sceneInfo.state == ENGINESTATE_LOAD) {
        seenList  = stageObjectIDs;
        seenCount = sceneInfo.classCount;
        hudID     = -1;
        for (int32 i = 0; i < sceneInfo.classCount; ++i)
            if (HASH_MATCH_MD5(objectClassList[stageObjectIDs[i]].hash, hudHash))
                hudID = i;
    }
    return hudID >= 0 && classID == hudID;
}

// ---------------------------------------------------------------- network (from ../zelda-tmc-3ds net_3ds.c)

// The sockets service's buffer, never given back: 1 MB on the New 3DS, 256 KB on the Old 3DS / 2DS, as in
// ../legend-of-doom-3ds (net_3ds.c), whose 2DS had no megabyte to spare either; here a megabyte failed on the 2DS after
// the engine's pools and the updater's libraries ("NO NETWORK SERVICE"). Transfers are slower with less.
static LightLock sNetLock = 1; // LightLock's unlocked value
static int sNetRefs;
static void *sSocBuffer;
static bool sAcReady;

bool Port::NetAcquire()
{
    LightLock_Lock(&sNetLock);
    bool ok = true;
    if (!sSocBuffer) {
        const Result ac = acInit();
        sAcReady        = R_SUCCEEDED(ac);
        bool isNew3DS = true;
        APT_CheckNew3DS(&isNew3DS);
        const u32 size = isNew3DS ? 1024 * 1024 : 256 * 1024;
        sSocBuffer     = memalign(0x1000, size);
        const Result soc = sAcReady && sSocBuffer ? socInit((u32 *)sSocBuffer, size) : -1;
        DEV_LOG("network: acInit %08lx, buffer %s (%lu KB), socInit %08lx", (unsigned long)ac, sSocBuffer ? "ok" : "NULL",
                (unsigned long)(size >> 10), (unsigned long)soc);
        if (!sAcReady || !sSocBuffer || R_FAILED(soc)) {
            free(sSocBuffer);
            sSocBuffer = NULL;
            if (sAcReady)
                acExit();
            sAcReady = false;
            ok       = false;
        }
    }
    if (ok)
        ++sNetRefs;
    LightLock_Unlock(&sNetLock);
    return ok;
}

void Port::NetRelease()
{
    // The service stays up once started (its buffer with it): in ../zelda-tmc-3ds socExit froze the game when the FTP
    // server stopped with a client still connected. The kernel closes the sessions when the process ends.
    LightLock_Lock(&sNetLock);
    if (sNetRefs > 0)
        --sNetRefs;
    LightLock_Unlock(&sNetLock);
}

bool Port::WifiConnected()
{
    u32 wifi = 0;
    if (sAcReady && R_SUCCEEDED(ACU_GetWifiStatus(&wifi)))
        return wifi != 0;
    return osGetWifiStrength() > 0; // without AC, as ../legend-of-doom-3ds
}

// ---------------------------------------------------------------- frame counter, restart

static u64 sSecondStart;
static unsigned sFrames, sPasses;
static float sFps, sGameFps;

enum { RELAUNCH_MS = 10000 };
static u64 sRelaunchAt; // osGetTime() the countdown ends at (0: none)

float Port::Fps() { return sFps; }
float Port::GameFps() { return sGameFps; }

void Port::RequestRelaunch() { sRelaunchAt = osGetTime() + RELAUNCH_MS; }

unsigned Port::RelaunchSecondsLeft(float *progress)
{
    const u64 at = sRelaunchAt;
    if (!at)
        return 0;
    const u64 now = osGetTime();
    if (progress)
        *progress = now >= at ? 1.0f : 1.0f - (float)(at - now) / (float)RELAUNCH_MS;
    return now >= at ? 1 : (unsigned)((at - now + 999) / 1000);
}

bool Port::FrameEnd()
{
    NetPlay::FrameEnd();
    const u64 now = svcGetSystemTick();
    if (!sSecondStart)
        sSecondStart = now;
    ++sPasses;
    if (!RenderDevice::CheckForFrameSkip()) // the pictures drawn and the logic passes, apart (issue #36)
        ++sFrames;
    if (now - sSecondStart >= SYSCLOCK_ARM11) {
        const double perSecond = (double)SYSCLOCK_ARM11 / (double)(now - sSecondStart);
        sFps         = (float)(sFrames * perSecond);
        sGameFps     = (float)(sPasses * perSecond);
        sFrames = sPasses = 0;
        sSecondStart = now;
    }
#if !MANIA_DEV_TOOLS
    ApplyExtras();      // the dev tools do it in their own frame end, as the next one
    BottomUi::Update(); // the dev tools call it from their own frame end
    if (DevFtp::Tick()) // an install over the install-only FTP: relaunch into it
        return true;
#endif
    if (Updater_ShouldClose()) // a 3DSX update: back to the Homebrew Launcher, which starts the new file
        return true;
    if (sRelaunchAt && osGetTime() >= sRelaunchAt) {
        // aptExit() starts this title again once the process has exited (as HOME -> close).
        aptSetChainloaderToSelf();
        return true;
    }
    return false;
}

#endif
