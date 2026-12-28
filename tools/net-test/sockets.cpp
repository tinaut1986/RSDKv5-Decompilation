// The connections over real sockets: two players in two threads of this process.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>
#include <unistd.h>

#include "../../RSDKv5/RSDK/Net/NetUdp.cpp" // (its parts are tested too)
#include "../../RSDKv5/RSDK/Net/Sha256.hpp"

using namespace NetLink;

static uint32_t Ms()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
#define CHECK(c) do { if (!(c)) { printf("FAILED line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

static uint32_t Play(Connector &c, bool host)
{
    Session s;
    Identity me{};
    strcpy(me.name, host ? "HOST" : "GUEST");
    strcpy(me.version, "1");
    s.Open(c.link, host, c.sid, me, Ms());
    uint32_t state = 1;
    bool playing = false, done = false, fed = false;
    for (const uint32_t t0 = Ms(); Ms() - t0 < 20000;) {
        s.Poll(Ms());
        if (host && s.GetState() == LOBBY && !playing && !done && !s.StartPending())
            s.RequestStart(MatchConfig{}, Ms());
        MatchConfig m;
        if (s.TakeStart(&m))
            s.BeginMatch(Ms()), playing = true;
        if (playing) {
            if (!fed) s.Feed((uint16_t)rand() & 0xFFF, Ms());
            fed = true;
            if (s.Ready()) {
                uint16_t k[2];
                s.Take(k);
                fed = false;
                state = (state ^ (k[0] | (uint32_t)k[1] << 16)) * 16777619u;
                if (s.Tick() == 300)
                    s.EndMatch(false), playing = false, done = true;
                usleep(4000);
            }
        }
        else if (done && Ms() - t0 > 6000)
            break;
        usleep(500);
    }
    CHECK(done);
    printf("  %s: 300 passes, state %08x, ping %d ms, delay %d\n", host ? "host " : "guest", state, s.RttMs(), s.Delay());
    s.Close();
    delete c.link;
    return state;
}

int main(int argc, char **argv)
{
    uint8_t d[32];
    Sha256().Add("abc", 3).End(d);
    CHECK(d[0] == 0xba && d[1] == 0x78 && d[2] == 0x16 && d[31] == 0xad);

    const bool server   = argc > 2 && !strcmp(argv[1], "server"); // and its address
    const bool turn     = argc > 3 && !strcmp(argv[1], "turn"); // the host's account, the guest's ("" none)
    const bool internet = server || turn || (argc > 1 && !strcmp(argv[1], "internet"));
    CHECK(Digest::Md5("abc").substr(0, 4) == "\x90\x01\x50\x98" && Digest::Sha1("abc").substr(0, 4) == "\xa9\x99\x3e\x36");
    CHECK(Digest::HmacSha1("Jefe", "what do ya want for nothing?").substr(0, 4) == "\xef\xfc\xdf\x6a");
    Connector h{}, g{};
    h.chosen = g.chosen = -1;
    strcpy(h.name, "HOST");
    strcpy(g.name, "GUEST");
    uint32_t hs = 0, gs = 0;
    bool hok = false, gok = false;
    if (internet) {
        MakeCode(h.code);
        strcpy(g.code, h.code);
        if (turn)
            snprintf(h.turn, sizeof(h.turn), "%s", argv[2]), snprintf(g.turn, sizeof(g.turn), "%s", argv[3]), h.onlyTurn = g.onlyTurn = true;
        if (server)
            snprintf(h.relay, sizeof(h.relay), "%s", argv[2]), snprintf(g.relay, sizeof(g.relay), "%s", argv[2]);
        printf("%s, code %s\n", server ? "dedicated server" : "internet", h.code);
    }
    else
        puts("same Wi-Fi");
    const uint32_t t0 = Ms();
    std::thread a([&] {
        hok = server ? Server(h, true) : internet ? Internet(h, true) : HostLan(h);
        printf("  host : %s after %u ms (%s)\n", hok ? "linked" : "not linked", Ms() - t0, h.status);
        if (hok)
            hs = Play(h, true);
    });
    std::thread b([&] {
        if (!internet)
            std::thread([&] {
                while (!g.foundCount) usleep(1000);
                printf("  guest: found \"%s\"\n", g.found[0].name);
                g.chosen = 0;
            }).detach();
        gok = server ? Server(g, false) : internet ? Internet(g, false) : JoinLan(g);
        printf("  guest: %s after %u ms (%s)\n", gok ? "linked" : "not linked", Ms() - t0, g.status);
        if (gok)
            gs = Play(g, false);
    });
    a.join();
    b.join();
    CHECK(hok && gok && hs == gs);
    puts("PASSED");
}
