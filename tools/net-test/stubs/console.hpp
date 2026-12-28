#pragma once
#include <3ds.h>
namespace NetLink { struct Transport; }
enum { A_START, A_LEAVE_MATCH, A_LEAVE, A_PICK, A_CHAR, A_SAVE, A_VIDEO, A_DRIFT, A_DRIFT_END };
struct ConsoleHooks {
    virtual NetLink::Transport *Link() = 0;
    virtual uint32_t Sid() = 0; // a new one every session, as the real links'
    virtual void Check(bool ok, const char *what) = 0;
    virtual void Pass(uint32_t match, uint32_t tick, uint32_t hash) = 0;
};
struct ConsoleApi {
    virtual void Start(World *, ConsoleHooks *) = 0;
    virtual void Connect(bool host) = 0;
    virtual void Act(int) = 0;
    virtual void Loop(double loadMs) = 0;
    virtual void Quit() = 0;
    virtual int Phase() = 0;
    virtual unsigned Waiting() = 0;
    virtual int Delay() = 0;
    virtual int Resyncs() = 0;
    virtual const char *Status() = 0;
    virtual int NetUsers() = 0;
    virtual uint64_t Held() = 0;
    virtual void Describe(char *, unsigned) = 0;
    virtual int Result() = 0; // -1: none or left, else the winner's bits
};
