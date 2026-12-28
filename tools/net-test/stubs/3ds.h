// Just enough of libctru and the engine to run Net/NetPlay.cpp on a PC, two of them in one process (netplay.cpp).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
typedef int64_t s64;
typedef int32_t Result;
#define R_SUCCEEDED(r) ((r) >= 0)
#define SYSCLOCK_ARM11 268111856ULL
#define U64_MAX UINT64_MAX
#define CUR_THREAD_HANDLE 0
struct MemInfo { uintptr_t base_addr; u32 size; };
struct PageInfo { u32 flags; };
typedef void *Thread;
enum { KEY_A = 1, KEY_B = 2, KEY_SELECT = 4, KEY_START = 8, KEY_RIGHT = 16, KEY_LEFT = 32, KEY_UP = 64, KEY_DOWN = 128, KEY_X = 1024, KEY_Y = 2048 };

// The world around one console: the harness's side
struct World {
    virtual u64 Tick() = 0;
    virtual void Sleep(s64 ns) = 0; // the other console runs meanwhile
    virtual u32 Keys() = 0;
};
extern World *world;
inline u64 svcGetSystemTick() { return world->Tick(); }
inline u64 osGetTime() { return world->Tick() / 268111; }
inline void svcSleepThread(s64 ns) { world->Sleep(ns); }
inline Result svcQueryMemory(MemInfo *, PageInfo *, uintptr_t) { return -1; }
inline Result svcGetThreadPriority(s32 *p, int) { return *p = 0x30, 0; }
inline Thread threadCreate(void (*f)(void *), void *arg, size_t, int, int, bool) { return f(arg), (Thread)1; }
inline Result threadJoin(Thread, u64) { return 0; }
inline void threadFree(Thread) {}
inline void aptSetSleepAllowed(bool) {}
inline void hidScanInput() {}
inline u32 hidKeysHeld() { return world->Keys(); }
