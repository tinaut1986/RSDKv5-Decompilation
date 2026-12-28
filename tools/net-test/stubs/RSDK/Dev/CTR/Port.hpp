#pragma once
namespace RSDK { namespace Port {
inline bool plus;
inline int tab, netUsers;
inline bool DataHasPlus() { return true; }
inline bool PlusApplied() { return true; }
inline bool NetAcquire() { ++netUsers; return true; }
inline void NetRelease() { --netUsers; }
inline bool WifiConnected() { return true; }
inline float Fps() { return 60; }
} }
