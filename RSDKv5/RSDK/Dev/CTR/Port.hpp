#ifndef PORT_CTR_HPP
#define PORT_CTR_HPP

// The player's side of the 3DS port, in every build (the dev tools add their switches on top): the options of the
// bottom screen (OPTIONS, UPDATES), saved in sdmc:/3ds/Sonic Mania 3DS/port-settings.ini (the game keeps its own
// Settings.ini there and the SD card ignores case), a frame counter, the TOP HUD option and the restart into a newly
// installed build.

#if RETRO_PLATFORM == RETRO_3DS

namespace RSDK
{
namespace Port
{

// The options. Read at boot (Load), written on every change (Save).
extern bool frameSkip;  // FRAMES AUTO: skip drawing a pass that is more than a tick late
extern bool lock30;     // FRAMES LOCK 30: draw every other pass (the logic stays at 60)
extern bool gpu;        // RENDERER GPU (production builds; the dev tools keep their own switches, see GpuMode)
extern int fps;         // SHOW FPS: 0 off, 1 top left, 2 top right, 3 bottom left, 4 bottom right
extern int hud;         // TOP HUD: 0 shown, 1 auto (hidden while the GAME tab is open), 2 hidden
extern int tab;         // the bottom screen's open tab (BottomUi)
extern bool autoUpdate; // UPDATES > AUTO UPDATE: look for a newer build at boot and offer it
extern bool betas;      // UPDATES > BETAS: the beta channel too (pre-releases)
extern int theme;       // OPTIONS > THEME: the bottom screen's look: 0 classic, 1 options, 2 pause, 3 main menu (the game's)
extern int accent;      // OPTIONS > ACCENT: the classic look's colours: 0 Mania, 1 Sonic, 2 Knuckles, 3 Super Sonic, 4 Green Hill, 5 grey
extern int depth3d;     // OPTIONS > 3D DEPTH: the 3D effect's strength, 0..4 = 50 75 100 150 200 % (2 = as designed)
extern bool plus;       // OPTIONS > PLUS: Sonic Mania Plus content (Mighty, Ray, Encore); off by default, read at boot
extern bool plusAsked;  // the one-time question (OfferPlus) was answered
extern int achNotice;   // ACHIEVEMENTS > NOTICE: 0 off, 1 top (the game's own), 2 bottom (over the tab bar)
extern bool achSound;   // ACHIEVEMENTS > SOUND: a sparkle when one unlocks
extern bool extras;     // OPTIONS > EXTRAS: shows the EXTRAS tab (IMMORTAL, AIR JUMP, STAGES); off by default
extern bool immortal;   // EXTRAS > IMMORTAL: player 1 kept invincible (PortGame_Immortal); saved, with EXTRAS on
extern bool ssSpeed;    // EXTRAS > SPECIAL SPEED: X raises the Special Stages' speed level (Plus only; PortGame_ssSpeed); saved, with EXTRAS on
extern bool hiddenBoxes; // EXTRAS > HIDDEN MONITORS: the boxes under the signpost drawn half transparent (PortGame_hiddenBoxes); saved, with EXTRAS on
extern bool airJump;    // EXTRAS > AIR JUMP: hold the 3DS Y button in the air to keep rising (PortGame_AirJump); saved, with EXTRAS on
// EXTRAS > CHARACTER: 0 the game's own choice, 1 Sonic, 2 Tails, 3 Knuckles, 4 Mighty, 5 Ray (Plus); player 1 becomes it
// in Mania Mode, at once in a stage (PortGame_Character); saved, with EXTRAS on
enum { CHAR_DEFAULT, CHAR_SONIC, CHAR_TAILS, CHAR_KNUCKLES, CHAR_MIGHTY, CHAR_RAY, CHAR_COUNT };
extern int character;
// OPTIONS > LOADING: false BAR (the loading box on the bottom screen), true ICON (only the game's own spinning ball,
// UI/WaitSpinner.bin, on the top screen's bottom right corner where UIWaitSpinner draws it; the bottom screen stays)
extern bool loadIcon;
// The bulb next to the clock: the bottom screen black (only the bulb and a faint "touch to turn on"), until a touch
extern bool bottomOff;
extern bool cameraAhead; // OPTIONS > CAMERA: AHEAD (on) moves the view ahead of the player at speed, CLASSIC (off, default) is the game's

void Load(); // before the engine starts
void Save();  // written by a thread of its own (a slow SD card must not hold the game)
void Flush(); // at exit: the last Save is on the card

// EXTRAS off: the switches it holds go off too (and are saved off).
void SetExtras(bool on);
// Every frame, in every build: IMMORTAL and AIR JUMP handed to the game (GameInfo.c).
void ApplyExtras();
// EXTRAS > STAGES: load that scene of the scene list (category, index in it). Main thread, at the frame's end.
void LoadScene(int category, int scene);
// EXTRAS > STAGES > Videos: the intro, as the title screen plays it (altMusic: IntroTee.ogg, the video 1.8 s in).
void PlayIntro(bool altMusic);

// Sonic Mania Plus. The decompilation's license wants every build given to anyone to start with it off; an option
// off by default is allowed. OfferPlus asks once, at boot, when the data has the Plus content; ApplyPlus hands the
// option to the engine (the DLC check) before the game starts, so a change counts from the next start.
void OfferPlus();
// A console sometimes starts the game in a smaller memory mode than the RSF asks for (#18): the bottom screen says to
// power it off and on, and the game does not start (true: leave). Right after the bottom screen is up, before the
// engine's memory is taken. storageFailed: the engine's memory pools did not fit (InitStorage), whatever the mode says.
// The screen offers RESTART (the console restarts straight into the game in its full mode: RebootIntoGame) or EXIT.
bool LowMemoryStop(bool storageFailed = false);
// Restarts the console into this title in the model's full memory mode (NS_RebootToTitle). Returns only on failure.
Result RebootIntoGame();
// The last thing main does. After RebootIntoGame the HOME menu is not running until the player presses HOME: leaving the
// game then left the console on a dead black screen, so the console restarts instead, which ends in HOME.
void LeaveWithoutHome();
// One line on the memory the game got and who started it, for the boot log and the NOT ENOUGH MEMORY screen:
// "MEM 64 MB, LIMIT 64 MB, TYPE 6, FROM 000400000F800100" (FROM: the title that jumped to the game, NONE from HOME).
// Worked out on the first call (it reads the launch argument once) and kept.
const char *MemoryReport();
void ApplyPlus();
bool PlusApplied();
bool DataHasPlus();

// The renderer: GPU draws what it can, CPU is the original software renderer.
bool GpuMode();
void SetGpuMode(bool on);

// Pictures drawn in the last second (the passes FRAMES skips are not counted).
float Fps();
// Logic passes in the last second: the speed the game runs at (60 = full).
float GameFps();
// True when entities of this (stage) class must not be drawn: the game's HUD under TOP HUD hidden / auto.
bool HideHud(uint16 classID);

// After an update is installed: the game starts again into the new build 10 s later.
void RequestRelaunch();
// 0 when no restart is coming, else the seconds left; *progress 0..1 along the wait.
unsigned RelaunchSecondsLeft(float *progress);

// The network (sockets), shared by the updater and the dev tools' FTP server: the first user starts it (a 1 MB
// buffer); it then stays up until the process ends. False when it cannot start.
bool NetAcquire();
void NetRelease();
bool WifiConnected();

// Once per main-loop iteration: the frame counter, the bottom screen (production builds) and the restart. True when
// the engine must quit (the app starts again by itself).
bool FrameEnd();

} // namespace Port
} // namespace RSDK

#endif

#endif
