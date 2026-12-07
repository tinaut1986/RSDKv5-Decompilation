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
                         // 3 pixel perfect (960x240 at 1x), 4 pixel perfect x2 (480x240 at 2x): a wider view, unscaled
enum { SCALE_PERFECT = 3, SCALE_PERFECT2 = 4, SCALE_COUNT = 5 };
int GameWidth(); // the game's picture width for the scaling: 424 (fills the screen at 2.26x), 960 or 480
extern bool plus;        // OPTIONS > PLUS: Sonic Mania Plus content (Mighty, Ray, Encore); off by default, read at boot
extern bool plusAsked;   // the one-time question (OfferPlus) was answered
extern bool extras;      // OPTIONS > EXTRAS: shows the EXTRAS tab (IMMORTAL, AIR JUMP, STAGES); off by default
extern bool immortal;    // EXTRAS > IMMORTAL: player 1 kept invincible (PortGame_Immortal); saved, with EXTRAS on
extern bool airJump;     // EXTRAS > AIR JUMP: hold triangle in the air to keep rising (PortGame_AirJump)
extern bool cameraAhead; // OPTIONS > CAMERA: AHEAD moves the view ahead of the player at speed; CLASSIC is the game's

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

} // namespace Port
} // namespace RSDK

#endif

#endif
