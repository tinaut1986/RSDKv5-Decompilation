// One console: the real netplay code with a pretend game. Built as a library, loaded twice (netplay.cpp).
#include "../../../RSDKv5/RSDK/Net/NetPlay.cpp"
#include "console.hpp"

World *world;
int PortGame_netMatch, PortGame_netPlayer;
unsigned PortGame_netTime;
static ConsoleHooks *hooks;
static int saves = 1234, kept;   // the game's variables: a match must give them back
static bool haveKept;
static int endAt, passInScene;
static uint32_t matchSeed;

void PortGame_NetBoot(void) {}
int PortGame_NetBackup(void) { hooks->Check(!haveKept, "a second backup over the first"); return kept = saves, haveKept = true, 1; }
void PortGame_NetBegin(const PortNetStart *s) { hooks->Check(SKU::theStorage.fileList.n == 0, "started over a save being written"); saves = -1; endAt = 200 + s->zone * 300 + s->act * 77; }
void PortGame_NetRestore(void) { hooks->Check(haveKept, "nothing to restore"); saves = kept, haveKept = false; }
void PortGame_NetResult(PortNetResult *o) { memset(o, 0, sizeof(*o)); o->winner = 1 + randSeed % 2; }
void PortGame_NetProgress(PortNetStart *o) { o->lives = 2; }
int PortGame_ZoneListPos(int, int act, int) { return act; }
namespace NetLink {
bool HostUds(Connector &) { return false; }
bool JoinUds(Connector &) { return false; }
static bool Take(Connector &c) { c.link = hooks->Link(), c.sid = hooks->Sid(); return true; }
bool HostLan(Connector &c) { return Take(c); }
bool JoinLan(Connector &c) { return Take(c); }
bool Internet(Connector &c, bool) { return Take(c); }
bool Server(Connector &c, bool) { return Take(c); }
Transport *Pumped(Transport *link) { return link; }
void MakeCode(char *o) { strcpy(o, "ABCDEFGH"); }
}

struct Real : ConsoleApi {
    void Start(World *w, ConsoleHooks *h) override { world = w, hooks = h; NetPlay::Init(); }
    void Connect(bool host) override { host ? NetPlay::Host(NetPlay::WAY_WIFI) : NetPlay::Join(NetPlay::WAY_WIFI); }
    void Act(int what) override
    {
        switch (what) {
            case A_START: NetPlay::StartMatch(); break;
            case A_LEAVE_MATCH: NetPlay::LeaveMatch(); break;
            case A_LEAVE: NetPlay::Leave(); break;
            case A_PICK: NetPlay::Pick().zone = (NetPlay::Pick().zone + 5) % 12, NetPlay::Pick().act ^= 1, NetPlay::Pick().mode ^= 1; break;
            case A_CHAR: NetPlay::NextCharacter(); break;
            case A_SAVE: if (!NetPlay::Playing()) SKU::theStorage.fileList.n = 1; break;
            case A_VIDEO: if (!NetPlay::Playing()) sceneInfo.state = ENGINESTATE_VIDEOPLAYBACK; break;
            case A_DRIFT: if (NetPlay::Playing()) objectEntityList[3].position.x += 7; break;
            case A_DRIFT_END: if (NetPlay::Playing()) endAt -= 40; break; // this side reaches the end sooner
        }
    }
    // One turn of the main loop (RunRetroEngine)
    void Loop(double loadMs) override
    {
        const bool ran = NetPlay::Gate();
        if (ran) {
            if (NetPlay::Playing())
                NetPlay::FillControllers();
            if (sceneInfo.state == ENGINESTATE_LOAD) {
                for (double t = 0; t < loadMs; t += 80) {
                    world->Sleep(80000000);
                    NetPlay::KeepAlive();
                }
                passInScene = 0;
                memset(objectEntityList, 0, sizeof(objectEntityList));
                sceneInfo.state = ENGINESTATE_REGULAR;
            }
            if (NetPlay::Playing()) {
                uint32 k = 0;
                for (int c = 0; c < 3; ++c) {
                    const InputState *in = &controller[c].keyUp;
                    for (int i = 0; i < 12; ++i) k = k * 31 + (in[i].press != 0);
                }
                randSeed = randSeed * 1103515245u + 12345;
                EntityBase &e = objectEntityList[k % ENTITY_COUNT];
                e.classID = 1, e.position.x += (int32)(k ^ randSeed), e.velocity.y ^= (int32)k;
                uint32 h = randSeed;
                for (const EntityBase &o : objectEntityList) h = (h ^ (uint32)o.position.x) * 16777619u, h = (h ^ (uint32)o.velocity.y) * 16777619u;
                hooks->Pass(sCfg.seed, sSession.Tick(), h);
                if (++passInScene >= endAt)
                    sceneInfo.activeCategory = 0, sceneInfo.listPos = 1, sceneInfo.state = ENGINESTATE_LOAD;
            }
            NetPlay::AfterPass();
        }
        SKU::theStorage.fileList.n = 0; // FrameInit of the next turn; (a save asked for above is written then)
        if (savePending)
            SKU::theStorage.fileList.n = 1, savePending = false;
        NetPlay::FrameEnd();
        hooks->Check(NetPlay::Playing() == (haveKept != 0), "the game's variables and the match disagree");
        hooks->Check(NetPlay::Playing() == (SKU::theStorage.noSaveActive != 0), "saving is not back (or not off)");
        hooks->Check(NetPlay::Playing() || saves == 1234, "the player's own save was lost");
        hooks->Check(NetPlay::Playing() || !PortGame_netMatch, "the match's clock outside a match");
    }
    void Quit() override { NetPlay::Shutdown(); }
    int Phase() override { return NetPlay::GetPhase(); }
    unsigned Waiting() override { return NetPlay::WaitingMs(); }
    int Delay() override { return NetPlay::InputDelay(); }
    int Resyncs() override { return sResyncs; }
    const char *Status() override { return NetPlay::Status(); }
    int NetUsers() override { return Port::netUsers; }
    uint64_t Held() override { const uint64_t h = RenderDevice::held; RenderDevice::held = 0; return h; }
    void Describe(char *o, unsigned n) override { sSession.Describe(o, n); }
    int Result() override { return NetPlay::LastResult().valid && NetPlay::LastResult().finished ? NetPlay::LastResult().winner : -1; }
    bool savePending = false;
};
extern "C" __attribute__((visibility("default"))) ConsoleApi *MakeConsole() { return new Real; }
