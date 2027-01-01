#ifndef NET_PLAY_HPP
#define NET_PLAY_HPP

// Two-player netplay in the engine (docs/netplay.md): the ONLINE tab drives it (the 3DS's bottom screen, the Vita's SELECT menu), the main loop asks it
// before every pass. Both consoles run the same game and only exchange the keys (NetLink.hpp), so everything the logic
// reads must be the same on both: while a match runs (Playing), the options that change the game, the saves, the clock
// and the skipped pictures' effect on the objects are all put on one footing here.

#include "NetConnect.hpp"

#define RETRO_NETPLAY (RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA)

namespace RSDK
{
namespace NetPlay
{

#if RETRO_NETPLAY

enum Way { WAY_WIRELESS, WAY_WIFI, WAY_INTERNET, WAY_COUNT };
enum { SERVER_MAX = 63 };
enum Phase { OFF, CONNECTING, LOBBY, PLAYING, FAILED };

// The game's zones, in its own order (ZONE_GHZ..ZONE_TMZ)
enum { ZONES = 12 };
extern const char *const kZoneName[ZONES];

// What the host picks (its own character apart)
struct Choice {
    int mode; // NetLink::Mode
    int zone, act;
    int items; // 0 fixed, 1 random, 2 teleport
    int lives; // versus: 1, 3 or 0 (no limit)
};
struct MatchResult {
    bool valid;
    bool finished;  // to its end, not left
    int mode;
    int winner;     // bit 0: player 1, bit 1: player 2 (both: a draw)
    struct {
        bool finished; // passed the signpost
        int minutes, seconds, centis, rings, score;
    } p[2];
};

void Init(); // after the engine's init: keeps the game's variables as they are at boot
void Shutdown();

// ---- the bottom screen
Phase GetPhase();
const char *Status(); // an English literal
Way GetWay();
bool IsHost();
const char *Code();   // the room's code (host, internet)
int Router();          // NetLink::Router: what this side's router allows (internet)
const char *Address(); // this console's (same Wi-Fi)
int FoundCount();
const char *FoundName(int i);
int Chosen();
const char *PeerName();
int PingMs();
int InputDelay();
int Wins(int player);  // versus matches won since the players met
const MatchResult &LastResult();
Choice &Pick();        // the host's own; the guest sees HostPick
Choice HostPick();
// The acts VERSUS can be played in: the 12 of the game's Competition and the ones adapted since (VersusActs in
// Dev/CTR/GameInfo.c). The others have no goal for two players, or leave player 2 behind.
bool VersusAct(int zone, int act);
void NextMode(); // the host's pick, one step on, over the acts that cannot be played
void NextZone(int step);
void NextAct();
void NextLives();
int Character(int player); // 0 Sonic, 1 Tails, 2 Knuckles, 3 Mighty, 4 Ray
void NextCharacter();      // this player's
bool PlusHere();           // both consoles have Plus on
bool Starting();
// How long the pass has been waiting for the other console (ms); 0 when it runs
unsigned WaitingMs();

// INTERNET: through a dedicated server (tools/server) when one is filled in and chosen, else peer to peer. Kept on the SD card.
const char *Server(); // "name[:port]", empty: none
void SetServer(const char *address);
bool UseServer();
bool ServerMissing(); // chosen, but it does not answer: this connection goes on without it
void SetUseServer(bool on);

void Host(Way way);
void Join(Way way, const char *code = NULL);
void ChooseFound(int i);
void Leave();       // the connection (and what is running over it)
void StartMatch();  // host
void LeaveMatch();
void Describe(char *out, unsigned cap); // SITE NET
bool SelfTest(const char *spec);        // SITE NETTEST (dev builds)

// ---- the engine
bool Playing();
// Before a pass of the logic: true when it can run (its keys are in). False: draw nothing, call again.
bool Gate();
void AfterPass();    // after it: the state's check, and the end of a match
void FrameEnd();     // every main loop turn: the link and the starts
void KeepAlive();    // from inside a stage load
// Tests: this console asks, with its next keys, for the act's end ("", "here") or for a "special" or "bonus" stage
// (PortGame_NetFinish, PortGame_NetStage). False: another word.
bool TestOrder(const char *what);
void FillControllers(); // ProcessInput: this pass's keys
int ViewScreen(int screenCount); // whose split screen this console shows
#else
inline bool Playing() { return false; }
inline int ViewScreen(int) { return 0; }
#endif

} // namespace NetPlay
} // namespace RSDK

#endif
