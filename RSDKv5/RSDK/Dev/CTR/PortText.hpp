#ifndef PORT_TEXT_CTR_HPP
#define PORT_TEXT_CTR_HPP

// The port's own text (bottom screen, loading box, updater) in the game's language, as ../zelda-tmc-3ds
// (port_text_i18n.c) does it: call sites keep the English literal (upper case) and Tr looks it up. The language is the
// one the game uses (SKU::curSKU.language, which the game's options menu sets), read on every call, so the port follows
// a change made in the game at once. Korean and the two Chinese fall back to English: the system font of the western
// and Japanese consoles has no glyphs for them. Shared with the Vita's menu (Dev/Vita/VitaUi.cpp), which has a table of
// its own too (Dev/Vita/VitaText.cpp) and stays in English in Japanese if the console's Japanese font does not open.

#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA

namespace RSDK
{
namespace Port
{

// The game's language as one of the port's columns: LANGUAGE_EN..LANGUAGE_JP, anything else LANGUAGE_EN.
int TextLanguage();
// The language's own name (ENGLISH, ESPAÑOL, 日本語...).
const char *LanguageName();

// `english` in the game's language; text with no entry comes back unchanged (new text degrades to English).
const char *Tr(const char *english);

#if RETRO_PLATFORM == RETRO_VITA
enum { VITA_TEXT_COLS = 6 }; // EN, FR, IT, GE, SP, JP
extern const char *const kVitaText[][VITA_TEXT_COLS]; // a NULL row ends it
#endif

} // namespace Port
} // namespace RSDK

#endif

#endif
