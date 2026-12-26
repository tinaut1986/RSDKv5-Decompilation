// The 3DS's local wireless (nwm::UDS) as a netplay link: two consoles side by side, without a router.
#include "RSDK/Core/RetroEngine.hpp"

#if RETRO_PLATFORM == RETRO_3DS

#include <3ds.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Net/NetConnect.hpp"

using namespace NetLink;

namespace
{

enum { COMM_ID = 0x05A23010, CHANNEL = 1, SHARED = 0x4000 };
const char kPass[] = "sonic mania 3ds netplay 1";

struct AppData {
    u32 magic, sid;
    char name[NAME_MAX + 4];
};
enum { APP_MAGIC = 0x334D5331 };

struct UdsLink : Transport {
    udsBindContext bind;
    bool host;
    u64 looked = 0;
    int gone   = 0;
    // The other console switched off, out of reach or back at its HOME menu's network: the system knows before our 30 s of
    // silence are over. Asked twice a second, believed the third time in a row.
    bool Gone()
    {
        const u64 now = svcGetSystemTick();
        if (now - looked < SYSCLOCK_ARM11 / 2)
            return gone >= 3;
        looked = now;
        udsConnectionStatus st;
        memset(&st, 0, sizeof(st));
        const bool alone = R_SUCCEEDED(udsGetConnectionStatus(&st)) && (host ? st.total_nodes < 2 : st.status == 3); // 3: not connected
        gone             = alone ? gone + 1 : 0;
        return gone >= 3;
    }
    ~UdsLink() override
    {
        svcSleepThread(50000000); // the goodbye goes out first
        if (host)
            udsDestroyNetwork();
        else
            udsDisconnectNetwork();
        udsUnbind(&bind);
        udsExit();
    }
    void Send(const void *data, int size) override
    {
        udsSendTo(UDS_BROADCAST_NETWORKNODEID, CHANNEL, UDS_SENDFLAG_Default, data, (size_t)size);
    }
    int Recv(void *data, int cap) override
    {
        static u32 packet[UDS_DATAFRAME_MAXSIZE / 4 + 1];
        size_t n = 0;
        u16 from = 0;
        if (R_FAILED(udsPullPacket(&bind, packet, sizeof(packet), &n, &from)) || !n || (int)n > cap)
            return Gone() ? -1 : 0;
        memcpy(data, packet, n);
        return (int)n;
    }
};

bool Start(Connector &c)
{
    const Result r = udsInit(SHARED, NULL);
    DEV_LOG("uds: init %08lx", (unsigned long)r);
    if (R_FAILED(r))
        c.status = "LOCAL WIRELESS IS NOT AVAILABLE";
    return R_SUCCEEDED(r);
}

bool Linked(Connector &c, const udsBindContext &bind, bool host, u32 sid)
{
    UdsLink *l = new UdsLink;
    l->bind    = bind;
    l->host    = host;
    c.link     = l;
    c.sid      = sid;
    return true;
}

} // namespace

namespace NetLink
{

bool HostUds(Connector &c)
{
    if (!Start(c))
        return false;
    udsNetworkStruct net;
    udsBindContext bind;
    udsGenerateDefaultNetworkStruct(&net, COMM_ID, 0, 2);
    Result r = udsCreateNetwork(&net, kPass, sizeof(kPass), &bind, CHANNEL, UDS_DEFAULT_RECVBUFSIZE);
    DEV_LOG("uds: network %08lx", (unsigned long)r);
    if (R_FAILED(r)) {
        c.status = "LOCAL WIRELESS IS NOT AVAILABLE";
        udsExit();
        return false;
    }
    AppData app;
    memset(&app, 0, sizeof(app));
    app.magic = APP_MAGIC;
    app.sid   = (u32)(svcGetSystemTick() * 2654435761u) ^ (u32)osGetTime();
    strcpy(app.name, c.name);
    udsSetApplicationData(&app, sizeof(app));
    c.status = "WAITING FOR THE OTHER PLAYER...";
    while (!c.cancel) {
        udsConnectionStatus st;
        if (R_SUCCEEDED(udsGetConnectionStatus(&st)) && st.total_nodes >= 2) {
            udsSetNewConnectionsBlocked(true, true, false);
            return Linked(c, bind, true, app.sid);
        }
        svcSleepThread(50000000);
    }
    udsDestroyNetwork();
    udsUnbind(&bind);
    udsExit();
    return false;
}

bool JoinUds(Connector &c)
{
    if (!Start(c))
        return false;
    const size_t size = 0x4000;
    void *scan        = malloc(size);
    udsNetworkStruct nets[FOUND_MAX];
    bool ok  = false;
    c.status = scan ? "LOOKING FOR GAMES..." : "NOT ENOUGH MEMORY";
    int fails = 0;
    while (scan && !c.cancel && !ok) {
        const int chosen = c.chosen;
        if (chosen >= 0) {
            udsBindContext bind;
            const Result r = udsConnectNetwork(&nets[chosen], kPass, sizeof(kPass), &bind, UDS_BROADCAST_NETWORKNODEID, UDSCONTYPE_Client, CHANNEL,
                                               UDS_DEFAULT_RECVBUFSIZE);
            DEV_LOG("uds: connect %08lx", (unsigned long)r);
            if (R_SUCCEEDED(r)) {
                ok = Linked(c, bind, false, c.found[chosen].sid);
                break;
            }
            if (++fails >= 10) {
                c.status = "THE CONSOLES CANNOT REACH EACH OTHER";
                break;
            }
            svcSleepThread(200000000);
            continue;
        }
        udsNetworkScanInfo *list = NULL;
        size_t total             = 0;
        memset(scan, 0, size);
        if (R_SUCCEEDED(udsScanBeacons(scan, size, &list, &total, COMM_ID, 0, NULL, false)))
            for (size_t i = 0; i < total; ++i) {
                AppData app;
                size_t got = 0;
                if (R_FAILED(udsGetNetworkStructApplicationData(&list[i].network, &app, sizeof(app), &got)) || got != sizeof(app) || app.magic != APP_MAGIC)
                    continue;
                const int count = c.foundCount;
                int at          = 0;
                while (at < count && c.found[at].sid != app.sid) ++at;
                if (at < count || count >= FOUND_MAX)
                    continue;
                app.name[NAME_MAX] = 0;
                strcpy(c.found[count].name, app.name);
                c.found[count].sid = app.sid;
                nets[count]        = list[i].network;
                __sync_synchronize();
                c.foundCount = count + 1;
            }
        free(list);
        svcSleepThread(100000000);
    }
    free(scan);
    if (!ok)
        udsExit();
    return ok;
}

} // namespace NetLink

#endif
