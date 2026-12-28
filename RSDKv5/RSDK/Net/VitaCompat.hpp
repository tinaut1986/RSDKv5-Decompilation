#ifndef NET_VITA_COMPAT_HPP
#define NET_VITA_COMPAT_HPP

// The few libctru calls Net/NetPlay.cpp and Net/NetUdp.cpp make, on the PS Vita (tools/net-test/stubs/3ds.h does the same
// for the host tests). A tick is a microsecond here.

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/power.h>
#include <psp2/rtc.h>
#include <stdint.h>
#include <stdlib.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;

#define SYSCLOCK_ARM11    1000000ULL
#define U64_MAX           UINT64_MAX
#define CUR_THREAD_HANDLE 0

inline u64 svcGetSystemTick() { return sceKernelGetProcessTimeWide(); }
inline void svcSleepThread(s64 ns) { sceKernelDelayThread((SceUInt)(ns / 1000)); }
inline u64 osGetTime()
{
    SceRtcTick t;
    return sceRtcGetCurrentTick(&t) >= 0 ? t.tick / 1000 : 0;
}

struct VitaThread {
    void (*run)(void *);
    void *arg;
    SceUID id;
};
typedef VitaThread *Thread;

inline int VitaThreadMain(SceSize, void *argp)
{
    VitaThread *t = *(VitaThread **)argp;
    t->run(t->arg);
    return 0;
}
inline s32 svcGetThreadPriority(s32 *, int) { return 0; }
// Behind the game's own thread, on the cores it does not run on. The priority and the core asked for are the 3DS's.
inline Thread threadCreate(void (*run)(void *), void *arg, size_t stack, int, int, bool)
{
    VitaThread *t = (VitaThread *)malloc(sizeof(VitaThread));
    if (!t)
        return NULL;
    t->run = run;
    t->arg = arg;
    t->id  = sceKernelCreateThread("mania_netplay", VitaThreadMain, 0x10000100 + 10, stack * 2, 0,
                                  SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (t->id < 0 || sceKernelStartThread(t->id, sizeof(t), &t) < 0) {
        if (t->id >= 0)
            sceKernelDeleteThread(t->id);
        free(t);
        return NULL;
    }
    return t;
}
inline s32 threadJoin(Thread t, u64 ns)
{
    SceUInt us = ns / 1000 > 0xFFFFFFFFu ? 0xFFFFFFFFu : (SceUInt)(ns / 1000);
    return sceKernelWaitThreadEnd(t->id, NULL, ns == U64_MAX ? NULL : &us);
}
inline void threadFree(Thread t)
{
    sceKernelDeleteThread(t->id);
    free(t);
}

// The console must not go to sleep (nor its Wi-Fi) while the other one counts on it: the timers are reset, once a frame is plenty
inline bool vitaStayAwake;
inline void aptSetSleepAllowed(bool on) { vitaStayAwake = !on; }
inline void VitaPowerTick()
{
    if (vitaStayAwake)
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
}

#endif
