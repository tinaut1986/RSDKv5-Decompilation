#ifndef NET_CONNECT_HPP
#define NET_CONNECT_HPP

// How two consoles find each other. Each function below blocks (names to look up, networks to scan) and belongs in a
// thread of its own; it talks to the screen through a Connector and leaves the open link in it.

#include "NetLink.hpp"

namespace NetLink
{

enum { CODE_LEN = 8, FOUND_MAX = 5 };
// The letters and digits of a room code: none that look alike (I, O, 0, 1)
extern const char kCodeChars[33];

struct Found {
    char name[NAME_MAX + 1];
    uint32_t sid;
    uint32_t ip;   // UDP: network order
    uint16_t port; // UDP: network order
};

// What the router in front of this console allows (INTERNET)
enum Router { ROUTER_UNKNOWN, ROUTER_STRICT, ROUTER_NORMAL, ROUTER_OPEN };

struct Connector {
    // Given
    char name[NAME_MAX + 1];
    char code[CODE_LEN + 1]; // INTERNET: the host's is made by MakeCode, the guest types it
    char relay[64];          // INTERNET: "name[:port]" of a dedicated server (tools/server), empty: none. Server is all through it;
                             // Internet only falls back on it
    char turn[160];          // INTERNET: a TURN account, "host:port user password", for the routers that let nobody through; empty:
                             // none. One of the two consoles having it is enough
    bool onlyTurn;           // (tests) no other way
    volatile bool noServer;  // the dedicated server was not there: peer to peer after all
    volatile int router;     // INTERNET: a Router, once known
    char address[16];        // SAME WI-FI: this console's address, to show
    volatile bool cancel;
    // Shown while it works
    const char *volatile status; // an English literal (Port::Tr knows it)
    Found found[FOUND_MAX];      // games found (joining); the first foundCount are ready to be read
    volatile int foundCount;
    volatile int chosen;         // set by the screen: the one to join (-1: none yet)
    // The result (true returned)
    Transport *link; // new'd: the caller's
    uint32_t sid;
};

// Same Wi-Fi: the host waits, the guest lists the games around and joins the chosen one.
bool HostLan(Connector &c);
bool JoinLan(Connector &c);
// Internet, peer to peer: both know the code. A STUN server tells each console its public address; the two addresses are
// swapped, encrypted with the code, through a public MQTT broker; then both send to each other at once, which opens the
// way through their routers. The game itself never goes through a server.
bool Internet(Connector &c, bool host);
// Internet through a dedicated server (c.relay): both consoles only ever talk to it, which any router allows. The server puts
// the two that know the same code together and hands their packets over; no other service is asked for anything. A server that
// is not there: peer to peer instead (noServer).
bool Server(Connector &c, bool host);
void MakeCode(char out[CODE_LEN + 1]);
// The same link, its calls to the system made by a thread (Dev/CTR/NetPump.cpp); `link` belongs to it from then on.
Transport *Pumped(Transport *link);

} // namespace NetLink

#endif
