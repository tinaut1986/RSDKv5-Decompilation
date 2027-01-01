#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Net/NetPlay.hpp"

#if RETRO_NETPLAY

#if RETRO_PLATFORM == RETRO_VITA
#include "RSDK/Net/VitaCompat.hpp"
#else
#include <3ds.h>
#endif
#include <stdio.h>
#include <string.h>

#include "RSDK/Dev/CTR/BottomUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#if RETRO_PLATFORM == RETRO_VITA
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "VitaVersion.h" // platforms/Vita.cmake
#define NET_DATA     BASE_PATH
#define NET_PLATFORM 'v'
#define NET_STATS    1 // the link's numbers in the log
#define NET_TESTS    !PORT_IS_RELEASE
#else
#include "RSDK/Dev/CTR/Port.hpp"
#include "RSDK/Dev/CTR/PortVersion.h"
#define NET_DATA     "sdmc:/3ds/Sonic Mania 3DS/"
#define NET_PLATFORM 'c'
#define NET_STATS    MANIA_DEV_TOOLS
#define NET_TESTS    MANIA_DEV_TOOLS
#endif

#ifndef NETPLAY_TURN
#define NETPLAY_TURN ""
#endif

using namespace RSDK;
using namespace RSDK::NetPlay;

// Dev/CTR/NetUds.cpp: the 3DS's local wireless
namespace NetLink
{
bool HostUds(Connector &c);
bool JoinUds(Connector &c);
} // namespace NetLink

const char *const NetPlay::kZoneName[ZONES] = { "GREEN HILL",  "CHEMICAL PLANT", "STUDIOPOLIS", "FLYING BATTERY", "PRESS GARDEN",     "STARDUST SPEEDWAY",
                                                "HYDROCITY",   "MIRAGE SALOON",  "OIL OCEAN",   "LAVA REEF",      "METALLIC MADNESS", "TITANIC MONARCH" };

namespace
{

enum { CHARACTERS = 5, RESYNC_MAX = 4 };

Phase sPhase = OFF;
Way sWay;
bool sHost;
const char *sStatus = "";

char sServer[SERVER_MAX + 1];
bool sUseServer;
const char kServerFile[] = NET_DATA "netplay-server.txt"; // the address, then "server" or "p2p"

NetLink::Connector sConn;
Thread sThread;
volatile bool sThreadDone, sThreadOk;
NetLink::Transport *sLink;
NetLink::Session sSession;

Choice sPick = { NetLink::MODE_VERSUS, 0, 0, 0, 1 };
int sCharacter;
int sWins[2];
MatchResult sResult;

// The match
bool sPlaying, sStartHeld;
bool sFed; // this pass's own keys are taken: Gate may be asked again before it runs
NetLink::MatchConfig sCfg;
NetLink::MatchConfig sHeld; // a start both sides agreed on (sStartHeld), until this console can
int sResyncs;
uint16 sKeys[2];
u64 sWaitSince;
#if NET_STATS
u64 sNetTicks, sGateTicks; // since the last line on the link: the socket calls, and the whole of Gate
#endif
int32 sKeepPlus, sKeepNoSave;
bool32 sKeepConfirm, sKeepXY;

uint32 NowMs() { return (uint32)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000)); }

uint32 Fnv(uint32 h, const void *data, size_t words)
{
    const uint32 *p = (const uint32 *)data;
    for (size_t i = 0; i < words; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

void Identify(NetLink::Identity *id)
{
    memset(id, 0, sizeof(*id));
    String name;
    memset(&name, 0, sizeof(name));
    SKU::userStorage->GetUsername(&name);
    int n = 0;
    for (; n < name.length && n < NetLink::NAME_MAX; ++n) id->name[n] = (char)name.chars[n];
    if (!n)
        strcpy(id->name, "PLAYER");
    // A development build's version says little: two of them only play together when their code is the same. The two platforms'
    // code never is, so between a 3DS and a Vita the version alone decides (NetLink::SameGame): build both from the same source.
    static uint32 code;
    if (strstr(PORT_VERSION, "dev") && !code) {
        code = 1;
#if RETRO_PLATFORM == RETRO_VITA
        SceKernelMemBlockInfo mem;
        memset(&mem, 0, sizeof(mem));
        mem.size = sizeof(mem);
        if (sceKernelGetMemBlockInfoByAddr((void *)&Identify, &mem) >= 0)
            code = Fnv(2166136261u, mem.mappedBase, mem.mappedSize / 4);
#else
        MemInfo mem;
        PageInfo page;
        if (R_SUCCEEDED(svcQueryMemory(&mem, &page, (u32)&Identify)))
            code = Fnv(2166136261u, (const void *)mem.base_addr, mem.size / 4);
#endif
    }
    if (code)
        snprintf(id->version, sizeof(id->version), "%.30s %c%08lx", PORT_VERSION, NET_PLATFORM, (unsigned long)code);
    else
        snprintf(id->version, sizeof(id->version), "%.40s", PORT_VERSION);
    static uint32 data;
    if (!data) {
        data = 2166136261u;
        for (int32 i = 0; i < dataFileListCount; ++i) {
            data = Fnv(data, dataFileList[i].hash, 4);
            data = Fnv(data, &dataFileList[i].size, 1);
        }
        data |= 1;
    }
    id->dataHash = data;
    id->plus     = Port::plus && Port::DataHasPlus();
}

void ConnectThread(void *)
{
    bool ok = false;
    switch (sWay) {
#if RETRO_PLATFORM == RETRO_3DS
        case WAY_WIRELESS: ok = sHost ? NetLink::HostUds(sConn) : NetLink::JoinUds(sConn); break;
#endif
        case WAY_WIFI: ok = sHost ? NetLink::HostLan(sConn) : NetLink::JoinLan(sConn); break;
        default: ok = NetPlay::UseServer() ? NetLink::Server(sConn, sHost) : NetLink::Internet(sConn, sHost); break;
    }
    sThreadOk = ok;
    __sync_synchronize();
    sThreadDone = true;
}

void Connect(Way way, bool host, const char *code)
{
    if (sPhase != OFF && sPhase != FAILED)
        return;
    memset(&sConn, 0, sizeof(sConn));
    sConn.chosen = -1;
    sConn.status = "PLEASE WAIT";
    sWay         = way;
    sHost        = host;
    sPhase       = FAILED;
    sResult      = {};
    sWins[0] = sWins[1] = 0;
    NetLink::Identity me;
    Identify(&me);
    strcpy(sConn.name, me.name);
    if (way == WAY_WIRELESS) {
#if RETRO_PLATFORM != RETRO_3DS
        sStatus = "NO LOCAL WIRELESS HERE"; // the 3DS's own
        return;
#elif MANIA_DEV_TOOLS
        DevTools::SetFtp(false); // the wireless chip leaves the access point
#endif
    }
    else {
        if (!Port::NetAcquire()) {
            sStatus = "NO NETWORK SERVICE";
            return;
        }
        if (!Port::WifiConnected()) {
            sStatus = "NOT CONNECTED TO WI-FI";
            Port::NetRelease();
            return;
        }
        if (host && way == WAY_INTERNET)
            NetLink::MakeCode(sConn.code);
        else if (code)
            snprintf(sConn.code, sizeof(sConn.code), "%s", code);
        if (way == WAY_INTERNET)
            strcpy(sConn.relay, sServer);
        // A TURN account, for the routers that let nobody through: the player's own, else the one this build was made with
        if (way == WAY_INTERNET) {
            snprintf(sConn.turn, sizeof(sConn.turn), "%s", NETPLAY_TURN);
            if (FILE *f = fopen(NET_DATA "netplay-turn.txt", "r")) {
                char where[80], user[64], pass[64];
                if (fscanf(f, "%79s %63s %63s", where, user, pass) == 3 && strlen(where) + strlen(user) + strlen(pass) + 3 < sizeof(sConn.turn))
                    snprintf(sConn.turn, sizeof(sConn.turn), "%s %s %s", where, user, pass);
                fclose(f);
            }
        }
    }
    sThreadDone = sThreadOk = false;
    s32 prio                = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    sThread = threadCreate(ConnectThread, NULL, 32 * 1024, prio + 1 < 0x3F ? prio + 1 : 0x3F, 0, false);
    if (!sThread) {
        sStatus = "NOT ENOUGH MEMORY";
        if (way != WAY_WIRELESS)
            Port::NetRelease();
        return;
    }
    sPhase = CONNECTING;
    DEV_LOG("netplay: %s, way %d", host ? "host" : "join", (int)way);
}

void Unlink()
{
    sStartHeld = false;
    sSession.Close();
    if (sLink) {
        delete sLink;
        sLink = NULL;
        if (sWay != WAY_WIRELESS)
            Port::NetRelease();
        aptSetSleepAllowed(true);
    }
}

void PullStart()
{
    if (sSession.TakeStart(&sHeld))
        sStartHeld = true;
}

// The game goes back to the title screen with its own variables, whatever the match was doing.
void MatchOver(bool finished)
{
    if (!sPlaying)
        return;
    sResult          = {};
    sResult.valid    = true;
    sResult.finished = finished;
    sResult.mode     = sCfg.mode;
    if (finished && sCfg.mode == NetLink::MODE_VERSUS) {
        PortNetResult r;
        PortGame_NetResult(&r);
        sResult.winner = r.winner;
        for (int p = 0; p < 2; ++p) {
            sResult.p[p] = { r.finished[p] != 0, r.minutes[p], r.seconds[p], r.centis[p], r.rings[p], r.score[p] };
            if (r.winner == (1 << p))
                ++sWins[p];
        }
    }
    DEV_LOG("netplay: match over (%s) after %lu passes, delay %d, ping %d, %lu waits", finished ? "finished" : "left",
            (unsigned long)sSession.Tick(), sSession.Delay(), sSession.RttMs(), (unsigned long)sSession.stats.waits);
    sSession.EndMatch(!finished);
    // A restart of this match, or one asked for in it, dies with it; the next match, which the host has begun already, does not
    PullStart();
    if (!sStartHeld || sHeld.resync) {
        sSession.CancelStart();
        sStartHeld = false;
    }
    sPlaying           = false;
    PortGame_netMatch  = 0;
    PortGame_netPlayer = 0;
    sWaitSince         = 0;

    SKU::userCore->values[0]       = sKeepPlus;
    SKU::userStorage->noSaveActive = sKeepNoSave;
    engine.confirmFlip             = sKeepConfirm;
    engine.XYFlip                  = sKeepXY;
    PortGame_NetRestore();
    for (int32 i = 1; i < PLAYER_COUNT; ++i) inputSlots[i] = INPUT_AUTOASSIGN, inputSlotDevices[i] = NULL;
    memset(controller, 0, sizeof(controller));
    for (int32 c = 0; c < CHANNEL_COUNT; ++c) StopChannel(c);
    videoSettings.screenCount = 1;
    viewScreen                = 0;
    ForceHardReset(true);
    SetScene("Presentation", "Title Screen");
    sceneInfo.state = ENGINESTATE_LOAD;
#if RETRO_PLATFORM == RETRO_VITA
    Port::ApplyAccept();  // OPTIONS > ACCEPT BUTTON may have changed meanwhile
    VitaUi::OpenOnline(); // the result and the next match
#else
    Port::tab = 6; // BottomUi's TAB_ONLINE: the result and the next match
#endif
}

// A save asked for in the last pass is written by the next one, straight from the game's variables: not before that.
bool StorageBusy() { return ((SKU::DummyUserStorage *)SKU::userStorage)->fileList.Count() > 0; }

bool BeginMatch(const NetLink::MatchConfig &cfg)
{
    if (!sPlaying) {
        if (!PortGame_NetBackup()) {
            sStatus = "NOT ENOUGH MEMORY";
            return false;
        }
        sKeepPlus    = SKU::userCore->values[0];
        sKeepNoSave  = SKU::userStorage->noSaveActive;
        sKeepConfirm = engine.confirmFlip;
        sKeepXY      = engine.XYFlip;
        sResyncs     = 0;
    }
    sCfg = cfg;
#if RETRO_PLATFORM == RETRO_VITA
    VitaUi::CloseForMatch();
#endif
    if (sceneInfo.state == ENGINESTATE_VIDEOPLAYBACK)
        StopVideo();
    else if (sceneInfo.state == ENGINESTATE_SHOWIMAGE)
        videoSettings.dimMax = 1.0;
    for (int32 c = 0; c < CHANNEL_COUNT; ++c) StopChannel(c);

    // Nothing is saved during a match (the game is told so), both consoles have the same content and the same buttons
    SKU::userCore->values[0]       = cfg.plus;
    SKU::userStorage->noSaveActive = true;
    engine.confirmFlip = engine.XYFlip = true;

    PortNetStart s;
    memset(&s, 0, sizeof(s));
    s.versus       = cfg.mode == NetLink::MODE_VERSUS;
    s.character[0] = cfg.character[0];
    s.character[1] = cfg.character[1];
    s.items        = cfg.itemMode;
    s.zone         = cfg.zone;
    s.act          = cfg.act;
    s.plus         = cfg.plus;
    InputDevice *const pad = inputDeviceCount > 0 ? inputDeviceList[0] : NULL; // the console's buttons: the same ID on every one
    s.input                = pad ? pad->id : 1;
    s.lives        = cfg.lives;
    s.continues    = cfg.continues;
    s.score        = cfg.score;
    s.emeralds     = cfg.emeralds;
    s.nextSpecial  = cfg.nextSpecial;
    s.storedStage  = cfg.storedStage;
    PortGame_NetBegin(&s);
    PortGame_netTime  = (cfg.seed & 0x3FFFFFFF) + 1;
    PortGame_netMatch = 1;
    PortGame_netPlayer = s.versus ? sSession.Player() : 0;

    // What the engine keeps from one scene to the next
    // Versus: a pad in both slots (one missing opens the pause menu). Co-op: the second slot on "auto", as in one player:
    // the sidekick's Player_Create puts it there, and that would take the only pad there is away from player 1.
    for (int32 i = 0; i < PLAYER_COUNT; ++i) {
        const bool given    = i == 0 || (i == 1 && s.versus);
        inputSlots[i]       = given ? (int32)s.input : i == 1 ? (int32)INPUT_AUTOASSIGN : (int32)INPUT_NONE;
        inputSlotDevices[i] = given ? pad : NULL;
    }
    if (pad)
        pad->isAssigned = true;
    memset(controller, 0, sizeof(controller));
    memset(stickL, 0, sizeof(stickL));
#if RETRO_REV02
    memset(stickR, 0, sizeof(stickR));
    memset(triggerL, 0, sizeof(triggerL));
    memset(triggerR, 0, sizeof(triggerR));
#endif
    for (int32 i = 0; i < SCREEN_COUNT; ++i) {
        SetScreenSize((uint8)i, 400, 240);
        screens[i].position.x = screens[i].position.y = 0;
    }
    videoSettings.screenCount = 1; // the stage asks for two (Zone_StageLoad)
    viewScreen                = 0;
    engine.gameSpeed          = 1;
    engine.frameStep          = false;
    sceneInfo.debugMode       = false;
    sceneInfo.timeEnabled     = false;
    sceneInfo.activeCategory  = cfg.category;
    sceneInfo.listPos         = cfg.listPos;
    sceneInfo.state           = ENGINESTATE_LOAD;
    ForceHardReset(true);
    SetRandSeed((int32)cfg.seed);

    sSession.BeginMatch(NowMs());
    sKeys[0] = sKeys[1] = 0;
    sWaitSince          = 0;
    sFed                = false;
    sPlaying            = true;
    DEV_LOG("netplay: match, mode %d, scene %d/%d, characters %d %d, seed %08lx, delay %d, ping %d%s", cfg.mode, cfg.category, cfg.listPos,
            cfg.character[0], cfg.character[1], (unsigned long)cfg.seed, sSession.Delay(), sSession.RttMs(), cfg.resync ? ", again" : "");
    return true;
}

const char *ErrorText(NetLink::Error e)
{
    switch (e) {
        case NetLink::ERR_LEFT: return "THE OTHER PLAYER LEFT";
        case NetLink::ERR_VERSION: return "THE CONSOLES HAVE DIFFERENT VERSIONS OF THE PORT";
        case NetLink::ERR_DATA: return "THE CONSOLES HAVE DIFFERENT GAME DATA (DATA.RSDK)";
        default: return "THE CONNECTION WAS LOST";
    }
}

NetLink::MatchConfig Config(bool resync)
{
    NetLink::MatchConfig c;
    memset(&c, 0, sizeof(c));
    if (resync) {
        c = sCfg;
        if (c.mode == NetLink::MODE_COOP) { // the act they are in, with what they had
            PortNetStart now;
            memset(&now, 0, sizeof(now));
            PortGame_NetProgress(&now);
            c.category  = sceneInfo.activeCategory;
            c.listPos   = sceneInfo.listPos;
            c.lives     = (uint8)now.lives;
            c.continues = (uint8)now.continues;
            c.score     = now.score;
            c.emeralds  = (uint8)now.emeralds;
            c.nextSpecial = (uint8)now.nextSpecial;
            c.storedStage = (uint16)now.storedStage;
        }
    }
    else {
        c.mode         = (uint8)sPick.mode;
        c.character[0] = (uint8)(1 << sCharacter);
        c.character[1] = sSession.PeerCharacter();
        c.itemMode     = (uint8)sPick.items;
        c.plus         = PlusHere();
        c.zone         = (uint8)sPick.zone;
        c.act          = (uint8)sPick.act;
        c.lives        = c.mode == NetLink::MODE_VERSUS ? (uint8)sPick.lives : 3;
        for (int32 i = 0; i < sceneInfo.categoryCount; ++i)
            if (!strcmp(sceneInfo.listCategory[i].name, "Mania Mode")) {
                c.category = (uint8)i;
                c.listPos  = (uint16)(sceneInfo.listCategory[i].sceneOffsetStart
                                     + PortGame_ZoneListPos(sPick.zone, sPick.act, c.mode == NetLink::MODE_VERSUS || c.character[0] == 4));
            }
        const uint8 last = c.plus ? 16 : 4; // Mighty and Ray: Plus only
        for (uint8 &id : c.character)
            if (!id || id > last || (id & (id - 1)))
                id = 1;
    }
    c.resync = resync;
    const u64 t = svcGetSystemTick() ^ osGetTime();
    c.seed      = (uint32)(t ^ t >> 32) * 2654435761u;
    return c;
}

// Everything that would show a difference: where every object is, how it moves, and the random numbers' state. The
// music's objects follow what is heard, which is each console's own.
uint32 StateHash()
{
    static uint32 musicHash[4];
    static bool hashed;
    if (!hashed) {
        GEN_HASH_MD5("Music", musicHash);
        hashed = true;
    }
    int32 music = -1;
    for (int32 i = 0; i < sceneInfo.classCount; ++i)
        if (HASH_MATCH_MD5(objectClassList[stageObjectIDs[i]].hash, musicHash))
            music = i;
    uint32 h = (2166136261u ^ randSeed) * 16777619u;
    h        = (h ^ (sceneInfo.listPos | (uint32)sceneInfo.state << 16)) * 16777619u;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        const EntityBase &o = objectEntityList[e];
        if (!o.classID || o.classID == music)
            continue;
        const uint32 w[6] = { (uint32)e << 16 | o.classID, (uint32)o.position.x, (uint32)o.position.y, (uint32)o.velocity.x, (uint32)o.velocity.y,
                              (uint32)o.groundVel };
        h = Fnv(h, w, 6);
    }
    return h;
}

// Tests: orders sent with the keys (four bits of them are free), so that both consoles follow them in the same pass
enum { KEY_TESTFINISH = 0x8000, KEY_TESTHERE = 0x4000, KEY_TESTSPECIAL = 0x2000, KEY_TESTBONUS = 0x1000 };
volatile uint16 sTestKeys;

uint16 HeldKeys()
{
    uint16 out = 0;
#if RETRO_PLATFORM == RETRO_VITA
    if (VitaUi::Open()) // the buttons are the menu's; the match goes on
        return 0;
    // By their place, as on the 3DS: cross is its B, circle its A, square its Y, triangle its X. SELECT is the port's menu.
    static const u32 map[12] = { SCE_CTRL_UP, SCE_CTRL_DOWN, SCE_CTRL_LEFT, SCE_CTRL_RIGHT, SCE_CTRL_CROSS, SCE_CTRL_CIRCLE, 0, SCE_CTRL_SQUARE,
                                 SCE_CTRL_TRIANGLE, 0, SCE_CTRL_START, 0 };
    static const int32 dev[12] = { KEYMASK_UP, KEYMASK_DOWN, KEYMASK_LEFT, KEYMASK_RIGHT, KEYMASK_A, KEYMASK_B, KEYMASK_C, KEYMASK_X, KEYMASK_Y,
                                   KEYMASK_Z, KEYMASK_START, KEYMASK_SELECT };
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    pad.lx = pad.ly = 128;
    sceCtrlPeekBufferPositive(0, &pad, 1);
    u32 held = pad.buttons;
    if (pad.lx < 128 - 40) // the stick moves as the arrows, past the third of its way the game asks for
        held |= SCE_CTRL_LEFT;
    else if (pad.lx > 128 + 40)
        held |= SCE_CTRL_RIGHT;
    if (pad.ly < 128 - 40)
        held |= SCE_CTRL_UP;
    else if (pad.ly > 128 + 40)
        held |= SCE_CTRL_DOWN;
    for (int i = 0; i < 12; ++i)
        if ((held & map[i]) || (VitaDev::heldKeys & dev[i])) // (debug/input.txt)
            out |= 1 << i;
#else
    // The port's own buttons (Input/CTR/CTRInputDevice.cpp), in ControllerKeys' order
    static const u32 map[12] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_B, KEY_A, 0, KEY_Y, KEY_X, 0, KEY_START, KEY_SELECT };
    u32 held                 = hidKeysHeld();
#if MANIA_DEV_TOOLS
    held |= DevTools::injectKeys;
#endif
    for (int i = 0; i < 12; ++i)
        if (held & map[i])
            out |= 1 << i;
#endif
    return out;
}

// The connection ended by itself (or by the other player) while this side wanted it
void Dropped()
{
    sStatus = ErrorText(sSession.GetError());
    DEV_LOG("netplay: %s", sStatus);
    MatchOver(false);
    Unlink();
    sPhase = FAILED;
}

} // namespace

// ---------------------------------------------------------------- the bottom screen

void NetPlay::Init()
{
    PortGame_NetBoot();
    if (FILE *f = fopen(kServerFile, "r")) {
        char way[8] = "";
        if (fscanf(f, "%63s %7s", sServer, way) < 1)
            sServer[0] = 0;
        fclose(f);
        if (!strcmp(sServer, "-")) // none
            sServer[0] = 0;
        sUseServer = strcmp(way, "p2p") != 0; // a line written by hand on a PC: the address alone will do
    }
}

static void SaveServer()
{
    if (FILE *f = fopen(kServerFile, "w")) {
        fprintf(f, "%s\n%s\n", sServer[0] ? sServer : "-", sUseServer ? "server" : "p2p");
        fclose(f);
    }
}

const char *NetPlay::Server() { return sServer; }
bool NetPlay::ServerMissing() { return sConn.noServer; }
bool NetPlay::UseServer() { return sUseServer && sServer[0]; }
void NetPlay::SetServer(const char *address)
{
    snprintf(sServer, sizeof(sServer), "%s", address);
    sUseServer = sServer[0] != 0;
    SaveServer();
}
void NetPlay::SetUseServer(bool on)
{
    sUseServer = on && sServer[0];
    SaveServer();
}

Phase NetPlay::GetPhase() { return sPlaying ? PLAYING : sPhase; }
const char *NetPlay::Status() { return sPhase == CONNECTING && !sLink ? sConn.status : sStatus; }
Way NetPlay::GetWay() { return sWay; }
bool NetPlay::IsHost() { return sHost; }
const char *NetPlay::Code() { return sConn.code; }
int NetPlay::Router() { return sConn.router; }
const char *NetPlay::Address() { return sConn.address; }
int NetPlay::FoundCount() { return sConn.foundCount; }
const char *NetPlay::FoundName(int i) { return sConn.found[i].name; }
int NetPlay::Chosen() { return sConn.chosen; }
const char *NetPlay::PeerName() { return sSession.Peer().name; }
int NetPlay::PingMs() { return sSession.RttMs(); }
int NetPlay::InputDelay() { return sSession.Delay(); }
int NetPlay::Wins(int p) { return sWins[p & 1]; }
const MatchResult &NetPlay::LastResult() { return sResult; }
Choice &NetPlay::Pick() { return sPick; }

bool NetPlay::VersusAct(int zone, int act)
{
    // bit 0: act 1, bit 1: act 2
    static const uint8 kActs[ZONES] = { 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3 };
    return zone >= 0 && zone < ZONES && (kActs[zone] >> (act & 1) & 1);
}

// An act of the picked zone that can be played; with none, the next zone's (`step`: which way)
static void FitPick(int step)
{
    if (sPick.mode != NetLink::MODE_VERSUS)
        return;
    while (!NetPlay::VersusAct(sPick.zone, sPick.act)) {
        if (NetPlay::VersusAct(sPick.zone, sPick.act ^ 1))
            sPick.act ^= 1;
        else
            sPick.zone = (sPick.zone + ZONES + step) % ZONES;
    }
}
void NetPlay::NextMode()
{
    sPick.mode = sPick.mode == NetLink::MODE_VERSUS ? NetLink::MODE_COOP : NetLink::MODE_VERSUS;
    FitPick(1);
}
void NetPlay::NextZone(int step)
{
    sPick.zone = (sPick.zone + ZONES + step) % ZONES;
    FitPick(step);
}
void NetPlay::NextAct()
{
    sPick.act ^= 1;
    FitPick(1);
}
void NetPlay::NextLives() { sPick.lives = sPick.lives == 1 ? 3 : sPick.lives == 3 ? 0 : 1; }
bool NetPlay::PlusHere() { return Port::plus && Port::PlusApplied() && sSession.Peer().plus; }
bool NetPlay::Starting() { return sSession.StartPending() || sStartHeld; }

Choice NetPlay::HostPick()
{
    if (sHost)
        return sPick;
    const NetLink::MatchConfig &p = sSession.PeerPreview();
    Choice c                      = { p.mode, p.zone < ZONES ? p.zone : 0, p.act & 1, p.itemMode < 3 ? p.itemMode : 0, p.lives };
    return c;
}

int NetPlay::Character(int player)
{
    if (player == (sHost ? 0 : 1))
        return sCharacter;
    const int id = sSession.PeerCharacter();
    for (int i = 0; i < CHARACTERS; ++i)
        if (id == 1 << i)
            return i;
    return 0;
}

void NetPlay::NextCharacter() { sCharacter = (sCharacter + 1) % (PlusHere() ? (int)CHARACTERS : 3); }

unsigned NetPlay::WaitingMs() { return sPlaying && sWaitSince ? (unsigned)((svcGetSystemTick() - sWaitSince) / (SYSCLOCK_ARM11 / 1000)) : 0; }

void NetPlay::Host(Way way) { Connect(way, true, NULL); }
void NetPlay::Join(Way way, const char *code) { Connect(way, false, code); }
void NetPlay::ChooseFound(int i)
{
    if (sConn.chosen < 0 && i >= 0 && i < sConn.foundCount)
        sConn.chosen = i;
}

void NetPlay::Leave()
{
    if (sThread) {
        sConn.cancel = true; // FrameEnd puts it away once the thread is through
        return;
    }
    MatchOver(false);
    Unlink();
    sPhase = OFF;
}

void NetPlay::StartMatch()
{
    FitPick(1); // (the tests pick a zone by its number)
    if (sHost && sPhase == LOBBY && !sPlaying && !Starting())
        sSession.RequestStart(Config(false), NowMs());
}

void NetPlay::LeaveMatch() { MatchOver(false); }

void NetPlay::Shutdown()
{
    if (sThread) {
        sConn.cancel = true;
        threadJoin(sThread, 10000000000ULL);
        sThread = NULL;
    }
    Unlink();
    sPhase = OFF;
}

void NetPlay::Describe(char *out, unsigned cap)
{
    static const char *const kPhase[] = { "off", "connecting", "lobby", "playing", "failed" };
    snprintf(out, cap, "%s, way %d, %s, \"%s\" code %s peer %s ping %d delay %d spare %d pass %lu waits %lu waiting %u ms resyncs %d%s", kPhase[GetPhase()], (int)sWay,
             sHost ? "host" : "guest", Status(), sConn.code[0] ? sConn.code : "-", sSession.Peer().name[0] ? sSession.Peer().name : "-", PingMs(),
             InputDelay(), sSession.Spare(), (unsigned long)sSession.Tick(), (unsigned long)sSession.stats.waits, WaitingMs(), sResyncs,
             sSession.Desynced() ? " OUT OF STEP" : "");
}

// ---------------------------------------------------------------- the engine

bool NetPlay::Playing() { return sPlaying; }

int NetPlay::ViewScreen(int screenCount) { return sPlaying && screenCount > 1 ? sSession.Player() : 0; }

bool NetPlay::Gate()
{
    if (!sPlaying)
        return true;
#if RETRO_PLATFORM == RETRO_3DS
    hidScanInput(); // ProcessInput does not in a match (FillControllers)
#endif
    const u64 from = svcGetSystemTick();
    for (;;) {
#if NET_STATS
        const u64 netFrom = svcGetSystemTick();
#endif
        sSession.Poll(NowMs());
        if (sSession.GetState() == NetLink::CLOSED) {
            Dropped();
            return true; // on to the title screen
        }
        if (sSession.PeerAborted()) {
            sStatus = "THE OTHER PLAYER LEFT THE MATCH";
            MatchOver(false);
            return true;
        }
        if (!sFed) {
            const uint16 test = sTestKeys;
            sTestKeys         = 0;
            sSession.Feed(HeldKeys() | test, NowMs());
        }
        sFed = true;
#if NET_STATS
        sNetTicks += svcGetSystemTick() - netFrom;
#endif
        if (sSession.Ready())
            break;
        const u64 waited = svcGetSystemTick() - from;
        if (!sWaitSince)
            sWaitSince = from;
        if (waited > SYSCLOCK_ARM11 / 250) // 4 ms
            sSession.NoteWait(WaitingMs());
        if (waited > SYSCLOCK_ARM11 / 20) { // the system and the bottom screen get their turn
            RenderDevice::HoldPass(waited - SYSCLOCK_ARM11 / 60); // (this turn of the main loop took a pass's place already)
            return false;
        }
        svcSleepThread(500000);
    }
    // The time spent waiting moves this console's schedule. Left alone, the one whose clock is ahead stayed late for good: it
    // waited for the keys at every pass, and the frame skip, which only sees a late pass, dropped two pictures in three.
    if (sWaitSince)
        RenderDevice::HoldPass(svcGetSystemTick() - from);
    sWaitSince = 0;
    sSession.Take(sKeys);
    sFed = false;
#if NET_STATS
    sGateTicks += svcGetSystemTick() - from;
#endif
    PortGame_netTime = (sCfg.seed & 0x3FFFFFFF) + 1 + sSession.Tick() / 60;
    if (sSession.ShouldYield())
        RenderDevice::HoldPass(SYSCLOCK_ARM11 / 120);
    return true;
}

bool NetPlay::TestOrder(const char *what)
{
#if NET_TESTS
    const uint16 keys = !*what                     ? KEY_TESTFINISH
                        : !strcmp(what, "here")    ? KEY_TESTFINISH | KEY_TESTHERE
                        : !strcmp(what, "special") ? KEY_TESTSPECIAL
                        : !strcmp(what, "bonus")   ? KEY_TESTBONUS
                                                   : 0;
    if (!keys || !sPlaying)
        return false;
    sTestKeys = keys;
    return true;
#else
    (void)what;
    return false;
#endif
}

void NetPlay::FillControllers()
{
    for (int c = 0; c <= CONT_P2; ++c) {
        const uint16 k     = c == CONT_ANY ? sKeys[0] | sKeys[1] : sKeys[c - 1];
        InputState *to[12] = { &controller[c].keyUp, &controller[c].keyDown, &controller[c].keyLeft, &controller[c].keyRight,
                               &controller[c].keyA,  &controller[c].keyB,    &controller[c].keyC,    &controller[c].keyX,
                               &controller[c].keyY,  &controller[c].keyZ,    &controller[c].keyStart, &controller[c].keySelect };
        for (int i = 0; i < 12; ++i) to[i]->press = (k >> i) & 1;
    }
}

void NetPlay::AfterPass()
{
    if (!sPlaying)
        return;
    const uint32 tick = sSession.Tick();
#if NET_TESTS // never in a stable build: the other console's keys must not end an act
    const uint16 test = (sKeys[0] | sKeys[1]) & 0xF000;
    if (test) {
        DEV_LOG("netplay: test order %04x, pass %lu, scene %d/%d", test, (unsigned long)tick, sceneInfo.activeCategory, sceneInfo.listPos);
        if (test & KEY_TESTFINISH)
            {
                // versus, "finish here": to the places in debug/net-at.txt (x y x y and, optional, a collision plane each), the same file on both consoles
                int at[6] = { 0, 0, 0, 0, 0, 0 };
                FILE *f   = (test & KEY_TESTHERE) && sCfg.mode == NetLink::MODE_VERSUS ? fopen(NET_DATA "debug/net-at.txt", "r") : NULL;
                if (f) {
                    if (fscanf(f, "%d %d %d %d %d %d", &at[0], &at[1], &at[2], &at[3], &at[4], &at[5]) < 4)
                        at[0] = at[1] = at[2] = at[3] = 0;
                    fclose(f);
                    PortGame_NetMove(at);
                }
                else
                    PortGame_NetFinish(test & KEY_TESTHERE);
            }
        else
            PortGame_NetStage(test & KEY_TESTBONUS);
    }
    static int32 lastScene = -1; // the acts and scenes a match goes through
    if (sceneInfo.state != ENGINESTATE_LOAD && sceneInfo.listPos != lastScene) {
        lastScene = sceneInfo.listPos;
        DEV_LOG("netplay: pass %lu, scene %d/%d", (unsigned long)tick, sceneInfo.activeCategory, sceneInfo.listPos);
    }
#endif
    if (tick % NetLink::Session::CHECK_EVERY == 0)
        sSession.SetCheck(tick, StateHash());
#if NET_STATS
    if (tick % 600 == 0) { // how the link does, every ten seconds or so
        static u64 last;
        const u64 now = svcGetSystemTick();
        DEV_LOG("netplay: pass %lu, %.1f passes/s, %.1f fps, ping %d ms, delay %d, spare %d, waits %lu, packets %lu out %lu in, net %.2f ms gate %.2f ms a pass", (unsigned long)tick,
                last ? 600.0 * SYSCLOCK_ARM11 / (double)(now - last) : 0.0, Port::Fps(), sSession.RttMs(), sSession.Delay(), sSession.Spare(),
                (unsigned long)sSession.stats.waits, (unsigned long)sSession.stats.sent, (unsigned long)sSession.stats.received,
                sNetTicks / 600.0 / (SYSCLOCK_ARM11 / 1000), sGateTicks / 600.0 / (SYSCLOCK_ARM11 / 1000));
        sNetTicks = sGateTicks = 0;
        last = now;
    }
#endif
    // The end: the game leaves for its menus, the credits or a video, the same pass on both consoles
    const SceneListEntry &scene = sceneInfo.listData[sceneInfo.listPos];
    bool over = sceneInfo.state == ENGINESTATE_VIDEOPLAYBACK || sceneInfo.state == ENGINESTATE_SHOWIMAGE || sceneInfo.state == ENGINESTATE_DEVMENU;
    if (over && sceneInfo.state == ENGINESTATE_VIDEOPLAYBACK)
        StopVideo();
    if (sceneInfo.state == ENGINESTATE_LOAD && !strcmp(sceneInfo.listCategory[sceneInfo.activeCategory].name, "Presentation")
        && strcmp(scene.name, "Continue") && strcmp(scene.folder, "Continue"))
        over = true;
    if (over)
        MatchOver(true);
}

void NetPlay::KeepAlive()
{
    static uint32 last;
    const uint32 now = NowMs();
    if (!sLink || now - last < 50)
        return;
    last = now;
    sSession.Poll(now);
}

#if MANIA_DEV_TOOLS && RETRO_PLATFORM == RETRO_3DS
// SITE NETTEST host|join way mode zone matches seconds [act lives still]: matches that play themselves, each in the next zone, with the link's
// numbers in the log; "finish [here|special|bonus]" in a match: TestOrder. For the local wireless, which takes the console off the Wi-Fi and with it the remote control.
extern volatile u32 ctrPaceVblanks, ctrPaceRepeats, ctrPaceMaxRun;
namespace
{
struct {
    bool on, host, wasPlaying, ftp;
    int way, mode, zone, matches, seconds, act, lives, still, done;
    uint32 since, logged;
} sTest;

void TestStep(uint32 now)
{
    static uint32 ftpTry;
    if ((sTest.ftp || DevTools::swFtp) && !DevTools::FtpRunning() && !sTest.on && sPhase == OFF && !sThread && now - ftpTry > 3000) {
        ftpTry = now; // until it runs: right after a boot or the local wireless the Wi-Fi is not there yet
        DevTools::SetFtp(true);
    }
    if (!sTest.on)
        return;
    const uint32 in = now - sTest.since;
    switch (NetPlay::GetPhase()) { // (sPhase stays LOBBY in a match)
        case OFF:
            if (in < 1500) // (the reply goes out first)
                break;
            if (sTest.host)
                NetPlay::Host((Way)sTest.way);
            else
                NetPlay::Join((Way)sTest.way);
            sTest.since = now;
            break;
        case CONNECTING:
            if (!sTest.host && NetPlay::Chosen() < 0 && NetPlay::FoundCount())
                NetPlay::ChooseFound(0);
            if (in > 60000) {
                DEV_LOG("nettest: no link in 60 s: %s", NetPlay::Status());
                NetPlay::Leave();
                sTest.on = false;
            }
            break;
        case LOBBY:
            DevTools::injectKeys = 0;
            if (sTest.wasPlaying) {
                sTest.wasPlaying = false;
                sTest.since      = now;
                ++sTest.done;
                DEV_LOG("nettest: match %d over: %s", sTest.done, NetPlay::Status());
                break;
            }
            if (in > (sTest.host ? 4000u : 60000u)) {
                if (!sTest.host || sTest.done >= sTest.matches) {
                    DEV_LOG("nettest: end");
                    NetPlay::Leave();
                    sTest.on = false;
                    break;
                }
                NetPlay::Pick().mode = sTest.mode;
                NetPlay::Pick().zone = (sTest.zone + sTest.done) % ZONES;
                NetPlay::Pick().act   = sTest.act;
                NetPlay::Pick().lives = sTest.lives;
                NetPlay::StartMatch();
                sTest.since = now;
            }
            break;
        case PLAYING:
            if (!sTest.wasPlaying) {
                sTest.wasPlaying = true;
                sTest.since = sTest.logged = now;
                ctrPaceVblanks = ctrPaceRepeats = ctrPaceMaxRun = 0;
                break;
            }
            if (!sTest.still) // (else SITE INPUT moves the player)
                DevTools::injectKeys = KEY_RIGHT | (in / 500 % 3 == 0 ? KEY_A : 0);
            if (now - sTest.logged >= 5000) {
                char line[256];
                NetPlay::Describe(line, sizeof(line));
                DEV_LOG("nettest: scene %d/%d vblanks %lu repeated %lu longest %lu fps %.1f | %s", sceneInfo.activeCategory, sceneInfo.listPos,
                        (unsigned long)ctrPaceVblanks, (unsigned long)ctrPaceRepeats, (unsigned long)ctrPaceMaxRun, Port::Fps(), line);
                ctrPaceVblanks = ctrPaceRepeats = ctrPaceMaxRun = 0;
                sTest.logged = now;
            }
            if (sTest.host && in > (uint32)sTest.seconds * 1000)
                NetPlay::LeaveMatch();
            break;
        case FAILED:
            DEV_LOG("nettest: failed: %s", NetPlay::Status());
            NetPlay::Leave();
            sTest.on = false;
            break;
    }
    if (!sTest.on)
        DevTools::injectKeys = 0;
}
} // namespace

bool NetPlay::SelfTest(const char *spec)
{
    char role[8];
    if (spec && !strncmp(spec, "finish", 6))
        return TestOrder(spec[6] ? spec + 7 : "");
    if (!spec || sTest.on || sPhase != OFF)
        return false;
    sTest = {};
    sTest.lives = 1;
    if (sscanf(spec, "%7s %d %d %d %d %d %d %d %d", role, &sTest.way, &sTest.mode, &sTest.zone, &sTest.matches, &sTest.seconds, &sTest.act,
               &sTest.lives, &sTest.still) < 6
        || (unsigned)sTest.way >= WAY_INTERNET)
        return false;
    sTest.host  = role[0] == 'h';
    sTest.since = NowMs();
    sTest.ftp   = sTest.way == WAY_WIRELESS;
    sTest.on    = true;
    return true;
}
#endif

void NetPlay::FrameEnd()
{
#if RETRO_PLATFORM == RETRO_VITA
    VitaPowerTick();
#endif
    const uint32 now = NowMs();
#if MANIA_DEV_TOOLS && RETRO_PLATFORM == RETRO_3DS
    TestStep(now);
#endif
    if (sThread) {
        if (!sThreadDone)
            return;
        threadJoin(sThread, U64_MAX);
        threadFree(sThread);
        sThread = NULL;
        if (sThreadOk && !sConn.cancel) {
            NetLink::Identity me;
            Identify(&me);
#if RETRO_PLATFORM == RETRO_3DS
            sLink = NetLink::Pumped(sConn.link);
#else
            sLink = sConn.link;
#endif
            sSession.Open(sLink, sHost, sConn.sid, me, now);
            sStatus = "CONNECTING THE CONSOLES...";
            aptSetSleepAllowed(false);
        }
        else {
            if (sConn.link)
                delete sConn.link;
            if (sWay != WAY_WIRELESS)
                Port::NetRelease();
            sStatus = sConn.status;
            sPhase  = sConn.cancel ? OFF : FAILED;
            return;
        }
    }
    if (!sLink)
        return;
#if NET_STATS
    static bool waitLogged; // a match that stands still: which side lacks what
    if (WaitingMs() < 3000)
        waitLogged = false;
    else if (!waitLogged) {
        char line[200];
        sSession.Describe(line, sizeof(line));
        DEV_LOG("netplay: waiting for %u ms, last heard %lu ms ago: %s", WaitingMs(), (unsigned long)sSession.SilenceMs(now), line);
        waitLogged = true;
    }
#endif
    if (!sPlaying) {
        sSession.Poll(now);
        if (sSession.GetState() == NetLink::CLOSED) {
            Dropped();
            return;
        }
        if (sPhase == CONNECTING && sSession.GetState() == NetLink::LOBBY) {
            sPhase  = LOBBY;
            sStatus = "";
            DEV_LOG("netplay: with %s", sSession.Peer().name);
        }
        if (!PlusHere() && sCharacter > 2)
            sCharacter = 0;
        sSession.SetLobby(Config(false), (uint8)(1 << sCharacter));
    }
    else if (sHost && sSession.Desynced() && !Starting()) {
        // The consoles drifted apart: both start the act again from the host's
        DEV_LOG("netplay: OUT OF STEP at pass %lu, scene %d/%d", (unsigned long)sSession.DesyncTick(), sceneInfo.activeCategory, sceneInfo.listPos);
        if (++sResyncs > RESYNC_MAX) {
            sStatus = "THE CONSOLES KEEP GETTING OUT OF STEP";
            MatchOver(false);
        }
        else
            sSession.RequestStart(Config(true), now);
    }
    PullStart();
    // The next match while the last one still runs here: its end is a few passes away, or never comes (the host is gone from it)
    if (sStartHeld && sPlaying && !sHeld.resync) {
        if (WaitingMs() < 300)
            return;
        MatchOver(false);
    }
    if (sStartHeld && !StorageBusy()) {
        sStartHeld = false;
        sStatus    = "";
        if (!BeginMatch(sHeld)) {
            const char *why = sStatus;
            Unlink();
            sStatus = why;
            sPhase  = FAILED;
        }
    }
}

#endif
