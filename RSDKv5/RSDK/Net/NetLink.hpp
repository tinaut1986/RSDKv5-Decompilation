#ifndef NET_LINK_HPP
#define NET_LINK_HPP

// Two-player netplay: the protocol and the lockstep, without the engine or the 3DS (host test: tools/net-test/run.sh).
//
// Both consoles run the same game from the same start and only exchange the keys: pass T of the logic runs once the keys
// of both players for pass T are there. A console's keys are sent `delay` passes ahead, which hides the trip. Packets may
// be lost, repeated or swapped: every one carries all the keys the other side has not confirmed yet.

#include <stdint.h>

namespace NetLink
{

// Something that carries small packets to the other console and back (UDP, the 3DS's local wireless).
struct Transport {
    virtual ~Transport() {}
    virtual void Send(const void *data, int size) = 0; // may be lost
    virtual int Recv(void *data, int cap)         = 0; // the size, 0: nothing waiting, -1: closed for good
};

enum { PACKET_MAX = 256, NAME_MAX = 12, VERSION_MAX = 40 };

struct Identity {
    char name[NAME_MAX + 1];
    char version[VERSION_MAX + 1]; // the build: both consoles must run the same one (SameGame)
    uint32_t dataHash;             // the game data: the same
    uint8_t plus;                  // Sonic Mania Plus is on
};

// Whether two builds (Identity::version) play the same game. The same text; or, a 3DS and a Vita development build
// ("VERSION cHASH", "VERSION vHASH": the hash of the code, which only two consoles of one kind can share), the same VERSION.
bool SameGame(const char *a, const char *b);

enum Mode : uint8_t { MODE_VERSUS, MODE_COOP };

// What a match starts from; decided by the host, the same on both sides.
struct MatchConfig {
    uint8_t mode;
    uint8_t character[2]; // the game's IDs (ID_SONIC 1 .. ID_RAY 16)
    uint8_t itemMode;     // versus: 0 fixed, 1 random, 2 teleport
    uint8_t plus;
    uint8_t resync;       // a restart of the same match after the consoles drifted apart
    uint8_t zone, act;    // versus: for the game's own results
    uint16_t listPos;     // the scene, in the game's scene list
    uint8_t category;
    uint8_t emeralds;     // co-op, carried over a resync
    uint8_t lives;        // versus: 0, no limit
    uint8_t continues;
    uint8_t nextSpecial;  // co-op: the Special Stage that comes next, and the stage to go back to from one
    uint16_t storedStage;
    int32_t score;
    uint32_t seed;
};

enum State { CLOSED, HELLO, LOBBY, MATCH };
enum Error { ERR_NONE, ERR_LOST, ERR_LEFT, ERR_VERSION, ERR_DATA };

class Session
{
public:
    // `sid`: known to both sides, tells this session's packets from anything else.
    void Open(Transport *t, bool isHost, uint32_t sid, const Identity &self, uint32_t now);
    void Close(); // says goodbye (several times: packets get lost); the transport stays the caller's

    // As often as possible: reads what came, answers, keeps the link alive.
    void Poll(uint32_t now);

    State GetState() const { return state; }
    Error GetError() const { return error; }
    const Identity &Peer() const { return peer; }
    bool IsHost() const { return host; }
    int Player() const { return host ? 0 : 1; }
    int RttMs() const { return (int)rtt; } // the middle one of the last pings
    uint32_t SilenceMs(uint32_t now) const { return now - lastHeard; }

    // Lobby: the host's choice shown to the guest, and the character each one picked.
    void SetLobby(const MatchConfig &preview, uint8_t ownCharacter);
    const MatchConfig &PeerPreview() const { return peerPreview; }
    uint8_t PeerCharacter() const { return peerCharacter; }

    // The host asks for a match (also while one runs: a resync). Both sides get it from TakeStart once, then call BeginMatch.
    void RequestStart(const MatchConfig &cfg, uint32_t now);
    bool StartPending() const { return startWanted || startReady; }
    // Whatever start is under way is off (the match it belongs to is over, or this player left); the other side, if it has
    // begun already, is told.
    void CancelStart();
    bool TakeStart(MatchConfig *out);
    void BeginMatch(uint32_t now);
    // `aborted`: this player left; false: the match reached its end (on the same pass on both sides).
    void EndMatch(bool aborted);
    bool PeerAborted() const { return peerAborted; }

    // One pass: Feed once with the keys held now, then Ready until true, then Take.
    void Feed(uint16_t keys, uint32_t now);
    bool Ready() const { return state == MATCH && remoteCount > tick && localCount > tick; }
    void Take(uint16_t keys[2]); // player 1's, player 2's; the pass counter moves on
    uint32_t Tick() const { return tick; }
    int Delay() const { return delay; }
    int Spare() const { return spareShown; } // passes of the other player's keys in hand, at the least, over the last second
    // The pass could not run at once: the other player's keys are not here yet (counted once a pass, and once more when
    // it is long enough to show: a freeze).
    void NoteWait(uint32_t ms);
    // This side runs ahead of the other: hold one pass a little (then both wait less for each other).
    bool ShouldYield();

    enum { CHECK_EVERY = 60 };
    // The state's hash after pass `t` (every CHECK_EVERY passes); Desynced once two of the same pass differ.
    void SetCheck(uint32_t t, uint32_t hash);
    bool Desynced() const { return desync; }
    uint32_t DesyncTick() const { return desyncTick; }

    // For the logs: where a match stands
    void Describe(char *out, unsigned cap) const;

    struct Stats {
        uint32_t sent, received, waits;
    } stats;

private:
    enum { RING = 256, KEYS_PER_PACKET = 48, DELAY_MIN = 1, DELAY_START = 2, DELAY_START_MAX = 8, DELAY_STUTTER = 4, DELAY_MAX = 14, WINDOW = 60, PINGS = 9 };
    enum Type : uint8_t { T_HELLO = 1, T_LOBBY, T_START, T_STARTACK, T_INPUT, T_PING, T_PONG, T_BYE };

    void SendHello(uint32_t now);
    void SendLobby();
    void SendGone(uint8_t match);
    void SendStart();
    void SendInput(uint32_t now);
    void SendPing(uint32_t now);
    void Handle(const uint8_t *p, int size, uint32_t now);
    void HandleInput(const uint8_t *p, int size, uint32_t now);
    void Fail(Error e);
    void CompareChecks();
    void NotePing(uint32_t ms);
    void TuneDelay(uint8_t window, uint8_t peerSpare, uint16_t peerWaits, uint8_t peerFreezes);

    Transport *link = nullptr;
    State state = CLOSED;
    Error error = ERR_NONE;
    bool host = false;
    uint32_t session = 0;
    Identity self{}, peer{};
    bool peerHeardUs = false, havePeer = false;
    uint32_t lastHeard = 0, lastSent = 0, lastPing = 0, lastInput = 0;
    uint32_t pings[PINGS];
    int pingCount = 0;
    float rtt = 0, jitter = 0;
    uint32_t lastPoll = 0;
    bool late = false; // this side did not look after the link for a while (a load): what it times now is not the network

    MatchConfig preview{}, peerPreview{};
    uint8_t ownCharacter = 1, peerCharacter = 0;

    // Starting
    MatchConfig startCfg{};
    uint8_t startId = 0;     // the match being asked for / started
    bool startWanted = false; // host: START is repeated until the answer
    bool startReady = false; // TakeStart has one
    uint8_t matchId = 0;     // the match running (or the last one)
    uint8_t startDelay = DELAY_MIN;
    uint32_t lastStart = 0;
    uint8_t cancelled = 0;    // a start this side called off

    // The match
    bool peerAborted = false;
    bool ended = false, endAborted = false; // the last match is over here: its tail is still answered
    uint32_t tick = 0;
    int delay = DELAY_MIN;
    uint16_t localKeys[RING], remoteKeys[RING];
    uint32_t localCount = 0;  // keys known for passes [0, localCount)
    uint32_t remoteCount = 0;
    uint32_t ackedByPeer = 0; // the peer has ours for passes [0, ackedByPeer)
    uint16_t heldBack = 0;    // keys of passes that sent none (the delay going down): with the next ones
    // The delay follows how early the keys are there, on the other side, over windows of WINDOW passes
    uint8_t window = 0, spareNow = 255, spareLast = 0, peerWindow = 0, calm = 0;
    int spareShown = 0;
    uint32_t waitsWindow = 0;
    uint16_t waitsLast = 0;
    bool counted = false, frozen = false; // this pass's wait has been counted, and as one that shows
    uint8_t freezesNow = 0, freezesLast = 0;
    float advantage = 0, peerAdvantage = 0;
    uint32_t lastYield = 0;

    enum { CHECKS = 8 };
    struct Check {
        uint32_t tick, hash;
        bool set;
    } own[CHECKS], theirs[CHECKS];
    uint32_t lastCheckTick = 0, lastCheckHash = 0;
    bool haveCheck = false, desync = false;
    uint32_t desyncTick = 0;
};

} // namespace NetLink

#endif
