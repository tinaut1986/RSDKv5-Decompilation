// The link's socket calls on a thread of their own. Each is a request to another process, and on an Old 3DS the few of a
// pass took 4.6 ms of the main thread (0.9 on a New 3DS): the pass got no time to spare, and one picture in five was shown twice.
#include "RSDK/Core/RetroEngine.hpp"

#if RETRO_PLATFORM == RETRO_3DS

#include <3ds.h>
#include <string.h>

#include "RSDK/Net/NetConnect.hpp"

using namespace NetLink;

namespace
{

struct Queue {
    enum { COUNT = 64 }; // a full one loses packets, as the air does: the protocol sends them again
    struct Packet {
        u16 size;
        u8 data[PACKET_MAX];
    } packets[COUNT];
    unsigned first = 0, count = 0;
    LightLock lock;

    Queue() { LightLock_Init(&lock); }
    void Put(const void *data, int size)
    {
        if (size <= 0 || size > PACKET_MAX)
            return;
        LightLock_Lock(&lock);
        if (count < COUNT) {
            Packet &p = packets[(first + count++) % COUNT];
            p.size    = (u16)size;
            memcpy(p.data, data, (size_t)size);
        }
        LightLock_Unlock(&lock);
    }
    int Get(void *data, int cap)
    {
        int n = 0;
        LightLock_Lock(&lock);
        while (count && !n) {
            const Packet &p = packets[first];
            if (p.size <= cap)
                memcpy(data, p.data, n = p.size);
            first = (first + 1) % COUNT;
            --count;
        }
        LightLock_Unlock(&lock);
        return n;
    }
};

struct Pump : Transport {
    enum { EVERY_NS = 2000000 };
    Transport *link;
    Thread thread = NULL;
    LightEvent wake;
    Queue in, out;
    volatile bool stop = false, closed = false;

    explicit Pump(Transport *l) : link(l) { LightEvent_Init(&wake, RESET_ONESHOT); }
    ~Pump() override
    {
        if (thread) {
            stop = true;
            LightEvent_Signal(&wake);
            threadJoin(thread, U64_MAX); // what was sent last (the goodbye) goes out first
            threadFree(thread);
        }
        delete link;
    }
    static void Main(void *arg) { ((Pump *)arg)->Run(); }
    void Run()
    {
        u8 data[PACKET_MAX];
        for (;;) {
            const bool last = stop;
            int n;
            while ((n = out.Get(data, sizeof(data))) > 0) link->Send(data, n);
            if (last)
                return;
            for (int i = 0; i < 32 && !closed; ++i) {
                n = link->Recv(data, sizeof(data));
                if (n < 0)
                    closed = true;
                if (n <= 0)
                    break;
                in.Put(data, n);
            }
            LightEvent_WaitTimeout(&wake, EVERY_NS);
        }
    }
    void Send(const void *data, int size) override
    {
        out.Put(data, size);
        LightEvent_Signal(&wake);
    }
    int Recv(void *data, int cap) override
    {
        const int n = in.Get(data, cap);
        return n ? n : closed ? -1 : 0;
    }
};

} // namespace

Transport *NetLink::Pumped(Transport *link)
{
    Pump *p  = new Pump(link);
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    p->thread = threadCreate(Pump::Main, p, 16 * 1024, prio - 1, 0, false); // before the game: it only ever waits
    if (p->thread)
        return p;
    p->link = NULL; // no memory for it: the calls stay on the main thread
    delete p;
    return link;
}

#endif
