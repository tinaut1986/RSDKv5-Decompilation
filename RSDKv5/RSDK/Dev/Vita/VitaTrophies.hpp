#ifndef VITA_TROPHIES_HPP
#define VITA_TROPHIES_HPP

// The game's achievements as the Vita's own trophies (docs/vita.md, Trophies). The pack
// (vita/sce_sys/trophy/SMNA00001_00/TROPHY.TRP, tools/achievements/make-trp.py) is not signed: the system takes it only
// with Rinnegatamante's NoTrpDrm plugin. Without it nothing changes: the achievements stay the game's own (the notice,
// the SELECT menu's tab), and one notice at boot says so, once.

#if RETRO_PLATFORM == RETRO_VITA

namespace RSDK
{
namespace VitaTrophies
{

// At boot, after the saves' achievements are read and the display is up: the trophy set installed (the system's
// setup dialog), the achievements already unlocked turned into trophies.
void Init();
// An achievement (its index in achievementList, idPS4) unlocked: its trophy, on a thread of its own (the system shows
// its notice). Nothing when trophies are not available or it is unlocked already.
void Unlock(int achievement);
bool Available();

} // namespace VitaTrophies
} // namespace RSDK

#endif

#endif
