// Host test of the netplay protocol (RSDK/Net/NetLink): two sessions over a simulated network that loses, delays,
// repeats and swaps packets. Checks that both sides see the very same keys on every pass, that a match ends on the same
// pass, that a state that differs is noticed and restarted, and the delay each network ends up with.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include "../../RSDKv5/RSDK/Net/NetLink.hpp"

using namespace NetLink;

static std::mt19937 rng(1);
static double Rnd() { return std::uniform_real_distribution<double>(0, 1)(rng); }

struct Net {
    double lossPct, delayMs, jitterMs, dupPct;
    double burstEveryMs = 0, burstMs = 0; // the 3DS's Wi-Fi, now and then: packets held back, then all at once
};
struct Packet {
    double at;
    std::vector<uint8_t> data;
};
struct Pipe {
    std::vector<Packet> q;
};
static double nowMs;

struct Sim : Transport {
    Pipe *out, *in;
    Net net;
    double heldUntil = 0, nextBurst = 0;
    void Send(const void *d, int n) override
    {
        for (int copy = 0; copy < (Rnd() * 100 < net.dupPct ? 2 : 1); ++copy) {
            if (Rnd() * 100 < net.lossPct)
                continue;
            if (net.burstEveryMs > 0 && nowMs >= nextBurst) {
                heldUntil = nowMs + net.burstMs * (0.3 + 0.7 * Rnd());
                nextBurst = heldUntil + net.burstEveryMs * (0.5 + Rnd());
            }
            out->q.push_back({ std::max(nowMs, heldUntil) + net.delayMs + Rnd() * net.jitterMs, std::vector<uint8_t>((const uint8_t *)d, (const uint8_t *)d + n) });
        }
    }
    int Recv(void *d, int cap) override
    {
        for (size_t i = 0; i < in->q.size(); ++i)
            if (in->q[i].at <= nowMs) {
                const int n = std::min<int>(cap, (int)in->q[i].data.size());
                if (n)
                    memcpy(d, in->q[i].data.data(), n);
                in->q.erase(in->q.begin() + i);
                return n;
            }
        return 0;
    }
};

struct Console {
    Session s;
    Sim link;
    double passMs = 16.714; // how long a pass takes this console
    double next   = 0;
    double wobbleMs = 0, hitch = 0;    // an emulator: passes that come unevenly, and stutters (chance per pass)
    double delaySum = 0;
    int freezes = 0;                   // pictures held longer than two, as seen
    double waitedSince = -1;
    uint32_t state = 0;     // the "game": a hash of everything it was fed
    std::vector<uint32_t> log;
    int matches = 0;
    bool fed = false;
    bool playing = false;
    uint32_t endAt = 0, flipAt = 0;
    double stalledMs = 0;
    MatchConfig cfg{};
    double loadMs = 0, loadEnd = 0, nextLook = 0; // a stage load: the link is only looked after now and then

    void Step(uint16_t keys)
    {
        const uint32_t now = (uint32_t)nowMs;
        if (nowMs < loadEnd) {
            if (nowMs >= nextLook) {
                s.Poll(now);
                nextLook = nowMs + 50 + Rnd() * 1500;
            }
            return;
        }
        s.Poll(now);
        MatchConfig c;
        if (s.TakeStart(&c)) {
            cfg = c;
            s.BeginMatch(now);
            state = c.seed;
            log.clear();
            playing = true;
            fed = false;
            loadEnd = nowMs + loadMs;
            ++matches;
            if (c.resync)
                flipAt = 0;
        }
        if (!playing || nowMs < next)
            return;
        if (!fed)
            s.Feed(keys, now);
        fed = true;
        if (!s.Ready()) {
            if (waitedSince < 0)
                waitedSince = nowMs;
            if (nowMs - waitedSince > 4)
                s.NoteWait((uint32_t)(nowMs - waitedSince));
            return;
        }
        if (waitedSince >= 0) {
            stalledMs += nowMs - waitedSince;
            freezes += nowMs - waitedSince > 33;
        }
        waitedSince = -1;
        fed = false;
        uint16_t k[2];
        s.Take(k);
        state = (state ^ (k[0] | (uint32_t)k[1] << 16)) * 16777619u + 1;
        if (flipAt && s.Tick() == flipAt)
            ++state; // a console that drifts
        log.push_back(state);
        if (s.Tick() % Session::CHECK_EVERY == 0)
            s.SetCheck(s.Tick(), state);
        next = std::max(next + passMs, nowMs - passMs) + (Rnd() - 0.5) * wobbleMs + (Rnd() < hitch ? 20 + Rnd() * 60 : 0);
        delaySum += s.Delay();
        if (s.ShouldYield())
            next += 8;
        if (endAt && s.Tick() == endAt) {
            s.EndMatch(false);
            playing = false;
        }
    }
};

static Identity Id(const char *name, const char *version = "1", uint32_t hash = 7)
{
    Identity i{};
    strcpy(i.name, name);
    strcpy(i.version, version);
    i.dataHash = hash;
    return i;
}

struct Pair {
    Pipe a, b;
    Console h, g;
    Pair(Net n, const Identity &hi = Id("HOST"), const Identity &gi = Id("GUEST"))
    {
        nowMs      = 1000;
        h.link.out = &a, h.link.in = &b, h.link.net = n;
        g.link.out = &b, g.link.in = &a, g.link.net = n;
        h.s.Open(&h.link, true, 42, hi, 1000);
        g.s.Open(&g.link, false, 42, gi, 1000);
    }
    void Run(double ms)
    {
        for (double end = nowMs + ms; nowMs < end; nowMs += 1) {
            h.Step((uint16_t)(rng() & 0xFFF));
            g.Step((uint16_t)(rng() & 0xFFF));
        }
    }
};

#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            printf("FAILED line %d: %s\n", __LINE__, #c);                                                              \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

static void Match(const char *name, Net n, double guestPass = 16.714)
{
    Pair p(n);
    p.g.passMs = guestPass;
    p.Run(3000);
    CHECK(p.h.s.GetState() == LOBBY && p.g.s.GetState() == LOBBY);
    CHECK(!strcmp(p.h.s.Peer().name, "GUEST") && !strcmp(p.g.s.Peer().name, "HOST"));
    for (int round = 0; round < 2; ++round) {
        p.h.endAt = p.g.endAt = 3600; // a minute
        MatchConfig c{};
        c.seed = 99 + round;
        p.h.stalledMs = p.g.stalledMs = 0;
        p.h.s.RequestStart(c, (uint32_t)nowMs);
        const double from = nowMs;
        while ((p.h.matches <= round || p.g.matches <= round || p.h.playing || p.g.playing) && nowMs - from < 400000) p.Run(10);
        CHECK(p.h.matches == round + 1 && p.g.matches == round + 1);
        CHECK(!p.h.playing && !p.g.playing);
        CHECK(p.h.log.size() == 3600 && p.h.log == p.g.log);
        CHECK(!p.h.s.Desynced() && !p.g.s.Desynced());
        CHECK(p.h.s.GetState() == LOBBY && p.g.s.GetState() == LOBBY);
        printf("%-34s round %d: %5.1f passes/s, delay %2d/%2d, stalled %4.1f%% / %4.1f%%\n", name, round + 1, 3600 / ((nowMs - from) / 1000), p.h.s.Delay(),
               p.g.s.Delay(), p.h.stalledMs * 100 / (nowMs - from), p.g.stalledMs * 100 / (nowMs - from));
        p.Run(500);
    }
}

static void Quality(const char *name, Net n, bool emuHost, bool emuGuest, double maxDelayMs, double minSpeed)
{
    Pair p(n);
    for (int i = 0; i < 2; ++i)
        if (i ? emuGuest : emuHost) {
            Console &c = i ? p.g : p.h;
            c.wobbleMs = 8, c.hitch = 0.004;
        }
    p.Run(2500);
    p.h.s.RequestStart(MatchConfig{}, (uint32_t)nowMs);
    p.Run(8000);
    p.h.freezes = p.g.freezes = 0, p.h.delaySum = p.g.delaySum = 0;
    const uint32_t from = p.h.s.Tick();
    p.Run(180000);
    const double passes = p.h.s.Tick() - from, dh = p.h.delaySum / passes * 16.7, dg = p.g.delaySum / passes * 16.7;
    printf("%-44s %5.1f passes/s, keys %3.0f / %3.0f ms late, freezes a minute %4.1f / %4.1f\n", name, passes / 180, dh, dg, p.h.freezes / 3.0, p.g.freezes / 3.0);
    CHECK(passes / 180 > minSpeed && dh < maxDelayMs && dg < maxDelayMs);
}

int main()
{
    const Net wifi = { 1, 3, 6, 0, 4000, 60 }, radio = { 1, 1, 3, 0, 9000, 30 }, web = { 1, 20, 10, 0, 4000, 60 };
    Quality("two consoles, local wireless", radio, false, false, 60, 58);
    Quality("two consoles, same Wi-Fi", wifi, false, false, 60, 58);
    Quality("two consoles, internet (40 ms)", web, false, false, 90, 58);
    Quality("console and emulator, same Wi-Fi", wifi, false, true, 85, 57);
    Quality("emulator hosts, same Wi-Fi", wifi, true, false, 85, 57);
    Quality("console and emulator, internet (40 ms)", web, false, true, 90, 57);
    Quality("two emulators, same PC", { 0, 0, 1, 0 }, true, true, 85, 56);
    Match("local wireless", { 1, 2, 4, 0 });
    Match("same Wi-Fi", { 2, 4, 10, 1 });
    Match("internet 40 ms ping", { 1, 20, 6, 1 });
    Match("internet 100 ms ping", { 2, 50, 15, 1 });
    Match("internet 180 ms ping", { 3, 90, 25, 2 });
    Match("terrible (30% lost, 300 ms)", { 30, 150, 60, 10 });
    Match("Old 3DS guest (22 ms a pass)", { 1, 5, 8, 0 }, 22);

    // The first report from two consoles (2026-12-25): pings of 1200 and 600-900 ms on one Wi-Fi, and keys felt late. The loads
    // had spoilt the ping, and the delay came from it and never went down again.
    for (int emulator = 0; emulator < 2; ++emulator) {
        Pair p({ 1, 8, 12, 0 });
        p.h.loadMs = 4000, p.g.loadMs = 9000;
        p.g.passMs = emulator ? 17.2 : 16.714; // an emulator a little slow
        p.Run(3000);
        for (int m = 0; m < 3; ++m) {
            p.h.endAt = p.g.endAt = m < 2 ? 200 : 1000000; // short ones, one after the other: load upon load
            p.h.s.RequestStart(MatchConfig{}, (uint32_t)nowMs);
            p.Run(16000);
        }
        CHECK(p.h.playing && p.g.playing);
        const uint32_t from = p.h.s.Tick();
        p.Run(10000);
        printf("after loads%s: ping %d / %d ms, delay %d / %d, %.1f passes/s\n", emulator ? ", slow guest" : "", p.h.s.RttMs(), p.g.s.RttMs(), p.h.s.Delay(),
               p.g.s.Delay(), (p.h.s.Tick() - from) / 10.0);
        CHECK(p.h.s.RttMs() < 60 && p.g.s.RttMs() < 60);
        CHECK(p.h.s.Delay() <= 4 && p.g.s.Delay() <= 4);
        CHECK(p.h.s.Tick() - from > (emulator ? 570 : 590));
    }

    { // a drifted console: noticed, restarted, and in step again
        Pair p({ 5, 20, 10, 0 });
        p.Run(2000);
        p.g.flipAt = 500;
        MatchConfig c{};
        c.seed = 5;
        p.h.s.RequestStart(c, (uint32_t)nowMs);
        for (int i = 0; i < 3000 && !p.h.s.Desynced(); ++i) p.Run(10);
        CHECK(p.h.s.Desynced());
        CHECK(p.h.s.DesyncTick() == 540);
        c.resync = 1;
        p.h.s.RequestStart(c, (uint32_t)nowMs);
        p.Run(500);
        CHECK(p.h.matches == 2 && p.g.matches == 2);
        p.Run(10000);
        const size_t n = std::min(p.h.log.size(), p.g.log.size());
        CHECK(n > 400 && std::equal(p.h.log.begin(), p.h.log.begin() + n, p.g.log.begin()));
        CHECK(!p.h.s.Desynced() && !p.g.s.Desynced());
        puts("a drift: noticed, resynced");
    }
    { // one player leaves the match, then the session
        Pair p({ 20, 20, 10, 0 });
        p.Run(3000);
        p.h.s.RequestStart(MatchConfig{}, (uint32_t)nowMs);
        p.Run(3000);
        CHECK(p.h.playing && p.g.playing);
        p.g.s.EndMatch(true);
        p.g.playing = false;
        p.Run(1000);
        CHECK(p.h.s.PeerAborted());
        p.h.s.EndMatch(true);
        p.h.playing = false;
        p.Run(1000);
        CHECK(p.h.s.GetState() == LOBBY && p.g.s.GetState() == LOBBY);
        p.g.s.Close();
        p.Run(500);
        CHECK(p.h.s.GetState() == CLOSED && p.h.s.GetError() == ERR_LEFT);
        puts("leaving a match, then the session");
    }
    { // other builds, other data
        Pair p({ 10, 20, 0, 0 }, Id("A", "1"), Id("B", "2"));
        p.Run(3000);
        CHECK(p.h.s.GetError() == ERR_VERSION && p.g.s.GetError() == ERR_VERSION);
        Pair q({ 10, 20, 0, 0 }, Id("A", "1", 1), Id("B", "1", 2));
        q.Run(3000);
        CHECK(q.h.s.GetError() == ERR_DATA && q.g.s.GetError() == ERR_DATA);
        // development builds: a 3DS and a Vita of one version play together, two different builds of one platform do not
        CHECK(SameGame("0.5.19-dev.7+abc c01234567", "0.5.19-dev.7+abc v89abcdef"));
        CHECK(!SameGame("0.5.19-dev.7+abc c01234567", "0.5.19-dev.8+abd v89abcdef"));
        CHECK(!SameGame("0.5.19-dev.7+abc c01234567", "0.5.19-dev.7+abc c89abcdef"));
        CHECK(!SameGame("0.5.19-dev.7+abc v01234567", "0.5.19-dev.7+abc v89abcdef"));
        CHECK(SameGame("0.5.18", "0.5.18") && !SameGame("0.5.18", "0.5.19") && !SameGame("0.5.18", "0.5.18 v89abcdef"));
        puts("other versions and other data refused on both sides");
    }
    { // the network goes away; a 20 s silence (a load) does not end it
        Pair p({ 0, 20, 0, 0 });
        p.Run(2000);
        p.h.link.net.lossPct = p.g.link.net.lossPct = 100;
        p.Run(20000);
        CHECK(p.h.s.GetState() == LOBBY);
        p.Run(12000);
        CHECK(p.h.s.GetError() == ERR_LOST && p.g.s.GetError() == ERR_LOST);
        puts("a lost connection ends after 30 s");
    }
    { // garbage does no harm
        Pair p({ 0, 5, 0, 0 });
        p.Run(1000);
        p.h.s.RequestStart(MatchConfig{}, (uint32_t)nowMs);
        for (int i = 0; i < 200000; ++i) {
            std::vector<uint8_t> d(rng() % 256);
            for (auto &x : d) x = (uint8_t)rng();
            if (d.size() >= 8 && i % 4) { // a right head
                const uint8_t h[8] = { 0x53, 0x4D, 1, (uint8_t)(rng() % 8), 42, 0, 0, 0 }; // no T_BYE (8)
                memcpy(d.data(), h, 8);
                if (h[3] == 1 || h[3] == 3)
                    continue; // an identity or a start would be believed: the session's number is the secret
            }
            p.a.q.push_back({ nowMs, d });
            if (i % 50 == 0)
                p.Run(1);
        }
        puts("200000 random packets");
    }
    puts("ALL PASSED");
}
