#ifndef VITA_PORT_HPP
#define VITA_PORT_HPP

// The player's side of the Vita port: the options of the pause menu (VitaUi, SELECT), saved in
// ux0:data/SonicMania/port-settings.ini, next to the game's own Settings.ini. The names follow the 3DS port's
// (Dev/CTR/Port.hpp), whose options these are where they make sense on the Vita.

#if RETRO_PLATFORM == RETRO_VITA

namespace RSDK
{
namespace Port
{

extern int fps;          // OPTIONS > SHOW FPS: 0 off, 1 top left, 2 top right, 3 bottom left, 4 bottom right
extern int scale;        // OPTIONS > SCALING: 0 sharp (even pixels, soft edges), 1 smooth (bilinear), 2 pixel (nearest),
                         // 3 pixel perfect (each game pixel one screen pixel), 4 pixel perfect x2 (each game pixel 2x2)
enum { SCALE_PERFECT = 3, SCALE_PERFECT2 = 4, SCALE_COUNT = 5 };
// OPTIONS > WIDE VIEW (issue #27; OFF by default, ON for settings saved before it with a pixel-perfect scaling).
// ON: a stage sees more around: 960x544 at 1x and 480x272 at 2x with the pixel-perfect scalings, 640x362 scaled 1.5x
// with the others; the menus and other scenes stay 424x240, filling the screen. OFF: every scene stays 424x240:
// filling the screen, or with the pixel-perfect scalings at 1x or 2x (848x480) in the middle, black around it.
extern bool wideView;
// Whole screen pixels a game pixel takes for a picture of the game's w x h (1 or 2), or 0: the picture fills the screen.
int32 WholeScale(int32 w, int32 h);
// Where the game's picture is on the 960x544 display (screen 0's size, the scaling and the view).
void PictureRect(int32 *x, int32 *y, int32 *w, int32 *h);
extern bool frameSkip; // OPTIONS > FRAME SKIP: a pass the GPU makes late is not drawn, the game keeps its speed; off by default
extern bool stageView; // the scene takes the PIXEL PERFECT view: a stage, a special stage or a stage cutscene (not the
                       // menus, Blue Spheres, Puyo Puyo, D.A. Garden, Try Again or the pinball: RenderDevice::SceneLoading)
extern int32 pictureScale; // the GPU draws the scene's picture at this many times the game's size (2 on the pinball:
                           // its 3D table and models come out sharp; RenderDevice::SceneLoading), else 1
// The game's picture for the scaling, the view and the scene: 424x240, or 960x544 / 480x272 (WIDE VIEW, a stage).
void GameSize(int32 *w, int32 *h);
extern bool plus;        // OPTIONS > PLUS: Sonic Mania Plus content (Mighty, Ray, Encore); off by default, read at boot
extern bool plusAsked;   // the one-time question (OfferPlus) was answered
extern int trophyNote;   // NoTrpDrm offered (VitaTrophies.cpp): 1 answered, 2 installed by the game, waiting for a restart
extern bool extras;      // OPTIONS > EXTRAS: shows the EXTRAS tab (IMMORTAL, AIR JUMP, STAGES); off by default
extern bool immortal;    // EXTRAS > IMMORTAL: player 1 kept invincible (PortGame_Immortal); saved, with EXTRAS on
extern bool ssSpeed;     // EXTRAS > SPECIAL SPEED: triangle raises the Special Stages' speed level (Plus only; PortGame_ssSpeed)
extern bool hiddenBoxes; // EXTRAS > HIDDEN MONITORS: the boxes under the signpost drawn half transparent (PortGame_hiddenBoxes)
extern bool airJump;     // EXTRAS > AIR JUMP: hold triangle in the air to keep rising (PortGame_AirJump)
// EXTRAS > CHARACTER: 0 the game's own choice, 1 Sonic, 2 Tails, 3 Knuckles, 4 Mighty, 5 Ray (Plus); player 1 becomes it
// in Mania Mode, at once in a stage (PortGame_Character); saved, with EXTRAS on
enum { CHAR_DEFAULT, CHAR_SONIC, CHAR_TAILS, CHAR_KNUCKLES, CHAR_MIGHTY, CHAR_RAY, CHAR_COUNT };
extern int character;
extern bool cameraAhead; // OPTIONS > CAMERA: AHEAD moves the view ahead of the player at speed; CLASSIC is the game's
extern bool autoUpdate;  // UPDATES > AUTO CHECK: look for a newer release at boot (on by default)
extern bool betas;       // UPDATES > BETAS: the updater offers betas too (off by default; on in beta builds)
// OPTIONS > THEME: how the SELECT menu looks. CLASSIC: the cut panels of the 3DS screen; MANIA: the game's OPTIONS menu
// (its heading, its rings behind, every tab but GAME as a list of slanted buttons); PAUSE: the game's pause menu (the
// game dimmed behind, the same lists as a staircase); MAIN MENU: the game's main menu (THEME MANIA's layout in its
// yellow, the lists down a diagonal beside a window onto the game, the chosen button bouncing in the pulsing colour).
// All use the game's button icons.
enum { THEME_CLASSIC, THEME_MANIA, THEME_PAUSE, THEME_MENU, THEME_COUNT };
extern int theme;
extern bool gameFont; // OPTIONS > FONT: the game's own letters (UI/SmallFont.bin, UI/UIElements.bin) instead of the console's
// OPTIONS > LOADING: false BAR (the box with what is loading and a progress bar), true ICON (only the game's own spinning
// ball, UI/WaitSpinner.bin, in the picture's bottom right corner where UIWaitSpinner draws it)
extern bool loadIcon;
// OPTIONS > ACCEPT BUTTON: the face button that confirms in the game's menus and in the SELECT menu (the other one goes
// back). AUTO follows the console's own (SCE_SYSTEM_PARAM_ID_ENTER_BUTTON: circle on Japanese and Asian consoles).
// The game gets it as the engine's confirm flip (engine.confirmFlip): its menus' input and its button prompts.
enum { ACCEPT_AUTO, ACCEPT_CROSS, ACCEPT_CIRCLE, ACCEPT_COUNT };
extern int acceptButton;
bool SystemCircleAccepts(); // the console's own setting
bool CircleAccepts();       // the option resolved
void ApplyAccept();         // hands it to the game (Load and the option do it)

void Load(); // before the engine starts
void Save();

void SetExtras(bool on); // off: IMMORTAL and AIR JUMP go off too
void ApplyExtras();      // every frame: the extras and the camera handed to the game (GameInfo.c)
// EXTRAS > STAGES: load that scene of the scene list (category, index in it), at the next engine pass.
void LoadScene(int category, int scene);
// OPTIONS > INTRO: the intro video, as the title screen plays it (altMusic: IntroTee.ogg).
void PlayIntro(bool altMusic);

// Sonic Mania Plus: the decompilation's license wants every build given to anyone to start with it off. OfferPlus
// asks once (after the engine's init, before the first scene) when the data has the Plus content; ApplyPlus hands
// the option to the engine's DLC check.
void OfferPlus();
void ApplyPlus();
bool PlusApplied();
bool DataHasPlus();

// Netplay (Net/NetPlay.cpp), as the 3DS port's
bool NetAcquire(); // SceNet up
void NetRelease();
bool WifiConnected();
float Fps(); // pictures drawn in the last second

} // namespace Port
} // namespace RSDK

#endif

#endif
