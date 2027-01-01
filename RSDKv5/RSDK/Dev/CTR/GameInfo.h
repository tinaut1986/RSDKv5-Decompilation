#ifndef GAME_INFO_CTR_H
#define GAME_INFO_CTR_H

// What the bottom screen's game tab shows about the run in progress, read from the game's own state by GameInfo.c,
// which is compiled with the game (its headers, its `globals`, its objects) and linked into the same binary.

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int playerValid;      // slot 0 holds a Player (not a menu, not the Special Stage's UFO_Player)
    int character;        // ID_SONIC 1, ID_TAILS 2, ID_KNUCKLES 4, ID_MIGHTY 8, ID_RAY 16 (0: unknown)
    int sidekick;         // the assist's ID (0: none)
    int rings, score, lives, shield, super;
    int gameMode;         // 0 Mania, 1 Encore, 2 Time Attack, 3 Competition (Plus numbering), -1 unknown
    int saveSlot;         // -1: no save
    int emeralds;         // bit mask of the save's chaos emeralds (-1: unknown)
    int invincible;       // frames of invincibility left (the item box's, not the hit's)
    int speedShoes;       // frames of speed shoes left
    int hyperRing;        // the hyper ring is on
    int superReady;       // the HUD's Super prompt (50 rings, seven emeralds): 1 its button dimmed, 2 lit (now, in the air)
    int teamCount;        // Encore: the characters the HUD shows, leader first (0 elsewhere)
    int team[5];          // their IDs (ID_SONIC 1 .. ID_RAY 16): the leader, the buddy, then the stock (up to three)
} PortGameInfo;

void PortGame_GetInfo(PortGameInfo *out);

// The DEBUG tab's IMMORTAL (dev builds): called every frame. On, player 1 keeps the item box's invincibility (its
// stars too, made again when the scene has none): enemies and spikes do not hurt, touching enemies breaks them. It also
// keeps the Special Stage's rings up, and there is no drowning or crushing. Pits and other deaths still kill. Off, the invincibility runs out at once.
void PortGame_Immortal(int on);

// The DEBUG tab's AIR JUMP (dev builds): called every frame. On, player 1 in the air rises while the 3DS Y button is held
// (jumping again and again, to reach high places quickly).
void PortGame_AirJump(int on);

// Whether a second controller can join (Port.cpp: never; VitaPort.cpp: a PS TV's).
int Port_HasSecondPad(void);

// EXTRAS > SPECIAL SPEED: the Special Stages' speed key (Sonic Mania Plus) works without the game's Debug Mode.
extern int PortGame_ssSpeed;

// EXTRAS > HIDDEN MONITORS: the item boxes the goal's signpost uncovers are drawn half transparent where they wait.
extern int PortGame_hiddenBoxes;

// EXTRAS > CHARACTER: called every frame with the character asked for (ID_SONIC 1 .. ID_RAY 16; 0: the game's own
// choice, nothing done). Mania Mode only (not Encore, Time Attack or Competition, which have their own rules about
// characters). Out of a stage it is written into globals->playerID, so the next stage starts with it; in a stage player
// 1 is changed on the spot with the game's own Player_ChangeCharacter (as Encore's swaps do) once he is in play (not
// in a cutscene, a transformation, a death). Back to 0, player 1 returns to the game's own choice (the save's, the
// menu's) the same way. The save keeps the character it was made with (SaveRAM.characterID).
void PortGame_Character(int id);

// SITE ENTS: the players' states, the ActClear entity and the cutscene sequences, as raw function pointers (resolve them
// with addr2line on the ELF), to find what a stuck cutscene waits for.
void PortGame_Describe(char *out, unsigned cap);

// Every frame, before the objects update, in every build: game logic quirks that cost the 3DS what a PC does not notice.
// The credits' text lines that fade out (UICreditsText_State_FadeOut) are never destroyed by the game: at alpha 0 they
// go back to SetupIdleDelay and straight to FadeOut again, for good, so the entities pile up as the credits go on and
// each is still updated and drawn (the credits ran slower and slower on the 2DS). They are destroyed here.
void PortGame_Tick(void);

// OPTIONS > CAMERA (Port::cameraAhead): 1 AHEAD, the view moves ahead of the player at speed (CameraAhead in
// GameInfo.c, run by PortGame_Tick); 0 CLASSIC, the game's own camera.
extern int PortGame_cameraAhead;

extern int PortGame_slowPaper; // debug: Press Garden's paper rollers drawn by the game's own code

// A scene picked from the STAGES list: the game mode follows its category ("Encore Mode" -> Encore, "Mania Mode" ->
// Mania), as the menus would have set it; the other categories leave it.
void PortGame_SceneMode(const char *category);

// An entity whose draw the port skipped (the HUD hidden while the GAME tab shows its numbers). HUD_Draw also counts the
// Encore character swap's cooldown down (HUD->swapCooldown, one step per drawn frame); with it skipped the cooldown
// stayed at 60 after the first swap and every further one failed. It is counted down here instead.
// With TOP HUD on AUTO (PortGame_hudPrompts) what the GAME tab does not show stays on the top screen: Time Attack's replay
// and thumbs up, Encore's arrow over the character just swapped in. The Super icon goes to the tab with the numbers.
void PortGame_HiddenDraw(unsigned short classID);
extern int PortGame_hudPrompts;

// Item boxes opened since the last call: their contents (the game's ITEMBOX_* numbering, which is also the frame of
// the contents icon in Global/ItemBox.bin animation 2), at most `max`; returns how many. `reset` after a scene load:
// the boxes already open in it (reloaded from a checkpoint) are taken as known, not as news.
int PortGame_PollItems(int *types, int max, int reset);

// Engine side (Scene/Object.cpp): a class's LateUpdate replaced by the port's (Dev/Vita/TallScreen.c), for good
// classID: the game's own (Object->classID).
void Port_SetLateUpdate(unsigned short classID, void (*lateUpdate)(void));
// The same for a class's Draw.
void Port_SetDraw(unsigned short classID, void (*draw)(void));
// 1 while the draw lists run for nothing to be shown (netplay: the other player's screen, a skipped picture). A Draw that only
// draws, and changes nothing in the game, can leave its work out.
int Port_DrawMuted(void);
// The same for a class's Update.
void Port_SetUpdate(unsigned short classID, void (*update)(void));

// Engine side (Scene/Scene.cpp, Vita): how many lines further down the zone fills of a tall screen put the current
// stage's background, before its own parallax (tallLayerFills): something at parallax factor f (1.0 = 0x10000) is
// drawn `anchor - (size.y - 240) / 2 * f` lines lower. -1: the stage's background is drawn as the game draws it.
int Port_TallBackgroundAnchor(void);

// ---- Netplay (Net/NetPlay.cpp): the game's variables around a match. Both consoles start a match from the variables as
// they were at boot plus the same few values below, whatever each of them was doing; its own come back afterwards.

// 1 while a match runs: the camera option and the clock (Port_GameTime) follow it.
extern int PortGame_netMatch;
// Whose numbers the GAME tab shows: 1 for the guest of a versus match, 0 otherwise.
extern int PortGame_netPlayer;
// What the game takes for the time (its random numbers' seeds): the match's own.
extern unsigned PortGame_netTime;

typedef struct {
    int versus;       // Competition, else Mania Mode with player 2 as the sidekick
    int character[2]; // ID_SONIC 1 .. ID_RAY 16
    int items;        // versus: ITEMS_FIXED, ITEMS_RANDOM, ITEMS_TELEPORT
    int zone, act;
    int plus;
    unsigned input;   // the input device both players' slots are given
    int lives; // versus: 0, no limit
    int continues, score, emeralds, nextSpecial, storedStage; // co-op
} PortNetStart;

typedef struct {
    int winner; // bits
    int finished[2], minutes[2], seconds[2], centis[2], rings[2], score[2];
} PortNetResult;

void PortGame_NetBoot(void);   // once, after the engine's init
int PortGame_NetBackup(void);  // 0: no memory
void PortGame_NetBegin(const PortNetStart *start);
void PortGame_NetRestore(void);
void PortGame_NetResult(PortNetResult *out);
void PortGame_NetProgress(PortNetStart *out); // co-op: lives, continues, score and emeralds now
// The stage's place in "Mania Mode" (Knuckles has a Mirage Saloon 1 of his own)
int PortGame_ZoneListPos(int zone, int act, int knuckles);
// Tests (KEY_TESTFINISH in Net/NetPlay.cpp): the act's end. Versus: both players just before the signpost. Co-op: the signpost
// drops as after the act's boss, or beside player 1 (`here`, or an act without one). Run by both consoles in the same pass.
// In a Special Stage: the UFO is caught.
void PortGame_NetFinish(int here);
// Tests, versus: each player to a place of their own (x, y, x, y; 0 0: stays), on a collision plane each
void PortGame_NetMove(const int at[6]);
// The same for the way into a Special Stage (what the giant ring does) or a bonus stage (the star post's stars). Co-op.
void PortGame_NetStage(int bonus);
// Tests (SITE LOOK): the camera leaves the player and stays at a place of the stage (16.16)
void PortGame_LookAt(int x, int y);

#ifdef __cplusplus
}
#endif

#endif
