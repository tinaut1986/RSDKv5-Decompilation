#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Graphics/CTR/GpuFrame.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include "RSDK/Dev/CTR/Updater.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#include "VitaVersion.h" // PORT_IS_BETA, PORT_IS_RELEASE (platforms/Vita.cmake)

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

using namespace RSDK;

extern bool gifCheck; // Sprite.cpp: every sprite sheet decoded by both GIF decoders and compared (the log says where not)

bool VitaDev::gpu    = true;
bool VitaDev::record = true;
bool VitaDev::gpu3d  = true;
bool VitaDev::wholeFiles = true;
bool VitaDev::videoThread = true;
bool VitaDev::gpuTime     = false;
bool VitaDev::showPicture = true;
bool VitaDev::showOverlay = true;
bool VitaDev::drawLayers  = true;
bool VitaDev::drawSprites = true;
bool VitaDev::layerSpans  = true;
bool VitaDev::layerWaves  = true;
volatile int32 VitaDev::heldKeys = 0;
bool VitaDev::layerDepth  = true;
bool VitaDev::flatRoto    = true;
bool VitaDev::flatVert    = true;
bool VitaDev::solidTiles  = true;
bool VitaDev::rotoSpans   = true;
bool VitaDev::rotoDepth   = true;
bool VitaDev::cmdStats    = false;
int32 VitaDev::skipCmdTypes = 0;
bool VitaDev::freeze        = false;
int32 VitaDev::tallBackgrounds = 1;
int32 VitaDev::uiLayer         = 1;
int32 VitaDev::skipLayerKinds = 0;
int32 VitaDev::skipLayerIndex = 0;
int32 VitaDev::spanTiles      = 1024;
int32 VitaDev::spanParts      = 64;
int32 VitaDev::forceOpaque    = 0;
int32 VitaDev::testFill       = 0;
int32 VitaDev::tileQuadMin    = 4;
unsigned long long VitaDev::stageUs[VitaDev::STAGE_COUNT];
unsigned long long VitaDev::faces3D, VitaDev::scenes3D, VitaDev::modes3D;
unsigned long long VitaDev::NowUs() { return sceKernelGetProcessTimeWide(); }
bool VitaDev::stencilView = false;

// Special Stage helpers, as the 3DS's SITE SET ufonofall / ufotime (not saved): "ufonofall 1", the playfield's holes
// and its edge read as ground (GetTile); "ufotime 1", the countdown kept at 50 or more.
static bool sUfoNoFall, sUfoTime;
static bool InUfo() { return sceneInfo.listData && !strncmp(sceneInfo.listData[sceneInfo.listPos].folder, "UFO", 3); }
bool RSDK::DevNoFall() { return sUfoNoFall && InUfo(); }
// UFO_Setup's static variables as the game (Plus, GAME_VERSION 1.06) lays them out, up to the countdown
struct UfoSetupStatics {
    uint16 classID;
    uint8 active;
    void (*deformCB)();
    int32 timedOut, encoreStage, machLevel, scoreBonus, machPoints, rings;
};
static UfoSetupStatics *UfoSetup()
{
    static uint32 hash[4];
    static bool hashed;
    if (!hashed) {
        GEN_HASH_MD5("UFO_Setup", hash);
        hashed = true;
    }
    for (int32 i = 0; i < sceneInfo.classCount; ++i) {
        ObjectClass &oc = objectClassList[stageObjectIDs[i]];
        if (HASH_MATCH_MD5(oc.hash, hash) && oc.staticVars && *oc.staticVars)
            return (UfoSetupStatics *)*oc.staticVars;
    }
    return NULL;
}

namespace
{

FILE *sLog;

void DataPath(char *out, size_t size, const char *name) { snprintf(out, size, "%s%s", SKU::userFileDir, name); }

// "name 0|1" lines
void ReadSwitches()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/gpu.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char name[32];
    int value;
    while (fscanf(f, "%31s %d", name, &value) == 2) {
        // the ones that take a number
        if (!strcmp(name, "gpuclock")) {
            const int rc = scePowerSetGpuClockFrequency(value);
            VitaDev::Log("switch gpuclock %d: rc 0x%08x, now %d MHz", value, (unsigned)rc, scePowerGetGpuClockFrequency());
            continue;
        }
        if (!strcmp(name, "scale")) {
            if (value >= 0 && value < Port::SCALE_COUNT)
                Port::scale = value;
            VitaDev::Log("switch scale %d", Port::scale);
            continue;
        }
        if (!strcmp(name, "view")) {
            Port::wideView = value != 0;
            VitaDev::Log("switch view %d", value);
            continue;
        }
        if (!strcmp(name, "fps")) {
            Port::fps = value;
            VitaDev::Log("switch fps %d", value);
            continue;
        }
        if (!strcmp(name, "tilequads")) {
            VitaDev::tileQuadMin = value;
            VitaDev::Log("switch tilequads %d", value);
            continue;
        }
        if (!strcmp(name, "uilayer")) {
            VitaDev::uiLayer = value;
            VitaDev::Log("switch uilayer %d", value);
            continue;
        }
        if (!strcmp(name, "tallbg")) {
            VitaDev::tallBackgrounds = value;
            VitaDev::Log("switch tallbg %d", value);
            continue;
        }
        if (!strcmp(name, "skipcmds")) {
            VitaDev::skipCmdTypes = value;
            VitaDev::Log("switch skipcmds %d", value);
            continue;
        }
        if (!strcmp(name, "testfill")) {
            VitaDev::testFill = value;
            VitaDev::Log("switch testfill %d", value);
            continue;
        }
        if (!strcmp(name, "forceopaque")) {
            VitaDev::forceOpaque = value;
            VitaDev::Log("switch forceopaque %d", value);
            continue;
        }
        if (!strcmp(name, "spantiles")) {
            VitaDev::spanTiles = value;
            VitaDev::Log("switch spantiles %d", value);
            continue;
        }
        if (!strcmp(name, "spanparts")) {
            VitaDev::spanParts = value;
            VitaDev::Log("switch spanparts %d", value);
            continue;
        }
        if (!strcmp(name, "skiplayer")) {
            VitaDev::skipLayerIndex = value;
            VitaDev::Log("switch skiplayer %d", value);
            continue;
        }
        if (!strcmp(name, "skiplayers")) {
            VitaDev::skipLayerKinds = value;
            VitaDev::Log("switch skiplayers %d", value);
            continue;
        }
        if (!strcmp(name, "frameskip")) {
            Port::frameSkip = value != 0;
            VitaDev::Log("switch frameskip %d", value);
            continue;
        }
        bool *sw = !strcmp(name, "gpu") ? &VitaDev::gpu : !strcmp(name, "record") ? &VitaDev::record : !strcmp(name, "gpu3d") ? &VitaDev::gpu3d
                   : !strcmp(name, "whole") ? &VitaDev::wholeFiles
                   : !strcmp(name, "gifcheck") ? &gifCheck
                   : !strcmp(name, "vthread") ? &VitaDev::videoThread
                   : !strcmp(name, "stencilview") ? &VitaDev::stencilView
                   : !strcmp(name, "gputime") ? &VitaDev::gpuTime
                   : !strcmp(name, "showpic") ? &VitaDev::showPicture
                   : !strcmp(name, "showui") ? &VitaDev::showOverlay
                   : !strcmp(name, "layers") ? &VitaDev::drawLayers
                   : !strcmp(name, "sprites") ? &VitaDev::drawSprites
                   : !strcmp(name, "layerspans") ? &VitaDev::layerSpans
                   : !strcmp(name, "layerwaves") ? &VitaDev::layerWaves
                   : !strcmp(name, "layerdepth") ? &VitaDev::layerDepth
                   : !strcmp(name, "flatroto") ? &VitaDev::flatRoto
                   : !strcmp(name, "flatvert") ? &VitaDev::flatVert
                   : !strcmp(name, "solidtiles") ? &VitaDev::solidTiles
                   : !strcmp(name, "rotospans") ? &VitaDev::rotoSpans
                   : !strcmp(name, "rotodepth") ? &VitaDev::rotoDepth
                   : !strcmp(name, "cmdstats") ? &VitaDev::cmdStats
                   : !strcmp(name, "freeze") ? &VitaDev::freeze
                   : !strcmp(name, "ufonofall") ? &sUfoNoFall
                   : !strcmp(name, "ufotime") ? &sUfoTime
                                            : NULL;
        if (sw) {
            *sw = value != 0;
            VitaDev::Log("switch %s %d", name, value);
        }
    }
    fclose(f);
    remove(path);
}

void ReadSceneJump()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/scene.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    int32 cat = -1, pos = -1;
    const int32 got = fscanf(f, "%d %d", &cat, &pos);
    fclose(f);
    remove(path);
    if (got == 2)
        Port::LoadScene(cat, pos);
}

// debug/ach.txt: an achievement's identifier (ACH_GHZ...): unlocked as the game does (the notice, the tab, the trophy;
// it stays unlocked), as the 3DS's SITE ACH
void ReadAchievement()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/ach.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    static char id[48];
    const int32 got = fscanf(f, "%47s", id);
    fclose(f);
    remove(path);
    if (got == 1) {
        static SKU::AchievementID ach;
        ach.identifier = id;
        SKU::TryUnlockAchievement(&ach);
        VitaDev::Log("achievement %s", id);
    }
}

// debug/spawn.txt: an object class's name (ActClear...), and optionally a slot and 1 to freeze the engine: one is made at
// player 1 (in that slot), as the game makes it ("GameOver 16 1": the game over, as a death with no lives left); a class
// the scene has not loaded is logged
void ReadSpawn()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/spawn.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char name[48];
    int32 slot = -1, freeze = 0;
    const int32 got = fscanf(f, "%47s %d %d", name, &slot, &freeze);
    fclose(f);
    remove(path);
    if (got < 1 || sceneInfo.state != ENGINESTATE_REGULAR)
        return;
    RETRO_HASH_MD5(hash);
    GEN_HASH_MD5(name, hash);
    for (int32 c = 1; c < sceneInfo.classCount; ++c) {
        if (HASH_MATCH_MD5(objectClassList[stageObjectIDs[c]].hash, hash)) {
            Entity *player = &objectEntityList[0];
            if (slot >= 0 && slot < ENTITY_COUNT)
                ResetEntitySlot(slot, c, NULL);
            else
                CreateEntity(c, NULL, player->position.x, player->position.y);
            if (freeze == 1)
                sceneInfo.state = ENGINESTATE_FROZEN;
            VitaDev::Log("spawn %s", name);
            return;
        }
    }
    VitaDev::Log("spawn %s: not in this scene", name);
}

// debug/look.txt: "x y", a place of the stage in pixels: the camera leaves the player and stays there until the next load
void ReadLook()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/look.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    int32 x = 0, y = 0;
    const int32 got = fscanf(f, "%d %d", &x, &y);
    fclose(f);
    remove(path);
    if (got == 2 && sceneInfo.state == ENGINESTATE_REGULAR)
        PortGame_LookAt(x << 16, y << 16);
}

// debug/char.txt: EXTRAS > CHARACTER's value (0 default, 1 Sonic .. 5 Ray), EXTRAS turned on with it; not saved
void ReadCharacter()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/char.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    int32 v = -1;
    const int32 got = fscanf(f, "%d", &v);
    fclose(f);
    remove(path);
    if (got == 1 && v >= 0 && v < Port::CHAR_COUNT) {
        Port::extras    = true;
        Port::character = v;
        VitaDev::Log("character %d", v);
    }
}

} // namespace

void VitaDev::DumpLayers()
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/layers.bin");
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fwrite("RSLY", 1, 4, f);
    fwrite(fullPalette, sizeof(fullPalette), 1, f);
    fwrite(gfxLineBuffer, 1, SCREEN_YSIZE, f); // palette bank per screen line
    fwrite(tilesetPixels, 1, TILESET_SIZE, f);
    for (int32 l = 0; l < LAYER_COUNT; ++l) {
        const TileLayer &t = tileLayers[l];
        if (!t.layout || !t.xsize || !t.ysize)
            continue;
        const int32 hdr[10] = { l, t.type, t.drawGroup[0], t.widthShift, t.xsize, t.ysize, t.parallaxFactor, t.scrollSpeed, t.scrollPos,
                                t.scrollInfoCount };
        fwrite(hdr, sizeof(hdr), 1, f);
        fwrite(t.layout, sizeof(uint16), (size_t)t.ysize << t.widthShift, f);
        fwrite(t.lineScroll, 1, (size_t)t.ysize * TILE_SIZE, f);
        for (int32 i = 0; i < t.scrollInfoCount; ++i) {
            const int32 s[5] = { t.scrollInfo[i].tilePos, t.scrollInfo[i].parallaxFactor, t.scrollInfo[i].scrollSpeed,
                                 t.scrollInfo[i].scrollPos, t.scrollInfo[i].deform };
            fwrite(s, sizeof(s), 1, f);
        }
    }
    fclose(f);
    Log("dumplayers: %s written", path);
}

void VitaDev::Log(const char *fmt, ...)
{
    if (!sLog) {
        char path[0x100];
        DataPath(path, sizeof(path), "debug");
        sceIoMkdir(path, 0777); // a fresh install has no debug folder
        DataPath(path, sizeof(path), "debug/gpu-log.txt");
        sLog = fopen(path, "w");
        if (!sLog)
            return;
    }
    va_list args;
    va_start(args, fmt);
    vfprintf(sLog, fmt, args);
    va_end(args);
    fputc('\n', sLog);
    fflush(sLog);
}

// Local builds (neither beta nor release) keep the console reachable while it is measured with nobody at it: the
// auto-suspend put it to sleep after a few minutes without input, game open or not, and the Wi-Fi went with it (the
// dev plugin and VSA's web then stopped answering). The power tick resets every timer (the default tick): holding off
// only the suspend still let the screen go off and come back locked, the game running behind the lock screen. SceNet
// up keeps the Wi-Fi in use. Betas and releases suspend as any game does.
static void KeepAwake()
{
#if !PORT_IS_BETA && !PORT_IS_RELEASE
    static bool net;
    if (!net) {
        net = true;
        VitaDev::Log("keep awake: net %s", Updater_NetUp() ? "up" : "failed");
    }
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
#endif
}

// Whether any of the files that Poll reads is there, looked for from a thread of its own: opening them all in the main
// loop, four times a second, cost up to a refresh each time (Encore's Lava Reef 1 in the wide view: 58 fps, 59.9 without).
static volatile bool sFilesSeen, sNetSeen;

static int WatchFiles(SceSize, void *)
{
    static const char *const names[] = { "gpu.txt", "scene.txt", "ach.txt", "char.txt", "spawn.txt", "look.txt", "cmds.req", "shot.req" };
    char path[0x100], name[0x40];
    while (true) {
        SceIoStat stat;
        for (const char *n : names) {
            snprintf(name, sizeof(name), "debug/%s", n);
            DataPath(path, sizeof(path), name);
            if (sceIoGetstat(path, &stat) >= 0)
                sFilesSeen = true;
        }
        DataPath(path, sizeof(path), "debug/net.txt");
        if (sceIoGetstat(path, &stat) >= 0)
            sNetSeen = true;
        int32 keys = 0;
        DataPath(path, sizeof(path), "debug/input.txt");
        if (FILE *f = fopen(path, "r")) {
            if (fscanf(f, "%x", (unsigned *)&keys) != 1)
                keys = 0;
            fclose(f);
        }
        VitaDev::heldKeys = keys;
        sceKernelDelayThread(250 * 1000);
    }
    return 0;
}

// debug/net.txt, one command a line (the file is deleted once read): "host", "join" (SAME WI-FI), "hostnet", "joinnet CODE" (INTERNET), "choose N", "pick MODE
// ZONE ACT ITEMS [LIVES]" (the host's: 0 versus / 1 co-op, 0-11, 0-1, 0-2; 1, 3 or 0 for no limit), "char N", "start", "finish [here|special|bonus]" (NetPlay::TestOrder), "leavematch", "leave", "state" (the link
// to debug/net-state.txt; every other command writes it too)
void VitaDev::NetPoll()
{
#if RETRO_NETPLAY
    if (!sNetSeen)
        return;
    sNetSeen = false;
    char path[0x100];
    DataPath(path, sizeof(path), "debug/net.txt");
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char text[256];
    text[fread(text, 1, sizeof(text) - 1, f)] = 0;
    fclose(f);
    remove(path);
    char *rest = NULL;
    for (char *line = strtok_r(text, "\r\n", &rest); line; line = strtok_r(NULL, "\r\n", &rest)) {
        char cmd[16] = "";
        int a[5]     = { 0, 0, 0, 0, 1 };
        sscanf(line, "%15s %d %d %d %d %d", cmd, &a[0], &a[1], &a[2], &a[3], &a[4]);
        if (strcmp(cmd, "state"))
            Log("net: %s", line);
        if (!strcmp(cmd, "host"))
            NetPlay::Host(NetPlay::WAY_WIFI);
        else if (!strcmp(cmd, "join"))
            NetPlay::Join(NetPlay::WAY_WIFI);
        else if (!strcmp(cmd, "hostnet"))
            NetPlay::Host(NetPlay::WAY_INTERNET);
        else if (!strcmp(cmd, "joinnet"))
            NetPlay::Join(NetPlay::WAY_INTERNET, strlen(line) > 8 ? line + 8 : "");
        else if (!strcmp(cmd, "choose"))
            NetPlay::ChooseFound(a[0]);
        else if (!strcmp(cmd, "pick") && a[0] >= 0 && a[0] < 2 && a[1] >= 0 && a[1] < NetPlay::ZONES && a[2] >= 0 && a[2] < 2 && a[3] >= 0 && a[3] < 3)
            NetPlay::Pick() = { a[0], a[1], a[2], a[3], a[4] };
        else if (!strcmp(cmd, "char"))
            for (int i = 0; i < 5 && NetPlay::Character(NetPlay::IsHost() ? 0 : 1) != a[0]; ++i) NetPlay::NextCharacter();
        else if (!strcmp(cmd, "start"))
            NetPlay::StartMatch();
        else if (!strcmp(cmd, "finish"))
            NetPlay::TestOrder(strlen(line) > 7 ? line + 7 : "");
        else if (!strcmp(cmd, "leavematch"))
            NetPlay::LeaveMatch();
        else if (!strcmp(cmd, "leave"))
            NetPlay::Leave();
    }
    DataPath(path, sizeof(path), "debug/net-state.txt");
    if (FILE *o = fopen(path, "w")) {
        char state[256];
        NetPlay::Describe(state, sizeof(state));
        fprintf(o, "%s\naddress %s, found %d", state, NetPlay::Address(), NetPlay::FoundCount());
        for (int i = 0; i < NetPlay::FoundCount(); ++i) fprintf(o, ", %d: %s", i, NetPlay::FoundName(i));
        fprintf(o, "\nscene %d/%d state %d, screen %dx%d, screens %d, shown %d, %.1f fps\n", sceneInfo.activeCategory, sceneInfo.listPos, sceneInfo.state,
                screens[0].size.x, screens[0].size.y, videoSettings.screenCount, (int)viewScreen, Port::Fps());
        fclose(o);
    }
#endif
}

bool VitaDev::Poll()
{
    static int32 poll = 0;
    if (++poll < 30)
        return false;
    poll = 0;
    static bool watching;
    if (!watching) {
        watching            = true;
        const SceUID thread = sceKernelCreateThread("mania_debugfiles", WatchFiles, 0x10000100 + 20, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (thread >= 0)
            sceKernelStartThread(thread, 0, NULL);
    }
    struct Timed {
        unsigned long long start = NowUs();
        ~Timed() { stageUs[STAGE_POLL] += NowUs() - start; }
    } timed;
    KeepAwake();
    if (sUfoTime && InUfo()) {
        UfoSetupStatics *u = UfoSetup();
        if (u && u->rings < 50)
            u->rings = 50;
    }
    if (!sFilesSeen)
        return false;
    sFilesSeen = false;
    ReadSwitches();
    ReadSceneJump();
    ReadAchievement();
    ReadCharacter();
    ReadSpawn();
    ReadLook();
    char path[0x100];
    // debug/cmds.req: the next recorded frame's command list to debug/cmds.txt
    DataPath(path, sizeof(path), "debug/cmds.req");
    if (FILE *req = fopen(path, "rb")) {
        fclose(req);
        remove(path);
        static char out[0x100];
        DataPath(out, sizeof(out), "debug/cmds.txt");
        GpuFrame::dumpPath    = out;
        GpuFrame::dumpRequest = true;
    }
    DataPath(path, sizeof(path), "debug/shot.req");
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    fclose(f);
    remove(path);
    return true;
}

void VitaDev::WriteShot(const uint16 *pixels, int32 width, int32 height, int32 pitch)
{
    char path[0x100];
    DataPath(path, sizeof(path), "debug/shot.raw");
    FILE *o = fopen(path, "wb");
    if (o) {
        const uint16 size[2] = { (uint16)width, (uint16)height };
        fwrite(size, sizeof(size), 1, o);
        for (int32 y = 0; y < height; ++y) fwrite(pixels + y * pitch, sizeof(uint16), width, o);
        fclose(o);
    }
    DataPath(path, sizeof(path), "debug/state.txt");
    o = fopen(path, "w");
    if (o) {
        SceneListEntry *entry = sceneInfo.listData ? &sceneInfo.listData[sceneInfo.listPos] : NULL;
        PortGameInfo info;
        PortGame_GetInfo(&info);
        fprintf(o, "scene %d %d %s state %d timer %d\nmode %d char %d sidekick %d player %d\n", sceneInfo.activeCategory, sceneInfo.listPos,
                entry ? entry->name : "-", sceneInfo.state, sceneInfo.timeCounter, info.gameMode, info.character, info.sidekick, info.playerValid);
        fclose(o);
    }
}

#endif
