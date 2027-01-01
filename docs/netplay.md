# Netplay: two consoles, one game

The ONLINE tab (the 3DS's bottom screen, the PS Vita's SELECT menu) links two consoles and runs a match on both:

- **VERSUS**: the game's Competition, player 1 against player 2 to the signpost. Each console shows its own player's
  screen, whole (the 3DS port could not show a split screen before: `screenCount` 2 to 4 drew nothing).
- **CO-OP**: Mania Mode with no save, the guest playing the sidekick. The camera follows the host, as on one console.

| Way | Link | Finding each other |
|---|---|---|
| LOCAL WIRELESS | nwm::UDS (`Dev/CTR/NetUds.cpp`) | the beacons of the network the host makes |
| SAME WI-FI | UDP, ports 35016 (host) and 35017 (guest) (`Net/NetUdp.cpp`) | both sides call out: broadcast, their /24, then the usual home networks (an emulator may not know its own) |
| INTERNET | UDP, straight from console to console | an 8-letter room code (below) |

**State (2026-12-28):** played between a New 3DS, an Old 2DS and a PS Vita on one home network: versus over Wi-Fi in the 12 zones, co-op,
short matches by room code, and a minute over LOCAL WIRELESS between the two 3DS consoles, with no resyncs. Between two networks (a 5G
phone line and a home router): a New 3DS with an emulator on a PC and, on 2026-12-31, a PS Vita on the phone's hotspot with an Old 2DS at
home (v0.5.20): linked straight by room code every time (5 tries), a versus match and three minutes of co-op in Studiopolis 2 with no resyncs, ping
70-150 ms, a delay of 7-11 passes. Earlier that day the phone's data line went silent for up to 35 s at a time (the PC saw it too, with no
match on) and the link was lost after 30 s without a packet (`LOST_MS`). Studiopolis 2 was played online up to its boss (one home network). **Not tried:** the other bosses,
closing the lid in a match, a long LOCAL WIRELESS match. TURN has only run on a PC.

## How it works

Lockstep: both consoles run the same logic from the same start and exchange only the keys (`Net/NetLink.cpp`). Pass T runs
once both players' keys for T are in; a console sends its keys `delay` passes ahead (see below). Packets carry every key the other side has not confirmed, so a lost one costs nothing. The console
that runs ahead is held back half a pass now and then (`ShouldYield`). The slower console sets the speed for both.

`Net/NetPlay.cpp` ties it to the engine. The main loop asks `Gate` before `ProcessEngine`; `AfterPass` hashes the objects'
places and speeds and the random seed every 60 passes. When the hashes differ, both consoles start the act again from the
host's (at most 4 times a match), with `OUT OF STEP at pass N` in the log.

**The delay** is what a player feels. The ping only gives the first guess (2 to 8 passes); then each side tells the other, every
60 passes, how many passes of its keys it had in hand at the worst moment, and the sender goes down while there are two or more,
up when both sides keep waiting (`TuneDelay`, 1 to 14). A console that stutters (an emulator does) freezes the other player's
picture; told so, it sends its keys a little further ahead (up to 4 passes): half the freezes for some 20 ms, and nothing
changes between two consoles that run evenly. The first version took it from an average ping that the stage loads had
spoilt (a loading console answers late) and never lowered it: 14 passes, 234 ms, for whole matches. Pings are now the middle of
the last nine, none of them timed during a load. `debug/log.txt` (dev builds) has a line on the link every 600 passes.

**Everything the logic reads must be the same on both.** What was not, and where it is settled:

| Differs between consoles | Settled by |
|---|---|
| The game's variables (saves, options, progress) | A match starts from those of the boot (`PortGame_NetBoot`) plus `MatchConfig`; the console's own are kept and put back (`PortGame_NetBackup/Restore`) |
| Saves | `noSaveActive` during the match; a start waits for a save still being written (`StorageBusy`) |
| Objects' statics, the engine's leftovers | `ForceHardReset`, and `BeginMatch` resets the slots, screens and seed |
| `time()` as a random seed (Zone, Blue Spheres, Puyo) | `Net/GameTime.h`, included before every game file: the match's own clock |
| Skipped pictures: `Draw` functions change objects, and drawing sets `onScreen` | The draw lists always run in a match, `GpuFrame::muted` when nothing is to be shown (also for the other player's screen) |
| `onScreen` from the GPU recorder, the CPU fallback or nothing | `GpuFrame::onScreen`: one rule (the sprite's box in the clip) whatever draws |
| EXTRAS (SPECIAL SPEED too), CAMERA, TOP HUD, STAGES | Off during a match (`Port::ApplyExtras`, `HideHud`, `LoadScene`; `CameraAhead`) |
| Sonic Mania Plus | On when both consoles have it on |
| The music's position (`GetChannelPos`) | Only moves the music's own objects, left out of the hash |

A new option that touches the game, or a new use of the clock, of the sound or of the console's model in the logic needs a
line here. `Identity` refuses other versions (development builds: another code) and other game data.

A match ends when the game goes to a "Presentation" scene other than Continue (menu, title, credits).

## Internet

`Internet` in `Net/NetUdp.cpp`; `debug/log.txt` (dev builds) says how far it got, line by line.

1. STUN (Google, Cloudflare, sipgate) tells each console its public address, through the socket the game will use. Servers that
   see different ports mean a **strict** router (symmetric NAT): another port for every destination.
2. `PortOpener` asks the router to let the port in from anyone, for two hours: NAT-PMP, then UPnP. One open side is enough for
   any other one, strict or not.
3. The addresses are swapped through public MQTT brokers (HiveMQ and EMQX at once; Mosquitto when neither answers), on a topic
   made from the room code and encrypted with it (SHA-256, 20000 rounds). Nothing is retained there.
4. Both consoles knock at every address the other may have: public, opened, local when behind one router, the next ports of a
   strict router (many hand them out in order), and wherever the other's knocks came from. The first answer is the link; the way
   round through the router waits 1.5 s for a nearer one.
5. **One strict router** against one that is not (`Doors`, `Tries`): the strict side opens up to 40 sockets that all send to the other
   console, each with a public port of its own; the other side tries ports of its address, some 300 a second, one in four near the port
   STUN saw. The birthday paradox does the rest: 40 of 40 in the simulation, 13 s at the longest. Two strict
   routers do it only by luck. A router is judged on the STUN answers of one round (`Stun::Again`): answers from before and after
   a change of ports made a waiting host's normal router look strict, and the crossing was not tried.
6. **TURN** (`Net/Turn.hpp`), when either side has an account (`netplay-turn.txt`, else the build's `NETPLAY_TURN`, empty): it gets a public
   address on the relay, tells it in its card, and lets the other console's address in, whatever its port. Used after 2.5 s without a
   direct link. That crosses every pair of routers. No account comes with the source: public lists of TURN passwords belong to other
   people's projects.
7. When a dedicated server is filled in but peer to peer is chosen, it is the way out after 6 s.

Without 6 or 7, two strict routers cannot be crossed; the tab says so. There is no public relay to lean on: those that ask for no
account are for tests only (HiveMQ's broker, iroh's relays) or somebody else's.

**Dedicated server** (`Server` in `Net/NetUdp.cpp`, `tools/server/server.py`): the consoles join a room, whose number is made from the
code, and the server hands their packets to each other. No STUN, broker or port opening then. The address and the choice are kept in
`netplay-server.txt` ("name[:port]", then `server` or `p2p`). There is no public server. When it is silent for 8 s, both
consoles go peer to peer (`InsteadOfServer`).

`tools/net-test/nat.cpp` runs the real code through every pair. Each player can learn the other's IP address.

## PS Vita

SAME WI-FI and INTERNET (no local wireless with a 3DS). A dedicated server has no page in its menu: `netplay-server.txt` is read all
the same. The same `Net/` code: `Net/VitaCompat.hpp` stands in for the few libctru calls it makes. A 3DS and a Vita can play each other when both run
the same version (`NetLink::SameGame`): between two development builds of different platforms the hash of the code says
nothing, so build both from the same source. In a match, on the Vita:

- The game's screen is the 3DS's 400x240, whatever OPTIONS > WIDE VIEW says (which objects are awake depends on it); SCALING
  still applies: the whole height of the display (906x544) with SHARP, SMOOTH and PIXEL, 400x240 or 800x480 in the middle with
  PIXEL PERFECT 1X and 2X. The player's own view is back with the title screen.
- EXTRAS (CHARACTER, IMMORTAL, AIR JUMP...), the tall backgrounds and ACCEPT BUTTON are off; circle accepts, as the 3DS's A.
- A late pass runs undrawn even with FRAME SKIP off, and SELECT opens the menu without stopping the game.
- The game's code is compiled as the 3DS's: -O2, no contracted floats, `GameTime.h`. The sine and arc tables (`Core/Math.cpp`)
  come out the same from both toolchains' maths libraries (compared 2026-12-28).

## What can go wrong between two matches

The two consoles do not start, end or leave at the same moment, and packets get lost around it. The rules that keep one from
waiting for the other for good (each comes from a deadlock the tests found):

- Keys for a match that does not run here, and is not the next one, are answered with "that match is over" (`SendGone`).
- So are keys from beyond this side's last pass: the consoles had drifted, and that match has no common end.
- A start in progress dies with its match (`CancelStart`), and with the connection; the next match, already agreed, does not.
- One start at a time, agreed ones included (`StartPending`): a second one started the host twice, alone.
- A START older than the last one is late, not new.

## Tools

- `tools/net-test/run.sh`: the protocol over a simulated network; how a match feels between two consoles or with an emulator
  (speed, how late keys act, freezes); **two whole consoles** (`netplay.cpp`: the real `NetPlay.cpp` around a pretend game)
  through hundreds of sessions of loads, losses, HOME menu, stutters, drifts and players who start and leave at the worst moment,
  every pass compared; the internet link through every pair of routers
  (`NAT_ONLY=n NAT_LOG=1` for one of them); the real sockets, with the
  real dedicated server and a TURN relay (`turn_server.py`, `internet` only) too. `SESSIONS=10000` for a long run, `internet` for the room code. Run it after any
  change under `Net/`. It knows nothing of the game's own logic: a drift there only shows on consoles (`OUT OF STEP`).
- `tools/site.sh NET`: phase, peer, ping, delay, passes, waits. `tools/site.sh "TOUCH x y"` drives the tab.
- `SITE NETTEST host|join way mode zone matches seconds [act lives still]` (3DS dev builds): matches that play themselves. `still` 1: the
  player waits for `SITE INPUT`. `SITE NETTEST finish here` in a versus moves the players to the places in `debug/net-at.txt`
  (`x y x y`, 0 0 to leave one where it is; the same file on both consoles).
- Two emulators on one PC: `debug/ftp-port.txt` gives one of them another port for its FTP server.

## Versus in the acts the game leaves out

The game's Competition has 12 acts: Green Hill, Chemical Plant, Studiopolis and Stardust Speedway 1 and 2, Flying Battery 1, Press
Garden 2, Hydrocity 2, Mirage Saloon 2. The others have no signpost for two players, and some of their objects only know player 1.
`NetPlay::VersusAct` has the acts the lobby offers; `VersusActs` in `Dev/CTR/GameInfo.c` adapts, in every match:

| Act | What it needed |
| --- | --- |
| all | a goal, where Time Attack's finish gate stands (but in Mirage Saloon 1) |
| Hydrocity 1 | its boss taken away (it holds player 1's camera) |
| Lava Reef 1 | the background's height per screen (#59); a drill that held player 1's camera |
| Lava Reef 2 | two goals, one per way out, that count as one |
| Metallic Madness 1 | the background the see-saws throw a player into: which part is in sight, where it goes and who is in it, per screen; objects moving round player 2; the bottom limit of whoever goes; coming back out by dying or by the swap monitor |
| Metallic Madness 2 | turning poles that only let player 1 go, the falling spikes' marks per screen, the size a player comes back with |
| Oil Ocean 1 | nothing else |
| Mirage Saloon 1 | Knuckles' way in, whoever plays (the other one is a ride on the Tornado for one); the goal in the sand valley at the bottom right, since the way on to the gate has to be climbed or glided; two springs of ours in the middle of the act for the same reason; dusk or day per screen |
| Flying Battery 2 | doors that put the limits of the place they lead to on player 1, whoever went through |
| Press Garden 1 | the level goes round (2560 px): each player on their own, objects to the end somebody is at, the background per screen |
| Oil Ocean 2 | a submarine for each player (going in is a short fade, not the dive), the smoke only on who is outside |
| Titanic Monarch 1 | city or sky behind each screen by its own height (no fade between them); crash test cars and metal arms start with either player |
| Titanic Monarch 2 | the doors, as above; the four wings towards the last portal are shared: what one player clears is cleared for both |

LIVES in the lobby: 1 (the game's own), 3 or endless (`MatchConfig::lives` 0). Who loses one goes on from the last star post (#60).
