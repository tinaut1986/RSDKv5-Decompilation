#ifndef NET_GAME_TIME_H
#define NET_GAME_TIME_H

// Put before every file of the game (makefiles/3DS.cfg): its calls to time(), all of them seeds for random numbers, go to
// Port_GameTime (Dev/CTR/GameInfo.c), which gives both consoles of a netplay match the same time.
#include <time.h>
time_t Port_GameTime(time_t *out);
#define time(x) Port_GameTime(x)

#endif
