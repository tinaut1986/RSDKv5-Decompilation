// The 3DS, the PS Vita, and the host test (tools/net-test)
#if defined(__3DS__) || defined(__vita__) || defined(NET_TEST)

#include "NetConnect.hpp"
#include "Sha256.hpp"

#include <initializer_list>
#include <math.h>
#include <string>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__3DS__) || defined(__vita__)
#ifdef __vita__
#include "RSDK/Net/VitaCompat.hpp"
#else
#include <3ds.h>
#endif
#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#define NET_LOG(...) DEV_LOG("netplay: " __VA_ARGS__)
#else
#include <time.h>
#ifndef NET_LOG
#define NET_LOG(...) ((void)0)
#endif
#endif

using namespace NetLink;

const char NetLink::kCodeChars[33] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

namespace
{

#if defined(__3DS__) || defined(__vita__)
uint32_t NowMs() { return (uint32_t)(svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000)); }
void SleepMs(int ms) { svcSleepThread(ms * 1000000LL); }
void Noise(Sha256 &h)
{
    for (int i = 0; i < 16; ++i) {
        const u64 t[2] = { svcGetSystemTick(), osGetTime() };
        h.Add(t, sizeof(t));
        svcSleepThread(100000);
    }
}
#else
uint32_t NowMs()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
void SleepMs(int ms) { usleep((useconds_t)ms * 1000); }
void Noise(Sha256 &h)
{
    uint8_t b[32] = {};
    if (FILE *f = fopen("/dev/urandom", "rb")) {
        if (fread(b, 1, sizeof(b), f) == 0)
            b[0] = 1;
        fclose(f);
    }
    h.Add(b, sizeof(b));
}
#endif

void Random(void *out, size_t n) // n <= 32
{
    static uint32_t count;
    Sha256 h;
    Noise(h);
    ++count;
    h.Add(&count, sizeof(count));
    uint8_t d[32];
    h.End(d);
    memcpy(out, d, n);
}

typedef sockaddr_in Addr;
Addr MakeAddr(uint32_t ip, uint16_t port) // network order
{
    Addr a;
    memset(&a, 0, sizeof(a));
    a.sin_family      = AF_INET;
    a.sin_addr.s_addr = ip;
    a.sin_port        = port;
    return a;
}

bool Private(const Addr &a)
{
    const uint32_t ip = ntohl(a.sin_addr.s_addr);
    return ip >> 24 == 10 || ip >> 24 == 127 || ip >> 20 == 0xAC1 || ip >> 16 == 0xC0A8;
}

bool Same(const Addr &a, const Addr &b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

void NonBlocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

int UdpSocketAt(uint16_t port)
{
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    const Addr a = MakeAddr(htonl(INADDR_ANY), htons(port));
    if (bind(fd, (const sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    NonBlocking(fd);
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)); // not on every system; the sweep below does without
    return fd;
}

// `port` 0: any free one. Picked here and not by the system: the 3DS's sockets are not known for it (ftpd picks its own as well).
int UdpSocket(uint16_t port, uint16_t *got = NULL)
{
    int fd = -1;
    if (port)
        fd = UdpSocketAt(port);
    else
        for (int i = 0; i < 8 && fd < 0; ++i) {
            Random(&port, sizeof(port));
            port = (uint16_t)(20000 + port % 40000);
            fd   = UdpSocketAt(port);
        }
    if (got)
        *got = port;
    return fd;
}

void SendTo(int fd, const Addr &to, const void *data, size_t n) { (void)!sendto(fd, data, n, 0, (const sockaddr *)&to, sizeof(to)); }

int RecvFrom(int fd, Addr *from, void *data, size_t cap)
{
    socklen_t len = sizeof(*from);
    memset(from, 0, sizeof(*from));
    // An error that is not "nothing there" is about an earlier packet of ours nobody took (an emulator on Windows gets one for
    // each): on to the next, or it would hide what waits behind it.
    for (int i = 0; i < 16; ++i) {
        const int n = (int)recvfrom(fd, data, cap, 0, (sockaddr *)from, &len);
        if (n >= 0)
            return n;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
    }
    return 0;
}

uint32_t LocalIp() // network order
{
#ifdef __3DS__
    return (uint32_t)gethostid();
#elif defined(__vita__)
    SceNetCtlInfo info;
    memset(&info, 0, sizeof(info));
    return sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) >= 0 ? (uint32_t)inet_addr(info.ip_address) : 0;
#else
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    Addr a       = MakeAddr(inet_addr("8.8.8.8"), htons(53)); // nothing is sent: only the route's own address is asked for
    socklen_t n  = sizeof(a);
    uint32_t ip  = htonl(INADDR_LOOPBACK);
    if (fd >= 0 && connect(fd, (const sockaddr *)&a, sizeof(a)) == 0 && getsockname(fd, (sockaddr *)&a, &n) == 0)
        ip = a.sin_addr.s_addr;
    if (fd >= 0)
        close(fd);
    return ip;
#endif
}

bool Lookup(const char *host, uint16_t port, Addr *out)
{
    addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res)
        return false;
    *out          = *(const sockaddr_in *)res->ai_addr;
    out->sin_port = htons(port);
    freeaddrinfo(res);
    return true;
}

// A TCP connection within `ms`; -1: none
int TcpConnect(const Addr &to, uint32_t ms, const volatile bool &cancel)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        NET_LOG("tcp: no socket, error %d", errno);
        return -1;
    }
    NonBlocking(fd);
    if (connect(fd, (const sockaddr *)&to, sizeof(to)) == 0)
        return fd;
    if (errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EALREADY)
        for (uint32_t t0 = NowMs(); !cancel && NowMs() - t0 < ms;) {
            pollfd pf = { fd, POLLOUT, 0 };
            if (poll(&pf, 1, 50) <= 0)
                continue;
            if (pf.revents & POLLOUT)
                return fd; // (a refusal too, on some systems: the first send tells)
            // Another event than the one asked for. Not SO_ERROR: on the 3DS it is a number of the console's own, which libctru
            // does not translate, and a connection under way looked like a failure. A second connect says where it stands.
            if (connect(fd, (const sockaddr *)&to, sizeof(to)) == 0 || errno == EISCONN)
                return fd;
            if (errno != EINPROGRESS && errno != EALREADY && errno != EWOULDBLOCK)
                break;
            SleepMs(20);
        }
    NET_LOG("tcp: port %u, no connection, error %d", ntohs(to.sin_port), errno);
    close(fd);
    return -1;
}

// ---------------------------------------------------------------- the link

enum { KNOCK_MAGIC = 0x4B53 };
enum KnockType : uint8_t { K_KNOCK = 1, K_ANSWER, K_WHO, K_HERE, K_JOIN, K_JOINED }; // the last two: with a relay (tools/server)
struct Knock {
    uint16_t magic;
    uint8_t type, pad;
    uint32_t sid;
    char name[NAME_MAX + 4];
};

bool IsKnock(const void *data, int n, Knock *k)
{
    if (n != (int)sizeof(*k))
        return false;
    memcpy(k, data, sizeof(*k));
    k->name[NAME_MAX] = 0;
    return k->magic == KNOCK_MAGIC;
}

void SendKnock(int fd, const Addr &to, KnockType type, uint32_t sid, const char *name = "")
{
    Knock k;
    memset(&k, 0, sizeof(k));
    k.magic = KNOCK_MAGIC;
    k.type  = type;
    k.sid   = sid;
    strncpy(k.name, name, NAME_MAX);
    SendTo(fd, to, &k, sizeof(k));
}

#include "Turn.hpp"

// A knock through our place on the relay
void SendKnock(Turn &turn, const Addr &to, KnockType type, uint32_t sid)
{
    Knock k;
    memset(&k, 0, sizeof(k));
    k.magic = KNOCK_MAGIC;
    k.type  = type;
    k.sid   = sid;
    turn.Send(to, &k, sizeof(k));
}

enum { RAW_MAX = 700 }; // a packet with the relay's wrapping, or one of its longer answers

struct UdpLink : Transport {
    int fd;
    Turn *turn    = NULL;  // ours; kept alive whichever way we send, the other side may use it
    bool viaTurn  = false; // we send through it
    Addr peer;
    uint32_t sid;
    Addr relay; // port 0: none. Each side picks its own way: the other one may send through the relay even if we do not
    uint32_t joined = 0;
    UdpLink(int f, const Addr &p, uint32_t s, const Addr &r) : fd(f), peer(p), sid(s), relay(r) {}
    ~UdpLink() override
    {
        if (turn)
            turn->Release();
        delete turn;
        close(fd);
    }
    void Send(const void *data, int size) override
    {
        if (viaTurn)
            turn->Send(peer, data, (size_t)size);
        else
            SendTo(fd, peer, data, (size_t)size);
        if (relay.sin_port && NowMs() - joined > 10000) {
            joined = NowMs();
            SendKnock(fd, relay, K_JOIN, sid);
        }
    }
    int Recv(void *data, int cap) override
    {
        for (int i = 0; i < 32; ++i) {
            Addr from;
            Knock k;
            uint8_t raw[RAW_MAX];
            int n = RecvFrom(fd, &from, raw, sizeof(raw));
            if (n <= 0)
                break;
            const bool wrapped = turn && turn->Packet(&from, raw, &n);
            if (n < 0 || n > cap)
                continue;
            if (IsKnock(raw, n, &k)) { // the other side may still wait for its answer
                if (k.type == K_KNOCK && k.sid == sid) {
                    if (wrapped)
                        SendKnock(*turn, from, K_ANSWER, sid);
                    else
                        SendKnock(fd, from, K_ANSWER, sid);
                }
                continue;
            }
            memcpy(data, raw, (size_t)n);
            return n; // its own path may not be the one we send on: the session's number tells its packets (Session)
        }
        if (turn)
            turn->Tick(NowMs());
        return 0;
    }
};

bool Linked(Connector &c, int fd, const Addr &peer, uint32_t sid, const Addr &relay = MakeAddr(0, 0), Turn *turn = NULL, bool viaTurn = false)
{
    UdpLink *l = new UdpLink(fd, peer, sid, relay);
    l->turn    = turn;
    l->viaTurn = viaTurn;
    c.link     = l;
    c.sid  = sid;
    return true;
}

} // namespace

// ---------------------------------------------------------------- same Wi-Fi

enum { LAN_PORT = 35016, LAN_GUEST_PORT = 35017 };

namespace
{

// Calls out to every address the other console may have. Both sides do it, each on the other's port: one of them knowing
// its own network is enough, and what it sends opens the way back through a firewall on the other end. An emulator often
// does not know it (gethostid gives the address of one of the PC's virtual networks): the usual home networks are tried too.
struct Caller {
    uint32_t nets[8];
    int count = 0;
    uint32_t next = 0, at = 0;

    void Add(uint32_t net)
    {
        for (int i = 0; i < count; ++i)
            if (nets[i] == net)
                return;
        if (count < 8)
            nets[count++] = net;
    }
    explicit Caller(uint32_t ip) // network order
    {
        const uint32_t own = ntohl(ip);
        if (own && own >> 24 != 127)
            Add(own & 0xFFFFFF00u);
        static const uint8_t usual[][3] = { { 192, 168, 1 }, { 192, 168, 0 }, { 192, 168, 178 }, { 192, 168, 2 }, { 10, 0, 0 }, { 192, 168, 50 }, { 192, 168, 86 } };
        for (const uint8_t *n : usual) Add((uint32_t)n[0] << 24 | (uint32_t)n[1] << 16 | (uint32_t)n[2] << 8);
    }
    void Call(int fd, uint16_t port, KnockType type, uint32_t sid, const char *name)
    {
        const uint32_t now = NowMs();
        if (next && (int32_t)(now - next) < 0)
            return;
        next = (now + (at > 4096 ? 150 : 50)) | 1; // two rounds or so, then at leisure
        if (at % 256 == 0) { // broadcasts, and this very machine (two emulators on one PC)
            SendKnock(fd, MakeAddr(htonl(INADDR_BROADCAST), htons(port)), type, sid, name);
            SendKnock(fd, MakeAddr(htonl(nets[0] | 255), htons(port)), type, sid, name);
            SendKnock(fd, MakeAddr(htonl(INADDR_LOOPBACK), htons(port)), type, sid, name);
        }
        // Its own network every other time, the usual ones in between
        for (int i = 0; i < 16; ++i, ++at) {
            const uint32_t low = at % 256, turn = at / 256;
            const uint32_t net = turn % 2 == 0 || count == 1 ? nets[0] : nets[1 + turn / 2 % (uint32_t)(count - 1)];
            if (low >= 1 && low <= 254)
                SendKnock(fd, MakeAddr(htonl(net | low), htons(port)), type, sid, name);
        }
    }
};

void ShowAddress(Connector &c, uint32_t ip)
{
    const uint32_t a = ntohl(ip);
    snprintf(c.address, sizeof(c.address), "%u.%u.%u.%u", (unsigned)(a >> 24) & 255, (unsigned)(a >> 16) & 255, (unsigned)(a >> 8) & 255, (unsigned)a & 255);
}

} // namespace

bool NetLink::HostLan(Connector &c)
{
    const int fd = UdpSocket(LAN_PORT);
    if (fd < 0) {
        c.status = "CANNOT OPEN THE NETWORK";
        return false;
    }
    uint32_t sid;
    Random(&sid, sizeof(sid));
    const uint32_t ip = LocalIp();
    ShowAddress(c, ip);
    Caller caller(ip);
    c.status = "WAITING FOR THE OTHER PLAYER...";
    while (!c.cancel) {
        caller.Call(fd, LAN_GUEST_PORT, K_HERE, sid, c.name);
        uint8_t buf[PACKET_MAX];
        Addr from;
        Knock k;
        int n;
        while ((n = RecvFrom(fd, &from, buf, sizeof(buf))) > 0) {
            if (!IsKnock(buf, n, &k))
                continue;
            if (k.type == K_WHO)
                SendKnock(fd, from, K_HERE, sid, c.name);
            else if (k.type == K_KNOCK && k.sid == sid) {
                SendKnock(fd, from, K_ANSWER, sid);
                return Linked(c, fd, from, sid);
            }
        }
        SleepMs(5);
    }
    close(fd);
    return false;
}

bool NetLink::JoinLan(Connector &c)
{
    int fd = UdpSocket(LAN_GUEST_PORT);
    if (fd < 0)
        fd = UdpSocket(0); // taken (another emulator): the host still answers what this one asks
    if (fd < 0) {
        c.status = "CANNOT OPEN THE NETWORK";
        return false;
    }
    const uint32_t ip = LocalIp();
    ShowAddress(c, ip);
    Caller caller(ip);
    c.status      = "LOOKING FOR GAMES...";
    uint32_t next = NowMs();
    while (!c.cancel) {
        const int chosen   = c.chosen;
        const uint32_t now = NowMs();
        if (chosen < 0)
            caller.Call(fd, LAN_PORT, K_WHO, 0, "");
        else if ((int32_t)(now - next) >= 0) {
            next = now + 50;
            SendKnock(fd, MakeAddr(c.found[chosen].ip, c.found[chosen].port), K_KNOCK, c.found[chosen].sid, c.name);
        }
        uint8_t buf[PACKET_MAX];
        Addr from;
        Knock k;
        int n;
        while ((n = RecvFrom(fd, &from, buf, sizeof(buf))) > 0) {
            if (!IsKnock(buf, n, &k))
                continue;
            if (k.type == K_ANSWER && chosen >= 0 && k.sid == c.found[chosen].sid)
                return Linked(c, fd, from, k.sid);
            if (k.type != K_HERE)
                continue;
            const int count = c.foundCount;
            int at          = 0;
            while (at < count && c.found[at].sid != k.sid) ++at;
            if (at == count && count < FOUND_MAX) {
                Found &f = c.found[count];
                strcpy(f.name, k.name);
                for (char *p = f.name; *p; ++p)
                    if ((unsigned char)*p < 0x20 || (unsigned char)*p > 0x7E)
                        *p = '?';
                f.sid  = k.sid;
                f.ip   = from.sin_addr.s_addr;
                f.port = from.sin_port;
                __sync_synchronize();
                c.foundCount = count + 1;
            }
        }
        SleepMs(5);
    }
    close(fd);
    return false;
}

// ---------------------------------------------------------------- internet

namespace
{

// The public address the routers give a socket (RFC 5389), asked for through that very socket.
struct Stun {
    static const int COUNT = 3; // servers that see different ports: a router that opens a new one for every destination
    Addr server[COUNT];
    bool haveServer[COUNT] = {};
    uint8_t id[12];
    uint32_t ip = 0;
    uint16_t port = 0, top = 0, seen[COUNT] = {}; // `seen`: this round's answers, network order
    bool strict = false;

    void Find()
    {
        static const struct {
            const char *host;
            uint16_t port;
        } kServers[COUNT] = { { "stun.l.google.com", 19302 }, { "stun.cloudflare.com", 3478 }, { "stun.sipgate.net", 3478 } };
        for (int i = 0; i < COUNT; ++i) haveServer[i] = Lookup(kServers[i].host, kServers[i].port, &server[i]);
        Random(id, sizeof(id));
    }
    // Asked again while a host waits. Only answers of one round are held against each other: a router may give new ports in between
    // (after one was opened by UPnP, or a silence), and an old answer beside new ones made a normal router look strict.
    void Again(int fd)
    {
        memset(seen, 0, sizeof(seen));
        Random(id, sizeof(id));
        Ask(fd);
    }
    void Ask(int fd)
    {
        uint8_t q[20] = { 0, 1, 0, 0, 0x21, 0x12, 0xA4, 0x42 };
        memcpy(q + 8, id, 12);
        for (int i = 0; i < COUNT; ++i)
            if (haveServer[i])
                SendTo(fd, server[i], q, sizeof(q));
    }
    bool Answer(const Addr &from, const uint8_t *p, int n)
    {
        if (n < 20 || p[0] != 1 || p[1] != 1 || memcmp(p + 8, id, 12))
            return false;
        for (int at = 20; at + 4 <= n;) {
            const int type = p[at] << 8 | p[at + 1], len = p[at + 2] << 8 | p[at + 3];
            const uint8_t *v = p + at + 4;
            if (at + 4 + len > n)
                break;
            if ((type == 0x0020 || type == 0x0001) && len >= 8 && v[1] == 1) {
                uint8_t a[6];
                memcpy(a, v + 2, 6);
                if (type == 0x0020)
                    for (int i = 0; i < 6; ++i) a[i] ^= p[4 + (i < 2 ? i : i - 2)]; // the port, then the address, with the cookie
                memcpy(&port, a, 2);
                memcpy(&ip, a + 2, 4);
                for (int i = 0; i < COUNT; ++i)
                    if (haveServer[i] && Same(from, server[i]))
                        seen[i] = port;
                for (int i = COUNT - 1; i >= 0; --i)
                    if (seen[i])
                        port = seen[i]; // always the same server's, while it answers
                top = 0;
                for (uint16_t p : seen)
                    if (ntohs(p) > ntohs(top))
                        top = p;
                if (Answers() >= 2) {
                    strict = false;
                    for (uint16_t p : seen) strict |= p && p != port;
                }
                return true;
            }
            at += 4 + ((len + 3) & ~3);
        }
        return false;
    }
    int Answers() const { return (seen[0] != 0) + (seen[1] != 0) + (seen[2] != 0); }
    int Servers() const { return haveServer[0] + haveServer[1] + haveServer[2]; }
    bool Strict() const { return strict; }
    // Where a strict router's next ports are, when it hands them out in order: past the highest one seen
    uint16_t Next() const { return top; }
};

// Asks the router to let packets for `port` in from anyone, for two hours: NAT-PMP, then UPnP. Many home routers do; it is
// what lets a console behind a strict router (a phone's, a mobile network's) reach this one. Nothing else is opened, and it
// closes by itself. Returns the public port (network order), 0: no.
struct PortOpener {
    const volatile bool &cancel;
    uint32_t localIp; // network order
    uint16_t port;    // host order
    enum { LEASE = 7200, PAGE = 32 * 1024 };

    uint32_t Gateway(int i) const { return htonl((ntohl(localIp) & 0xFFFFFF00u) | (i ? 254 : 1)); } // (the two usual ones)

    uint16_t Pmp()
    {
        const int fd = UdpSocket(0);
        if (fd < 0)
            return 0;
        uint16_t open = 0;
        uint8_t q[12] = { 0, 1, 0, 0, (uint8_t)(port >> 8), (uint8_t)port, (uint8_t)(port >> 8), (uint8_t)port, 0, 0, LEASE >> 8, LEASE & 255 };
        for (uint32_t t0 = NowMs(), asked = t0 - 250; !open && !cancel && NowMs() - t0 < 700; SleepMs(10)) {
            if (NowMs() - asked >= 250) {
                asked = NowMs();
                for (int i = 0; i < 2; ++i) SendTo(fd, MakeAddr(Gateway(i), htons(5351)), q, sizeof(q));
            }
            uint8_t a[64];
            Addr from;
            const int n = RecvFrom(fd, &from, a, sizeof(a));
            if (n >= 16 && a[0] == 0 && a[1] == 129 && !a[2] && !a[3] && (from.sin_addr.s_addr == Gateway(0) || from.sin_addr.s_addr == Gateway(1)))
                memcpy(&open, a + 10, 2);
        }
        close(fd);
        return open;
    }

    // One HTTP exchange; the answer (its head too) in `out`, as much as fits
    int Http(const Addr &to, const char *request, char *out, int cap)
    {
        const int fd = TcpConnect(to, 1500, cancel);
        if (fd < 0)
            return 0;
        int sent = 0, got = 0;
        const int len = (int)strlen(request);
        for (uint32_t t0 = NowMs(); !cancel && NowMs() - t0 < 2500;) {
            if (sent < len) {
                const int n = (int)send(fd, request + sent, (size_t)(len - sent), 0);
                if (n > 0)
                    sent += n;
                else if (errno != EAGAIN && errno != EWOULDBLOCK)
                    break;
                continue;
            }
            const int n = (int)recv(fd, out + got, (size_t)(cap - 1 - got), 0);
            if (n > 0)
                got += n;
            else if (n == 0 || got >= cap - 1 || (errno != EAGAIN && errno != EWOULDBLOCK))
                break;
            else {
                SleepMs(10);
                // All of it, for a router that leaves the connection open
                out[got]         = 0;
                const char *body = strstr(out, "\r\n\r\n");
                if (body && (strstr(body, "</root>") || strstr(body, "Envelope>")))
                    break;
            }
        }
        out[got] = 0;
        close(fd);
        return got;
    }

    // "http://a.b.c.d[:port]/path", on the home network only
    static bool Url(const char *url, Addr *to, char *path, size_t cap)
    {
        unsigned a, b, c, d, p = 80;
        int used = 0;
        if (sscanf(url, "http://%3u.%3u.%3u.%3u%n", &a, &b, &c, &d, &used) != 4 || !used)
            return false;
        url += used;
        if (*url == ':') {
            p = (unsigned)strtoul(url + 1, NULL, 10);
            for (++url; *url >= '0' && *url <= '9';) ++url;
        }
        size_t n = strcspn(url, " \r\n<");
        if (n >= cap || a > 255 || b > 255 || c > 255 || d > 255 || !p || p > 65535)
            return false;
        memcpy(path, url, n);
        path[n] = 0;
        if (!n)
            strcpy(path, "/");
        *to = MakeAddr(htonl(a << 24 | b << 16 | c << 8 | d), htons((uint16_t)p));
        return Private(*to);
    }

    uint16_t AddMapping(const Addr &to, const char *path, const char *service, char *page)
    {
        const uint32_t ip = ntohl(localIp);
        for (int tries = 0; tries < 3 && !cancel; ++tries) {
            const uint16_t open = (uint16_t)(port + tries * 7); // (taken by another console of the house)
            char *request       = page + PAGE / 2; // the answer's end is never needed that far
            char body[800];
            snprintf(body, sizeof(body),
                     "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                     "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:AddPortMapping xmlns:u=\"%s\"><NewRemoteHost></NewRemoteHost>"
                     "<NewExternalPort>%u</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>%u</NewInternalPort><NewInternalClient>%u.%u.%u.%u"
                     "</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>Sonic Mania 3DS</NewPortMappingDescription>"
                     "<NewLeaseDuration>%d</NewLeaseDuration></u:AddPortMapping></s:Body></s:Envelope>",
                     service, open, port, (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 255, (unsigned)(ip >> 8) & 255, (unsigned)ip & 255, (int)LEASE);
            const uint32_t gate = ntohl(to.sin_addr.s_addr);
            snprintf(request, PAGE / 2,
                     "POST %s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\nContent-Type: text/xml; charset=\"utf-8\"\r\nSOAPAction: \"%s#AddPortMapping\"\r\n"
                     "Content-Length: %u\r\nConnection: close\r\n\r\n%s",
                     path, (unsigned)(gate >> 24), (unsigned)(gate >> 16) & 255, (unsigned)(gate >> 8) & 255, (unsigned)gate & 255, ntohs(to.sin_port), service,
                     (unsigned)strlen(body), body);
            if (Http(to, request, page, PAGE / 2) <= 0)
                return 0;
            if (!strncmp(page, "HTTP/1.", 7) && !strncmp(page + 8, " 200", 4))
                return htons(open);
            if (!strstr(page, "<errorCode>718<")) // anything but "that port is taken"
                return 0;
        }
        return 0;
    }

    uint16_t Upnp(char *page)
    {
        const int fd = UdpSocket(0);
        if (fd < 0)
            return 0;
        static const char *const kWhat[] = { "urn:schemas-upnp-org:device:InternetGatewayDevice:1", "urn:schemas-upnp-org:service:WANIPConnection:1" };
        uint16_t open = 0;
        bool found    = false;
        Addr to;
        char path[200];
        for (uint32_t t0 = NowMs(), asked = t0 - 400; !found && !cancel && NowMs() - t0 < 1500; SleepMs(10)) {
            if (NowMs() - asked >= 400) {
                asked = NowMs();
                for (const char *what : kWhat) {
                    char q[200];
                    const int n = snprintf(q, sizeof(q), "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: %s\r\n\r\n", what);
                    SendTo(fd, MakeAddr(htonl(0xEFFFFFFAu), htons(1900)), q, (size_t)n);
                    for (int i = 0; i < 2; ++i) SendTo(fd, MakeAddr(Gateway(i), htons(1900)), q, (size_t)n);
                }
            }
            Addr from;
            const int n = RecvFrom(fd, &from, page, 2047);
            if (n <= 0)
                continue;
            page[n] = 0;
            for (char *line = page; line && !found; line = strchr(line, '\n')) {
                while (*line == '\n') ++line;
                if (!strncasecmp(line, "LOCATION:", 9)) {
                    line += 9;
                    while (*line == ' ') ++line;
                    found = Url(line, &to, path, sizeof(path));
                }
            }
        }
        close(fd);
        if (!found)
            return 0;
        const uint32_t gate = ntohl(to.sin_addr.s_addr);
        char request[400];
        snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\nConnection: close\r\n\r\n", path, (unsigned)(gate >> 24), (unsigned)(gate >> 16) & 255,
                 (unsigned)(gate >> 8) & 255, (unsigned)gate & 255, ntohs(to.sin_port));
        if (Http(to, request, page, PAGE) <= 0)
            return 0;
        for (const char *kind : { "service:WANIPConnection:", "service:WANPPPConnection:" }) {
            const char *at = strstr(page, kind);
            if (!at)
                continue;
            while (at > page && at[-1] != '>') --at;
            char service[100];
            const size_t len = strcspn(at, "< \r\n");
            const char *url  = strstr(at, "<controlURL>");
            if (len >= sizeof(service) || !url)
                continue;
            memcpy(service, at, len);
            service[len] = 0;
            url += 12;
            while (*url == ' ' || *url == '\r' || *url == '\n') ++url;
            Addr control = to;
            if (!strncmp(url, "http://", 7)) {
                if (!Url(url, &control, path, sizeof(path)))
                    continue;
            }
            else {
                const size_t n = strcspn(url, "< \r\n");
                snprintf(path, sizeof(path), "%s%.*s", *url == '/' ? "" : "/", (int)(n < 190 ? n : 190), url);
            }
            if ((open = AddMapping(control, path, service, page)) != 0)
                break;
        }
        return open;
    }

    uint16_t Open()
    {
        if (!Private(MakeAddr(localIp, 0)))
            return 0;
        uint16_t open = Pmp();
        if (open) {
            NET_LOG("the router opens port %u (NAT-PMP)", ntohs(open));
            return open;
        }
        char *page = cancel ? NULL : (char *)malloc(PAGE);
        if (page)
            open = Upnp(page);
        free(page);
        if (open)
            NET_LOG("the router opens port %u (UPnP)", ntohs(open));
        else
            NET_LOG("the router opens no port");
        return open;
    }
};

// Just enough MQTT 3.1.1 to leave a few bytes on a topic and read the other side's (QoS 0, nothing retained).
struct Mqtt {
    int fd = -1;
    uint8_t buf[512];
    int have = 0;
    uint32_t lastSend = 0;

    void Drop()
    {
        if (fd >= 0)
            close(fd);
        fd   = -1;
        have = 0;
    }
    bool Write(const uint8_t *p, int n)
    {
        for (int tries = 0; n > 0 && tries < 200; ++tries) {
            const int w = (int)send(fd, p, (size_t)n,
#ifdef MSG_NOSIGNAL
                                    MSG_NOSIGNAL
#else
                                    0
#endif
            );
            if (w > 0)
                p += w, n -= w;
            else if (errno == EAGAIN || errno == EWOULDBLOCK)
                SleepMs(5);
            else
                break;
        }
        if (n > 0)
            Drop();
        lastSend = NowMs();
        return n <= 0;
    }
    // `body` (up to 127 bytes, one length byte) under a fixed header
    bool Packet(uint8_t head, const uint8_t *body, int n)
    {
        uint8_t p[130] = { head, (uint8_t)n };
        memcpy(p + 2, body, (size_t)n);
        return Write(p, n + 2);
    }
    static int Str(uint8_t *p, const char *s)
    {
        const int n = (int)strlen(s);
        p[0] = 0, p[1] = (uint8_t)n;
        memcpy(p + 2, s, (size_t)n);
        return n + 2;
    }
    bool Open(const char *host, const char *topic, const volatile bool &cancel)
    {
        Addr a;
        if (!Lookup(host, 1883, &a) || cancel) {
            NET_LOG("%s: no address", host);
            return false;
        }
        fd = TcpConnect(a, 5000, cancel);
        if (fd < 0)
            return false;
        uint8_t b[128];
        uint8_t r[8];
        Random(r, sizeof(r));
        char id[24];
        snprintf(id, sizeof(id), "sm%02x%02x%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
        int n = Str(b, "MQTT");
        b[n++] = 4, b[n++] = 2, b[n++] = 0, b[n++] = 60; // version 3.1.1, a clean session, 60 s
        n += Str(b + n, id);
        if (!Packet(0x10, b, n))
            return false;
        n = 0;
        b[n++] = 0, b[n++] = 1;
        n += Str(b + n, topic);
        b[n++] = 0;
        // The answer to CONNECT must come before the subscription counts
        for (uint32_t t0 = NowMs(); !cancel && NowMs() - t0 < 5000; SleepMs(10)) {
            Read();
            if (fd < 0)
                return false;
            if (have >= 4) {
                const bool ok = buf[0] == 0x20 && buf[3] == 0;
                memmove(buf, buf + 4, (size_t)(have -= 4));
                if (ok)
                    return Packet(0x82, b, n);
                break;
            }
        }
        NET_LOG("%s: no answer to our hello", host);
        Drop();
        return false;
    }
    void Read()
    {
        if (fd < 0 || have >= (int)sizeof(buf))
            return;
        const int n = (int)recv(fd, buf + have, sizeof(buf) - (size_t)have, 0);
        if (n > 0)
            have += n;
        else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            Drop();
    }
    void Publish(const char *topic, const uint8_t *data, int n)
    {
        uint8_t b[127];
        const int t = Str(b, topic);
        memcpy(b + t, data, (size_t)n);
        Packet(0x30, b, t + n);
    }
    // The payload of the next message waiting; -1: none.
    int Next(uint8_t *out, int cap)
    {
        Read();
        while (have >= 2) {
            int len = 0, at = 1, shift = 0;
            for (;; shift += 7) {
                if (at >= have)
                    return -1;
                const uint8_t c = buf[at++];
                len |= (c & 0x7F) << shift;
                if (!(c & 0x80))
                    break;
                if (shift >= 14) {
                    Drop();
                    return -1;
                }
            }
            if (at + len > (int)sizeof(buf)) { // nothing of ours is this long
                Drop();
                return -1;
            }
            if (have < at + len)
                return -1;
            int got = -1;
            if ((buf[0] & 0xF6) == 0x30 && len >= 2) { // PUBLISH, QoS 0
                const int topic = buf[at] << 8 | buf[at + 1], size = len - 2 - topic;
                if (size >= 0 && size <= cap) {
                    memcpy(out, buf + at + 2 + topic, (size_t)size);
                    got = size;
                }
            }
            have -= at + len;
            memmove(buf, buf + at + len, (size_t)have);
            if (got >= 0)
                return got;
        }
        return -1;
    }
};

// What one console tells the other: where it can be reached. Only who knows the code can read or make one.
struct Card {
    uint8_t nonce[8];
    struct Body {
        uint32_t ip, localIp;
        uint16_t port, localPort;
        uint16_t open;     // a port the router was asked to leave open to anyone (0: none)
        uint8_t role, strict;
        uint32_t relayIp;  // a relay this side knows (0: none)
        uint16_t relayPort, turnPort;
        uint32_t turnIp;   // this side's place on a TURN relay (0: none)
    } body;
    uint8_t mac[12];
};

struct Room {
    uint8_t key[32];
    uint32_t sid;
    char topic[2][48]; // the host reads [0], the guest [1]

    void Derive(const char *tag, uint8_t out[32]) const { Sha256().Add(key, 32).Add(tag, strlen(tag)).End(out); }
    explicit Room(const char *code)
    {
        // Slow on purpose (0.3 s on the Old 3DS): the topics are public, and a code must not be found by trying them all
        Sha256().Add("sonic-mania-3ds room 3", 22).Add(code, CODE_LEN).End(key);
        for (int i = 0; i < 20000; ++i) Sha256().Add(key, 32).End(key);
        uint8_t d[32];
        Derive("topic", d);
        for (int r = 0; r < 2; ++r) {
            int n = snprintf(topic[r], sizeof(topic[r]), "sm3ds/");
            for (int i = 0; i < 16; ++i) n += snprintf(topic[r] + n, sizeof(topic[r]) - (size_t)n, "%02x", d[i]);
            snprintf(topic[r] + n, sizeof(topic[r]) - (size_t)n, "/%c", r ? 'g' : 'h');
        }
        Derive("sid", d);
        memcpy(&sid, d, 4);
    }
    void Crypt(Card &c) const
    {
        uint8_t d[32], b[sizeof(c.body)];
        Sha256().Add(key, 32).Add("body", 4).Add(c.nonce, 8).End(d);
        memcpy(b, &c.body, sizeof(b));
        for (size_t i = 0; i < sizeof(b); ++i) b[i] ^= d[i];
        memcpy(&c.body, b, sizeof(b));
    }
    void Mac(const Card &c, uint8_t out[12]) const
    {
        uint8_t inner[32], d[32];
        Sha256().Add(key, 32).Add("mac", 3).Add(c.nonce, 8).Add(&c.body, sizeof(c.body)).End(inner);
        Sha256().Add(key, 32).Add("outer", 5).Add(inner, 32).End(d);
        memcpy(out, d, 12);
    }
    void Seal(Card &c) const
    {
        Random(c.nonce, 8);
        Crypt(c);
        Mac(c, c.mac);
    }
    bool Unseal(Card &c) const
    {
        uint8_t m[12];
        Mac(c, m);
        if (memcmp(m, c.mac, 12))
            return false;
        Crypt(c);
        return true;
    }
};
static_assert(sizeof(Card) == 8 + 28 + 12, "a card has no holes");

// Both consoles use the first two at once, so one of them may be down; the third (slow) only when neither answers.
const char *const kBrokers[] = { "broker.hivemq.com", "broker.emqx.io", "test.mosquitto.org" };
enum { BROKERS = 3 };

int OpenBrokers(Mqtt *broker, const char *topic, const volatile bool &cancel)
{
    int up = 0;
    for (int i = 0; i < BROKERS && !cancel; ++i)
        if (i < 2 || !up)
            up += broker[i].Open(kBrokers[i], topic, cancel);
    return up;
}

} // namespace

void NetLink::MakeCode(char out[CODE_LEN + 1])
{
    uint8_t r[CODE_LEN];
    Random(r, sizeof(r));
    for (int i = 0; i < CODE_LEN; ++i) out[i] = kCodeChars[r[i] % 32];
    out[CODE_LEN] = 0;
}

namespace
{

// One strict router against one that is not, without anybody's help. The strict side's public port cannot be told: it is a new
// one for every destination. So that side opens many doors, sockets that all send to the other console, each with a public port
// of its own; the other side tries ports by the thousand, from its one socket, which the doors expect. With 40 doors, 6000
// tries out of 64512 find one 98 times in 100 (the birthday paradox, as Tailscale does it).
struct Doors {
    enum { MAX = 40 };
    int fd[MAX], count = 0;
    uint32_t last = 0;

    ~Doors()
    {
        for (int i = 0; i < count; ++i) close(fd[i]);
    }
    void Open()
    {
        while (count < MAX) { // (as many as the system gives: an Old 3DS has less memory for them)
            const int f = UdpSocket(0);
            if (f < 0)
                break;
            fd[count++] = f;
        }
        NET_LOG("doors: %d open", count);
        last = NowMs() - 1000;
    }
    void Knock(const Addr &to, uint32_t sid) // keeps them open too
    {
        if (NowMs() - last < 1000)
            return;
        last = NowMs();
        for (int i = 0; i < count; ++i) SendKnock(fd[i], to, K_KNOCK, sid);
    }
    int Take(int i) // out of the lot: the caller's now
    {
        const int f = fd[i];
        fd[i]       = fd[--count];
        return f;
    }
};

struct Tries {
    enum { FIRST = 1024, ALL = 65536 - FIRST };
    uint32_t start = 0, step = 0, n = 0;
    uint16_t Next(uint16_t seen) // host order; `seen`: a port the strict router gave: carriers often keep a customer to a block of them
    {
        if (!step) {
            uint32_t r[2];
            Random(r, sizeof(r));
            start = r[0] % ALL;
            step  = r[1] % ALL | 1;
            while (step % 3 == 0 || step % 7 == 0) step = (step + 2) % ALL | 1; // (nothing in common with ALL: every port once)
        }
        const uint32_t i = n++;
        if (i % 4 == 0 && i < 4096 * 4) { // one in four around it: +1, -1, +2, -2...
            const int32_t off = (int32_t)(i / 4 / 2 + 1), p = seen + (i / 4 % 2 ? -off : off);
            if (p >= FIRST && p < 65536)
                return (uint16_t)p;
        }
        return (uint16_t)(FIRST + (start + (uint64_t)i * step) % ALL);
    }
};

bool FindServer(const char *text, Addr *out) // "name[:port]"
{
    char name[64];
    snprintf(name, sizeof(name), "%s", text);
    char *colon = strchr(name, ':');
    if (colon)
        *colon = 0;
    const unsigned long port = colon ? strtoul(colon + 1, NULL, 10) : 35018;
    *out                     = MakeAddr(0, 0);
    return name[0] && port && port < 65536 && Lookup(name, (uint16_t)port, out);
}
} // namespace

// No server there: the consoles try without it, the other one does the same
static bool InsteadOfServer(Connector &c, bool host)
{
    NET_LOG("server: peer to peer instead");
    c.noServer = true;
    for (int i = 0; i < 250 && !c.cancel; ++i) SleepMs(10); // (time to read why)
    c.relay[0] = 0;
    return !c.cancel && Internet(c, host);
}

bool NetLink::Server(Connector &c, bool host)
{
    c.status = "CONNECTING TO THE SERVER...";
    Addr server;
    if (!FindServer(c.relay, &server)) {
        NET_LOG("server: no such address");
        c.status = "THE SERVER'S ADDRESS IS NOT FOUND";
        return InsteadOfServer(c, host);
    }
    const int fd = UdpSocket(0);
    if (fd < 0) {
        c.status = "CANNOT OPEN THE NETWORK";
        return false;
    }
    const Room room(c.code);
    const uint32_t started = NowMs();
    uint32_t heard = started, asked = started - 1000;
    bool in        = false;
    while (!c.cancel) {
        const uint32_t now = NowMs();
        if (now - asked >= 250) {
            asked = now;
            SendKnock(fd, server, K_JOIN, room.sid);
            SendKnock(fd, server, K_KNOCK, room.sid); // handed to the other console, once it is there
        }
        uint8_t buf[PACKET_MAX];
        Addr from;
        Knock k;
        int n;
        while ((n = RecvFrom(fd, &from, buf, sizeof(buf))) > 0) {
            if (!Same(from, server) || !IsKnock(buf, n, &k) || k.sid != room.sid)
                continue;
            heard = now;
            if (!in) {
                in       = true;
                c.status = host ? "WAITING FOR THE OTHER PLAYER..." : "LOOKING FOR THE HOST...";
                NET_LOG("server: in the room");
            }
            if (k.type == K_KNOCK)
                SendKnock(fd, server, K_ANSWER, room.sid);
            else if (k.type == K_ANSWER) {
                NET_LOG("linked, through the server");
                return Linked(c, fd, server, room.sid, server);
            }
        }
        const char *fail = now - heard >= 8000 ? "THE SERVER DOES NOT ANSWER" : !host && now - started >= 60000 ? "NO HOST WITH THIS CODE" : NULL;
        if (fail) {
            NET_LOG("server: %s", fail);
            c.status = fail;
            break;
        }
        SleepMs(10);
    }
    close(fd);
    return !in && !c.cancel && InsteadOfServer(c, host);
}

bool NetLink::Internet(Connector &c, bool host)
{
    c.status = "CONNECTING TO THE INTERNET...";
    uint16_t localPort;
    const int fd = UdpSocket(0, &localPort);
    if (fd < 0) {
        c.status = "CANNOT OPEN THE NETWORK";
        return false;
    }
    const Room room(c.code);
    const uint32_t localIp = LocalIp();
    Stun *stun   = new Stun;
    Mqtt *broker = new Mqtt[BROKERS];
    bool ok      = false;
    const char *fail = NULL;
    uint8_t buf[RAW_MAX];

    // Our public address, and whether the router keeps it for everyone: a second server must have its say too
    stun->Find();
    bool one = false;
    for (uint32_t t0 = NowMs(), asked = t0 - 500, first = t0; !c.cancel && NowMs() - t0 < 4000 && stun->Servers(); SleepMs(10)) {
        if (NowMs() - asked >= 500) {
            stun->Ask(fd);
            asked = NowMs();
        }
        Addr from;
        int n;
        while ((n = RecvFrom(fd, &from, buf, sizeof(buf))) > 0) stun->Answer(from, buf, n);
        if (stun->ip && !one)
            one = true, first = NowMs();
        if (stun->Answers() == stun->Servers() || (one && NowMs() - first > 900))
            break;
    }
    NET_LOG("public address: %d of %d servers answer, router %s", stun->Answers(), stun->Servers(), !stun->ip ? "unknown" : stun->Strict() ? "strict" : "normal");
    // (Without one the other side's may do: ours is learnt from our first packet)
    if (!stun->Servers())
        fail = "NO INTERNET CONNECTION";
    Addr relay = MakeAddr(0, 0);
    if (c.relay[0] && FindServer(c.relay, &relay))
        NET_LOG("a server to fall back on");
    Turn *turn = NULL;
    {
        char where[80], user[64], pass[64];
        Addr at;
        if (sscanf(c.turn, "%79s %63s %63s", where, user, pass) == 3) {
            if (!strncmp(where, "turn:", 5))
                memmove(where, where + 5, strlen(where + 5) + 1);
            where[strcspn(where, "?")] = 0;
            if (FindServer(strchr(where, ':') ? where : strcat(where, ":3478"), &at))
                turn = new Turn(fd, at, user, pass);
            else
                NET_LOG("turn: no such address");
        }
    }
    Doors *doors = NULL;
    Tries tries;
    bool crossing = false;
    bool turnTold = false, haveOwnTurn = false, haveTheirTurn = false, turnHeard = false;
    Addr turnPeer = MakeAddr(0, 0); // the other console, as our place on the relay sees it
    PortOpener opener = { c.cancel, localIp, localPort };
    const uint16_t open = fail || c.cancel ? 0 : opener.Open();
    c.router            = open ? ROUTER_OPEN : !stun->ip ? ROUTER_UNKNOWN : stun->Strict() ? ROUTER_STRICT : ROUTER_NORMAL;
    int up              = 0;
    if (!fail)
        up = OpenBrokers(broker, room.topic[host ? 0 : 1], c.cancel);
    NET_LOG("meeting servers: %d", up);
    uint32_t silent = NowMs(); // since when no meeting server is there: they are tried again, not given up at once

    Card::Body peer;
    memset(&peer, 0, sizeof(peer));
    bool havePeer = false, haveHeard = false, haveDirect = false, haveRelayed = false, haveMet = false;
    Addr heard = MakeAddr(0, 0), direct = heard; // where the other side's packets come from; a way that works, the long way round
    uint32_t started = NowMs(), knocked = 0, published = started - 2000, asked = started, met = 0, reopened = started, joined = started - 5000, spray = 0;
    if (!fail)
        c.status = !up ? "THE MEETING SERVERS DO NOT ANSWER, TRYING AGAIN..." : host ? "WAITING FOR THE OTHER PLAYER..." : "LOOKING FOR THE HOST...";
    while (!fail && !ok && !c.cancel) {
        const uint32_t now = NowMs();
        if (up)
            silent = now;
        else if (!haveMet && now - silent >= 90000)
            fail = "THE MEETING SERVERS DO NOT ANSWER";
        // Our card, until the link is there; the guest gives up after a while (a wrong code finds nobody)
        if (now - published >= (haveMet ? 700u : 2000u)) {
            published = now;
            Card card;
            memset(&card, 0, sizeof(card));
            card.body.ip        = stun->ip;
            card.body.localIp   = localIp;
            card.body.port      = stun->Strict() ? stun->Next() : stun->port;
            card.body.localPort = htons(localPort);
            card.body.open      = open;
            card.body.role      = host ? 0 : 1;
            card.body.strict    = stun->Strict();
            card.body.relayIp   = relay.sin_addr.s_addr;
            card.body.relayPort = relay.sin_port;
            if (turn && turn->state == Turn::READY)
                card.body.turnIp = turn->relayed.sin_addr.s_addr, card.body.turnPort = turn->relayed.sin_port;
            room.Seal(card);
            up = 0;
            for (int i = 0; i < BROKERS; ++i) {
                if (broker[i].fd < 0)
                    continue;
                broker[i].Publish(room.topic[host ? 1 : 0], (const uint8_t *)&card, sizeof(card));
                up += broker[i].fd >= 0;
            }
        }
        if (!up && !havePeer && now - reopened >= 5000) { // a host may wait for minutes: the brokers may hang up
            reopened = now;
            up       = OpenBrokers(broker, room.topic[host ? 0 : 1], c.cancel);
            if (up && !haveMet)
                c.status = host ? "WAITING FOR THE OTHER PLAYER..." : "LOOKING FOR THE HOST...";
        }
        if (now - asked >= 10000) { // keeps the router's door open, and notices a new address
            asked = now;
            stun->Again(fd);
        }
        for (int i = 0; i < BROKERS; ++i) {
            int n;
            while (broker[i].fd >= 0 && (n = broker[i].Next(buf, sizeof(buf))) >= 0) {
                Card card;
                if (n != (int)sizeof(card))
                    continue;
                memcpy(&card, buf, sizeof(card));
                if (!room.Unseal(card) || card.body.role != (host ? 1 : 0))
                    continue;
                peer = card.body;
                if (turn)
                    turn->Permit(peer.ip);
                if (!relay.sin_port && peer.relayPort) // one relay is enough for both
                    relay = MakeAddr(peer.relayIp, peer.relayPort);
                if (!havePeer) {
                    havePeer = true;
                    NET_LOG("the other side answers: router %s%s%s", peer.strict ? "strict" : "normal", peer.open ? ", open port" : "", peer.relayPort ? ", relay" : "");
                    published = now - 2000; // ours at once: the other side may have joined after our last one
                    if (!haveMet)
                        haveMet = true, met = now;
                    c.status = "CONNECTING THE CONSOLES...";
                }
            }
        }
        if (relay.sin_port && now - joined >= 2000) {
            joined = now;
            SendKnock(fd, relay, K_JOIN, room.sid);
        }
        if (turn) {
            turn->Tick(now);
            if (!turnTold && turn->state != Turn::ASKING) {
                turnTold  = true;
                published = now - 2000;
                if (turn->state == Turn::READY)
                    NET_LOG("turn: we have a place on the relay");
                else
                    NET_LOG("turn: refused, error %d (0: no answer)", turn->why);
            }
        }
        if (haveMet && now - knocked >= 100) {
            knocked = now;
            if (havePeer && peer.turnPort)
                SendKnock(fd, MakeAddr(peer.turnIp, peer.turnPort), K_KNOCK, room.sid);
            if (turnHeard)
                SendKnock(*turn, turnPeer, K_KNOCK, room.sid);
            if (havePeer && !c.onlyTurn) {
                if (peer.ip && peer.port)
                    SendKnock(fd, MakeAddr(peer.ip, peer.port), K_KNOCK, room.sid);
                if (peer.ip && peer.open)
                    SendKnock(fd, MakeAddr(peer.ip, peer.open), K_KNOCK, room.sid);
                if (peer.localIp && peer.ip == stun->ip) // behind the same router
                    SendKnock(fd, MakeAddr(peer.localIp, peer.localPort), K_KNOCK, room.sid);
                // A strict router opens another port for us than the ones the servers saw; many hand them out in order
                if (peer.ip && peer.strict)
                    for (int i = 0; i < 6; ++i) SendKnock(fd, MakeAddr(peer.ip, htons((uint16_t)(ntohs(peer.port) + 1 + spray++ % 48))), K_KNOCK, room.sid);
            }
            if (haveHeard && !c.onlyTurn) // wherever it says it is, its packets come from here
                SendKnock(fd, heard, K_KNOCK, room.sid);
            if (relay.sin_port)
                SendKnock(fd, relay, K_KNOCK, room.sid);
        }
        // One strict router, and the usual ways have had their time
        if (!ok && havePeer && now - met >= 1500 && peer.ip && stun->ip && peer.ip != stun->ip && (stun->Strict() || peer.strict) && !c.onlyTurn) {
            if (!crossing) {
                crossing = true;
                c.status = "CROSSING THE ROUTER, UP TO 40 SECONDS...";
                NET_LOG("one strict router, %s: looking for a way through", stun->Strict() && peer.strict ? "or two" : peer.strict ? "the other side's" : "ours");
                if (stun->Strict()) {
                    doors = new Doors;
                    doors->Open();
                }
            }
            if (doors)
                doors->Knock(MakeAddr(peer.ip, peer.port), room.sid);
            // (both, when both look strict: there is some luck in it, and one of the two may be judged wrongly)
            if (peer.strict && !haveHeard)
                for (int i = 0; i < 4; ++i) // some 300 a second
                    SendKnock(fd, MakeAddr(peer.ip, htons(tries.Next(ntohs(peer.port)))), K_KNOCK, room.sid);
        }
        Addr from;
        Knock k;
        int n;
        for (int i = 0; doors && !ok && i < doors->count; ++i)
            while (!ok && (n = RecvFrom(doors->fd[i], &from, buf, sizeof(buf))) > 0) {
                if (!IsKnock(buf, n, &k) || k.sid != room.sid)
                    continue;
                if (k.type == K_KNOCK) {
                    SendKnock(doors->fd[i], from, K_ANSWER, room.sid);
                    SendKnock(doors->fd[i], from, K_KNOCK, room.sid);
                }
                else if (k.type == K_ANSWER) {
                    NET_LOG("linked, through one of the doors");
                    ok = Linked(c, doors->Take(i), from, room.sid);
                    if (turn)
                        turn->Release();
                    delete turn;
                    turn = NULL;
                    close(fd);
                }
            }
        while (!ok && (n = RecvFrom(fd, &from, buf, sizeof(buf))) > 0) {
            const bool wrapped = turn && turn->Packet(&from, buf, &n);
            if (n <= 0 || (!wrapped && stun->Answer(from, buf, n)) || !IsKnock(buf, n, &k) || k.sid != room.sid)
                continue;
            const bool relayed = relay.sin_port && Same(from, relay);
            const bool theirTurn = havePeer && peer.turnPort && Same(from, MakeAddr(peer.turnIp, peer.turnPort));
            if (c.onlyTurn && !wrapped && !theirTurn)
                continue;
            if (k.type == K_KNOCK) {
                if (wrapped) {
                    SendKnock(*turn, from, K_ANSWER, room.sid);
                    turnPeer = from, turnHeard = true;
                }
                else
                    SendKnock(fd, from, K_ANSWER, room.sid);
                // It may come before the other side's card, or from a port no card tells
                if (!haveMet) {
                    haveMet  = true;
                    met      = now;
                    c.status = "CONNECTING THE CONSOLES...";
                }
                if (!relayed && !wrapped && !theirTurn && (!haveHeard || (Private(from) && !Private(heard)))) {
                    heard = from, haveHeard = true;
                    if (turn)
                        turn->Permit(from.sin_addr.s_addr);
                    SendKnock(fd, heard, K_KNOCK, room.sid);
                }
            }
            else if (k.type == K_ANSWER) {
                if (wrapped)
                    turnPeer = from, haveOwnTurn = true;
                else if (theirTurn)
                    haveTheirTurn = true;
                else if (relayed)
                    haveRelayed = true;
                else if (Private(from) || (havePeer && peer.ip != stun->ip)) {
                    NET_LOG("linked, %s", Private(from) ? "on the same network" : "straight");
                    ok = Linked(c, fd, from, room.sid, relay, turn);
                }
                else if (!haveDirect)
                    direct = from, haveDirect = true; // perhaps through the router and back: a nearer one first
            }
        }
        if (!ok && haveDirect && now - met >= 1500) {
            NET_LOG("linked, through the router");
            ok = Linked(c, fd, direct, room.sid, relay, turn);
        }
        // The relay, when the straight ways have had their time (they answer within a second, or never)
        if (!ok && (haveOwnTurn || haveTheirTurn) && now - met >= 2500) {
            NET_LOG("linked, through the TURN relay");
            ok = haveTheirTurn ? Linked(c, fd, MakeAddr(peer.turnIp, peer.turnPort), room.sid, relay, turn) : Linked(c, fd, turnPeer, room.sid, relay, turn, true);
        }
        if (!ok && haveRelayed && now - met >= 6000) {
            NET_LOG("linked, through the relay");
            ok = Linked(c, fd, relay, room.sid, relay, turn);
        }
        if (!ok && haveMet && now - met >= (crossing ? 42000u : 30000u))
            fail = turn && turn->state == Turn::FAILED ? (turn->why ? "THE RELAY REFUSES THE ACCOUNT IN NETPLAY-TURN.TXT" : "THE RELAY DOES NOT ANSWER")
                   : stun->Strict() && peer.strict && !peer.turnPort ? "BOTH CONNECTIONS ARE TOO CLOSED: TRY ANOTHER WI-FI ON ONE SIDE" : "THE CONSOLES CANNOT REACH EACH OTHER";
        if (!host && !haveMet && now - started >= 60000)
            fail = "NO HOST WITH THIS CODE";
        if (!ok)
            SleepMs(10);
    }
    for (int i = 0; i < BROKERS; ++i) broker[i].Drop();
    delete[] broker;
    delete stun;
    delete doors;
    if (!ok) {
        if (turn)
            turn->Release();
        delete turn;
        close(fd);
        if (fail) {
            c.status = fail;
            NET_LOG("internet: %s", fail);
        }
    }
    return ok;
}

#endif
