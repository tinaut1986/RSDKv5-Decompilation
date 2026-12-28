// Compiled with the game on the Vita (platforms/Vita.cmake): the game's scanline callbacks that assume a screen 240 lines
// tall (SCREEN_YCENTER / SCREEN_YSIZE), rewritten for the real height (ScreenInfo->size.y). The pixel-perfect scalings
// draw the stages 272 or 544 lines tall (OPTIONS > SCALING); at 240 lines these give the same numbers as the originals.
// PortGame_TallScreen swaps them in on the layers that use the originals, every frame (a stage sets them at load).
#include "Game.h"
#include "GameInfo.h"

// ---- UFO special stages (UFO_Setup.c): the playfield, the 3D floor and the 3D roof. The same perspective, over every
// line of the screen around its centre.

static void UfoLines(ScanlineInfo *scanlines, int32 height, int32 palShift, int32 palBias, int32 posShift, bool32 negFirst)
{
    EntityUFO_Camera *camera = RSDK_GET_ENTITY(SLOT_UFO_CAMERA, UFO_Camera);

    int32 sin  = RSDK.Sin1024(camera->angle) >> 2;
    int32 cos  = RSDK.Cos1024(camera->angle) >> 2;
    int32 sinX = RSDK.Sin1024(-camera->angleX) >> 2;
    int32 cosX = RSDK.Cos1024(-camera->angleX) >> 2;

    const int32 centerY = ScreenInfo->size.y >> 1;
    int32 cosVal        = -centerY * cosX;

    for (int32 i = -centerY; i < ScreenInfo->size.y - centerY; ++i) {
        int32 div = sinX + (cosVal >> 8);
        if (!div)
            div = 1;

        int32 h             = height / div;
        scanlines->deform.x = negFirst ? (-cos * h) >> 8 : -(cos * h) >> 8;
        scanlines->deform.y = (sin * h) >> 8;

        int32 pos = ((cosX * h) >> 8) - (sinX * ((i * h) >> 8) >> 8);
        RSDK.SetActivePalette(CLAMP((abs(pos) >> palShift) - palBias, 0, 7), i + centerY, i + centerY + 1);

        scanlines->position.x = (sin * pos - ScreenInfo->center.x * scanlines->deform.x) + (camera->position.x >> posShift);
        scanlines->position.y = (cos * pos - ScreenInfo->center.x * scanlines->deform.y) + (camera->position.y >> posShift);

        scanlines++;
        cosVal += cosX;
    }
}

// (the playfield's deform.x is (-cos * h) >> 8, the others' -(cos * h) >> 8: they round apart, negFirst keeps each)
static void Tall_UFO_Playfield(ScanlineInfo *scanlines)
{
    EntityUFO_Camera *camera = RSDK_GET_ENTITY(SLOT_UFO_CAMERA, UFO_Camera);
    RSDK.SetClipBounds(0, 0, camera->clipY, ScreenInfo->size.x, ScreenInfo->size.y);
    UfoLines(scanlines, camera->height, 15, 0, 0, true);
}

static void Tall_UFO_3DFloor(ScanlineInfo *scanlines)
{
    EntityUFO_Camera *camera = RSDK_GET_ENTITY(SLOT_UFO_CAMERA, UFO_Camera);
    RSDK.SetClipBounds(0, 0, camera->clipY + 24, ScreenInfo->size.x, ScreenInfo->size.y);
    UfoLines(scanlines, camera->height + 0x1000000, 15, 8, 0, false);
}

static void Tall_UFO_3DRoof(ScanlineInfo *scanlines)
{
    EntityUFO_Camera *camera = RSDK_GET_ENTITY(SLOT_UFO_CAMERA, UFO_Camera);
    RSDK.SetClipBounds(0, 0, 0, ScreenInfo->size.x, camera->clipY - 48);
    UfoLines(scanlines, (camera->height >> 2) - 0x600000, 14, 0, 3, false);
}

// ---- Flying Battery's inside background (FBZSetup.c)

static void Tall_FBZ_AddDynamicBG(ScanlineInfo *scanlines, int32 parallaxFactorX, int32 parallaxFactorY, int32 startLine, int32 lineCount,
                                  int32 sourcePosY)
{
    RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];

    int32 scanlineX = (parallaxFactorX * screen->position.x) << 8;
    int32 screenY   = (parallaxFactorY * screen->position.y) >> 8;

    int32 start = startLine - screenY;
    int32 end   = start + lineCount;

    if (start < screen->size.y && end > 0) {
        end = MIN(end, screen->size.y);

        int32 scanlineY = sourcePosY;
        if (start < 0) {
            scanlineY = sourcePosY - (start << 16);
            start     = 0;
        }

        ScanlineInfo *scanlinePtr = &scanlines[start];
        int32 count               = end - start;
        for (int32 i = 0; i < count; ++i) {
            scanlinePtr->position.x = scanlineX;
            scanlinePtr->position.y = scanlineY;
            scanlinePtr->deform.x   = 0x10000;

            ++scanlinePtr;
            scanlineY += 0x10000;
        }
    }
}

static void Tall_FBZ_BGInside(ScanlineInfo *scanlines)
{
    RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
    int32 y                = screen->position.y >> 3;

    ScanlineInfo *scanlinePtr = scanlines;
    for (int32 i = 0; i < screen->size.y; ++i) {
        int32 pos               = (i + y) & 0x3FF;
        scanlinePtr->deform.x   = FBZSetup->scanlineDeformX[pos];
        scanlinePtr->deform.y   = 0;
        scanlinePtr->position.x = ((screen->position.x << 14) - FBZSetup->scanlineDeformX[pos] * screen->center.x) & 0xFFFF8000;
        scanlinePtr->position.y = FBZSetup->scanlinePosY[pos];
        ++scanlinePtr;
    }

    Tall_FBZ_AddDynamicBG(scanlines, 128, 32, 0, 112, 576 << 16);
    Tall_FBZ_AddDynamicBG(scanlines, 128, 32, 456, 128, 512 << 16);
    Tall_FBZ_AddDynamicBG(scanlines, 112, 64, 420, 16, 816 << 16);
    Tall_FBZ_AddDynamicBG(scanlines, 144, 80, 640, 48, 768 << 16);
    Tall_FBZ_AddDynamicBG(scanlines, 160, 96, 512, 64, 704 << 16);
}

// ---- The game's camera keeps the screen centre it was made with (Camera_Create): OPTIONS > SCALING changed in a stage
// moves it to the new one, or the player is left off the screen.

static void FixCameras(void)
{
    static int32 lastH;
    if (ScreenInfo->size.y == lastH)
        return;
    lastH = ScreenInfo->size.y;
    if (!Camera || !Camera->classID) // the class's statics exist only in the scenes that load it
        return;
    foreach_all(Camera, camera) { camera->centerY = ScreenInfo[camera->screenID].center.y - 16; }
}

// ---- The special stages' palm trees and pillars (UFO_Decoration.c): LateUpdate hides one whose projected x is 256 px or
// more from the screen's centre, which fits a 424-wide screen (212 + 44 of margin). Wider, they vanished mid-screen as
// they came closer and spread out. The same test, the limit grown with the width (256 again at 424).

static void Wide_UFO_Decoration_LateUpdate(void)
{
    RSDK_THIS(UFO_Decoration);

    int32 x = self->position.x;
    int32 y = self->height;
    int32 z = self->position.y;

    Matrix *m = &UFO_Camera->matWorld;

    self->zdepth = m->values[2][1] * (y >> 16) + m->values[2][2] * (z >> 16) + m->values[2][0] * (x >> 16) + m->values[2][3];

    if (self->zdepth >= 0x4000) {
        int32 depth = (int32)((m->values[0][3] << 8) + (m->values[0][2] * (z >> 8) & 0xFFFFFF00) + (m->values[0][0] * (x >> 8) & 0xFFFFFF00)
                              + (m->values[0][1] * (y >> 8) & 0xFFFFFF00))
                      / self->zdepth;
        const int32 limit = ScreenInfo->size.x > 424 ? 0x100 * ScreenInfo->size.x / 424 : 0x100;
        self->visible     = abs(depth) < limit;
    }
}

void Port_SetLateUpdate(unsigned short classID, void (*lateUpdate)(void)); // Scene/Object.cpp
void Port_SetDraw(unsigned short classID, void (*draw)(void));
void Port_SetUpdate(unsigned short classID, void (*update)(void));
int Port_TallBackgroundAnchor(void); // Scene/Scene.cpp
void Port_SetDrawShiftY(int shift);  // Graphics/Drawing.cpp

static void FixDecorations(void)
{
    if (UFO_Decoration && UFO_Decoration->classID)
        Port_SetLateUpdate(UFO_Decoration->classID, Wide_UFO_Decoration_LateUpdate);
}

// ---- Things drawn as part of a background (ParallaxSprite.c: Mirage Saloon's cacti, Flying Battery's clouds): where
// the engine moves a background down on a tall screen (Scene.cpp, tallLayerFills), they go down with it, by the same
// amount for their own parallax factor. Elsewhere Port_TallBackgroundAnchor is -1 and they are drawn as the game does.

static void Tall_ParallaxSprite_Draw(void)
{
    RSDK_THIS(ParallaxSprite);

    const int32 anchor = Port_TallBackgroundAnchor();
    if (anchor < 0) {
        ParallaxSprite_Draw();
        return;
    }
    RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
    const int32 half       = (screen->size.y - 240) / 2;
    const int32 shift      = anchor - FROM_FIXED(self->parallaxFactor.y * half);
    self->position.y += TO_FIXED(shift);
    ParallaxSprite_Draw();
    self->position.y -= TO_FIXED(shift);
}

static void FixParallaxSprites(void)
{
    if (ParallaxSprite && ParallaxSprite->classID)
        Port_SetDraw(ParallaxSprite->classID, Tall_ParallaxSprite_Draw);
}

// ---- Mania Mode's intro over the sea (AIZSetup.c, AIZTornadoPath.c): two tests made for a 424-wide screen.
// - AIZSetup_CutsceneSonic_EnterAIZ puts the camera at x = the screen's width every frame while the Tornado is left of
//   it. The Tornado moves with the camera, so 960 wide the camera went back to 960 each frame and the intro stayed on
//   the empty sea. The same step, at 424: the cutscene's state is swapped for it.
// - AIZTornadoPath's HandleMoveSpeed has the camera follow the path once its x is at least the width: its Update sees a
//   424-wide screen (nothing else there reads the width).

static bool32 Wide_AIZSetup_CutsceneSonic_EnterAIZ(EntityCutsceneSeq *host)
{
    MANIA_GET_PLAYER(player1, player2, camera);
    EntityAIZTornado *tornado = AIZSetup->tornado;

    if (!host->timer) {
        CutsceneSeq_LockAllPlayerControl();
        player1->stateInput = StateMachine_None;
    }
    Zone->playerBoundActiveL[0] = false;

    if (player2->classID == Player->classID)
        player2->state = AIZSetup_PlayerState_Static;

    const int32 width = ScreenInfo->size.x > 424 ? 424 : ScreenInfo->size.x;
    if (tornado->position.x < width << 16)
        camera->position.x = width << 16;

    return tornado->disableInteractions;
}

static void Wide_AIZTornadoPath_Update(void)
{
    const int32 width = ScreenInfo->size.x;
    if (width > 424)
        ScreenInfo->size.x = 424;
    AIZTornadoPath_Update();
    ScreenInfo->size.x = width;
}

// The claw's chain (here and in the Green Hill cutscene after it) has a fixed number of links, and its end showed: on
// a taller screen it goes on up to the top.
static void Tall_AIZKingClaw_Draw(void)
{
    RSDK_THIS(AIZKingClaw);
    RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
    if (screen->size.y > 240 && SceneInfo->currentDrawGroup != Zone->objectDrawGroup[0]) {
        const int32 moveX = RSDK.Sin256(self->angle) << 12, moveY = RSDK.Cos256(self->angle) << 12;
        const int32 top   = (screen->position.y - 16) << 16;
        Vector2 link      = self->position;
        for (int32 i = 0; i < 64 && moveY > 0 && link.y > top; ++i) {
            link.x -= moveX;
            link.y -= moveY;
            RSDK.DrawSprite(&self->chainAnimator, &link, false);
        }
    }
    AIZKingClaw_Draw();
}

static void FixAIZIntro(void)
{
    if (AIZKingClaw && AIZKingClaw->classID)
        Port_SetDraw(AIZKingClaw->classID, Tall_AIZKingClaw_Draw);
    if (AIZTornadoPath && AIZTornadoPath->classID)
        Port_SetUpdate(AIZTornadoPath->classID, Wide_AIZTornadoPath_Update);
    if (!AIZSetup || !AIZSetup->classID || !CutsceneSeq || !CutsceneSeq->classID)
        return;
    foreach_all(CutsceneSeq, seq)
    {
        if (seq->currentState == AIZSetup_CutsceneSonic_EnterAIZ)
            seq->currentState = Wide_AIZSetup_CutsceneSonic_EnterAIZ;
        for (int32 i = 0; i < 0x40; ++i)
            if (seq->cutsceneStates[i] == AIZSetup_CutsceneSonic_EnterAIZ)
                seq->cutsceneStates[i] = Wide_AIZSetup_CutsceneSonic_EnterAIZ;
    }
}

// ---- The zone's title card (TitleCard.c) places its words, stripes and curtains for a 240-line screen: on a taller one
// it sat at the top. It is drawn moved down to the middle, its curtains and stripes stretched to both edges
// (Drawing.cpp, Port_SetDrawShiftY). Its rectangles already use the screen's centre and size.

static void Tall_TitleCard_Draw(void)
{
    RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
    const int32 shift      = screen->size.y > 240 ? (screen->size.y - 240) / 2 : 0;
    Port_SetDrawShiftY(shift);
    TitleCard_Draw();
    Port_SetDrawShiftY(0);
}

static void FixTitleCard(void)
{
    if (TitleCard && TitleCard->classID)
        Port_SetDraw(TitleCard->classID, Tall_TitleCard_Draw);
}

// ----

void PortGame_TallScreen(void)
{
    if (PortGame_netMatch) // netplay: 240 lines, and the game as the 3DS has it (what is still swapped in gives the same at that size)
        return;
    FixCameras();
    FixDecorations();
    FixParallaxSprites();
    FixAIZIntro();
    FixTitleCard();

    static const struct {
        void (*from)(ScanlineInfo *);
        void (*to)(ScanlineInfo *);
    } swaps[] = {
        { UFO_Setup_Scanline_Playfield, Tall_UFO_Playfield },
        { UFO_Setup_Scanline_3DFloor, Tall_UFO_3DFloor },
        { UFO_Setup_Scanline_3DRoof, Tall_UFO_3DRoof },
        { FBZSetup_Scanline_BGInside, Tall_FBZ_BGInside },
    };
    for (int32 l = 0; l < LAYER_COUNT; ++l) {
        TileLayer *layer = RSDK.GetTileLayer(l);
        if (!layer || !layer->scanlineCallback)
            continue;
        for (uint32 s = 0; s < sizeof(swaps) / sizeof(swaps[0]); ++s)
            if (layer->scanlineCallback == swaps[s].from)
                layer->scanlineCallback = swaps[s].to;
    }
}
