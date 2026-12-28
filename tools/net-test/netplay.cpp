// Two whole consoles (the real Net/NetPlay.cpp and NetLink.cpp around a pretend game) in simulated time, through thousands of
// sessions where everything goes wrong: loads of all lengths, packets lost in bursts, a console in the HOME menu, an
// emulator that stutters, players who start, leave and change their minds at the worst moment, saves being written, drifts.
// After each, the noise stops, and both must come back to a match that runs, the lobby or an error that says why: never one
// waiting for the other for good, never a different pass, never the player's own save lost.
//   netplay LIBRARY_COPY_1 LIBRARY_COPY_2 [sessions] [first seed]
#include <cstdlib>
#include <dlfcn.h>
#include <map>
#include <random>
#include <string>
#include <ucontext.h>
#include <vector>

#include "../../RSDKv5/RSDK/Net/NetLink.hpp"
#include "stubs/console.hpp"

static std::mt19937 rng;
static double Rnd() { return (rng() % 1000000) / 1e6; }
static bool One(double chance) { return Rnd() < chance; }

struct Net { double loss, delay, jitter, burstEvery, burstLen; };
struct Packet { double at; std::string data; };
struct Side;
static double nowMs;
static ucontext_t scheduler;
static uint32_t seedNow;
static bool failed;

struct Match { std::map<uint32_t, uint32_t> passes; };

struct Side : World, ConsoleHooks {
    ConsoleApi *api;
    ucontext_t ctx;
    std::vector<char> stack = std::vector<char>(512 * 1024);
    double wake = 0;
    double clock = 1, clockOffset = 0;  // an emulator's seconds are not quite the wall's
    double passMs = 16.714, hitch = 0;  // chance of a stutter per pass
    double loadMs = 0;
    std::vector<Packet> in;
    Side *other;
    Net net;
    double burstUntil = 0;
    std::vector<int> todo;
    bool off = false, quit = false;
    uint32_t keys = 0;
    std::map<uint32_t, Match> matches;
    double next = 0;

    u64 Tick() override { return (u64)((nowMs * clock + clockOffset) * (SYSCLOCK_ARM11 / 1000)); }
    void Sleep(s64 ns) override
    {
        wake = nowMs + ns / 1e6 / clock;
        swapcontext(&ctx, &scheduler);
    }
    u32 Keys() override
    {
        if (One(0.15))
            keys = rng() & 0xCFF;
        return keys;
    }
    struct Wire : NetLink::Transport {
        Side *me;
        void Send(const void *d, int n) override
        {
            Side &o = *me->other;
            if (me->off || o.off || One(me->net.loss) || nowMs < me->burstUntil)
                return;
            if (me->net.burstEvery > 0 && One(1 / (me->net.burstEvery * 0.09)))
                me->burstUntil = nowMs + me->net.burstLen * Rnd();
            for (int i = One(0.01) ? 2 : 1; i > 0; --i)
                o.in.push_back({ nowMs + me->net.delay + me->net.jitter * Rnd() * Rnd(), std::string((const char *)d, (size_t)n) });
        }
        int Recv(void *d, int cap) override
        {
            for (size_t i = 0; i < me->in.size(); ++i)
                if (me->in[i].at <= nowMs) {
                    const int n = (int)me->in[i].data.size() < cap ? (int)me->in[i].data.size() : cap;
                    memcpy(d, me->in[i].data.data(), (size_t)n);
                    me->in.erase(me->in.begin() + (long)i);
                    return n;
                }
            return 0;
        }
    };
    NetLink::Transport *Link() override
    {
        Wire *w = new Wire;
        w->me   = this;
        return w;
    }
    uint32_t Sid() override { return seedNow * 2654435761u; }
    void Check(bool ok, const char *what) override
    {
        if (!ok && !failed) {
            failed = true;
            printf("seed %u at %.0f ms: %s\n", seedNow, nowMs, what);
        }
    }
    void Pass(uint32_t m, uint32_t t, uint32_t h) override
    {
        matches[m].passes[t] = h;
    }
    void Main()
    {
        while (!quit) {
            for (int a : todo) api->Act(a);
            todo.clear();
            next += (double)api->Held() / (SYSCLOCK_ARM11 / 1000) / clock;
            if (nowMs > next + 4 * passMs)
                next = nowMs;
            if (nowMs < next)
                Sleep((s64)((next - nowMs) * 1e6 * clock));
            next += passMs;
            if (One(hitch))
                Sleep((s64)(1e6 * (20 + 100 * Rnd())));
            api->Loop(loadMs);
        }
        api->Quit();
        for (;;) Sleep(1000000000);
    }
};
static Side *starting;
static void Entry() { starting->Main(); }

static void Run(Side *s, double ms)
{
    for (const double end = nowMs + ms; nowMs < end; nowMs += 0.5)
        for (int i = 0; i < 2; ++i)
            if (nowMs >= s[i].wake) {
                starting = &s[i];
                swapcontext(&scheduler, &s[i].ctx);
            }
}

static ConsoleApi *Load(const char *path)
{
    void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        puts(dlerror());
        exit(1);
    }
    return ((ConsoleApi * (*)()) dlsym(lib, "MakeConsole"))();
}

enum { OFF, CONNECTING, LOBBY, PLAYING, FAILED };

int main(int argc, char **argv)
{
    const int sessions = argc > 3 ? atoi(argv[3]) : 300;
    const unsigned first = argc > 4 ? (unsigned)atoi(argv[4]) : 1;
    ConsoleApi *apis[2] = { Load(argv[1]), Load(argv[2]) };
    static Side s[2];
    for (int i = 0; i < 2; ++i) {
        s[i].api = apis[i], s[i].other = &s[1 - i];
        s[i].clockOffset = i ? 5000000 : 1000;
        apis[i]->Start(&s[i], &s[i]);
        getcontext(&s[i].ctx);
        s[i].ctx.uc_stack.ss_sp   = s[i].stack.data();
        s[i].ctx.uc_stack.ss_size = s[i].stack.size();
        s[i].ctx.uc_link          = NULL;
        makecontext(&s[i].ctx, Entry, 0);
    }
    int bad = 0, played = 0, resyncs = 0;
    unsigned long passes = 0, compared = 0;
    int ends = 0;
    for (int n = 0; n < sessions; ++n) {
        seedNow = first + (unsigned)n;
        rng.seed(seedNow);
        failed = false;
        const Net net = { One(0.3) ? Rnd() * 0.2 : 0.01, 1 + Rnd() * 60, Rnd() * 30, One(0.4) ? 2000 + Rnd() * 8000 : 0, 400 };
        for (int i = 0; i < 2; ++i) {
            Side &c = s[i];
            const bool emulator = One(0.5);
            c.net = net, c.in.clear(), c.off = false, c.matches.clear(), c.burstUntil = 0;
            c.clock  = emulator ? 0.8 + Rnd() * 0.3 : 1;
            c.clockOffset += 0; // time never goes back within a console
            c.passMs = emulator ? 16.7 + Rnd() * 4 : 16.714;
            c.hitch  = emulator ? Rnd() * 0.02 : 0;
            c.loadMs = 300 + Rnd() * Rnd() * 12000;
        }
        // clock changes above must not turn a console's time back
        static double lastTick[2];
        for (int i = 0; i < 2; ++i) {
            const double t = nowMs * s[i].clock + s[i].clockOffset;
            if (t < lastTick[i])
                s[i].clockOffset += lastTick[i] - t;
        }
        for (Side &c : s) c.todo.push_back(A_LEAVE);
        do Run(s, 1500);
        while (apis[0]->Phase() != OFF || apis[1]->Phase() != OFF);
        for (Side &c : s) c.in.clear();
        apis[0]->Connect(true);
        apis[1]->Connect(false);
        Run(s, 1500);
        s[0].todo.push_back(A_START);
        // One session in four is a calm one: a match, played to its end
        const bool calm = n % 4 == 3;
        bool drifted = false;
        for (int k = 0, acts = 5 + (int)(rng() % 25); !calm && k < acts; ++k) {
            Run(s, One(0.4) ? Rnd() * 60 : Rnd() * 4000);
            Side &c = s[rng() % 2];
            const double r = Rnd();
            if (r < 0.25) s[0].todo.push_back(A_START);
            else if (r < 0.40) c.todo.push_back(A_LEAVE_MATCH);
            else if (r < 0.50) c.todo.push_back(A_PICK), c.todo.push_back(A_CHAR);
            else if (r < 0.58) c.todo.push_back(A_SAVE);
            else if (r < 0.63) c.todo.push_back(A_VIDEO);
            else if (r < 0.70) c.todo.push_back(A_DRIFT), drifted = true;
            else if (r < 0.75) c.todo.push_back(A_DRIFT_END), drifted = true;
            else if (r < 0.80) c.wake = nowMs + Rnd() * 9000; // the HOME menu
            else if (r < 0.84) { c.off = true; Run(s, Rnd() * 5000); c.off = false; } // Wi-Fi gone for a moment
            else if (r < 0.88) for (Side &x : s) x.todo.push_back(A_LEAVE_MATCH); // both at once
            else if (r < 0.91) s[0].todo.push_back(A_START), c.todo.push_back(A_LEAVE_MATCH);
            else if (r < 0.92) c.todo.push_back(A_LEAVE);
        }
        // Quiet: a good network, short loads. Whatever is left must sort itself out.
        for (Side &c : s) c.net = { 0, 5, 3, 0, 0 }, c.hitch = 0, c.loadMs = 300;
        Run(s, 32000);
        if ((apis[0]->Phase() == PLAYING) != (apis[1]->Phase() == PLAYING)) // caught a few passes from the end
            Run(s, 1000);
        const int a = apis[0]->Phase(), b = apis[1]->Phase();
        const bool fine = (a == LOBBY && b == LOBBY) || (a == PLAYING && b == PLAYING && apis[0]->Waiting() < 500 && apis[1]->Waiting() < 500)
                          || (a != LOBBY && a != PLAYING && a != CONNECTING && b != LOBBY && b != PLAYING && b != CONNECTING);
        if (!fine && !failed) {
            failed = true;
            printf("seed %u: stuck, host phase %d (waits %u ms, \"%s\"), guest phase %d (waits %u ms, \"%s\")\n", seedNow, a, apis[0]->Waiting(), apis[0]->Status(), b,
                   apis[1]->Waiting(), apis[1]->Status());
            for (ConsoleApi *c : apis) {
                char line[256];
                c->Describe(line, sizeof(line));
                printf("    %s\n", line);
            }
        }
        if (calm && !failed) {
            Run(s, 60000);
            const int x = apis[0]->Result(), y = apis[1]->Result();
            if (x < 0 || x != y)
                failed = true, printf("seed %u: a calm match ends with %d and %d\n", seedNow, x, y);
            ends += x >= 0;
        }
        // The same game on both, pass by pass
        for (auto &m : s[0].matches)
            for (auto &q : m.second.passes) {
                auto &o  = s[1].matches[m.first].passes;
                auto at = o.find(q.first);
                if (!drifted && at != o.end() && at->second != q.second && !failed)
                    failed = true, printf("seed %u: pass %u differs\n", seedNow, q.first);
                compared += at != o.end();
            }
        // The two can still play
        if (!failed && apis[0]->Phase() == LOBBY) {
            s[0].todo.push_back(A_START);
            Run(s, 2500);
            if (apis[0]->Phase() != PLAYING || apis[1]->Phase() != PLAYING)
                failed = true, printf("seed %u: a new match does not start (%d, %d)\n", seedNow, apis[0]->Phase(), apis[1]->Phase());
        }
        for (auto &m : s[0].matches) {
            ++played;
            passes += m.second.passes.size();
        }
        resyncs += apis[0]->Resyncs();
        for (Side &c : s) c.todo.push_back(A_LEAVE);
        Run(s, 1500);
        for (int i = 0; i < 2; ++i)
            if (apis[i]->NetUsers() != 0 && !failed)
                failed = true, printf("seed %u: the network service is held %d times after leaving\n", seedNow, apis[i]->NetUsers());
        for (int i = 0; i < 2; ++i) lastTick[i] = nowMs * s[i].clock + s[i].clockOffset;
        bad += failed;
    }
    printf("%d sessions, %d matches, %lu passes (%lu compared), %d calm matches to the end, %d resyncs: %d FAILED\n", sessions, played, passes, compared, ends, resyncs, bad);
    return bad != 0;
}
