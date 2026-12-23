// The console drawn in Options > Controls in place of the game's controller picture (issue #39). PadArt.cpp puts its
// pixels into the sprite sheet when the sheet is loaded, GameInfo.c points the picture's frame at them.
#ifndef PAD_ART_H_
#define PAD_ART_H_

#if defined(__vita__)
#define PAD_ART_VITA 1
#else
#define PAD_ART_VITA 0
#endif
#include "PadArt.inc"

// Where the picture goes in UI/Controllers.gif: the free lines at its bottom.
#define PAD_ART_X 1
#define PAD_ART_Y 396

#if !PAD_ART_VITA
// The middle of the D-pad and of the face buttons (x, y, x, y) in the picture of this console's model.
#ifdef __cplusplus
extern "C"
#else
extern
#endif
const short *PadArtCentres(void);
#endif

#endif
