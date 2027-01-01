// Compiled with the game (GAME_SOURCES in the Makefile): reads the run in progress for the bottom screen.
#include "Game.h"
#include "GameInfo.h"
#include "PadArt.h"

void PortGame_GetInfo(PortGameInfo *out)
{
    memset(out, 0, sizeof(*out));
    out->gameMode = -1;
    out->saveSlot = -1;
    out->emeralds = -1;
    if (!globals)
        return;
    out->gameMode  = globals->gameMode;
    out->character = globals->playerID & 0xFF;
    out->sidekick  = (globals->playerID >> 8) & 0xFF;
    if (globals->saveSlotID != NO_SAVE_SLOT)
        out->saveSlot = globals->saveSlotID;
    // The run's save RAM: the slot's, or with no save globals->noSaveSlot, which keeps the emeralds of that run too
    if (SaveGame && SaveGame->saveRAM)
        out->emeralds = SaveGame_GetSaveRAM()->collectedEmeralds;
    if (Player && Player->classID) {
        EntityPlayer *p = RSDK_GET_ENTITY(SLOT_PLAYER1 + PortGame_netPlayer, Player);
        if (p && p->classID == Player->classID) {
            out->playerValid = 1;
            out->character   = p->characterID;
            out->rings       = p->rings;
            out->score       = p->score;
            out->lives       = p->lives;
            out->shield      = p->shield;
            out->super       = p->superState == SUPERSTATE_SUPER;
            out->invincible  = p->invincibleTimer;
            out->speedShoes  = p->speedShoesTimer;
            out->hyperRing   = p->hyperRing;
            // The HUD's own conditions (HUD_LateUpdate for the icon, HUD_Draw for its button)
            if (globals->gameMode < MODE_TIMEATTACK && SceneInfo->timeEnabled && p->rings >= 50 && p->superState < SUPERSTATE_SUPER
                && out->emeralds >= 0x7F) {
                out->superReady = 1;
                if (p->state == Player_State_Air && p->jumpAbilityState == 1
#if MANIA_USE_PLUS
                    && (!Player->canSuperCB || Player->canSuperCB(true))
#endif
                )
                    out->superReady = 2;
            }
#if MANIA_USE_PLUS
            // Encore's HUD shows the characters in place of the lives: the leader, the buddy (the sidekick's entity) and
            // the stock (HUD_Draw: GET_STOCK_ID 1..3)
            if (globals->gameMode == MODE_ENCORE) {
                out->team[out->teamCount++] = p->characterID;
                EntityPlayer *buddy = RSDK_GET_ENTITY(SLOT_PLAYER2, Player);
                if (buddy->classID == Player->classID && buddy->characterID)
                    out->team[out->teamCount++] = buddy->characterID;
                for (int i = 1; i < 4; ++i)
                    if (GET_STOCK_ID(i))
                        out->team[out->teamCount++] = GET_STOCK_ID(i);
            }
#endif
        }
    }
}

int PortGame_hudPrompts = 0;

void PortGame_HiddenDraw(unsigned short classID)
{
    if (!HUD || classID != HUD->classID)
        return;
    if (PortGame_hudPrompts && globals->gameMode != MODE_COMPETITION) {
        // The game's own draw with its numbers out of the screen: what is left is what the bottom screen does not show
        RSDK_THIS(HUD);
        const Vector2 score = self->scorePos, time = self->timePos, rings = self->ringsPos, life = self->lifePos;
        const int32 prompt = self->actionPromptPos;
        self->scorePos.x = self->timePos.x = self->ringsPos.x = self->lifePos.x = -TO_FIXED(1024);
        if (globals->gameMode < MODE_TIMEATTACK)
            self->actionPromptPos = -TO_FIXED(32); // the Super icon: the GAME tab's
        HUD_Draw(); // counts the swap's cooldown down too
        self->actionPromptPos = prompt;
        self->scorePos = score;
        self->timePos  = time;
        self->ringsPos = rings;
        self->lifePos  = life;
        return;
    }
#if MANIA_USE_PLUS
    if (HUD->swapCooldown > 0)
        --HUD->swapCooldown;
#endif
}

void PortGame_Immortal(int on)
{
    static int wasOn;
    // The Special Stage has no Player: its ring counter (time drain, traps) is kept at 50 or more
    if (on && UFO_Setup && UFO_Setup->classID && UFO_Setup->rings < 50)
        UFO_Setup->rings = 50;
    if (!Player || !Player->classID) { // no Player here (menus, Special Stage, Blue Spheres)
        wasOn = 0;
        return;
    }
    EntityPlayer *p = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
    if (p->classID != Player->classID) {
        wasOn = 0;
        return;
    }
    // The effect shows only in play. A cutscene, an act clear or a paused scene takes the player's input away and may
    // recycle his entity, and the stars made here then pointed at something that is not a player (crash in
    // InvincibleStars). Out of play it is undone as if the option were off (no timer, no stars); it comes back with
    // the input.
    bool32 active = on && SceneInfo->state == ENGINESTATE_REGULAR && p->stateInput == Player_Input_P1;

    EntityInvincibleStars *stars = NULL;
    if (InvincibleStars && InvincibleStars->classID)
        stars = RSDK_GET_ENTITY(Player->playerCount + RSDK.GetEntitySlot(p), InvincibleStars);
    bool32 starsLive = stars && stars->classID == InvincibleStars->classID;

    if (active) {
        // No drowning (the air never runs out) and no crushing (squeezed between two solids: the flags are read by
        // the player's next update, so they are cleared before it). Pits and other deaths still kill.
        p->drownTimer = 0;
        if (p->deathType == PLAYER_DEATH_DROWN)
            p->deathType = PLAYER_DEATH_NONE;
        if (p->collisionFlagH == (1 | 2))
            p->collisionFlagH = 0;
        if (p->collisionFlagV == (1 | 2))
            p->collisionFlagV = 0;
        // Topped up just before it runs out (the item box gives 1260), and before the stars fade (its last 32 frames).
        // The player's update never sees it end, so the item box's music is ended here, when its time is over: it
        // played on until the stage was left.
        if (p->invincibleTimer < 40) {
            p->invincibleTimer = 1260;
#if MANIA_USE_PLUS
            bool32 stopPlaying = Music && Music->classID;
            for (int i = SLOT_PLAYER1 + 1; i < PLAYER_COUNT; ++i) {
                EntityPlayer *other = RSDK_GET_ENTITY(i, Player);
                if (other->classID == Player->classID && other->invincibleTimer > 0)
                    stopPlaying = false;
            }
            if (stopPlaying)
                Music_JingleFadeOut(TRACK_INVINCIBLE, true);
#endif
            if (stars && !starsLive && p->superState == SUPERSTATE_NONE)
                RSDK.ResetEntity(stars, InvincibleStars->classID, p);
        }
        wasOn = 1;
    }
    else if (wasOn) {
        if (p->invincibleTimer > 1)
            p->invincibleTimer = 1;
        if (starsLive)
            RSDK.ResetEntity(stars, TYPE_BLANK, NULL);
        wasOn = 0;
    }
}

void PortGame_Describe(char *out, unsigned cap)
{
    unsigned n = 0;
#define ADD(...) (n += (unsigned)snprintf(out + n, n < cap ? cap - n : 0, __VA_ARGS__))
    out[0] = 0;
    if (Player && Player->classID)
        for (int i = 0; i < 4; ++i) {
            EntityPlayer *p = RSDK_GET_ENTITY(i, Player);
            if (p->classID == Player->classID)
                ADD("P%d char %d state %p input %p anim %d inv %d | ", i, p->characterID, (void *)p->state, (void *)p->stateInput,
                    p->animator.animationID, p->invincibleTimer);
        }
    if (ActClear && ActClear->classID) {
        EntityActClear *a = RSDK_GET_ENTITY(SLOT_ACTCLEAR, ActClear);
        ADD("ACTCLEAR slot class %d state %p timer %d | ", a->classID, (void *)a->state, a->timer);
    }
    if (CutsceneSeq && CutsceneSeq->classID)
        for (int i = 0; i < ENTITY_COUNT; ++i) {
            EntityCutsceneSeq *c = RSDK_GET_ENTITY(i, CutsceneSeq);
            if (c->classID == CutsceneSeq->classID)
                ADD("SEQ slot %d stateID %d timer %d current %p | ", i, c->stateID, c->timer, (void *)c->currentState);
        }
    if (PhantomRuby && PhantomRuby->classID)
        for (int i = 0; i < ENTITY_COUNT; ++i) {
            EntityPhantomRuby *r = RSDK_GET_ENTITY(i, PhantomRuby);
            if (r->classID == PhantomRuby->classID)
                ADD("RUBY slot %d act %d vis %d onScr %d alpha %d ink %d pos %d,%d state %p grp %d anim %d | ", i, r->active, r->visible,
                    r->onScreen, r->alpha, r->inkEffect, r->position.x >> 16, r->position.y >> 16, (void *)r->state, r->drawGroup,
                    r->rubyAnimator.animationID);
        }
#if MANIA_USE_PLUS
    // Why the Encore swap (Y) fails: the conditions of Player_SwapMainPlayer
    if (Player && Player->classID) {
        EntityPlayer *p1 = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
        ADD("SWAP cant %d respawn %d cooldown %d grp %d time %d | ", Player->cantSwap, Player->respawnTimer, HUD ? HUD->swapCooldown : -1,
            p1->drawGroup, SceneInfo->timeEnabled);
    }
#endif
    ADD("CAM %d,%d", ScreenInfo->position.x, ScreenInfo->position.y);
#undef ADD
}

int PortGame_cameraAhead = 0;

// Press Garden 2's boss (Heavy Shinobi), two faults of the game:
// - The capsule (480 px past the boss) sets the camera's limits round itself as soon as a player is within 256 px, the boss
//   beaten or not. Past the middle of the arena's right trunk that shuts the player between the new left limit and the
//   trunk, which only goes when the boss is beaten, and the boss is out of reach. It waits for the boss now.
// - A shuriken a player breaks takes two off the count of shurikens (its state goes on with the entity already cleared,
//   so its time has run out too). The count goes below 0 (255) and the boss, which only jumps with none about, stands
//   still until a player comes near. Counted from the entities now.
static void BossGate_EggPrison_Update(void)
{
    bool32 alive = false;
    if (HeavyShinobi && HeavyShinobi->classID) {
        foreach_all(HeavyShinobi, boss)
        {
            if (boss->type == SHINOBI_MAIN)
                alive = true;
        }
    }
    if (!alive) {
        EggPrison_Update();
        return;
    }

    int32 boundsL[PLAYER_COUNT], boundsR[PLAYER_COUNT];
    bool32 activeL[PLAYER_COUNT], activeR[PLAYER_COUNT];
    for (int32 p = 0; p < PLAYER_COUNT; ++p) {
        boundsL[p] = Zone->cameraBoundsL[p];
        boundsR[p] = Zone->cameraBoundsR[p];
        activeL[p] = Zone->playerBoundActiveL[p];
        activeR[p] = Zone->playerBoundActiveR[p];
    }
    EggPrison_Update();
    for (int32 p = 0; p < PLAYER_COUNT; ++p) {
        Zone->cameraBoundsL[p]      = boundsL[p];
        Zone->cameraBoundsR[p]      = boundsR[p];
        Zone->playerBoundActiveL[p] = activeL[p];
        Zone->playerBoundActiveR[p] = activeR[p];
    }
}

static void HeavyShinobiFixes(void)
{
    if (!HeavyShinobi || !HeavyShinobi->classID)
        return;
    if (EggPrison && EggPrison->classID)
        Port_SetUpdate(EggPrison->classID, BossGate_EggPrison_Update);
    uint8 count = 0;
    foreach_all(HeavyShinobi, shuriken)
    {
        if (shuriken->state == HeavyShinobi_StateAsteron_Thrown || shuriken->state == HeavyShinobi_StateAsteron_Explode)
            ++count;
    }
    HeavyShinobi->activeShurikens = count;
}

// Studiopolis 2's boss (Weather Mobile), a fault of the game with two players: player 2's position wakes objects up too, so
// a second player running ahead sets the arena, with player 1's camera limits, before player 1 is anywhere near. The last
// bounds marker on the way (x 14724) then puts the bottom limit back to 2468, under the arena's floor (2240). The fight
// goes on, but beating the boss in the wind or the rain takes the top limit from the bottom one: the camera goes under the
// floor, and the capsule, which comes down with the screen, after it. The arena waits for player 1 now. On his own he
// wakes the boss from nearer than this (half a screen and 128 px).
static void WeatherMobileFix(void)
{
    if (!WeatherMobile || !WeatherMobile->classID)
        return;
    EntityPlayer *player1 = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
    foreach_all(WeatherMobile, boss)
    {
        if (boss->state == WeatherMobile_State_SetupArena
            && abs(boss->position.x - player1->position.x) > TO_FIXED(ScreenInfo->center.x + 256))
            boss->timer = 0;
    }
}

// ---- VERSUS in acts the game's Competition does not offer (NetPlay::VersusAct has the list). They were made for one player;
// what two need is put in here, in a Competition match only, the same pass on both consoles.

int PortGame_endlessLives; // a match with no limit of lives (PortGame_NetBegin)

// Their goal. Competition only keeps signposts of a type of its own (SIGNPOST_COMP), and these acts have none: one is put
// where Time Attack's finish gate stands (12 px lower, as in Green Hill 1, which has both), with the gate's reach. It takes
// the gate's own slot, which is free: the gate goes away outside Time Attack.
typedef struct {
    const char *folder;
    int8 act; // -1: the folder has only one
    int16 slot, x, y; // the slot as the scene file counts them
    int16 sizeX, sizeY, offsetX, offsetY; // where the camera stops at the goal
    int16 up, down;                       // how far over and under it the line goes
} VersusGoal;
static const VersusGoal kVersusGoals[] = {
    { "HCZ", 0, 1050, 16256, 2248, 383, 160, 32, -44, 95, 33 },
    { "OOZ1", 0, 525, 15808, 1512, 512, 256, 0, 0, 64, 32 },
    { "LRZ1", 0, 686, 21760, 2024, 512, 256, 0, 0, 80, 128 },
    { "LRZ2", 1, 1058, 16000, 1320, 512, 256, 0, 0, 64, 32 }, // two ways out
    { "LRZ2", 1, 943, 17024, 280, 512, 256, 0, 0, 225, 32 },
    // not at the gate: from here on the way up is climbed or glided, and not everybody can. Every way falls into this valley
    { "MSZ", 0, 791, 8500, 4010, 512, 256, 0, -42, 700, 32 },
    { "MMZ", 0, 780, 15520, 2280, 512, 256, 0, 0, 92, 32 },
    { "MMZ", 1, 923, 16068, 2616, 512, 5126, 0, 0, 2563, 42 },
    { "PSZ1", -1, 728, 15608, 744, 512, 256, 0, 0, 426, 32 },
    { "OOZ2", -1, 479, 15296, 1736, 512, 256, 0, 0, 1692, 32 },
    { "TMZ1", -1, 899, 2552, 360, 512, 246, 0, 0, 162, 32 },
    { "TMZ2", -1, 529, 5280, 4808, 512, 256, 0, 0, 108, 32 },
};

static void VersusGoals(void)
{
    if (!SignPost || !SignPost->classID)
        return;
    for (uint32 i = 0; i < sizeof(kVersusGoals) / sizeof(kVersusGoals[0]); ++i) {
        const VersusGoal *goal = &kVersusGoals[i];
        EntitySignPost *post   = RSDK_GET_ENTITY(RESERVE_ENTITY_COUNT + goal->slot, SignPost);
        if ((goal->act >= 0 && goal->act != Zone->actID) || post->classID || !RSDK.CheckSceneFolder(goal->folder))
            continue;
        // Its Create reads the type and the reach, and a new entity is all zeros (a signpost that Competition throws away):
        // filled in first, as the scene's own are
        RSDK.ResetEntity(post, SignPost->classID, NULL);
        post->classID          = SignPost->classID;
        post->interaction      = true;
        post->position.x       = TO_FIXED(goal->x);
        post->position.y       = TO_FIXED(goal->y);
        post->type             = SIGNPOST_COMP;
        post->vsBoundsSize.x   = TO_FIXED(goal->sizeX);
        post->vsBoundsSize.y   = TO_FIXED(goal->sizeY);
        post->vsBoundsOffset.x = TO_FIXED(goal->offsetX);
        post->vsBoundsOffset.y = TO_FIXED(goal->offsetY);
        post->vsExtendTop      = goal->up;
        post->vsExtendBottom   = goal->down;
        Entity *current        = SceneInfo->entity;
        SceneInfo->entity      = (Entity *)post;
        SignPost_Create(NULL);
        SceneInfo->entity = current;
    }
    // Two goals, one race: each signpost waits for everybody to pass it, so players who took different ways out would leave
    // both waiting. Who has passed one has passed them all.
    uint8 passed = 0;
    foreach_all(SignPost, it)
    {
        if (it->type == SIGNPOST_COMP)
            passed |= it->activePlayers;
    }
    foreach_all(SignPost, other)
    {
        if (other->type == SIGNPOST_COMP)
            other->activePlayers = passed;
    }
}

// Lava Reef 1: the background's height follows player 1's screen; each player's own here
static void Versus_LRZ1_Background(void)
{
    const int32 y      = ScreenInfo[SceneInfo->currentScreenID].position.y;
    const int32 scroll = MIN(0x800000 - 8 * y * y, 0);

    LRZ1Setup->background1->scrollPos = scroll;
    LRZ1Setup->background2->scrollPos = scroll;
}

// Metallic Madness 2: the marks of the falling spikes are drawn at the top of player 1's screen
static void Versus_SpikeCorridor_Draw(void)
{
    RSDK_THIS(SpikeCorridor);
    if (globals->gameMode != MODE_COMPETITION || self->stateDraw != SpikeCorridor_Draw_DropWarn) {
        SpikeCorridor_Draw();
        return;
    }
    Animator animator;
    memset(&animator, 0, sizeof(animator));
    const int32 offset = TO_FIXED(ScreenInfo[SceneInfo->currentScreenID].position.y) - self->startPos.y;
    SpikeCorridor_HandleDrawing(&animator, MAX(offset, 0), self->size, true);
}

// Metallic Madness: the turning poles wait for the first player who is not on them, and then forget the rest. Player 2 alone
// on one stayed in it for good: player 1, anywhere else, was that first player. Whoever is on it gets off first now.
static void Versus_RPlaneShifter_Update(void)
{
    RSDK_THIS(RPlaneShifter);
    if (globals->gameMode == MODE_COMPETITION && self->state == RPlaneShifter_State_FinishSpin) {
        foreach_active(Player, player)
        {
            const int32 bit = 1 << RSDK.GetEntitySlot(player);
            if (self->activePlayers & bit) {
                self->activePlayers &= ~bit;
                RPlaneShifter_HandlePlaneShift(player);
            }
        }
    }
    RPlaneShifter_Update();
}

// Metallic Madness 2: a player who dies comes back at the last star post as small (or as big) as they died, and a small one
// cannot use the turning poles. They come back as they were at the star post.
static struct {
    int32 post;
    bool32 small, dead;
} sVersusSize[2];
static void VersusSizes(void)
{
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID)
            continue;
        if (player->state == Player_State_Death || player->state == Player_State_Drown) {
            sVersusSize[p].dead = true;
            continue;
        }
        if (sVersusSize[p].dead && player->isChibi != sVersusSize[p].small) {
            SizeLaser_SetPlayerSize(player, sVersusSize[p].small);
            RSDK.SetSpriteAnimation(player->aniFrames, player->animator.animationID, &player->animator, true, 0);
        }
        sVersusSize[p].dead = false;
        if (StarPost->postIDs[p] != sVersusSize[p].post) {
            sVersusSize[p].post  = StarPost->postIDs[p];
            sVersusSize[p].small = player->isChibi;
        }
    }
}

// Press Garden 1 goes round: its last 384 px downwards are its first ones again, 2560 px lower. The game takes player 1 from
// one end to the other, and every object of the ends to the side player 1 is on; player 2 was moved with the objects, out
// of sight of their own camera, and found the other side empty. Each player goes round on their own here, and an object
// goes to its other place when a player is near that one and nobody is near the one it is at.
#define LOOP_Y (2560)
static int32 sVersusLoops[2]; // times round, for the background
// Many crates and rings are in the scene twice, once at each end: those stay, or the two would end up in the same place
static uint8 sVersusTwins[ENTITY_COUNT];
static bool32 sVersusTwinsFound;
static void VersusFindTwins(void)
{
    sVersusTwinsFound = true;
    for (int32 i = RESERVE_ENTITY_COUNT; i < ENTITY_COUNT; ++i) {
        Entity *top = RSDK_GET_ENTITY_GEN(i);
        if (!top->classID || top->position.y > TO_FIXED(384))
            continue;
        for (int32 e = RESERVE_ENTITY_COUNT; e < ENTITY_COUNT; ++e) {
            Entity *bottom = RSDK_GET_ENTITY_GEN(e);
            if (bottom->classID == top->classID && bottom->position.x == top->position.x
                && bottom->position.y == top->position.y + TO_FIXED(LOOP_Y))
                sVersusTwins[i] = sVersusTwins[e] = true;
        }
    }
}

static bool32 VersusNear(int32 x, int32 y)
{
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID == Player->classID && abs(player->position.x - x) < TO_FIXED(512) && abs(player->position.y - y) < TO_FIXED(400))
            return true;
    }
    return false;
}

static void VersusLoop(void)
{
    bool32 looping = false;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID || !player->camera || Zone->cameraBoundsB[p] < 2943)
            continue;
        looping                = true;
        Zone->cameraBoundsB[p] = 2943; // (PSZ1Setup_StaticUpdate looks for 2944)
        if (player->camera->boundsB > 2943) // or the camera takes it for a limit that closes in, and lets go of it slowly
            player->camera->boundsB = 2943;

        // Side by side at the seam, they stay on the same side of it for as long as the picture allows
        EntityPlayer *other = RSDK_GET_ENTITY(p ^ 1, Player);
        const bool32 beside = other->classID == Player->classID && abs(other->position.x - player->position.x) < TO_FIXED(512);
        int32 move          = 0;
        if (player->position.y >= TO_FIXED(beside && other->position.y > TO_FIXED(2300) ? 2800 : 2720))
            move = -LOOP_Y;
        else if (player->position.y <= TO_FIXED(beside && other->position.y < TO_FIXED(560) ? 124 : 144))
            move = LOOP_Y;
        if (move) {
            EntityCamera *camera = player->camera;
            player->position.y += TO_FIXED(move);
            camera->position.y += TO_FIXED(move);
            camera->center.y += move;
            ScreenInfo[camera->screenID].position.y += move;
            sVersusLoops[p] += move < 0 ? 1 : -1;
        }
    }
    if (!looping)
        return;
    if (!sVersusTwinsFound)
        VersusFindTwins();

    for (int32 i = RESERVE_ENTITY_COUNT; i < ENTITY_COUNT; ++i) {
        EntityPlatform *entity = RSDK_GET_ENTITY(i, Platform);
        if (!entity->classID || entity->classID == BoundsMarker->classID || sVersusTwins[i])
            continue;
        int32 move = 0;
        if (entity->position.y <= TO_FIXED(384))
            move = TO_FIXED(LOOP_Y);
        else if (entity->position.y >= TO_FIXED(LOOP_Y - 896))
            move = -TO_FIXED(LOOP_Y);
        if (!move || !VersusNear(entity->position.x, entity->position.y + move) || VersusNear(entity->position.x, entity->position.y))
            continue;
        entity->position.y += move;
        if (entity->classID == PrintBlock->classID || entity->classID == Platform->classID || entity->classID == Crate->classID) {
            entity->drawPos.y += move;
            entity->centerPos.y += move;
        }
    }
}

static int32 sVersusLoopShift[2]; // what the backgrounds have on them now
static void Versus_PSZ1_Background(void)
{
    static const int32 kShift[2] = { 160, 640 }, kHeight[2] = { 512, 768 };
    const int32 loops = sVersusLoops[SceneInfo->currentScreenID & 1];
    for (int32 l = 0; l < 2; ++l) {
        const int32 shift = TO_FIXED(((loops * kShift[l]) % kHeight[l] + kHeight[l]) % kHeight[l]);
        RSDK.GetTileLayer(l)->scrollPos += shift - sVersusLoopShift[l];
        sVersusLoopShift[l] = shift;
    }
}

// Doors that take a player elsewhere (Flying Battery 2, Oil Ocean 2, Titanic Monarch 2): the limits of the place they lead to
// were always put on player 1, and one player in a door's way shut it for the other. The same, each player on their own.
static void VersusLimits(EntityPlayer *player)
{
    const int32 p = RSDK.GetEntitySlot(player);
    if (WarpDoor && WarpDoor->classID && WarpDoor->boundCount) {
        // (WarpDoor_SetupBoundaries writes player 1's)
        int32 *const limits[] = { Zone->cameraBoundsL, Zone->cameraBoundsR, Zone->cameraBoundsT, Zone->cameraBoundsB, Zone->playerBoundsL,
                                  Zone->playerBoundsR, Zone->playerBoundsT, Zone->playerBoundsB, Zone->deathBoundary };
        int32 *const active[] = { Zone->playerBoundActiveL, Zone->playerBoundActiveR, Zone->playerBoundActiveT, Zone->playerBoundActiveB };
        int32 limits1[9], active1[4];
        for (int32 i = 0; i < 9; ++i) limits1[i] = limits[i][0];
        for (int32 i = 0; i < 4; ++i) active1[i] = active[i][0];
        const bool32 found = WarpDoor_SetupBoundaries(-1, &player->position);
        for (int32 i = 0; i < 9 && found; ++i) limits[i][p] = limits[i][0];
        for (int32 i = 0; i < 4 && found; ++i) active[i][p] = active[i][0];
        for (int32 i = 0; i < 9 && p; ++i) limits[i][0] = limits1[i];
        for (int32 i = 0; i < 4 && p; ++i) active[i][0] = active1[i];
    }
    if (player->camera) {
        player->camera->boundsL = Zone->cameraBoundsL[p];
        player->camera->boundsR = Zone->cameraBoundsR[p];
        player->camera->boundsT = Zone->cameraBoundsT[p];
        player->camera->boundsB = Zone->cameraBoundsB[p];
    }
    Zone->playerBoundsL[p] = TO_FIXED(Zone->cameraBoundsL[p]);
    Zone->playerBoundsR[p] = TO_FIXED(Zone->cameraBoundsR[p]);
    Zone->playerBoundsT[p] = TO_FIXED(Zone->cameraBoundsT[p]);
    Zone->playerBoundsB[p] = TO_FIXED(Zone->cameraBoundsB[p]);
    Zone->deathBoundary[p] = TO_FIXED(Zone->cameraBoundsB[p]);
    if (BoundsMarker && BoundsMarker->classID)
        BoundsMarker_ApplyAllBounds(player, true);
}

static void VersusTake(EntityPlayer *player, int32 x, int32 y)
{
    EntityCamera *camera = player->camera;
    if (camera) {
        camera->position.x += x - player->position.x;
        camera->position.y += y - player->position.y;
        ScreenInfo[camera->screenID].position.x = FROM_FIXED(camera->position.x);
        ScreenInfo[camera->screenID].position.y = FROM_FIXED(camera->position.y);
        camera->state                           = Camera_State_FollowXY;
        player->scrollDelay                     = 0;
    }
    player->position.x = x;
    player->position.y = y;
    VersusLimits(player);
}

static void Versus_WarpDoor_Update(void)
{
    if (globals->gameMode != MODE_COMPETITION) {
        WarpDoor_Update();
        return;
    }
    RSDK_THIS(WarpDoor);
    if (self->fadeTimer > 0)
        self->fadeTimer -= 16;
    EntityWarpDoor *tag = self->destinationTag >= 1 && self->destinationTag < 256 ? WarpDoor->tags[self->destinationTag] : NULL;
    if (!tag)
        return;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        const int32 bit      = 1 << p; // (hasWarped: who has just come out of this door and has not left it yet)
        if (player->classID != Player->classID || !Player_CheckValidState(player) || !Player_CheckCollisionTouch(player, self, &self->hitbox)) {
            self->hasWarped &= ~bit;
            continue;
        }
        if (self->hasWarped & bit)
            continue;
        if (self->forcePlayerState) {
            player->nextAirState    = StateMachine_None;
            player->nextGroundState = StateMachine_None;
            player->onGround        = false;
            player->state           = Player_State_Hurt;
            RSDK.SetSpriteAnimation(player->aniFrames, ANI_HURT, &player->animator, false, 0);
        }
        tag->hasWarped |= bit;
        VersusTake(player, tag->position.x + (self->warpToCenter ? 0 : player->position.x - self->position.x),
                   tag->position.y + (self->warpToCenter ? 0 : player->position.y - self->position.y));
        if (RSDK.CheckSceneFolder("FBZ")) {
            RSDK.PlaySfx(WarpDoor->sfxWarpDoor, false, 0xFF);
            tag->fadeOut   = self->go != 0;
            tag->fadeTimer = self->go ? 256 : 320;
        }
        else if (RSDK.CheckSceneFolder("TMZ2") && self->effect == 1) { // (TMZ2_WARPDOOR_EFFECT_MIST)
            const int32 sfx = RSDK.Rand(0, 6);
            RSDK.PlaySfx(WarpDoor->sfxRubyAttackL[sfx], false, 0xFF);
            RSDK.PlaySfx(WarpDoor->sfxRubyAttackR[sfx], false, 0xFF);
            foreach_all(TMZBarrier, barrier)
            {
                if (barrier->warpTag == self->tag)
                    barrier->cleared = true;
            }
            tag->fadeTimer = 512;
            if (self->destinationTag == 99 || self->destinationTag == 100)
                TMZ2Setup_DrawDynTiles_Eggman();
            else
                TMZ2Setup_DrawDynTiles_Ruby();
        }
    }
}

// (the flash, only for who came through)
static void Versus_WarpDoor_Draw(void)
{
    if (globals->gameMode == MODE_COMPETITION) {
        RSDK_THIS(WarpDoor);
        EntityPlayer *player = RSDK_GET_ENTITY(SceneInfo->currentScreenID, Player);
        if (abs(player->position.x - self->position.x) > TO_FIXED(400) || abs(player->position.y - self->position.y) > TO_FIXED(400))
            return;
    }
    WarpDoor_Draw();
}

// Oil Ocean 2's submarines. The first player in took the submarine with them: the tiles of all of them move as one, the
// screen goes dark for both, and a hatch only works once. Each player has their own here: where it is depends on what that
// player has done, which the hatch keeps (timer, a bit for each). Going in and out is a short fade to black, not the dive.
#define SUB_FADE (24)
static struct {
    Vector2 scroll; // where this player's submarine is, as the tile layer counts it
    int32 timer, hatch;
    // Out of the inside they are shot by a cork cannon, and go on like that outside up to the next one
    int32 velocity, tileCollisions;
    bool32 interaction;
    void (*state)(void);
} sVersusSub[2];

static void VersusSubBegin(EntityPlayer *player, EntityHatch *hatch)
{
    const int32 p           = RSDK.GetEntitySlot(player);
    sVersusSub[p].velocity       = player->velocity.y;
    sVersusSub[p].tileCollisions = player->tileCollisions;
    sVersusSub[p].interaction    = player->interaction;
    sVersusSub[p].state          = (void (*)(void))player->state;

    player->velocity.x      = 0;
    player->velocity.y      = 0;
    player->groundVel       = 0;
    player->nextAirState    = StateMachine_None;
    player->nextGroundState = StateMachine_None;
    player->interaction     = false;
    player->tileCollisions  = TILECOLLISION_NONE;
    player->blinkTimer      = 0;
    player->state           = Player_State_Static;
    if (hatch->go != HATCH_GO_SUBEXIT)
        RSDK.SetSpriteAnimation(player->aniFrames, ANI_JUMP, &player->animator, false, 0);
    RSDK.PlaySfx(hatch->go == HATCH_GO_SUBEXIT ? Hatch->sfxSurface : Hatch->sfxDescend, false, 0xFF);
    sVersusSub[p].timer = 1;
    sVersusSub[p].hatch = RSDK.GetEntitySlot(hatch);
}

static void Versus_Hatch_Update(void)
{
    if (globals->gameMode != MODE_COMPETITION) {
        Hatch_Update();
        return;
    }
    RSDK_THIS(Hatch);
    const bool32 entry = self->go == HATCH_GO_SUBENTRYHATCH || self->go == HATCH_GO_SUBENTRYHATCH_SMOGONLY;
    bool32 open        = false;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID || !Player_CheckValidState(player) || sVersusSub[p].timer)
            continue;
        const bool32 used = (self->timer >> p) & 1;
        if (self->go == HATCH_GO_SUBEXIT) {
            if (Player_CheckCollisionTouch(player, self, &Hatch->hitboxSubExit))
                VersusSubBegin(player, self);
            continue;
        }
        if ((self->go == HATCH_GO_SUBENTRYHATCH ? !used : self->go == HATCH_GO_SUBENTRYHATCH_SMOGONLY || used)
            && Player_CheckCollisionTouch(player, self, &self->hitbox)) {
            sVersusSub[p].scroll.x = used && self->go == HATCH_GO_SUBEXITHATCH_COPYTILES ? -TO_FIXED(self->dest) : 0;
            sVersusSub[p].scroll.y = used && self->go != HATCH_GO_SUBEXITHATCH_COPYTILES ? -TO_FIXED(self->depth) : 0;
            player->collisionLayers |= Zone->moveLayerMask;
            player->moveLayerPosition = sVersusSub[p].scroll;
        }
        if (!entry || used)
            continue;
        if (Player_CheckCollisionBox(player, self, &Hatch->hitboxL) == C_TOP || Player_CheckCollisionBox(player, self, &Hatch->hitboxR) == C_TOP
            || Player_CheckCollisionTouch(player, self, &Hatch->hitboxRange))
            open = true;
        if (Player_CheckCollisionBox(player, self, &Hatch->hitboxEntry) == C_TOP && player->onGround)
            VersusSubBegin(player, self);
    }
    if (entry) {
        RSDK.ProcessAnimation(&self->hatchAnimator);
        if (open != (self->hatchAnimator.animationID == 1)) {
            RSDK.PlaySfx(open ? Hatch->sfxHatchOpen : Hatch->sfxHatchClose, false, 0xFF);
            RSDK.SetSpriteAnimation(Hatch->aniFrames, open ? 1 : 2, &self->hatchAnimator, false, 0);
        }
    }
}

static void Versus_Hatch_Draw(void)
{
    RSDK_THIS(Hatch);
    if (globals->gameMode != MODE_COMPETITION || !((self->timer >> SceneInfo->currentScreenID) & 1))
        Hatch_Draw();
}

#define VERSUS_IN_SUB(player) ((player)->position.y > TO_FIXED(2100)) // Oil Ocean 2: the submarines' insides are all down there

static void Versus_OOZ2_Background(void)
{
    const int32 p     = SceneInfo->currentScreenID & 1;
    TileLayer *layer  = RSDK.GetTileLayer(Zone->moveLayer);
    layer->scrollPos  = sVersusSub[p].scroll.y;
    layer->scrollInfo[0].scrollPos = sVersusSub[p].scroll.x;
    if (OOZSetup->smogTimer > 600) // (the smoke's colours)
        RSDK.SetLimitedFade(0, 1, 2, VERSUS_IN_SUB(RSDK_GET_ENTITY(p, Player)) ? 0 : (OOZSetup->smogTimer - 600) >> 2, 0, 255);
}

static void Versus_OOZ2_Fade(void)
{
    const int32 timer = sVersusSub[SceneInfo->currentScreenID & 1].timer;
    if (timer) {
        const int32 alpha = 0x200 * (timer <= SUB_FADE ? timer : 2 * SUB_FADE - timer) / SUB_FADE;
        RSDK.FillScreen(0x000000, MIN(alpha, 0xFF), MIN(alpha, 0xFF), MIN(alpha, 0xFF));
    }
}

static void VersusSubs(uint8 back)
{
    bool32 outside = false;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID)
            continue;
        if (!VERSUS_IN_SUB(player))
            outside = true;
        if (back & (1 << p)) { // from the last star post: every submarine where it was
            memset(&sVersusSub[p], 0, sizeof(sVersusSub[p]));
            foreach_all(Hatch, used) { used->timer &= ~(1 << p); }
        }
        if (!sVersusSub[p].timer)
            continue;
        if (++sVersusSub[p].timer >= 2 * SUB_FADE) {
            sVersusSub[p].timer = 0;
            continue;
        }
        if (sVersusSub[p].timer != SUB_FADE)
            continue;

        EntityHatch *hatch     = RSDK_GET_ENTITY(sVersusSub[p].hatch, Hatch);
        EntityWarpDoor *door   = RSDK_GET_ENTITY(sVersusSub[p].hatch - 1, WarpDoor);
        EntityWarpDoor *to     = door->classID == WarpDoor->classID ? WarpDoor->tags[door->destinationTag & 0xFF] : NULL;
        player->state          = Player_State_Air;
        player->interaction    = true;
        player->visible        = true;
        player->tileCollisions = TILECOLLISION_DOWN;
        if (!to)
            continue;
        hatch->timer |= 1 << p;
        int32 x = to->position.x + player->position.x - hatch->position.x, y = to->position.y;
        if (hatch->go == HATCH_GO_SUBEXIT) {
            player->onGround = false;
            if (hatch->depth) { // (the others come out of a hatch, by a jump)
                player->velocity.y     = sVersusSub[p].velocity;
                player->tileCollisions = sVersusSub[p].tileCollisions;
                player->interaction    = sVersusSub[p].interaction;
                player->state          = (void *)sVersusSub[p].state;
            }
            foreach_all(Hatch, out)
            {
                if ((out->go != HATCH_GO_SUBEXITHATCH_COPYTILES && out->go != HATCH_GO_SUBEXITHATCH_NOCOPY)
                    || abs(out->position.x - to->position.x) > TO_FIXED(32) || abs(out->position.y - to->position.y) > TO_FIXED(32))
                    continue;
                out->timer |= 1 << p;
                if (out->go == HATCH_GO_SUBEXITHATCH_COPYTILES) { // it comes up further on, and the player out of the top
                    x                      = out->position.x + TO_FIXED(out->dest);
                    player->velocity.y     = -0xA0000;
                    player->applyJumpCap   = false;
                    sVersusSub[p].scroll.x = -TO_FIXED(out->dest);
                    RSDK.PlaySfx(Hatch->sfxGasPop, false, 0xFF);
                }
                else {
                    sVersusSub[p].scroll.y = -TO_FIXED(out->depth);
                }
            }
        }
        else {
            // Inside they stand: rolled up in the air, they would break the cork they land on
            y += player->position.y - hatch->position.y;
            player->state          = Player_State_Ground;
            sVersusSub[p].scroll.x = sVersusSub[p].scroll.y = 0;
            RSDK.SetSpriteAnimation(player->aniFrames, ANI_IDLE, &player->animator, true, 0);
        }
        VersusTake(player, x, y);
    }
    // The smoke takes rings off who is out in it
    OOZSetup->useSmogEffect = outside;
}

static void Versus_Smog_Update(void)
{
    int32 super[2];
    const bool32 versus = globals->gameMode == MODE_COMPETITION;
    for (int32 p = 0; p < 2 && versus; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        super[p]             = player->superState;
        if (player->classID == Player->classID && VERSUS_IN_SUB(player))
            player->superState = SUPERSTATE_SUPER;
    }
    Smog_Update();
    for (int32 p = 0; p < 2 && versus; ++p) RSDK_GET_ENTITY(p, Player)->superState = super[p];
}

// Things drawn by where player 1's screen is: by this one's
static void VersusOwnScreen(void (*draw)(void))
{
    const Vector2 position = ScreenInfo->position;
    ScreenInfo->position   = ScreenInfo[SceneInfo->currentScreenID].position;
    draw();
    ScreenInfo->position = position;
}

static void Versus_Smog_Draw(void)
{
    if (globals->gameMode != MODE_COMPETITION)
        Smog_Draw();
    else if (!VERSUS_IN_SUB(RSDK_GET_ENTITY(SceneInfo->currentScreenID, Player)))
        VersusOwnScreen(Smog_Draw);
}

// Titanic Monarch 1: city below, sky above, by the height of player 1's screen, for both. Each screen has its own here. The
// game is told it is in the lift, where it leaves the background alone; the change has no fade (the colours are everybody's).
static uint8 sVersusCity[2];
static bool32 VersusInLift(int32 screen) { return BGSwitch->layerIDs[screen] == TMZ1_BG_LIFT; }

static void Versus_TMZ1_Background(void)
{
    RSDK.CopyPalette(sVersusCity[SceneInfo->currentScreenID & 1] ? 3 : 4, 128, 0, 128, 56);
}

static void Versus_MonarchBG_Draw(void)
{
    if (globals->gameMode != MODE_COMPETITION)
        MonarchBG_Draw();
    else if (!VersusInLift(SceneInfo->currentScreenID))
        VersusOwnScreen(MonarchBG_Draw);
}

static void VersusCity(void)
{
    TMZ1Setup->stageState = TMZ1_STAGESTATE_LIFT;
    foreach_all(TMZ1Setup, change) { destroyEntity(change); }
    foreach_all(MonarchBG, monarch) { monarch->visible = true; }
    for (int32 s = 0; s < 2; ++s) {
        const int32 y = ScreenInfo[s].position.y + ScreenInfo[s].center.y;
        if (y > 4528 || (!Zone->timer && y > 4192))
            sVersusCity[s] = true;
        else if (y < 4192)
            sVersusCity[s] = false;
        if (VersusInLift(s))
            continue;
        for (int32 l = 0; l < 4; ++l) RSDK.GetTileLayer(l)->drawGroup[s] = (l >= 2) == sVersusCity[s] ? 0 : DRAWGROUP_COUNT;
        RSDK.GetTileLayer(4)->drawGroup[s] = DRAWGROUP_COUNT;
    }
}

// Titanic Monarch: the crash test cars and the metal arms only started with player 1 on them
static void Versus_CrashTest_Update(void)
{
    RSDK_THIS(CrashTest);
    CrashTest_Update();
    if (globals->gameMode == MODE_COMPETITION && self->state == CrashTest_State_AwaitPlayer && (self->activePlayers & 2)) {
        self->active = ACTIVE_NORMAL;
        self->timer  = 40;
        self->state  = CrashTest_State_Rev;
        RSDK.PlaySfx(CrashTest->sfxTrafficLight, false, 255);
    }
}

static void Versus_MetalArm_Update(void)
{
    RSDK_THIS(MetalArm);
    MetalArm_Update();
    if (globals->gameMode != MODE_COMPETITION || !(self->stoodPlayers & 2))
        return;
    if (self->state == MetalArm_State_Idle) {
        self->moveTimer = 0;
        self->holdTimer = 0;
        self->active    = ACTIVE_NORMAL;
        self->state     = MetalArm_State_MoveToHold;
    }
    else if (self->state == MetalArm_State_Holding) {
        self->holdTimer = 0;
    }
}

// Metallic Madness 1: the see-saws throw the player into the background, a part of the map further down that the game draws at
// half the size behind the part it belongs to. One background, one place for it and one camera, player 1's, for the whole
// game: each screen has its own here. Nothing the game goes by may come from the drawing: a console can skip a picture.
#define FARPLANE_Y (3072) // from here down the map is background

static EntityFarPlane *VersusFarPlane(int32 x) // the one a place belongs to (each is straight above its background)
{
    EntityFarPlane *nearest = NULL;
    foreach_all(FarPlane, plane)
    {
        if (!nearest || abs(plane->position.x - x) < abs(nearest->position.x - x))
            nearest = plane;
    }
    return nearest;
}

static EntityFarPlane *VersusFarPlaneOn(int32 screen) // the one that screen has in sight
{
    const RSDKScreenInfo *view = &ScreenInfo[screen];
    foreach_all(FarPlane, plane)
    {
        if (abs(plane->position.x - TO_FIXED(view->position.x + view->center.x)) <= plane->updateRange.x + TO_FIXED(view->center.x)
            && abs(plane->position.y - TO_FIXED(view->position.y + view->center.y)) <= plane->updateRange.y + TO_FIXED(view->center.y))
            foreach_return plane;
    }
    return NULL;
}

static void VersusFarPlanePlaces(const EntityFarPlane *plane)
{
    FarPlane->originPos = plane->origin;
    FarPlane->position  = plane->position;
}

static void Versus_FarPlane_LateUpdate(void)
{
    RSDK_THIS(FarPlane);
    if (globals->gameMode != MODE_COMPETITION) {
        FarPlane_LateUpdate();
        return;
    }
    if (self->active == ACTIVE_ALWAYS) {
        FarPlane_SetupEntities();
        for (int32 i = 0; i < self->entityCount; ++i) { // (the see-saws tell which side they are on by their size, set when drawn)
            Entity *child = RSDK_GET_ENTITY_GEN(self->entitySlots[i]);
            child->drawFX |= FX_SCALE;
            child->scale.x = child->scale.y = 0x100;
        }
    }
    else if (self->active == ACTIVE_BOUNDS) {
        self->active = ACTIVE_NORMAL;
        FarPlane_SetEntityActivities(ACTIVE_NORMAL);
    }
    else if (!RSDK.CheckOnScreen(self, NULL)) {
        self->active = ACTIVE_BOUNDS;
        FarPlane_SetEntityActivities(ACTIVE_NEVER);
    }
}

static void Versus_FarPlane_Draw(void)
{
    RSDK_THIS(FarPlane);
    if (globals->gameMode != MODE_COMPETITION || SceneInfo->currentDrawGroup) {
        FarPlane_Draw();
        return;
    }
    if (!SceneInfo->currentScreenID)
        RSDK.AddDrawListRef(1, SceneInfo->entitySlot); // once: the list is the same for every screen
    if (VersusFarPlaneOn(SceneInfo->currentScreenID) != self)
        return;
    const RSDKScreenInfo *view = &ScreenInfo[SceneInfo->currentScreenID];
    const int32 x              = TO_FIXED(view->position.x + view->center.x);
    const int32 y              = TO_FIXED(view->position.y + view->center.y);
    FarPlane->screenPos.x      = (x + self->origin.x - self->position.x) & 0xFFFE0000;
    FarPlane->screenPos.y      = (y + self->origin.y - self->position.y) & 0xFFFE0000;
    FarPlane->worldPos.x       = self->position.x - ((self->position.x - x) >> 1) + 0x8000;
    FarPlane->worldPos.y       = self->position.y - ((self->position.y - y) >> 1) + 0x8000;
}

// What is in the background, to where the screen shows it, and back before the next screen
static struct {
    Vector2 *place, old;
} sVersusFar[0x280];
static int32 sVersusFarCount;
static void VersusFarMove(Vector2 *place, const EntityFarPlane *plane)
{
    if (sVersusFarCount >= (int32)(sizeof(sVersusFar) / sizeof(sVersusFar[0])))
        return;
    sVersusFar[sVersusFarCount].place = place;
    sVersusFar[sVersusFarCount++].old = *place;
    place->x = FarPlane->worldPos.x + ((place->x - plane->origin.x) >> 1);
    place->y = FarPlane->worldPos.y + ((place->y - plane->origin.y) >> 1);
}

static void Versus_FarPlane_Apply(void)
{
    sVersusFarCount             = 0;
    const EntityFarPlane *plane = VersusFarPlaneOn(SceneInfo->currentScreenID);
    if (!plane)
        return;
    for (int32 group = 1; group <= 2; ++group) {
        for (int32 i = 0; i < 0x200; ++i) {
            Entity *entity = RSDK.GetDrawListRef(group, i);
            if (!entity)
                break;
            if (entity->classID == FarPlane->classID)
                continue;
            VersusFarMove(&entity->position, plane);
            entity->drawFX |= FX_SCALE;
            entity->scale.x = entity->scale.y = 0x100;
        }
    }
    foreach_active(InvincibleStars, stars)
    {
        if (stars->drawGroup < 3) {
            stars->starOffset = 10;
            stars->drawFX     = FX_SCALE;
            stars->scale.x = stars->scale.y = 0x100;
            for (int32 i = 0; i < 8; ++i) VersusFarMove(&stars->starPos[i], plane);
        }
    }
    foreach_active(ImageTrail, trail)
    {
        if (trail->drawGroup < 3) {
            trail->scale.x = trail->scale.y = 0x100;
            VersusFarMove(&trail->currentPos, plane);
            for (int32 i = 0; i < 7; ++i) VersusFarMove(&trail->statePos[i], plane);
        }
    }
}

static void Versus_FarPlane_Remove(void)
{
    while (sVersusFarCount > 0) {
        --sVersusFarCount;
        *sVersusFar[sVersusFarCount].place = sVersusFar[sVersusFarCount].old;
    }
}

// On the way there and back: the game moves player 1's bottom limit, whoever it is
static void VersusFarTravel(void (*state)(void))
{
    EntityPlayer *self   = RSDK_GET_ENTITY(SceneInfo->entitySlot, Player);
    const int32 p        = self->playerID;
    const int32 boundary = Zone->deathBoundary[0];
    VersusFarPlanePlaces(VersusFarPlane(self->position.x));
    state();
    const int32 change     = Zone->deathBoundary[0] - boundary;
    Zone->deathBoundary[0] = boundary;
    Zone->deathBoundary[p] += change;
}
static void Versus_PlayerState_ToBG(void) { VersusFarTravel(PlaneSeeSaw_PlayerState_ToBG); }
static void Versus_PlayerState_ToFG(void) { VersusFarTravel(PlaneSeeSaw_PlayerState_ToFG); }

static void Versus_PlaneSeeSaw_Update(void)
{
    RSDK_THIS(PlaneSeeSaw);
    const bool32 versus = globals->gameMode == MODE_COMPETITION;
    if (versus)
        VersusFarPlanePlaces(VersusFarPlane(self->position.x));
    PlaneSeeSaw_Update();
    for (int32 p = 0; p < 2 && versus; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->state == PlaneSeeSaw_PlayerState_ToBG)
            player->state = Versus_PlayerState_ToBG;
        else if (player->state == PlaneSeeSaw_PlayerState_ToFG)
            player->state = Versus_PlayerState_ToFG;
    }
}

static void VersusFarPlanes(void)
{
    RSDK.ClearCameras(); // the game leaves player 1's only: nothing moved round player 2
    for (int32 s = 0; s < 2; ++s) {
        EntityCamera *camera = RSDK_GET_ENTITY(SLOT_CAMERA1 + s, Camera);
        RSDK.AddCamera(&camera->center, TO_FIXED(ScreenInfo[s].center.x), TO_FIXED(ScreenInfo[s].center.y), false);
        RSDK.GetTileLayer(FarPlane->layerID)->drawGroup[s]  = VersusFarPlaneOn(s) ? 0 : DRAWGROUP_COUNT;
        RSDK.GetTileLayer(Zone->fgLayer[0])->drawGroup[s] = 2;
        RSDK.GetTileLayer(Zone->fgLayer[1])->drawGroup[s] = 7;
    }
    RSDK.SetDrawGroupProperties(1, false, Versus_FarPlane_Apply);
    RSDK.SetDrawGroupProperties(3, false, Versus_FarPlane_Remove);

    // Who dies in there comes back out of it, and the swap monitor can take a player in or out: everything goes by the place
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID || !Player_CheckValidState(player) || player->state == Versus_PlayerState_ToBG
            || player->state == Versus_PlayerState_ToFG)
            continue;
        const bool32 far           = player->position.y > TO_FIXED(FARPLANE_Y);
        const bool32 deep          = Zone->deathBoundary[p] > TO_FIXED(FARPLANE_Y + 1024);
        const EntityFarPlane *plane = VersusFarPlane(player->position.x);
        if (far != deep)
            Zone->deathBoundary[p] += far ? TO_FIXED(2048) : -TO_FIXED(2048);
        if (player->camera) {
            player->camera->targetMoveVel.x = far ? plane->position.x - plane->origin.x : 0;
            player->camera->targetMoveVel.y = far ? plane->position.y - plane->origin.y : 0;
        }
        if (far == (player->drawGroup == 2) && far == !!(player->drawFX & FX_SCALE))
            continue;
        EntityShield *shield = RSDK_GET_ENTITY(Player->playerCount + p, Shield);
        player->drawGroup    = far ? 2 : Zone->playerDrawGroup[0];
        player->scale.x = player->scale.y = far ? 0x100 : 0x200;
        player->drawFX = far ? player->drawFX | FX_SCALE : player->drawFX & ~FX_SCALE;
        if (shield->classID == Shield->classID)
            shield->drawFX = far ? shield->drawFX | FX_SCALE : shield->drawFX & ~FX_SCALE;
    }
}

// Mirage Saloon 1, by Knuckles' way in (the other one is a ride on the Tornado, for one player). Up at the top the colours go
// from dusk to day, for everybody, when player 1 gets there. Each screen goes by its own player here, and back again when
// they come down (a player who dies, or the swap monitor). Palette 3 is dusk, 4 is day; 1 and 2 are the day's sparkle.
#define DAY_FADE (256)
static struct {
    int32 day[2]; // how far each screen is (0: dusk, DAY_FADE: day)
    uint8 begun, waves, sparkle;
} sVersusSaloon;

static void Versus_MSZ1_Background(void)
{
    const int32 day = sVersusSaloon.day[SceneInfo->currentScreenID & 1];
    if (day < DAY_FADE) {
        if (day)
            RSDK.SetLimitedFade(0, 3, 4, day, 128, 255);
        else
            RSDK.CopyPalette(3, 128, 0, 128, 128);
    }
    else {
        RSDK.CopyPalette(4, 128, 0, 128, 128);
        RSDK.SetLimitedFade(0, 1, 2, sVersusSaloon.sparkle, 204, 207);
    }
    const uint8 waves = day >= DAY_FADE; // the heat haze over the background
    if (waves != sVersusSaloon.waves) {
        sVersusSaloon.waves = waves;
        for (int32 i = 0; i < 0x400; ++i) MSZSetup->background1->deformationData[i] = waves ? MSZSetup->deformData[i & 0x1F] : 0;
    }
}

// The way up in the middle of the act is climbed or glided too: two springs for who cannot. The first, on the platform over
// the spikes, is stronger than any of the game's and goes all the way up; the second is for who falls back half way.
// Their slots are past the scene's.
#define SALOON_SPRING_X (6476)
static void VersusSaloonSprings(void)
{
    static const int16 springs[][2] = { { SALOON_SPRING_X, 3764 }, { 6508, 3480 } };
    for (int32 i = 0; i < 2; ++i) {
        EntitySpring *spring = RSDK_GET_ENTITY(RESERVE_ENTITY_COUNT + 2000 + i, Spring);
        RSDK.ResetEntity(spring, Spring->classID, NULL);
        spring->classID     = Spring->classID;
        spring->interaction = true;
        spring->type        = 1; // a red one that looks up
        spring->position.x  = TO_FIXED(springs[i][0]);
        spring->position.y  = TO_FIXED(springs[i][1]);
        Entity *current     = SceneInfo->entity;
        SceneInfo->entity   = (Entity *)spring;
        Spring_Create(NULL);
        if (!i)
            spring->velocity.y = -TO_FIXED(19);
        SceneInfo->entity = current;
    }
}

static void VersusSaloon(void)
{
    if (!sVersusSaloon.begun) {
        sVersusSaloon.begun = true;
        foreach_all(MSZSetup, setup) { destroyEntity(setup); } // the one that waits for player 1
        VersusSaloonSprings();
        RSDK.CopyPalette(4, 128, 1, 128, 128);
        RSDK.CopyPalette(4, 128, 2, 128, 128);
        RSDK.RotatePalette(2, 204, 207, false);
    }
    if (!(Zone->timer & 3)) {
        ++MSZSetup->background1->deformationOffset;
        RSDK.RotatePalette(3, 240, 243, false); // (the game turns palette 0's, which is written again for every screen)
        RSDK.RotatePalette(4, 240, 243, false);
    }
    const int32 sparkle = sVersusSaloon.sparkle + 6;
    if (sparkle > 255) {
        RSDK.RotatePalette(1, 204, 207, false);
        RSDK.RotatePalette(2, 204, 207, false);
    }
    sVersusSaloon.sparkle = sparkle;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID || !Player_CheckValidState(player))
            continue;
        // the gap over the first spring is a narrow one: off it, in the middle
        if (player->velocity.y < -TO_FIXED(18) && abs(player->position.x - TO_FIXED(SALOON_SPRING_X)) < TO_FIXED(32)
            && abs(player->position.y - TO_FIXED(3730)) < TO_FIXED(40))
            player->position.x = TO_FIXED(SALOON_SPRING_X);
        int32 *day = &sVersusSaloon.day[p];
        if (player->position.y < TO_FIXED(*day ? 1900 : 1600))
            *day = MIN(*day + 4, DAY_FADE);
        else
            *day = MAX(*day - 4, 0);
    }
}

static void Versus_PaintingEyes_Draw(void)
{
    if (globals->gameMode != MODE_COMPETITION)
        PaintingEyes_Draw();
    else
        VersusOwnScreen(PaintingEyes_Draw);
}

static struct {
    uint8 begun, dead[2];
} sVersusPlay;

// What is left of the last match, before a new one
static void VersusClear(void)
{
    memset(sVersusSize, 0, sizeof(sVersusSize));
    memset(sVersusLoops, 0, sizeof(sVersusLoops));
    memset(sVersusTwins, 0, sizeof(sVersusTwins));
    sVersusTwinsFound = false;
    memset(sVersusLoopShift, 0, sizeof(sVersusLoopShift));
    memset(sVersusSub, 0, sizeof(sVersusSub));
    memset(sVersusCity, 0, sizeof(sVersusCity));
    memset(&sVersusSaloon, 0, sizeof(sVersusSaloon));
    memset(&sVersusPlay, 0, sizeof(sVersusPlay));
}

static void VersusActs(void)
{
    // (one function for every mode: a class keeps it once it has it)
    if (SpikeCorridor && SpikeCorridor->classID)
        Port_SetDraw(SpikeCorridor->classID, Versus_SpikeCorridor_Draw);
    if (RPlaneShifter && RPlaneShifter->classID)
        Port_SetUpdate(RPlaneShifter->classID, Versus_RPlaneShifter_Update);
    if (WarpDoor && WarpDoor->classID) {
        Port_SetUpdate(WarpDoor->classID, Versus_WarpDoor_Update);
        Port_SetDraw(WarpDoor->classID, Versus_WarpDoor_Draw);
    }
    if (Hatch && Hatch->classID) {
        Port_SetUpdate(Hatch->classID, Versus_Hatch_Update);
        Port_SetDraw(Hatch->classID, Versus_Hatch_Draw);
    }
    if (Smog && Smog->classID) {
        Port_SetUpdate(Smog->classID, Versus_Smog_Update);
        Port_SetDraw(Smog->classID, Versus_Smog_Draw);
    }
    if (MonarchBG && MonarchBG->classID)
        Port_SetDraw(MonarchBG->classID, Versus_MonarchBG_Draw);
    if (CrashTest && CrashTest->classID)
        Port_SetUpdate(CrashTest->classID, Versus_CrashTest_Update);
    if (MetalArm && MetalArm->classID)
        Port_SetUpdate(MetalArm->classID, Versus_MetalArm_Update);
    if (PaintingEyes && PaintingEyes->classID)
        Port_SetDraw(PaintingEyes->classID, Versus_PaintingEyes_Draw);
    if (FarPlane && FarPlane->classID) {
        Port_SetLateUpdate(FarPlane->classID, Versus_FarPlane_LateUpdate);
        Port_SetDraw(FarPlane->classID, Versus_FarPlane_Draw);
        Port_SetUpdate(PlaneSeeSaw->classID, Versus_PlaneSeeSaw_Update);
    }
    if (!globals || globals->gameMode != MODE_COMPETITION || !Zone || !Zone->classID || !Player || !Player->classID)
        return;

    VersusGoals();
    if (LRZ1Setup && LRZ1Setup->classID)
        RSDK.SetDrawGroupProperties(0, false, Versus_LRZ1_Background);
    // Hydrocity 1's boss only goes away in Time Attack; it is past the goal, but it holds player 1's camera
    if (ScrewMobile && ScrewMobile->classID) {
        foreach_all(ScrewMobile, mobile) { destroyEntity(mobile); }
        foreach_all(DiveEggman, eggman) { destroyEntity(eggman); }
    }
    // Lava Reef 1: a drill holds player 1's camera round itself, whoever set it off
    if (RockDrill && RockDrill->classID) {
        foreach_all(RockDrill, drill) { drill->lockCamera = false; }
    }
    if (SizeLaser && SizeLaser->classID && StarPost && StarPost->classID)
        VersusSizes();

    uint8 back = 0; // who has just come back at a star post
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID)
            continue;
        const bool32 dead = player->state == Player_State_Death || player->state == Player_State_Drown;
        if (!dead && sVersusPlay.dead[p])
            back |= 1 << p;
        sVersusPlay.dead[p] = dead;
    }
    if (WarpDoor && WarpDoor->classID && WarpDoor->boundCount) {
        if (!sVersusPlay.begun && WarpDoor->hasSetupStartBounds) { // (the game's own only looks at player 1)
            sVersusPlay.begun = true;
            back |= 2;
        }
        for (int32 p = 0; p < 2; ++p) {
            if (back & (1 << p))
                VersusLimits(RSDK_GET_ENTITY(p, Player));
        }
    }
    if (PSZ1Setup && PSZ1Setup->classID) {
        RSDK.SetDrawGroupProperties(0, false, Versus_PSZ1_Background);
        VersusLoop();
    }
    if (Hatch && Hatch->classID && RSDK.CheckSceneFolder("OOZ2")) {
        RSDK.SetDrawGroupProperties(0, false, Versus_OOZ2_Background);
        RSDK.SetDrawGroupProperties(Zone->hudDrawGroup, false, Versus_OOZ2_Fade);
        VersusSubs(back);
    }
    if (TMZ1Setup && TMZ1Setup->classID && RSDK.CheckSceneFolder("TMZ1")) {
        RSDK.SetDrawGroupProperties(0, false, Versus_TMZ1_Background);
        VersusCity();
    }
    if (FarPlane && FarPlane->classID && FarPlane->layerID != (uint16)-1)
        VersusFarPlanes();
    if (MSZSetup && MSZSetup->classID && RSDK.CheckSceneFolder("MSZ") && !Zone->actID) {
        RSDK.SetDrawGroupProperties(0, false, Versus_MSZ1_Background);
        VersusSaloon();
    }

    if (PortGame_netMatch && PortGame_endlessLives) {
        for (int32 p = 0; p < 2; ++p) {
            EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
            if (player->classID == Player->classID)
                player->lives = 99;
        }
    }
}

// EXTRAS > HIDDEN MONITORS: some acts hide item boxes near the goal, out of sight until the falling signpost lands on them
// (SignPost_State_Falling). Drawn half transparent, as the game's own editor does. They are buried in the floor, which most
// zones have in FG High, over the objects: they are drawn after it (in Lava Reef, after the rock piles that cover its
// floor). Only the drawing changes.
int PortGame_hiddenBoxes = 0;
static void Port_ItemBox_Draw(void)
{
    RSDK_THIS(ItemBox);
    if (!self->hidden) {
        ItemBox_Draw();
        return;
    }
    const int32 drawGroup = LRZRockPile && LRZRockPile->classID ? Zone->playerDrawGroup[1] : Zone->objectDrawGroup[1];
    if (SceneInfo->currentDrawGroup < drawGroup) {
        RSDK.AddDrawListRef(drawGroup, SceneInfo->entitySlot);
        return;
    }
    const int32 inkEffect = self->inkEffect, alpha = self->alpha, drawFX = self->drawFX;
    Vector2 contentsPos = self->position;
    contentsPos.y += self->direction == FLIP_NONE ? -TO_FIXED(3) : TO_FIXED(3);
    self->inkEffect = INK_ALPHA;
    self->alpha     = 0x80;
    self->drawFX    = FX_FLIP;
    RSDK.DrawSprite(&self->boxAnimator, NULL, false);
    RSDK.DrawSprite(&self->contentsAnimator, &contentsPos, false);
    self->inkEffect = inkEffect;
    self->alpha     = alpha;
    self->drawFX    = drawFX;
}

static void HiddenBoxes(void)
{
    if (ItemBox && ItemBox->classID) // (not in a netplay match: one console's option)
        Port_SetDraw(ItemBox->classID, PortGame_hiddenBoxes && !PortGame_netMatch ? Port_ItemBox_Draw : ItemBox_Draw);
}

void PortGame_LookAt(int x, int y)
{
    if (!Camera || !Camera->classID || !Zone)
        return;
    EntityCamera *camera = RSDK_GET_ENTITY(SLOT_CAMERA1, Camera);
    camera->state      = StateMachine_None;
    camera->target     = NULL;
    camera->position.x = x;
    camera->position.y = y;
    Zone->cameraBoundsL[0] = camera->boundsL = 0;
    Zone->cameraBoundsT[0] = camera->boundsT = 0;
    Zone->cameraBoundsR[0] = camera->boundsR = 0x7FFF;
    Zone->cameraBoundsB[0] = camera->boundsB = 0x7FFF;
}

// OPTIONS > CAMERA, AHEAD: each camera that follows a player looks ahead of him, by Camera.lookPos.x, which the game
// adds to the screen's position (Camera_SetCameraBounds) before clamping it to the stage's bounds and uses for nothing
// else. The look-ahead grows with the player's speed on the ground once he has kept a speed over kFrom for kHold
// frames in one direction, eases towards its target (a sixteenth of the way a frame, at most kStep), and stays as it
// is in the air (a jump or a spring does not swing the view). Below kFrom, turning round, out of the follow states
// (bosses, cutscenes, map view) or with the option off, it eases back to 0. Nothing is touched while it rests at 0.
static void CameraAhead(void)
{
    enum { MAX_SCREENS = 4, kHold = 24 };
    static const int32 kFrom = TO_FIXED(3), kFull = TO_FIXED(7), kMax = TO_FIXED(96), kStep = 0x18000, kMinStep = 0x4000;
    static int32 cur[MAX_SCREENS];    // the look-ahead, 16.16
    static int32 target[MAX_SCREENS]; // where it goes
    static int32 wrote[MAX_SCREENS];  // the lookPos.x written last (a new camera, after a load, starts from its own)
    static int held[MAX_SCREENS];     // frames over kFrom in one direction (sign = the direction)

    if (!Camera || !Camera->classID || !Player || !Player->classID)
        return;
    if (PortGame_netMatch) // an option of one console, and it moves what is in range: the game's own camera in a match
        return;
    foreach_all(Camera, camera)
    {
        const int s = camera->screenID;
        if (s < 0 || s >= MAX_SCREENS)
            continue;
        if (camera->lookPos.x != wrote[s]) { // not ours: a new camera or the game set it
            cur[s] = TO_FIXED(camera->lookPos.x);
            target[s] = 0;
            held[s]   = 0;
        }
        EntityPlayer *p = (EntityPlayer *)camera->target;
        const bool32 follows = camera->state == Camera_State_FollowXY || camera->state == Camera_State_FollowX;
        if (!PortGame_cameraAhead || !follows || !p || p->classID != Player->classID) {
            target[s] = 0;
            held[s]   = 0;
        }
        else if (p->onGround) {
            const int32 v = p->velocity.x, speed = v < 0 ? -v : v;
            if (speed < kFrom) {
                held[s]   = 0;
                target[s] = 0;
            }
            else {
                const int dir = v < 0 ? -1 : 1;
                if (held[s] * dir < 0) { // turned round
                    held[s]   = 0;
                    target[s] = 0;
                }
                if (held[s] * dir < kHold)
                    held[s] += dir;
                else {
                    const int32 a = speed >= kFull ? kMax : (int32)((long long)kMax * (speed - kFrom) / (kFull - kFrom));
                    target[s]     = dir * a;
                }
            }
        }
        if (!cur[s] && !target[s]) {
            wrote[s] = camera->lookPos.x;
            continue;
        }
        int32 d = target[s] - cur[s], step = d / 16;
        const int32 ad = d < 0 ? -d : d;
        if (step > kStep)
            step = kStep;
        else if (step < -kStep)
            step = -kStep;
        else if (step > -kMinStep && step < kMinStep)
            step = ad < kMinStep ? d : (d < 0 ? -kMinStep : kMinStep);
        cur[s] += step;
        camera->lookPos.x = FROM_FIXED(cur[s] + (cur[s] < 0 ? -0x8000 : 0x8000));
        wrote[s]          = camera->lookPos.x;
    }
}

#if MANIA_USE_PLUS
// Special Stages: Plus left a debug key in, UFO_HUD_Update raises the speed level when Y (the 3DS's X, the Vita's
// triangle) is pressed. It works here only with EXTRAS > SPECIAL SPEED (issue #43) or the game's own
// Debug Mode on; otherwise the press is hidden from that Update, its only reader (issue #40: pressed without meaning to).
int PortGame_ssSpeed = 0;
static void Port_UFO_HUD_Update(void)
{
    const bool32 press = ControllerInfo->keyY.press;
    // (not in a netplay match: one console's option)
    if ((!PortGame_ssSpeed || PortGame_netMatch) && !(globals->medalMods & MEDAL_DEBUGMODE))
        ControllerInfo->keyY.press = false;
    UFO_HUD_Update();
    ControllerInfo->keyY.press = press;
}
#endif

#if MANIA_USE_PLUS
// The main menu's Options without VIDEO: the port says it is a PC, so that button opened the PC's settings (window size,
// vsync...), none of which does anything here, screen filters included (issues #37 and #38). The other four buttons
// move up one place each, into two rows of two. Done once a menu load, when the menu has set its buttons up.
static void RemoveVideoOptions(void)
{
    if (!OptionsMenu || !OptionsMenu->classID || !OptionsMenu->optionsControl)
        return;
    EntityUIControl *control = OptionsMenu->optionsControl;
    if (control->classID != UIControl->classID || control->buttonCount != 5)
        return;
    EntityUIButton *video = control->buttons[0];
    if (!video || video->actionCB != OptionsMenu_VideoMenuButton_ActionCB)
        return;
    Vector2 place = video->position;
    for (int32 i = 1; i < 5; ++i) {
        EntityUIButton *button = control->buttons[i];
        const Vector2 next     = button->position;
        button->position       = place;
        place                  = next;
        control->buttons[i - 1] = button;
    }
    // buttons[4] stays as DATA too, past the count: OptionsMenu_MenuSetupCB turns DATA on and off through it
    control->buttonCount = 4;
    control->rowCount    = 2;
    RSDK.ResetEntity(video, TYPE_BLANK, NULL);
}

// Competition and Mean Bean Machine's 2P mode wait for a second controller to join: without one there was no way on but
// back (issue #45). Choosing them says so instead, in the game's own dialog. The buttons' callbacks are taken over once
// a menu load; they go on to the game's own when there is a second controller (a PS TV can have one).
static bool32 NoSecondPad(void)
{
    if (Port_HasSecondPad())
        return false;
    // in the order of LANGUAGE_*; the others see the English one; capitals, as the game's own notices
    static const uint16 *const texts[] = {
#define TEXT(t) (const uint16 *)(t)
        TEXT(u"THIS MODE NEEDS A SECOND CONTROLLER,\nWHICH THIS CONSOLE DOES NOT HAVE."),
        TEXT(u"CE MODE DEMANDE\nUNE DEUXI\u00C8ME MANETTE,\nQUE CETTE CONSOLE N'A PAS."),
        TEXT(u"QUESTA MODALIT\u00C0 RICHIEDE\nUN SECONDO CONTROLLER,\nCHE QUESTA CONSOLE NON HA."),
        TEXT(u"DIESER MODUS BRAUCHT\nEINEN ZWEITEN CONTROLLER,\nDEN DIESE KONSOLE NICHT HAT."),
        TEXT(u"ESTE MODO NECESITA UN SEGUNDO MANDO,\nQUE ESTA CONSOLA NO TIENE."),
        TEXT(u"\u3053\u306E\u30E2\u30FC\u30C9\u306B\u306F\n2\u3064\u3081\u306E\u30B3\u30F3\u30C8\u30ED\u30FC\u30E9\u30FC\u304C\u5FC5\u8981\u3067\u3059\u304C\u3001\n\u3053\u306E\u672C\u4F53\u3067\u306F\u4F7F\u3048\u307E\u305B\u3093\u3002"),
#undef TEXT
    };
    const uint16 *text = texts[Localization->language >= 0 && Localization->language < 6 ? Localization->language : 0];
    int32 length       = 0;
    while (text[length]) ++length;
    String message;
    INIT_STRING(message);
    RSDK.InitString(&message, "", length + 1);
    for (int32 i = 0; i < length; ++i) message.chars[i] = text[i];
    message.length = length;
    UIDialog_CreateDialogOk(&message, StateMachine_None, true);
    return true;
}

static bool32 TwoPlayerButton(EntityUIButton *button)
{
    if (button->actionCB == MainMenu_MenuButton_ActionCB && button->frameID == 2) // Competition
        return true;
    EntityUIButton *choice = UIButton_GetChoicePtr(button, button->selection);
    return choice && choice->classID == UIChoice->classID && ((EntityUIChoice *)choice)->actionCB == ExtrasMenu_Puyo_vs2P_ActionCB;
}

static void ButtonTouched(void)
{
    RSDK_THIS(UIButton);
    if (!TwoPlayerButton(self) || !NoSecondPad())
        UIButton_SelectedCB();
}

// With the A button UIButton_ProcessButtonCB calls UIButton_SelectedCB itself, not the button's own.
static void ButtonKeys(void)
{
    RSDK_THIS(UIButton);
    const bool32 moves = UIControl->anyUpPress || UIControl->anyDownPress || UIControl->anyLeftPress || UIControl->anyRightPress;
    if (!UIControl->anyConfirmPress || moves || self->disabled || !TwoPlayerButton(self) || !NoSecondPad())
        UIButton_ProcessButtonCB();
}

static void TwoPlayerNotice(void)
{
    if (!UIButton || !UIButton->classID || !UIDialog || !UIDialog->classID)
        return;
    foreach_all(UIButton, button)
    {
        if (button->selectedCB == UIButton_SelectedCB)
            button->selectedCB = ButtonTouched;
        if (button->processButtonCB == UIButton_ProcessButtonCB)
            button->processButtonCB = ButtonKeys;
    }
}
#endif

// Options > Controls shows the console in the player's hands, its own model (issue #39), not a Switch (3DS) or a PS4 pad (Vita). The
// picture's frame points at our drawing (PadArt.cpp), and the five labels move so that the end of each one's pointer lies
// on its button, as in the game's own pads. Done once a menu load, told by the frame's size (every load reads the frames
// again), and at a language change: a long text ends beside the console instead of over it.
static void PadArtScreen(void)
{
    if (!UIPicture || !UIPicture->classID || !UIButtonLabel || !UIButtonLabel->classID || !UIWidgets || !UIWidgets->classID || !OptionsMenu
        || !OptionsMenu->classID)
        return;
    // By UIButtonLabel's type (look up, jump, move, jump, crouch), from the middle of the menu's screen: the place of the
    // pointer, and how many lines its slanted end loses (the 3DS's D-pad is small and close to the panel's bottom).
#if PAD_ART_VITA
    EntityUIControl *control        = OptionsMenu->controlsControl_PS4;
    const int32 frameID             = 0;
    const int32 pictureX            = 22;
    const int32 textEnd             = -79;
    static const int16 places[5][3] = { { -149, -2, 0 }, { 145, 1, 0 }, { -129, 16, 0 }, { 143, 28, 0 }, { -172, 35, 0 } };
#else
    EntityUIControl *control        = OptionsMenu->controlsControl_NX;
    const int32 frameID             = 2;
    const int32 pictureX            = 34;
    const int16 *middle             = PadArtCentres(); // of the D-pad and of the face buttons, in this model's picture
    const int32 padX = pictureX - PAD_ART_W / 2 + middle[0], padY = 32 - PAD_ART_H / 2 + middle[1];
    const int32 faceX = pictureX - PAD_ART_W / 2 + middle[2], faceY = 32 - PAD_ART_H / 2 + middle[3];
    const int32 textEnd      = padX - 17;
    const int16 places[5][3] = {
        { padX - 82, padY - 18, 0 }, { faceX + 36, faceY - 14, 0 }, { padX - 61, padY - 1, 2 }, { faceX + 35, faceY + 12, 0 }, { padX - 102, padY + 14, 4 }
    };
#endif
    static const int16 pivots[5] = { -14, -31, -9, -37, -10 }; // the pointers' own, in UI/ButtonLabel.bin
    static uint16 textFrames;
    SpriteFrame *frame = RSDK.GetFrame(UIPicture->aniFrames, 1, frameID);
    if (!control || control->classID != UIControl->classID || !frame)
        return;
    const bool32 loaded = frame->width != PAD_ART_W || frame->height != PAD_ART_H;
    if (!loaded && textFrames == UIWidgets->textFrames)
        return;
    textFrames = UIWidgets->textFrames;
    if (loaded) {
        frame->sprX   = PAD_ART_X;
        frame->sprY   = PAD_ART_Y;
        frame->width  = PAD_ART_W;
        frame->height = PAD_ART_H;
        frame->pivotX = -(PAD_ART_W / 2);
        frame->pivotY = -(PAD_ART_H / 2);
        foreach_all(UIPicture, picture)
        {
            if (picture->listID == 1 && picture->frameID == frameID && UIControl_ContainsPos(control, &picture->position))
                picture->position.x = control->startPos.x + TO_FIXED(pictureX);
        }
    }
    foreach_all(UIButtonLabel, label)
    {
        if (label->type >= 5 || !UIControl_ContainsPos(control, &label->position))
            continue;
        const int16 *place      = places[label->type];
        SpriteFrame *pointer    = RSDK.GetFrame(UIButtonLabel->aniFrames, 0, label->type);
        const SpriteFrame *text = RSDK.GetFrame(textFrames, label->listID, label->frameID);
        if (!pointer || !text)
            continue;
        // The text and its pointer share the label's place: the pointer's pivot takes the text's move back
        int32 x = place[0];
        if (x < 0 && x + text->width > textEnd)
            x = textEnd - text->width;
        pointer->pivotX = pivots[label->type] + place[0] - x;
        if (loaded) {
            pointer->sprY += place[2];
            pointer->pivotY += place[2];
            pointer->height -= place[2];
        }
        label->position.x = control->startPos.x + TO_FIXED(x);
        label->position.y = control->startPos.y + TO_FIXED(place[1]);
    }
}

// The prompts of START and SELECT, in the menus (UIButtonPrompt) and in play (the HUD's, at the end of a time attack), show
// those buttons (issue #50) and not the ones of the console the port passes for: + and -, OPTIONS and SHARE. The frames
// point at our drawings (PadArt.cpp); every load reads the frames again, so it is told by their size.
static void KeyPrompts(uint16 aniFrames)
{
#if PAD_ART_VITA
    const int32 type = UIBUTTONPROMPT_PS4;
#else
    const int32 type = UIBUTTONPROMPT_SWITCH;
#endif
    for (int32 i = 0; i < 2; ++i) {
        const int32 width  = i ? PAD_SELECT_W : PAD_START_W;
        SpriteFrame *frame = RSDK.GetFrame(aniFrames, type, 4 + i);
        if (!frame || (frame->width == width && frame->height == PAD_KEYS_H))
            continue;
        frame->sprX   = PAD_KEYS_X;
        frame->sprY   = PAD_KEYS_Y + i * (PAD_KEYS_H + 1);
        frame->width  = width;
        frame->height = PAD_KEYS_H;
        frame->pivotX = -(width / 2);
        frame->pivotY = -(PAD_KEYS_H / 2);
    }
}

#if PORT_TALL_SCREEN
void PortGame_TallScreen(void); // Dev/Vita/TallScreen.c
#endif

// The two achievements of the Blue Spheres medallions. BSS_Setup_HandleSteppedObjects asks for all 32 and for a count of
// 31 at once, after GameProgress_GiveMedal already counted the last one, so it never gives them. Asked here for as long
// as they are not given: a save that already has the medallions gets them too. The engine ignores the ones already got.
static void MedalAchievements(void)
{
    static bool32 given[2]; // this session: gold, silver
    if ((given[0] && given[1]) || !globals || globals->saveLoaded != STATUS_OK || API_GetNoSave() || !API_GetAchievementsEnabled())
        return;
    ProgressRAM *progress = GameProgress_GetProgressRAM();
    if (!given[0] && progress->goldMedalCount >= GAMEPROGRESS_MEDAL_COUNT) {
        API_UnlockAchievement(&achievementList[ACH_GOLD_MEDAL]);
        given[0] = true;
    }
    if (!given[1] && progress->silverMedalCount >= GAMEPROGRESS_MEDAL_COUNT) {
        API_UnlockAchievement(&achievementList[ACH_SILVER_MEDAL]);
        given[1] = true;
    }
}

// ---- Press Garden's paper rollers (PaperRoller.c). The paper is six rows of up to 64 short lines, the same two curves
// three times, and the game worked every point of them out twice: 1.4 ms a frame on the Old 3DS, for rollers out of sight
// too. Here each point is worked out once, and only for a paper on the screen. The lines are the same; nothing but lines
// is drawn, and no variable of the game changes.
static void Fast_PaperRoller_Curve(Vector2 *pts, int32 count, int32 startX, int32 startY, int32 endX, int32 endY, Vector2 deform)
{
    RSDK_THIS(PaperRoller);
    const int32 moveX = (endX - startX) / count, moveY = (endY - startY) / count;
    if (!deform.y) {
        for (int32 i = 0; i <= count; ++i, startX += moveX, startY += moveY) pts[i].x = startX, pts[i].y = startY;
        return;
    }
    const int32 sinA = RSDK.Sin256(self->angle), cosA = RSDK.Cos256(self->angle);
    const int32 sinN = RSDK.Sin256(-self->angle & 0xFF), cosN = RSDK.Cos256(-self->angle & 0xFF);
    const int32 half   = self->length << 15;
    const int32 right  = abs(half - deform.x), left = abs(half + deform.x);
    const int32 rightN = right >> 16, leftN = left >> 16, deformY = deform.y >> 8;
    for (int32 i = 0; i <= count; ++i, startX += moveX, startY += moveY) {
        const int32 dx = (startX - self->position.x) >> 8, dy = (startY - self->position.y) >> 8;
        const int32 ax = dy * sinA + dx * cosA, ay = dy * cosA - dx * sinA;
        int32 lenY     = 0;
        if (ax >= deform.x) {
            if (rightN > 0)
                lenY = deformY * ((right + deform.x - ax) >> 8) / rightN;
        }
        else if (leftN > 0)
            lenY = deformY * ((half + ax) >> 8) / leftN;
        const int32 ox = ax >> 8, oy = (lenY + ay) >> 8;
        pts[i].x       = self->position.x + oy * sinN + ox * cosN;
        pts[i].y       = self->position.y - ox * sinN + oy * cosN;
    }
}

static void Fast_PaperRoller_Lines(const Vector2 *pts, int32 count, int32 offsetX, int32 offsetY, const color *fixed)
{
    RSDK_THIS(PaperRoller);
    const RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
    const int32 x1 = screen->position.x - 4, x2 = screen->position.x + screen->size.x + 4;
    const int32 y1 = screen->position.y - 4, y2 = screen->position.y + screen->size.y + 4;
    int32 id = (Zone->timer + (self->direction ? 0 : count - 1)) % count;
    for (int32 i = 0; i < count; ++i) {
        const Vector2 a = pts[i], b = pts[i + 1];
        const int32 ax = FROM_FIXED(a.x), ay = FROM_FIXED(a.y), bx = FROM_FIXED(b.x), by = FROM_FIXED(b.y);
        if (!((ax < x1 && bx < x1) || (ax > x2 && bx > x2) || (ay < y1 && by < y1) || (ay > y2 && by > y2)))
            RSDK.DrawLine(offsetX + a.x, offsetY + a.y, offsetX + b.x, offsetY + b.y, fixed ? *fixed : PaperRoller->colors[id], 0x7F, INK_NONE, false);
        if (self->direction)
            id = id + 1 == count ? 0 : id + 1;
        else
            id = id ? id - 1 : count - 1;
    }
}

int PortGame_slowPaper; // SITE SET slowpaper 1: the game's own drawing, to compare

static void Fast_PaperRoller_Draw(void)
{
    RSDK_THIS(PaperRoller);
    const int32 count = self->length / 4 + (self->length % 4 > 0);
    if (count > 64 || Zone->timer < 0 || PortGame_slowPaper) {
        PaperRoller_Draw();
        return;
    }
    if (count > 0 && !Port_DrawMuted()) {
        const int32 armX = (RSDK.Cos256(self->angle) << 7) * self->length, armY = (RSDK.Sin256(self->angle) << 7) * self->length;
        const int32 upX = 0x1800 * RSDK.Cos256(self->angle - 64), upY = 0x1800 * RSDK.Sin256(self->angle - 64);
        const int32 downX = 0x1800 * RSDK.Cos256(self->angle + 64), downY = 0x1800 * RSDK.Sin256(self->angle + 64);
        const int32 x1 = self->position.x - armX, y1 = self->position.y - armY, x2 = self->position.x + armX, y2 = self->position.y + armY;

        // Out of sight whole: its length either way, the rollers and how far the players push the paper
        const RSDKScreenInfo *screen = &ScreenInfo[SceneInfo->currentScreenID];
        const int32 reach = 64 + (MAX(abs(self->deformPosTop.y), abs(self->deformPosBottom.y)) >> 16);
        const int32 rx = (abs(armX) >> 16) + reach, ry = (abs(armY) >> 16) + reach;
        const int32 px = FROM_FIXED(self->position.x) - screen->position.x, py = FROM_FIXED(self->position.y) - screen->position.y;
        if (px + rx >= 0 && px - rx <= screen->size.x && py + ry >= 0 && py - ry <= screen->size.y) {
            static Vector2 top[65], bottom[65];
            Fast_PaperRoller_Curve(top, count, x1 + upX, y1 + upY, x2 + upX, y2 + upY, self->deformPosTop);
            Fast_PaperRoller_Curve(bottom, count, x2 + downX, y2 + downY, x1 + downX, y1 + downY, self->deformPosBottom);

            int32 angle = self->angle + 32;
            if (angle < 0)
                angle = ((-1 - (self->angle + 32)) & 0xFFFFFF00) + self->angle + 288;
            int32 ox = 0, oy = 0;
            switch (angle >> 6) {
                case 0: oy = 0x10000; break;
                case 1: ox = -0x10000; break;
                case 2: oy = -0x10000; break;
                case 3: ox = 0x10000; break;
            }
            const color edge = 0xD0B898;
            for (int32 row = 0; row < 3; ++row) {
                Fast_PaperRoller_Lines(top, count, ox * row, oy * row, row == 2 ? &edge : NULL);
                Fast_PaperRoller_Lines(bottom, count, -ox * row, -oy * row, row == 2 ? &edge : NULL);
            }
        }
    }
    PaperRoller_DrawRollers(); // (sprites: they also tell the game whether it is on the screen)
}

void PortGame_Tick(void)
{
#ifdef __3DS__
    if (PaperRoller && PaperRoller->classID)
        Port_SetDraw(PaperRoller->classID, Fast_PaperRoller_Draw);
#endif
    MedalAchievements();
    HeavyShinobiFixes();
    WeatherMobileFix();
    VersusActs();
    HiddenBoxes();
    CameraAhead();
#if MANIA_USE_PLUS
    if (UFO_HUD && UFO_HUD->classID)
        Port_SetUpdate(UFO_HUD->classID, Port_UFO_HUD_Update);
    RemoveVideoOptions();
    TwoPlayerNotice();
#endif
    PadArtScreen();
    if (UIButtonPrompt && UIButtonPrompt->classID)
        KeyPrompts(UIButtonPrompt->aniFrames);
    if (HUD && HUD->classID)
        KeyPrompts(HUD->superButtonFrames);
#if PORT_TALL_SCREEN
    PortGame_TallScreen(); // the scanline callbacks for screens taller than 240 lines
#endif
    if (!UICreditsText || !UICreditsText->classID)
        return;
    for (int i = 0; i < ENTITY_COUNT; ++i) {
        EntityUICreditsText *label = RSDK_GET_ENTITY(i, UICreditsText);
        if (label->classID == UICreditsText->classID && label->state == UICreditsText_State_FadeOut && label->alpha <= 0)
            RSDK.ResetEntity(label, TYPE_BLANK, NULL);
    }
}

void PortGame_SceneMode(const char *category)
{
    if (!globals)
        return;
    if (!strcmp(category, "Mania Mode"))
        globals->gameMode = MODE_MANIA;
#if MANIA_USE_PLUS
    else if (!strcmp(category, "Encore Mode"))
        globals->gameMode = MODE_ENCORE;
#endif
}

void PortGame_Character(int id)
{
    // The game's own choice (a save loaded, a menu) and the last character written here: back to DEFAULT, player 1
    // returns to the game's choice. globals->playerID differing from what was written means the game chose anew.
    static int sGameChoice, sWritten;
    if (!globals)
        return;
#if MANIA_USE_PLUS
    if (globals->gameMode != MODE_MANIA)
        return;
    if (id > ID_KNUCKLES && !API.CheckDLC(DLC_PLUS)) // Mighty and Ray: Plus only
        id = 0;
#else
    if (globals->gameMode != MODE_MANIA && globals->gameMode != MODE_NOSAVE)
        return;
    if (id > ID_KNUCKLES)
        id = 0;
#endif
    const int current = globals->playerID & 0xFF;
    if (current != sWritten)
        sGameChoice = current;
    if (!id && !sWritten)
        return; // nothing changed here, nothing to undo
    const int want = id ? id : sGameChoice;
    if (!want)
        return;
    globals->playerID = (globals->playerID & ~0xFF) | want;
    sWritten          = want;

    if (!Player || !Player->classID || SceneInfo->state != ENGINESTATE_REGULAR)
        return;
    EntityPlayer *p = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
    if (p->classID != Player->classID || p->stateInput != Player_Input_P1)
        return;
    if (p->characterID != want) {
        if (p->state == Player_State_Death || p->state == Player_State_Drown || p->animator.animationID == ANI_TRANSFORM)
            return;
        Player_ChangeCharacter(p, want);
    }
    if (!id)
        sWritten = 0; // back to the game's choice, in play too: done
}

void PortGame_AirJump(int on)
{
    if (!on || !Player || !Player->classID || SceneInfo->state != ENGINESTATE_REGULAR)
        return;
    EntityPlayer *p = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
    if (p->classID != Player->classID || p->stateInput != Player_Input_P1 || p->onGround)
        return;
    if (p->state == Player_State_Death || p->state == Player_State_Drown || p->state == Player_State_Hurt)
        return;
    // The 3DS Y button (the game's X, one of the three jump buttons) held: keep rising
    if (ControllerInfo[p->controllerID].keyX.down && p->velocity.y > -0x60000)
        p->velocity.y = -0x60000;
}

// One bit per entity slot: that slot's box was already reported (or found open). Cleared again when the slot holds a
// closed box, so a box restored by a checkpoint counts anew when it is opened again.
static uint8 sBoxKnown[ENTITY_COUNT / 8 + 1];

int PortGame_PollItems(int *types, int max, int reset)
{
    if (reset)
        memset(sBoxKnown, 0, sizeof(sBoxKnown));
    if (!ItemBox || !ItemBox->classID)
        return 0;
    int n = 0;
    foreach_all(ItemBox, box)
    {
        const int slot  = RSDK.GetEntitySlot(box);
        const uint8 bit = 1 << (slot & 7);
        // The contents are given at the end of ItemBox_State_Break (a random box has its type by then)
        const bool32 opened = box->state == ItemBox_State_IconFinish || box->state == ItemBox_State_Broken;
        if (!opened)
            sBoxKnown[slot >> 3] &= ~bit;
        else if (!(sBoxKnown[slot >> 3] & bit)) {
            sBoxKnown[slot >> 3] |= bit;
#if MANIA_USE_PLUS
            if (box->type == ITEMBOX_STOCK) // Encore's character boxes: no contents icon
                continue;
#endif
            if (!reset && n < max)
                types[n++] = box->type;
        }
    }
    return n;
}

// ---------------------------------------------------------------- netplay (GameInfo.h, Net/NetPlay.cpp)

#undef time // the Makefile gives the game Port_GameTime in its place
#include <stddef.h>
#include <time.h>

int PortGame_netMatch;
int PortGame_netPlayer;
unsigned PortGame_netTime;

time_t Port_GameTime(time_t *out)
{
    const time_t now = PortGame_netMatch ? (time_t)PortGame_netTime : time(NULL);
    if (out)
        *out = now;
    return now;
}

// The game's variables but the 4 MB of the Time Attack replays, which a match does not touch. Nearly all zeros: kept as
// the words that are not.
typedef struct {
    int32 count;
    int32 *words; // place, value
} NetVars;
static NetVars netBoot, netMine;

#define NET_WORDS ((int32)(sizeof(GlobalVariables) / sizeof(int32)))
#if MANIA_USE_PLUS
#define NET_SKIP_FROM ((int32)(offsetof(GlobalVariables, replayWriteBuffer) / sizeof(int32)))
#define NET_SKIP_TO   ((int32)(offsetof(GlobalVariables, replayTableID) / sizeof(int32)))
#else
#define NET_SKIP_FROM NET_WORDS
#define NET_SKIP_TO   NET_WORDS
#endif

static int NetKeep(NetVars *v)
{
    const int32 *g = (const int32 *)globals;
    int32 n        = 0;
    for (int32 i = 0; i < NET_WORDS; ++i) {
        if (i == NET_SKIP_FROM)
            i = NET_SKIP_TO;
        if (i < NET_WORDS && g[i])
            ++n;
    }
    free(v->words);
    v->count = 0;
    v->words = (int32 *)malloc((size_t)(n + 1) * 2 * sizeof(int32));
    if (!v->words)
        return 0;
    for (int32 i = 0; i < NET_WORDS; ++i) {
        if (i == NET_SKIP_FROM)
            i = NET_SKIP_TO;
        if (i < NET_WORDS && g[i]) {
            v->words[v->count * 2]     = i;
            v->words[v->count * 2 + 1] = g[i];
            ++v->count;
        }
    }
    return 1;
}

static void NetPut(const NetVars *v)
{
    int32 *g = (int32 *)globals;
    memset(g, 0, (size_t)NET_SKIP_FROM * sizeof(int32));
    if (NET_SKIP_TO < NET_WORDS)
        memset(g + NET_SKIP_TO, 0, (size_t)(NET_WORDS - NET_SKIP_TO) * sizeof(int32));
    for (int32 i = 0; i < v->count; ++i) g[v->words[i * 2]] = v->words[i * 2 + 1];
}

void PortGame_NetBoot(void)
{
    if (globals)
        NetKeep(&netBoot);
}

int PortGame_NetBackup(void) { return globals && netBoot.words && NetKeep(&netMine); }

void PortGame_NetRestore(void)
{
    if (!netMine.words)
        return;
    NetPut(&netMine);
    free(netMine.words);
    netMine.words = NULL;
    netMine.count = 0;
}

void PortGame_NetBegin(const PortNetStart *s)
{
    NetPut(&netBoot);
    VersusClear();
    PortGame_endlessLives = s->versus && !s->lives;
    globals->saveSlotID = NO_SAVE_SLOT;
    globals->medalMods  = 0;
    globals->continues  = 0;
    globals->playerID   = s->character[0] | s->character[1] << 8;
    globals->itemMode   = ITEMS_FIXED;
#if MANIA_USE_PLUS
    globals->lastHasPlus    = s->plus; // else the game thinks the DLC was just bought (or lost) and says so
    globals->hasPlusInitial = s->plus;
    globals->characterFlags = 0;
    globals->stock          = 0;
#endif
    EntityCompetitionSession *session = CompetitionSession_GetSession();
    if (s->versus) {
        // CompetitionMenu_RulesButton_ActionCB and CompetitionMenu_StartMatch, without the menu
        globals->gameMode    = MODE_COMPETITION;
        globals->itemMode    = s->items;
        session->inMatch     = true;
        session->playerCount = 2;
        session->matchCount  = 1;
        session->itemMode    = s->items;
        session->zoneID      = s->zone;
        session->actID       = s->act;
        session->stageIndex  = s->zone < COMPETITION_STAGE_COUNT ? s->zone : 0;
        for (int32 p = 0; p < 2; ++p) {
            session->playerID[p] = s->character[p];
            session->lives[p]    = s->lives ? s->lives : 99;
#if MANIA_USE_PLUS
            session->inputSlots[p]       = (int32)s->input;
            session->screenBorderType[p] = VS_BORDER_NONE; // each console shows one player's screen, whole
#endif
        }
    }
    else {
        globals->gameMode  = MODE_MANIA;
        globals->continues = s->continues;
        SaveRAM *ram           = (SaveRAM *)globals->noSaveSlot;
        ram->lives             = s->lives;
        ram->continues         = s->continues;
        ram->score             = s->score;
        ram->collectedEmeralds = s->emeralds;
        ram->nextSpecialStage  = s->nextSpecial;
        ram->storedStageID     = s->storedStage;
    }
}

void PortGame_NetResult(PortNetResult *out)
{
    memset(out, 0, sizeof(*out));
    EntityCompetitionSession *session = CompetitionSession_GetSession();
    out->winner                       = session->matchWinner[0] & 3;
    for (int32 p = 0; p < 2; ++p) {
        out->finished[p] = session->finishState[p] == FINISHTYPE_PASSEDSIGNPOST;
        out->minutes[p]  = session->time[p].minutes;
        out->seconds[p]  = session->time[p].seconds;
        out->centis[p]   = session->time[p].milliseconds;
        out->rings[p]    = session->rings[p];
        out->score[p]    = session->score[p];
    }
}

void PortGame_NetProgress(PortNetStart *out)
{
    const SaveRAM *ram = (const SaveRAM *)globals->noSaveSlot;
    out->continues     = globals->continues;
    out->emeralds      = ram->collectedEmeralds;
    out->nextSpecial   = ram->nextSpecialStage;
    out->storedStage   = ram->storedStageID;
    out->lives         = ram->lives;
    out->score         = ram->score;
    if (Player && Player->classID) {
        const EntityPlayer *p = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
        if (p->classID == Player->classID)
            out->lives = p->lives, out->score = p->score;
    }
    if (out->lives < 1)
        out->lives = 1;
}

static void NetMovePlayers(int32 x, int32 y)
{
    for (int32 p = 0; p < Player->playerCount; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID)
            continue;
        player->position.x = x - TO_FIXED(24 * p);
        player->position.y = y;
        player->velocity.x = player->velocity.y = player->groundVel = 0;
        player->onGround   = false;
        if (player->camera) {
            player->camera->position.x = player->camera->lastPos.x = x;
            player->camera->position.y = player->camera->lastPos.y = y;
        }
    }
}

void PortGame_NetMove(const int at[6])
{
    if (SceneInfo->state != ENGINESTATE_REGULAR || globals->gameMode != MODE_COMPETITION || !Player || !Player->classID)
        return;
    for (int32 p = 0; p < 2; ++p) {
        EntityPlayer *player = RSDK_GET_ENTITY(p, Player);
        if (player->classID != Player->classID || (at[p * 2] <= 0 && at[p * 2 + 1] <= 0))
            continue;
        player->position.x = TO_FIXED(at[p * 2]);
        player->position.y = TO_FIXED(at[p * 2 + 1]);
        player->collisionPlane = at[4 + p] & 1;
        player->velocity.x = player->velocity.y = player->groundVel = 0;
        player->onGround   = false;
        if (player->camera) {
            player->camera->position.x = player->camera->lastPos.x = player->position.x;
            player->camera->position.y = player->camera->lastPos.y = player->position.y;
        }
        Player_ResetBoundaries(player); // the start's limits may end above this place
        if (BoundsMarker && BoundsMarker->classID)
            BoundsMarker_ApplyAllBounds(player, true);
        if (WarpDoor && WarpDoor->classID && WarpDoor->boundCount)
            VersusLimits(player);
    }
}

void PortGame_NetStage(int bonus)
{
    if (SceneInfo->state != ENGINESTATE_REGULAR || globals->gameMode != MODE_MANIA || !Player || !Player->classID || !Zone || !Zone->classID)
        return;
    SaveGame_SaveGameState();
    SaveRAM *saveRAM       = SaveGame_GetSaveRAM();
    saveRAM->storedStageID = SceneInfo->listPos;
    if (bonus) {
        RSDK.SetEngineState(ENGINESTATE_FROZEN);
        RSDK.SetScene("Blue Spheres", "");
        SceneInfo->listPos += globals->blueSpheresID;
    }
    else {
        RSDK.SetScene("Special Stage", "");
        SceneInfo->listPos += saveRAM->nextSpecialStage;
    }
    Zone_StartFadeOut(10, 0xF0F0F0);
    Music_Stop();
}

void PortGame_NetFinish(int here)
{
    if (SceneInfo->state == ENGINESTATE_REGULAR && UFO_Setup && UFO_Setup->classID) {
        UFO_Setup_Finish_Win();
        return;
    }
    if (SceneInfo->state != ENGINESTATE_REGULAR || !Player || !Player->classID || !SignPost || !SignPost->classID || !Zone || !Zone->classID)
        return;
    if (ActClear && ActClear->classID && RSDK_GET_ENTITY(SLOT_ACTCLEAR, ActClear)->classID == ActClear->classID)
        return;
    EntitySignPost *post = NULL;
    foreach_all(SignPost, it)
    {
        if (!post && it->type != SIGNPOST_DECOR)
            post = it;
    }
    if (globals->gameMode == MODE_COMPETITION) {
        if (post)
            NetMovePlayers(post->position.x - TO_FIXED(120), post->position.y - TO_FIXED(24));
        return;
    }
    EntityPlayer *player1 = RSDK_GET_ENTITY(SLOT_PLAYER1, Player);
    if (post && !here)
        NetMovePlayers(post->position.x - TO_FIXED(64), post->position.y - TO_FIXED(24));
    else {
        post                     = CREATE_ENTITY(SignPost, NULL, player1->position.x + TO_FIXED(48), player1->position.y - TO_FIXED(32));
        post->spawnedByDebugMode = true;
    }
    post->active     = ACTIVE_NORMAL;
    post->velocity.x = post->velocity.y = 0;
    post->state      = SignPost_State_Falling;
}

int PortGame_ZoneListPos(int zone, int act, int knuckles) { return TimeAttackData_GetManiaListPos(zone, act, knuckles ? CHAR_KNUX : CHAR_SONIC); }
