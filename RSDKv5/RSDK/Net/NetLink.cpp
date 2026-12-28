#include "NetLink.hpp"

#include <stdio.h>
#include <string.h>

using namespace NetLink;

namespace
{

// The platform's letter in a development build's version, and how long the text before it is; 0: another kind of text
char PlatformOf(const char *version, size_t *len)
{
    const char *at = strrchr(version, ' ');
    if (!at || (at[1] != 'c' && at[1] != 'v') || strlen(at + 2) != 8)
        return 0;
    *len = (size_t)(at - version);
    return at[1];
}

enum { MAGIC = 0x4D53, PROTO = 3 };
enum {
    LOST_MS   = 30000, // a stage load on the Old 3DS takes up to ~20 s, and the console may sit in the HOME menu
    HELLO_MS  = 200,
    LOBBY_MS  = 250,
    START_MS  = 100,
    RESEND_MS = 16,
};
const float FRAME_MS = 1000.0f / 59.83f; // the 3DS's refresh

// Both ends are little-endian ARM (and the PC the host test runs on), with the same alignment rules: the structures go
// out as they are.
struct Head {
    uint16_t magic;
    uint8_t proto, type;
    uint32_t session;
};
struct PHello {
    Head h;
    uint8_t heard;
    Identity id;
};
struct PLobby {
    Head h;
    uint8_t character, doneMatch, aborted;
    MatchConfig preview;
};
struct PStart {
    Head h;
    uint8_t id, delay;
    MatchConfig cfg;
};
struct PStartAck {
    Head h;
    uint8_t id;
};
struct PInput {
    Head h;
    uint8_t match, count;
    uint16_t waits;     // passes that waited for keys in the sender's last window
    uint8_t freezes, pad;   // of them, those a player sees
    uint8_t window, spare; // that window's number, and the passes of keys it had in hand at the least
    uint32_t tick;      // the sender's next pass
    uint32_t have;      // the sender has the receiver's keys for passes [0, have)
    uint32_t first;     // keys[0] is for this pass
    int16_t advantage;  // passes the sender thinks it is ahead, x64
    uint32_t checkTick, checkHash; // checkTick 0: none yet
    uint16_t keys[48];
};
struct PPing {
    Head h;
    uint32_t stamp;
    uint8_t late; // the answering side was not looking (a load)
};
static_assert(sizeof(PInput) <= PACKET_MAX, "the input packet fits");

} // namespace

bool NetLink::SameGame(const char *a, const char *b)
{
    if (!strncmp(a, b, VERSION_MAX))
        return true;
    size_t na = 0, nb = 0;
    const char pa = PlatformOf(a, &na), pb = PlatformOf(b, &nb);
    return pa && pb && pa != pb && na == nb && !memcmp(a, b, na);
}

void Session::Open(Transport *t, bool isHost, uint32_t sid, const Identity &me, uint32_t now)
{
    *this     = Session();
    link      = t;
    host      = isHost;
    session   = sid;
    self      = me;
    state     = HELLO;
    lastHeard = now;
    lastSent  = now - HELLO_MS;
}

void Session::Close()
{
    if (link && state != CLOSED) {
        Head h = { MAGIC, PROTO, T_BYE, session };
        for (int i = 0; i < 4; ++i) link->Send(&h, sizeof(h));
    }
    link  = nullptr;
    state = CLOSED;
}

void Session::Fail(Error e)
{
    error = e;
    state = CLOSED;
}

void Session::SendHello(uint32_t now)
{
    PHello p = { { MAGIC, PROTO, T_HELLO, session }, havePeer, self };
    link->Send(&p, sizeof(p));
    lastSent = now;
}

void Session::SendLobby()
{
    PLobby p = { { MAGIC, PROTO, T_LOBBY, session }, ownCharacter, (uint8_t)(ended ? matchId : 0), endAborted, preview };
    link->Send(&p, sizeof(p));
}

// "That match is over for me": to a side that still waits in it
void Session::SendGone(uint8_t match)
{
    PLobby p = { { MAGIC, PROTO, T_LOBBY, session }, ownCharacter, match, 1, preview };
    link->Send(&p, sizeof(p));
}

void Session::CancelStart()
{
    if (startWanted || startReady || startId != matchId)
        cancelled = startId;
    startWanted = startReady = false;
}

void Session::SendStart()
{
    PStart p = { { MAGIC, PROTO, T_START, session }, startId, startDelay, startCfg };
    link->Send(&p, sizeof(p));
}

void Session::SendPing(uint32_t now)
{
    PPing p = { { MAGIC, PROTO, T_PING, session }, now, 0 };
    link->Send(&p, sizeof(p));
    lastPing = now;
}

void Session::SendInput(uint32_t now)
{
    PInput p;
    memset(&p, 0, sizeof(p));
    p.h        = { MAGIC, PROTO, T_INPUT, session };
    p.match    = matchId;
    p.waits    = waitsLast;
    p.freezes  = freezesLast;
    p.window   = window;
    p.spare    = spareLast;
    p.tick     = tick;
    p.have     = remoteCount;
    p.first    = ackedByPeer;
    uint32_t n = localCount - ackedByPeer;
    if (n > KEYS_PER_PACKET)
        n = KEYS_PER_PACKET;
    p.count = (uint8_t)n;
    float a = advantage * 64;
    p.advantage = (int16_t)(a > 30000 ? 30000 : a < -30000 ? -30000 : a);
    p.checkTick = haveCheck ? lastCheckTick : 0;
    p.checkHash = lastCheckHash;
    for (uint32_t i = 0; i < n; ++i) p.keys[i] = localKeys[(ackedByPeer + i) % RING];
    link->Send(&p, (int)(sizeof(p) - sizeof(p.keys) + n * sizeof(p.keys[0])));
    lastInput = now;
    ++stats.sent;
}

void Session::Poll(uint32_t now)
{
    if (state == CLOSED)
        return;
    late     = now - lastPoll > 60;
    lastPoll = now;
    uint8_t buf[PACKET_MAX];
    for (int i = 0; i < 64 && state != CLOSED; ++i) {
        const int n = link->Recv(buf, sizeof(buf));
        if (n == 0)
            break;
        if (n < 0) {
            Fail(ERR_LOST);
            return;
        }
        Handle(buf, n, now);
    }
    if (state == CLOSED)
        return;
    if (now - lastHeard > LOST_MS) {
        Fail(ERR_LOST);
        return;
    }
    switch (state) {
        case HELLO:
            if (now - lastSent >= HELLO_MS)
                SendHello(now);
            break;
        case LOBBY:
            if (now - lastSent >= LOBBY_MS) {
                SendLobby();
                lastSent = now;
            }
            break;
        case MATCH:
            if (now - lastInput >= RESEND_MS) // the pass is waiting (or the console is slow): the keys and what we have, again
                SendInput(now);
            break;
        default: break;
    }
    if (state != HELLO && now - lastPing >= (pingCount >= PINGS && state == MATCH ? 500u : 150u))
        SendPing(now);
    if (startWanted && now - lastStart >= START_MS) {
        SendStart();
        lastStart = now;
    }
}

void Session::Handle(const uint8_t *p, int size, uint32_t now)
{
    Head h;
    if (size < (int)sizeof(h))
        return;
    memcpy(&h, p, sizeof(h));
    if (h.magic != MAGIC || h.proto != PROTO || h.session != session)
        return;
    lastHeard = now;
    ++stats.received;
    // Its answer to our HELLO was lost, but only a side that has our identity goes on to the lobby and sends these
    if (state == HELLO && havePeer && (h.type == T_LOBBY || h.type == T_PING)) {
        peerHeardUs = true;
        state       = LOBBY;
        lastSent    = now - LOBBY_MS;
    }
    switch (h.type) {
        case T_HELLO: {
            PHello m;
            if (size < (int)sizeof(m))
                return;
            memcpy(&m, p, sizeof(m));
            peer                      = m.id;
            peer.name[NAME_MAX]       = 0;
            peer.version[VERSION_MAX] = 0;
            for (char *c = peer.name; *c; ++c) // drawn on the screen
                if ((unsigned char)*c < 0x20 || (unsigned char)*c > 0x7E)
                    *c = '?';
            havePeer = true;
            // Different builds or data cannot stay together. The other side must learn it too: it gets our identity first.
            const Error bad = !SameGame(peer.version, self.version) ? ERR_VERSION : peer.dataHash != self.dataHash ? ERR_DATA : ERR_NONE;
            if (bad != ERR_NONE) {
                for (int i = 0; i < 4; ++i) SendHello(now);
                Fail(bad);
                return;
            }
            if (m.heard)
                peerHeardUs = true;
            else
                SendHello(now); // it waits for our answer
            if (state == HELLO && peerHeardUs) {
                SendHello(now);
                state    = LOBBY;
                lastSent = now - LOBBY_MS;
            }
            break;
        }
        case T_LOBBY: {
            PLobby m;
            if (size < (int)sizeof(m) || state == HELLO)
                return;
            memcpy(&m, p, sizeof(m));
            peerCharacter = m.character;
            peerPreview   = m.preview;
            if (state == MATCH && m.doneMatch == matchId && m.aborted)
                peerAborted = true;
            break;
        }
        case T_START: {
            PStart m;
            if (size < (int)sizeof(m) || host || state == HELLO)
                return;
            memcpy(&m, p, sizeof(m));
            PStartAck a = { { MAGIC, PROTO, T_STARTACK, session }, m.id };
            link->Send(&a, sizeof(a));
            if (m.id != startId && (uint8_t)(m.id - startId) < 128) { // not a repeat, nor an old one that comes late
                startId    = m.id;
                startCfg   = m.cfg;
                startDelay = m.delay < DELAY_MIN ? (uint8_t)DELAY_MIN : m.delay > DELAY_MAX ? (uint8_t)DELAY_MAX : m.delay;
                startReady = true;
            }
            break;
        }
        case T_STARTACK: {
            PStartAck m;
            if (size < (int)sizeof(m) || !host)
                return;
            memcpy(&m, p, sizeof(m));
            if (startWanted && m.id == startId) {
                startWanted = false;
                startReady  = true;
            }
            break;
        }
        case T_INPUT: HandleInput(p, size, now); break;
        case T_PING: {
            PPing m;
            if (size < (int)sizeof(m))
                return;
            memcpy(&m, p, sizeof(m));
            m.h.type = T_PONG;
            m.late   = late;
            link->Send(&m, sizeof(m));
            break;
        }
        case T_PONG: {
            PPing m;
            if (size < (int)sizeof(m))
                return;
            memcpy(&m, p, sizeof(m));
            if (!m.late && !late)
                NotePing(now - m.stamp);
            break;
        }
        case T_BYE: Fail(ERR_LEFT); break;
        default: break;
    }
}

void Session::HandleInput(const uint8_t *data, int size, uint32_t now)
{
    PInput m;
    const int fixed = (int)(sizeof(m) - sizeof(m.keys));
    if (size < fixed)
        return;
    memset(&m, 0, sizeof(m));
    memcpy(&m, data, (size_t)(size < (int)sizeof(m) ? size : (int)sizeof(m)));
    if (m.count > KEYS_PER_PACKET || size < fixed + m.count * (int)sizeof(m.keys[0]) )
        return;
    if (m.match != matchId) {
        // Not the match that runs here. If it is not the one about to start either, its player waits for nobody.
        if (m.match == cancelled || (m.match != startId && (uint8_t)(matchId - m.match) < 128))
            SendGone(m.match);
        return;
    }
    if (m.have > ackedByPeer && m.have <= localCount)
        ackedByPeer = m.have;
    if (state != MATCH) {
        // Over here, and the other side is still on its last passes: it needs our keys (or to know that we left)
        // Further than our last pass, it is not in step any more and its match has no end here: over as well.
        if (ended && now - lastInput >= RESEND_MS / 2) {
            if (endAborted || m.tick >= localCount) {
                SendGone(matchId);
                lastInput = now;
            }
            else
                SendInput(now);
        }
        return;
    }
    // Keys in order, those we did not have. Never further than the ring can hold.
    for (uint32_t i = 0; i < m.count; ++i) {
        const uint32_t t = m.first + i;
        if (t == remoteCount && t < tick + RING - 1) {
            remoteKeys[t % RING] = m.keys[i];
            ++remoteCount;
        }
    }
    // The trip is in both sides' figures alike, and goes away in their difference (ShouldYield)
    const float ahead = (float)tick - (float)m.tick;
    advantage += (ahead - advantage) * 0.1f;
    peerAdvantage = m.advantage / 64.0f;

    if (m.window != peerWindow) {
        peerWindow = m.window;
        TuneDelay(m.window, m.spare, m.waits, m.freezes);
    }

    if (m.checkTick) {
        Check &c = theirs[m.checkTick / CHECK_EVERY % CHECKS];
        if (!c.set || c.tick != m.checkTick) {
            c = { m.checkTick, m.checkHash, true };
            CompareChecks();
        }
    }
}

void Session::NotePing(uint32_t ms)
{
    if (ms > 2000)
        return;
    pings[pingCount % PINGS] = ms;
    if (++pingCount >= 2 * PINGS)
        pingCount -= PINGS;
    const int n = pingCount < PINGS ? pingCount : (int)PINGS;
    uint32_t v[PINGS];
    for (int i = 0; i < n; ++i) {
        int j = i;
        for (; j > 0 && v[j - 1] > pings[i]; --j) v[j] = v[j - 1];
        v[j] = pings[i];
    }
    rtt    = (float)v[n / 2];
    jitter = (float)(v[n * 3 / 4] - v[0]);
}

// Once a window of the other side: how early our keys were there. Two passes in hand at the worst moment is one more than
// needed: they go out a pass later, felt at once by this player. Both sides waiting again and again: a pass earlier.
// The other side alone waiting, now and then: this console stutters (an emulator does), and its hitches froze the other
// player's picture. Keys a little further ahead hide the short ones. Waiting at nearly every pass is another matter: this
// console is too slow, which no delay helps.
void Session::TuneDelay(uint8_t, uint8_t peerSpare, uint16_t peerWaits, uint8_t peerFreezes)
{
    if (calm)
        --calm;
    if (peerWaits >= 3 && waitsLast >= 3) {
        if (delay < DELAY_MAX)
            ++delay;
        calm = 8;
    }
    else if (peerFreezes && peerFreezes <= 4 && peerWaits <= WINDOW / 4) {
        if (delay < DELAY_STUTTER)
            ++delay;
        calm = 20;
    }
    else if (peerSpare >= 2 && !peerWaits && !calm && delay > DELAY_MIN) {
        const int down = peerSpare / 2;
        delay          = delay - down < DELAY_MIN ? (int)DELAY_MIN : delay - down;
        calm           = 1; // the keys under way are still early
    }
}

void Session::SetLobby(const MatchConfig &p, uint8_t c)
{
    preview      = p;
    ownCharacter = c;
}

void Session::RequestStart(const MatchConfig &cfg, uint32_t now)
{
    if (!host || state == HELLO || state == CLOSED || StartPending()) // (a second one over an agreed one would start this side twice)
        return;
    startCfg  = cfg;
    cancelled = 0;
    if (++startId == 0)
        startId = 1;
    // A first guess: TuneDelay does the rest
    const int d = (int)((rtt * 0.5f + jitter) / FRAME_MS) + 2; // rounded up, and one for the pass the keys arrive in
    startDelay  = (uint8_t)(d < DELAY_START ? (int)DELAY_START : d > DELAY_START_MAX ? (int)DELAY_START_MAX : d);
    if (cfg.resync && delay > startDelay)
        startDelay = (uint8_t)delay;
    startWanted = true;
    lastStart   = now - START_MS;
}

bool Session::TakeStart(MatchConfig *out)
{
    if (!startReady || state == CLOSED)
        return false;
    startReady = false;
    *out       = startCfg;
    return true;
}

void Session::BeginMatch(uint32_t now)
{
    state       = MATCH;
    matchId     = startId;
    delay       = startDelay;
    tick        = 0;
    remoteCount = 0;
    ackedByPeer = 0;
    peerAborted = ended = endAborted = false;
    heldBack = 0;
    window = peerWindow = 0, spareNow = 255, spareLast = 0, calm = 2, spareShown = 0;
    waitsWindow = 0, waitsLast = 0;
    freezesNow = freezesLast = 0, frozen = false;
    stats.waits = 0;
    counted     = false;
    advantage = peerAdvantage = 0;
    lastYield = 0;
    haveCheck = desync = false;
    memset(own, 0, sizeof(own));
    memset(theirs, 0, sizeof(theirs));
    memset(localKeys, 0, sizeof(localKeys));
    memset(remoteKeys, 0, sizeof(remoteKeys));
    localCount = (uint32_t)delay; // nothing held for the first passes: there is no earlier one to send their keys from
    lastHeard  = now;
    lastInput  = now - RESEND_MS;
}

void Session::EndMatch(bool aborted)
{
    if (state != MATCH)
        return;
    state      = LOBBY;
    ended      = true;
    endAborted = aborted;
    lastSent -= LOBBY_MS;
    for (int i = 0; aborted && i < 3; ++i) SendLobby();
}

void Session::Feed(uint16_t keys, uint32_t now)
{
    if (state != MATCH)
        return;
    heldBack |= keys;
    bool sent = false;
    while (localCount < tick + (uint32_t)delay + 1 && localCount < ackedByPeer + RING - 1) {
        localKeys[localCount % RING] = heldBack;
        ++localCount;
        sent = true;
    }
    if (!sent)
        return; // the delay has just gone down: the passes ahead have their keys
    heldBack = 0;
    SendInput(now);
}

void Session::Take(uint16_t keys[2])
{
    const uint16_t mine = localKeys[tick % RING], other = remoteKeys[tick % RING];
    keys[host ? 0 : 1] = mine;
    keys[host ? 1 : 0] = other;
    ++tick;
    counted = frozen = false;
    const uint32_t spare = remoteCount - tick;
    if (spare < spareNow)
        spareNow = (uint8_t)spare;
    if (tick % WINDOW == 0) {
        spareLast   = spareNow;
        spareShown  = spareNow;
        spareNow    = 255;
        waitsLast   = (uint16_t)(stats.waits - waitsWindow);
        waitsWindow = stats.waits;
        freezesLast = freezesNow, freezesNow = 0;
        ++window;
    }
}

void Session::NoteWait(uint32_t ms)
{
    if (!counted)
        ++stats.waits;
    counted = true;
    if (ms >= 25 && !frozen && freezesNow < 255)
        ++freezesNow, frozen = true;
}

bool Session::ShouldYield()
{
    if (state != MATCH || tick - lastYield < 30 || (advantage - peerAdvantage) * 0.5f < 0.75f)
        return false;
    lastYield = tick;
    return true;
}

void Session::SetCheck(uint32_t t, uint32_t hash)
{
    if (!t)
        return;
    own[t / CHECK_EVERY % CHECKS] = { t, hash, true };
    lastCheckTick = t, lastCheckHash = hash;
    haveCheck = true;
    CompareChecks();
}

void Session::CompareChecks()
{
    for (int i = 0; i < CHECKS; ++i)
        if (own[i].set && theirs[i].set && own[i].tick == theirs[i].tick && own[i].hash != theirs[i].hash && !desync) {
            desync     = true;
            desyncTick = own[i].tick;
        }
}

void Session::Describe(char *out, unsigned cap) const
{
    snprintf(out, cap, "state %d match %u start %u%s%s cancelled %u pass %lu own %lu acked %lu theirs %lu delay %d", (int)state, matchId, startId, startWanted ? " wanted" : "",
             startReady ? " ready" : "", cancelled, (unsigned long)tick, (unsigned long)localCount, (unsigned long)ackedByPeer, (unsigned long)remoteCount, delay);
}
