#ifndef UPSTREAM_CTR_HPP
#define UPSTREAM_CTR_HPP

// The original 3DS port (SaturnSH2x2's, title 0x3082) keeps its data in /3ds/SonicMania/; ours is /3ds/Sonic Mania 3DS/.
// As ../zelda-tmc-3ds does with its upstream port: the game's data is read from there in place when our folder has none
// (no second copy of Data.rsdk on the SD), and its saves are offered once for import.
// On the PS Vita the same with SonicMastr's earlier port (MANIA0001): its data is in ux0:data/Mania/, ours in
// ux0:data/SonicMania/; the question is asked in the Vita's own box (VitaUi::Ask). Built for both (platforms/Vita.cmake).

#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA

namespace RSDK
{
namespace Port
{

#if RETRO_PLATFORM == RETRO_VITA
#define UPSTREAM_DIR "ux0:data/Mania/"
#else
#define UPSTREAM_DIR "/3ds/SonicMania/"
#endif

// `path` (in our folder) when that file exists, else the same name in UPSTREAM_DIR when that one does; `out` gets the
// path to open. False when neither exists (`out` keeps ours).
bool UpstreamFallback(const char *path, const char *name, char *out, unsigned cap);

// At boot, before the game reads its saves: when our folder has no saves and the original port's has some, asks once
// (on the bottom screen; on the Vita in its box) whether to copy them here; the answer is kept in save-import.txt.
void OfferSaveImport();

#if RETRO_PLATFORM == RETRO_3DS

// At boot, right after the bottom screen is up: with no Data.rsdk (nor Data.romfs) in either folder, or one that is not
// a data pack, the engine stopped on a black top screen and a bottom screen that answered nothing (#14). Both screens
// say where the file goes (and name a .rsdk found under another name), and the game does not start (true: leave).
bool MissingDataStop();

// At boot, once the bottom screen is up: the sound needs the console's DSP firmware (sdmc:/3ds/dspfirm.cdc). When the audio
// could not start for want of it, says so and offers to extract it from the Home Menu (EXTRACT / NO SOUND); the game runs
// silent without it. Never ships Nintendo's file: it is copied from the player's own console.
void EnsureDspFirmware();
#endif

} // namespace Port
} // namespace RSDK

#endif

#endif
