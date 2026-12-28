// Two players on the internet, each behind a router of every kind: the real Net/NetUdp.cpp, over pretend UDP sockets that
// go through pretend routers (their ports, their filters, NAT-PMP) to pretend STUN servers and a pretend relay. The meeting
// broker and the UPnP router are small real servers on this machine.
#include <arpa/inet.h>
#include <atomic>
#include <errno.h>
#include <fcntl.h>
#include <list>
#include <map>
#include <mutex>
#include <netdb.h>
#include <poll.h>
#include <random>
#include <set>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <strings.h>
#include <sys/socket.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

static thread_local char lastLog[200];
static void Log(const char *f, ...)
{
    va_list v;
    va_start(v, f);
    vsnprintf(lastLog, sizeof(lastLog), f, v);
    va_end(v);
    if (getenv("NAT_LOG"))
        fprintf(stderr, "[%p] %s\n", (void *)lastLog, lastLog);
}
#define NET_LOG(...) Log(__VA_ARGS__)

enum Kind { FULL, ADDRESS, PORT, STRICT_ORDER, STRICT_RANDOM, KINDS };
static const char *const kKind[] = { "open cone", "address filter", "port filter", "strict, ports in order", "strict, random ports" };
typedef std::pair<uint32_t, uint16_t> End; // host order

static double Now()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
struct World;
struct Box {
    uint32_t ip;
    Kind kind;
    bool pmp = false;
    int upnpPort = 0; // a real server's
    uint16_t next = 30000;
    bool changed = false;
    struct Map { End inside; End to; std::set<End> filter; bool open; };
    std::map<uint16_t, Map> maps; // by outside port
    std::map<std::pair<End, End>, uint16_t> flows; // an answer leaves by the open port its question came in by
};
struct Device {
    World *world;
    Box *router;
    uint32_t ip;
};
struct Datagram { double at; End from; std::string data; };
struct Sock { Device *dev; uint16_t port; std::list<Datagram> in; };
struct World {
    std::mutex m;
    std::map<int, Sock> socks;
    std::vector<Box *> routers;
    std::mt19937 rng{ 7 };
    bool relay = false, stun = true;
    double changeAt = 0;
    std::vector<End> relayed;
    struct Place { uint16_t port; std::set<uint32_t> lets; };
    std::map<End, Place> turn; // by client
};
static thread_local Device *me;
static std::atomic<int> nextFd{ 100000 };
static const uint32_t kStun[3] = { 0x08080801, 0x08080802, 0x08080803 }, kRelay = 0x09090909, kTurn = 0x0A0A0A0A, kTurnOut = 0x0A0A0A0B;
static std::atomic<int> brokerPort{ 0 };

static uint16_t Out(World &w, Device *d, uint16_t port, End to)
{
    Box &r         = *d->router;
    if (w.changeAt && Now() > w.changeAt && !r.changed) {
        r.changed = true;
        for (auto i = r.maps.begin(); i != r.maps.end();) i->second.open ? ++i : i = r.maps.erase(i);
    }
    const End inside  = { d->ip, port };
    const bool strict = r.kind >= STRICT_ORDER;
    if (r.flows.count({ inside, to }))
        return r.flows[{ inside, to }];
    for (auto &m : r.maps)
        if (m.second.inside == inside && !m.second.open && (!strict || m.second.to == to)) {
            m.second.filter.insert(to);
            return m.first;
        }
    uint16_t p;
    do p = r.kind == STRICT_RANDOM ? (uint16_t)(1024 + w.rng() % 60000) : ++r.next;
    while (r.maps.count(p));
    r.maps[p] = { inside, to, { to }, false };
    return p;
}
static void Give(World &w, uint32_t ip, uint16_t port, Box *r, End from, const std::string &data, double delay)
{
    for (auto &s : w.socks)
        if (s.second.dev->ip == ip && s.second.dev->router == r && s.second.port == port)
            s.second.in.push_back({ Now() + delay, from, data });
}
static void Outside(World &w, End from, End to, const std::string &data) // a packet on the internet
{
    for (int i = 0; i < 3; ++i)
        if (to.first == kStun[i] && data.size() == 20 && w.stun && !(i == 0 && w.changeAt && Now() > w.changeAt)) {
            std::string a(32, 0);
            a[0] = 1, a[1] = 1, a[3] = 12;
            memcpy(&a[4], &data[4], 16);
            a[21] = 0x20, a[23] = 8, a[25] = 1;
            const uint16_t p = htons(from.second ^ 0x2112);
            const uint32_t x = htonl(from.first ^ 0x2112A442);
            memcpy(&a[26], &p, 2), memcpy(&a[28], &x, 4);
            Outside(w, to, from, a);
            return;
        }
    if (to.first == kTurn) { // a TURN relay: who asks twice (the second time with a name) gets a port; it lets in only who is announced
        const int type = (uint8_t)data[0] << 8 | (uint8_t)data[1];
        const auto attr = [](int t, const std::string &v) { std::string a{ (char)(t >> 8), (char)t, 0, (char)v.size() }; a += v; while (a.size() % 4) a += (char)0; return a; };
        const auto find = [&](int t) { for (size_t at = 20; at + 4 <= data.size();) { const size_t l = (uint8_t)data[at + 3]; if (((uint8_t)data[at] << 8 | (uint8_t)data[at + 1]) == t) return at; at += 4 + ((l + 3) & ~3u); } return std::string::npos; };
        const auto reply = [&](int t, const std::string &body) { Outside(w, to, from, std::string{ (char)(t >> 8), (char)t, 0, (char)body.size() } + data.substr(4, 16) + body); };
        const auto coded = [](End e) { const uint16_t p = htons(e.second ^ 0x2112); const uint32_t x = htonl(e.first ^ 0x2112A442); return std::string("\0\1", 2) + std::string((const char *)&p, 2) + std::string((const char *)&x, 4); };
        if (type != 0x16 && find(8) == std::string::npos)
            return reply(type | 0x110, attr(9, std::string("\0\0\4\1", 4)) + attr(0x14, "here") + attr(0x15, "nonce"));
        if (type == 3) {
            if (!w.turn.count(from))
                w.turn[from] = { (uint16_t)(50000 + w.turn.size()), {} };
            return reply(0x103, attr(0x16, coded({ kTurnOut, w.turn[from].port })));
        }
        const size_t peer = find(0x12);
        if (!w.turn.count(from) || peer == std::string::npos)
            return reply(type | 0x100, "");
        uint32_t ip;
        memcpy(&ip, &data[peer + 8], 4);
        ip = ntohl(ip) ^ 0x2112A442;
        if (type == 8)
            return w.turn[from].lets.insert(ip), reply(0x108, "");
        const size_t body = find(0x13);
        if (type == 0x16 && body != std::string::npos && w.turn[from].lets.count(ip))
            Outside(w, { kTurnOut, w.turn[from].port }, { ip, (uint16_t)(((uint8_t)data[peer + 6] << 8 | (uint8_t)data[peer + 7]) ^ 0x2112) }, data.substr(body + 4, (uint8_t)data[body + 3]));
        return;
    }
    if (to.first == kTurnOut) {
        for (auto &t : w.turn)
            if (t.second.port == to.second && t.second.lets.count(from.first)) {
                const uint16_t p = htons(from.second ^ 0x2112);
                const uint32_t x = htonl(from.first ^ 0x2112A442);
                std::string b    = std::string("\0\x12\0\x08\0\1", 6) + std::string((const char *)&p, 2) + std::string((const char *)&x, 4) + std::string("\0\x13\0", 3) + (char)data.size() + data;
                while (b.size() % 4) b += (char)0;
                Outside(w, { kTurn, 3478 }, t.first, std::string{ 0, 0x17, 0, (char)b.size() } + std::string("\x21\x12\xA4\x42", 4) + std::string(12, 'x') + b);
                return;
            }
        return;
    }
    if (to.first == kRelay) {
        if (!w.relay)
            return;
        if (data.size() == 24 && data[2] == 5) { // K_JOIN
            bool known = false;
            for (End &e : w.relayed) known |= e == from;
            if (!known && w.relayed.size() >= 2)
                return;
            if (!known)
                w.relayed.push_back(from);
            std::string a = data;
            a[2]          = 6; // K_JOINED
            Outside(w, to, from, a);
            return;
        }
        for (size_t i = 0; i < w.relayed.size(); ++i)
            if (w.relayed[i] == from && w.relayed.size() == 2) {
                Outside(w, to, w.relayed[1 - i], data);
                return;
            }
        return;
    }
    for (Box *r : w.routers)
        if (r->ip == to.first) {
            auto m = r->maps.find(to.second);
            if (m == r->maps.end())
                return;
            bool pass = m->second.open || r->kind == FULL;
            if (r->kind == ADDRESS)
                for (const End &e : m->second.filter) pass |= e.first == from.first;
            else
                pass |= m->second.filter.count(from) != 0;
            if (m->second.open)
                r->flows[{ m->second.inside, from }] = to.second;
            if (pass)
                Give(w, m->second.inside.first, m->second.inside.second, r, from, data, 15 + w.rng() % 10);
        }
}

static int SimSocket(int a, int type, int p)
{
    if (type != SOCK_DGRAM)
        return socket(a, type, p);
    std::lock_guard<std::mutex> l(me->world->m);
    const int fd = nextFd++;
    me->world->socks[fd] = { me, 0, {} };
    return fd;
}
static int SimBind(int fd, const sockaddr *a, socklen_t)
{
    std::lock_guard<std::mutex> l(me->world->m);
    me->world->socks[fd].port = ntohs(((const sockaddr_in *)a)->sin_port);
    return 0;
}
static ssize_t SimSendto(int fd, const void *d, size_t n, int, const sockaddr *a, socklen_t)
{
    World &w = *me->world;
    std::lock_guard<std::mutex> l(w.m);
    const uint16_t port = w.socks[fd].port;
    const End to        = { ntohl(((const sockaddr_in *)a)->sin_addr.s_addr), ntohs(((const sockaddr_in *)a)->sin_port) };
    const std::string data((const char *)d, n);
    Box &r = *me->router;
    if (to.first >> 16 == 0xC0A8 || to.first >> 24 == 239) {
        const uint32_t gate = (me->ip & ~255u) | 1;
        if (to.first == gate && to.second == 5351 && r.pmp && n == 12) {
            const uint16_t in = (uint16_t)((uint8_t)data[4] << 8 | (uint8_t)data[5]);
            uint16_t out      = in;
            while (r.maps.count(out)) ++out;
            r.maps[out] = { { me->ip, in }, {}, {}, true };
            std::string ans(16, 0);
            ans[1] = (char)129, ans[8] = data[4], ans[9] = data[5], ans[10] = (char)(out >> 8), ans[11] = (char)out;
            Give(w, me->ip, port, &r, to, ans, 3);
        }
        else if (to.second == 1900 && r.upnpPort) {
            char ans[200];
            snprintf(ans, sizeof(ans), "HTTP/1.1 200 OK\r\nST: x\r\nLocation: http://127.0.0.1:%d/root.xml\r\n\r\n", r.upnpPort);
            Give(w, me->ip, port, &r, { gate, 1900 }, ans, 3);
        }
        else
            Give(w, to.first, to.second, &r, { me->ip, port }, data, 2);
        return (ssize_t)n;
    }
    const uint16_t out = Out(w, me, port, to);
    if (to.first == r.ip)
        return (ssize_t)n; // no way back in from inside, as in many homes
    Outside(w, { r.ip, out }, to, data);
    return (ssize_t)n;
}
static ssize_t SimRecvfrom(int fd, void *d, size_t cap, int, sockaddr *a, socklen_t *)
{
    World &w = *me->world;
    std::lock_guard<std::mutex> l(w.m);
    auto &in = w.socks[fd].in;
    for (auto i = in.begin(); i != in.end(); ++i)
        if (i->at <= Now()) {
            const size_t n = std::min(cap, i->data.size());
            memcpy(d, i->data.data(), n);
            sockaddr_in *f     = (sockaddr_in *)a;
            f->sin_family      = AF_INET;
            f->sin_addr.s_addr = htonl(i->from.first);
            f->sin_port        = htons(i->from.second);
            in.erase(i);
            return (ssize_t)n;
        }
    errno = EAGAIN;
    return -1;
}
static int SimClose(int fd)
{
    if (fd < 100000)
        return close(fd);
    std::lock_guard<std::mutex> l(me->world->m);
    me->world->socks.erase(fd);
    return 0;
}
static int SimConnect(int fd, const sockaddr *a, socklen_t n)
{
    if (fd >= 100000)
        return 0;
    sockaddr_in to = *(const sockaddr_in *)a;
    if (to.sin_port == htons(1883))
        to.sin_port = htons((uint16_t)brokerPort);
    return connect(fd, (const sockaddr *)&to, n);
}
static int SimGetsockname(int fd, sockaddr *a, socklen_t *n)
{
    if (fd < 100000)
        return getsockname(fd, a, n);
    ((sockaddr_in *)a)->sin_addr.s_addr = htonl(me->ip);
    return 0;
}
static int SimGetaddrinfo(const char *name, const char *, const addrinfo *, addrinfo **out)
{
    const std::string h = name;
    const uint32_t ip   = h == "stun.l.google.com" ? kStun[0] : h == "stun.cloudflare.com" ? kStun[1] : h == "stun.sipgate.net" ? kStun[2] : h == "relay.test" ? kRelay : h == "turn.test" ? kTurn : INADDR_LOOPBACK;
    sockaddr_in *s      = new sockaddr_in{};
    s->sin_family       = AF_INET;
    s->sin_addr.s_addr  = htonl(ip);
    *out                = new addrinfo{};
    (*out)->ai_addr     = (sockaddr *)s;
    return 0;
}
static void SimFreeaddrinfo(addrinfo *a)
{
    delete (sockaddr_in *)a->ai_addr;
    delete a;
}
static int SimFcntl(int fd, int c, int v) { return fd >= 100000 ? 0 : fcntl(fd, c, v); }
static int SimSetsockopt(int fd, int l, int o, const void *v, socklen_t n) { return fd >= 100000 ? 0 : setsockopt(fd, l, o, v, n); }
#define socket(a, t, p) SimSocket(a, t, p)
#define bind(f, a, n) SimBind(f, a, n)
#define sendto(f, d, n, g, a, l) SimSendto(f, d, n, g, a, l)
#define recvfrom(f, d, n, g, a, l) SimRecvfrom(f, d, n, g, a, l)
#define close(f) SimClose(f)
#define connect(f, a, n) SimConnect(f, a, n)
#define getsockname(f, a, n) SimGetsockname(f, a, n)
#define getaddrinfo(h, s, i, o) SimGetaddrinfo(h, s, i, o)
#define freeaddrinfo(a) SimFreeaddrinfo(a)
#define fcntl(f, c, v) SimFcntl(f, c, v)
#define setsockopt(f, l, o, v, n) SimSetsockopt(f, l, o, v, n)
#include "../../RSDKv5/RSDK/Net/NetUdp.cpp"
#undef socket
#undef bind
#undef sendto
#undef recvfrom
#undef close
#undef connect
#undef getsockname
#undef getaddrinfo
#undef freeaddrinfo
#undef fcntl
#undef setsockopt

// ---- the servers on this machine

static int Listen(std::atomic<int> *port)
{
    const int fd  = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a = {};
    a.sin_family = AF_INET, a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof(a);
    if (bind(fd, (sockaddr *)&a, n) || listen(fd, 200) || getsockname(fd, (sockaddr *)&a, &n))
        exit(1);
    *port = ntohs(a.sin_port);
    return fd;
}
static void Broker(int fd)
{
    static std::mutex m;
    static std::map<std::string, std::vector<int>> subs;
    for (;;) {
        const int c = accept(fd, NULL, NULL);
        std::thread([c] {
            std::string in;
            char b[1024];
            for (ssize_t n; (n = recv(c, b, sizeof(b), 0)) > 0;) {
                in.append(b, (size_t)n);
                while (in.size() >= 2 && in.size() >= 2 + (size_t)(uint8_t)in[1]) {
                    const std::string p = in.substr(0, 2 + (size_t)(uint8_t)in[1]);
                    in.erase(0, p.size());
                    std::lock_guard<std::mutex> l(m);
                    if ((uint8_t)p[0] == 0x10)
                        (void)!send(c, "\x20\x02\x00\x00", 4, MSG_NOSIGNAL);
                    else if ((uint8_t)p[0] == 0x82) {
                        subs[p.substr(6, (size_t)(uint8_t)p[5])].push_back(c);
                        (void)!send(c, "\x90\x03\x00\x01\x00", 5, MSG_NOSIGNAL);
                    }
                    else if ((uint8_t)p[0] == 0x30)
                        for (int to : subs[p.substr(4, (size_t)(uint8_t)p[3])]) (void)!send(to, p.data(), p.size(), MSG_NOSIGNAL);
                }
            }
            std::lock_guard<std::mutex> l(m);
            for (auto &s : subs)
                for (size_t i = 0; i < s.second.size();) s.second[i] == c ? (void)s.second.erase(s.second.begin() + (long)i) : (void)++i;
            close(c);
        }).detach();
    }
}
static void Igd(int fd, World *w, Box *r) // a UPnP router's web server; the first port asked for is taken
{
    bool refused = false;
    for (;;) {
        const int c = accept(fd, NULL, NULL);
        std::string in;
        char b[4096];
        for (ssize_t n; (n = recv(c, b, sizeof(b), 0)) > 0;) {
            in.append(b, (size_t)n);
            const size_t head = in.find("\r\n\r\n"), len = in.find("Content-Length: ");
            if (head != std::string::npos && (len == std::string::npos || in.size() >= head + 4 + (size_t)atoi(in.c_str() + len + 16)))
                break;
        }
        std::string out;
        if (!in.compare(0, 4, "GET "))
            out = "HTTP/1.1 200 OK\r\n\r\n<?xml version=\"1.0\"?><root><device><serviceList><service><serviceType>urn:schemas-upnp-org:service:Layer3Forwarding:1"
                  "</serviceType><controlURL>/wrong</controlURL></service><service><serviceType>urn:schemas-upnp-org:service:WANIPConnection:1</serviceType>"
                  "<serviceId>x</serviceId><controlURL>/ctl/IPConn</controlURL></service></serviceList></device></root>";
        else {
            auto field = [&](const char *t) { const size_t at = in.find(t); return at == std::string::npos ? std::string() : in.substr(at + strlen(t), in.find('<', at + 1) - at - strlen(t)); };
            unsigned ip[4] = {};
            sscanf(field("<NewInternalClient>").c_str(), "%u.%u.%u.%u", ip, ip + 1, ip + 2, ip + 3);
            const bool good = !in.compare(0, 16, "POST /ctl/IPConn") && in.find("SOAPAction: \"urn:schemas-upnp-org:service:WANIPConnection:1#AddPortMapping\"") != std::string::npos;
            if (good && refused) {
                std::lock_guard<std::mutex> l(w->m);
                r->maps[(uint16_t)atoi(field("<NewExternalPort>").c_str())] = { { ip[0] << 24 | ip[1] << 16 | ip[2] << 8 | ip[3], (uint16_t)atoi(field("<NewInternalPort>").c_str()) }, {}, {}, true };
            }
            out = good && refused ? "HTTP/1.1 200 OK\r\n\r\n<s:Envelope></s:Envelope>" : "HTTP/1.1 500 Internal Server Error\r\n\r\n<s:Envelope><errorCode>718</errorCode></s:Envelope>";
            refused = true;
        }
        (void)!send(c, out.data(), out.size(), MSG_NOSIGNAL);
        close(c);
    }
}

struct Case {
    std::string name;
    Kind a, b;
    int port = 0; // whose router opens ports: bit 0 the host's, bit 1 the guest's (NAT-PMP); bit 2: the host's, by UPnP
    bool relay = false, sameHome = false, noStun = false, server = false, down = false;
    bool luck = false;
    int waitMs = 700;    // the guest comes this long after the host
    bool change = false; // meanwhile (10 s) the routers give new ports, as after a port opened by UPnP, and a STUN server goes silent
    int turn = 0; // who has a TURN account: bit 0 the host, bit 1 the guest
    int expect = 1; // 1 linked, 0 not
    bool got = false;
    double ms = 0;
    std::string how;
};

static void Run(Case &c)
{
    World &w = *new World; // never freed: the UPnP server's thread may still look at it
    w.relay = c.relay, w.stun = !c.noStun;
    Box &ra = *new Box{ 0x52000001, c.a }, &rb = *new Box{ 0x52000002, c.b };
    ra.pmp = c.port & 1, rb.pmp = (c.port & 2) != 0;
    if (c.port & 4) {
        std::atomic<int> *p = new std::atomic<int>;
        const int fd        = Listen(p);
        ra.upnpPort         = *p;
        // (the world outlives its test: this server never ends)
        std::thread(Igd, fd, &w, &ra).detach();
    }
    w.routers = { &ra, &rb };
    Device da{ &w, &ra, 0xC0A80105 }, db{ &w, c.sameHome ? &ra : &rb, 0xC0A80106 };
    Connector h{}, g{};
    { me = &da; MakeCode(h.code); }
    strcpy(g.code, h.code);
    strcpy(h.name, "HOST"), strcpy(g.name, "GUEST");
    w.relay |= c.server && !c.down;
    if (c.server)
        strcpy(h.relay, "relay.test:35018"), strcpy(g.relay, "relay.test");
    if (c.turn & 1)
        strcpy(h.turn, "turn.test:3478 me secret");
    if (c.turn & 2)
        strcpy(g.turn, "turn:turn.test:3478?transport=udp me secret");
    if (c.relay)
        strcpy(h.relay, "relay.test"); // one of them knows it
    bool ho = false, go = false, talk[2] = { false, false };
    const double t0 = Now();
    if (c.change)
        w.changeAt = t0 + 10000;
    auto side = [&](Device *d, Connector &k, bool host, bool &ok, bool &heard) {
        me = d;
        ok = c.server ? Server(k, host) : Internet(k, host);
        if (host)
            c.how = ok ? lastLog : k.status;
        if (!ok)
            return;
        if (host)
            c.ms = Now() - t0;
        // They hear each other, and still do later
        int got = 0;
        for (double end = Now() + 4000; Now() < end;) {
            k.link->Send("hello", 5);
            char b[PACKET_MAX];
            while (k.link->Recv(b, sizeof(b)) == 5) ++got;
            usleep(16000);
        }
        heard = got > 100;
        delete k.link;
    };
    std::thread a(side, &da, std::ref(h), true, std::ref(ho), std::ref(talk[0]));
    std::thread b([&] { usleep((unsigned)c.waitMs * 1000); side(&db, g, false, go, talk[1]); });
    a.join(), b.join();
    c.got = ho && go && talk[0] && talk[1];
    if (getenv("NAT_VERBOSE"))
        fprintf(stderr, "%s: host %d %d (%s), guest %d %d (%s)\n", c.name.c_str(), ho, talk[0], h.status, go, talk[1], g.status);
}

int main()
{
    signal(13, SIG_IGN);
    const int fd = Listen(&brokerPort);
    std::thread(Broker, fd).detach();
    std::vector<Case> all;
    for (int a = 0; a < KINDS; ++a)
        for (int b = 0; b < KINDS; ++b) {
            Case c;
            c.a = (Kind)a, c.b = (Kind)b;
            c.name   = std::string(kKind[a]) + " / " + kKind[b];
            // What cannot be counted on without help: two strict routers
            c.expect = a < STRICT_ORDER || b < STRICT_ORDER;
            all.push_back(c);
            if (!c.expect) {
                Case r = c;
                r.relay = true, r.expect = 1, r.name += ", with a relay";
                all.push_back(r);
                static const char *const who[] = { "", ", the first has TURN", ", the second has TURN", ", both have TURN" };
                for (int t = 1; t < 4; ++t) {
                    r      = c;
                    r.turn = t, r.expect = 1, r.name += who[t];
                    all.push_back(r);
                }
                if (a == STRICT_RANDOM) {
                    r = c;
                    r.port = 2, r.expect = 1, r.name += ", the second opens a port";
                    all.push_back(r);
                }
            }
        }
    for (int i = 0; i < 40; ++i) { // the way through one strict router is a matter of luck: how much of it
        Case l;
        l.a = i % 2 ? PORT : STRICT_RANDOM, l.b = i % 2 ? STRICT_RANDOM : PORT, l.name = "luck, strict random against port filter", l.luck = true;
        all.push_back(l);
    }
    Case c;
    c.a = c.b = PORT, c.sameHome = true, c.name = "both in one home";
    all.push_back(c);
    c.sameHome = false, c.noStun = true, c.port = 0, c.expect = 0, c.name = "no STUN server answers";
    all.push_back(c);
    c.noStun = false, c.expect = 1, c.port = 4, c.a = PORT, c.b = STRICT_RANDOM, c.name = "port filter with UPnP / strict, random ports";
    all.push_back(c);
    c = Case();
    c.server = true, c.a = c.b = STRICT_RANDOM, c.name = "dedicated server, both routers strict";
    all.push_back(c);
    c.a = c.b = PORT, c.sameHome = true, c.noStun = true, c.name = "dedicated server, both in one home";
    all.push_back(c);
    c.sameHome = false, c.noStun = false, c.expect = 1, c.down = true, c.name = "dedicated server that is down: peer to peer";
    all.push_back(c);
    if (const char *only = getenv("NAT_ONLY")) // one of them, by its number
        all = { all[(size_t)atoi(only) % all.size()] };
    for (int strict = 0; strict < 2; ++strict) // the first report from two networks: it only worked with the strict side hosting
        for (int change = 0; change < 2; ++change)
            for (int i = 0; i < 3; ++i) {
                c = Case();
                c.a = strict ? STRICT_RANDOM : PORT, c.b = strict ? PORT : STRICT_RANDOM, c.waitMs = 25000, c.change = change;
                c.name = std::string(strict ? "strict" : "normal") + " host waits 25 s for a " + (strict ? "normal" : "strict") + " guest" + (change ? ", new ports meanwhile" : "");
                all.push_back(c);
            }
    std::vector<std::thread> t;
    for (Case &k : all) t.emplace_back(Run, std::ref(k));
    for (auto &x : t) x.join();
    int bad = 0, lucky = 0, tried = 0;
    double longest = 0;
    for (const Case &k : all) {
        if (k.luck) {
            ++tried, lucky += k.got;
            longest = std::max(longest, k.ms);
            continue;
        }
        const bool strict = k.a >= STRICT_ORDER && k.b >= STRICT_ORDER; // (luck may still link them)
        const bool fine   = k.got == (k.expect != 0) || (k.got && strict);
        bad += !fine;
        printf("%-72s %-10s %5.1f s  %s%s\n", k.name.c_str(), k.got ? "linked" : "no", k.ms / 1000, k.how.c_str(), fine ? "" : "   <-- UNEXPECTED");
    }
    printf("one strict router: %d of %d linked, %.0f s at the longest\n", lucky, tried, longest / 1000);
    bad += lucky < tried * 85 / 100;
    printf("%zu pairs of routers: %d UNEXPECTED\n", all.size(), bad);
    fflush(stdout);
    _exit(bad != 0);
}
