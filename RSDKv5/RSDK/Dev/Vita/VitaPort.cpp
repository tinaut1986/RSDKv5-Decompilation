#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#include "VitaVersion.h" // PORT_IS_BETA (platforms/Vita.cmake)

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/io/stat.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

using namespace RSDK;

int Port::fps          = 0;
int Port::scale        = 0;
bool Port::stageView    = false;
int32 Port::pictureScale = 1;
bool Port::frameSkip    = false;
void Port::GameSize(int32 *w, int32 *h)
{
    const bool perfect = stageView && (scale == SCALE_PERFECT || scale == SCALE_PERFECT2);
    *w                 = !perfect ? 424 : scale == SCALE_PERFECT ? 960 : 480;
    *h                 = !perfect ? 240 : scale == SCALE_PERFECT ? 544 : 272;
}
bool Port::plus        = false;
bool Port::plusAsked   = false;
int Port::trophyNote   = 0;
bool Port::extras      = false;
bool Port::immortal    = false;
bool Port::airJump     = false;
int Port::character     = Port::CHAR_DEFAULT;
bool Port::cameraAhead = false;
bool Port::autoUpdate  = true;
bool Port::betas       = PORT_IS_BETA != 0;
int Port::theme        = Port::THEME_CLASSIC;
bool Port::gameFont    = false;
bool Port::loadIcon    = false;

static void SettingsPath(char *out, size_t size) { snprintf(out, size, "%sport-settings.ini", BASE_PATH); }

void Port::Load()
{
    char path[0x100];
    SettingsPath(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char key[24];
        int v;
        while (fscanf(f, " %23[^=]=%d", key, &v) == 2) {
            if (!strcmp(key, "fps"))
                fps = v < 0 || v > 4 ? 0 : v;
            else if (!strcmp(key, "scale"))
                scale = v < 0 || v >= SCALE_COUNT ? 0 : v;
            else if (!strcmp(key, "frameskip"))
                frameSkip = v != 0;
            else if (!strcmp(key, "autoupdate"))
                autoUpdate = v != 0;
            else if (!strcmp(key, "betas"))
                betas = v != 0;
            else if (!strcmp(key, "plus"))
                plus = v != 0;
            else if (!strcmp(key, "plusasked"))
                plusAsked = v != 0;
            else if (!strcmp(key, "trophynote"))
                trophyNote = v;
            else if (!strcmp(key, "extras"))
                extras = v != 0;
            else if (!strcmp(key, "immortal"))
                immortal = v != 0;
            else if (!strcmp(key, "airjump"))
                airJump = v != 0;
            else if (!strcmp(key, "character"))
                character = v < 0 || v >= CHAR_COUNT ? CHAR_DEFAULT : v;
            else if (!strcmp(key, "camera"))
                cameraAhead = v != 0;
            else if (!strcmp(key, "theme"))
                theme = v < 0 || v >= THEME_COUNT ? THEME_CLASSIC : v;
            else if (!strcmp(key, "font"))
                gameFont = v != 0;
            else if (!strcmp(key, "loading"))
                loadIcon = v != 0;
        }
        fclose(f);
    }
    SetExtras(extras);
}

void Port::Save()
{
    sceIoMkdir(BASE_PATH, 0777);
    char path[0x100];
    SettingsPath(path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "fps=%d\nscale=%d\nplus=%d\nplusasked=%d\nextras=%d\nimmortal=%d\nairjump=%d\ncamera=%d\nframeskip=%d\nautoupdate=%d\nbetas=%d\ntheme=%d\nfont=%d\n", fps, scale, (int)plus, (int)plusAsked,
            (int)extras, (int)(extras && immortal), (int)(extras && airJump), (int)cameraAhead, (int)frameSkip, (int)autoUpdate, (int)betas, theme, (int)gameFont);
    fprintf(f, "trophynote=%d\ncharacter=%d\nloading=%d\n", (int)trophyNote, extras ? character : 0, (int)loadIcon);
    fclose(f);
}

void Port::SetExtras(bool on)
{
    extras = on;
    if (!on)
        immortal = airJump = false, character = CHAR_DEFAULT;
}

void Port::ApplyExtras()
{
    PortGame_Immortal(immortal);
    PortGame_AirJump(airJump);
    PortGame_Character(character > CHAR_DEFAULT && character < CHAR_COUNT ? 1 << (character - 1) : 0);
    PortGame_cameraAhead = cameraAhead;
}

void Port::LoadScene(int category, int scene)
{
    if (category < 0 || category >= sceneInfo.categoryCount || scene < 0 || scene >= sceneInfo.listCategory[category].sceneCount)
        return;
    const SceneListInfo *l   = &sceneInfo.listCategory[category];
    sceneInfo.activeCategory = (uint8)category;
    sceneInfo.listPos        = (uint16)(l->sceneOffsetStart + scene);
    sceneInfo.state          = ENGINESTATE_LOAD;
    PortGame_SceneMode(l->name);
}

// As Port::PlayIntro on the 3DS: the title scene again (it runs once the video ends), its music, the video over it.
static bool32 IntroSkip()
{
    const ControllerState &c = controller[CONT_ANY];
    if (!c.keyA.press && !c.keyB.press && !c.keyStart.press)
        return false;
    for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch)
        if (channels[ch].state == CHANNEL_STREAM)
            StopChannel(ch);
    return true;
}

void Port::PlayIntro(bool altMusic)
{
    for (int c = 0; c < sceneInfo.categoryCount; ++c) {
        const SceneListInfo *l = &sceneInfo.listCategory[c];
        for (int s = 0; s < l->sceneCount; ++s) {
            if (strcasecmp(sceneInfo.listData[l->sceneOffsetStart + s].name, "Title Screen"))
                continue;
            for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch)
                if (channels[ch].state == CHANNEL_STREAM)
                    StopChannel(ch);
            LoadScene(c, s);
            PlayStream(altMusic ? "IntroTee.ogg" : "IntroHP.ogg", 0, 0, 0, false);
            LoadVideo("Mania.ogv", altMusic ? 1.8 : 0.0, IntroSkip);
            return;
        }
    }
}

bool Port::DataHasPlus()
{
    // Mighty's sprites are only in the data of the Plus version (1.06), which the PC versions all get; owning the DLC
    // is another matter, which the data cannot tell: the question says so.
    FileInfo info;
    InitFileInfo(&info);
    if (!LoadFile(&info, "Data/Sprites/Players/Mighty.bin", FMODE_RB))
        return false;
    CloseFile(&info);
    return true;
}

void Port::OfferPlus()
{
    if (plusAsked || !DataHasPlus())
        return;
    const char *lines[] = { "THE GAME DATA HAS THE PLUS CONTENT: MIGHTY, RAY AND ENCORE MODE.", "TURN IT ON ONLY IF YOU OWN SONIC MANIA PLUS.",
                            "YOU CAN CHANGE IT IN THE MENU (SELECT) > OPTIONS > PLUS." };
    const int answer = VitaUi::Ask("SONIC MANIA PLUS", lines, 3, "TURN ON", "LEAVE OFF");
    if (answer < 0)
        return;
    plus      = answer == 1;
    plusAsked = true;
    Save();
    ApplyPlus();
}

void Port::ApplyPlus()
{
#if RETRO_REV02
    if (SKU::userCore)
        SKU::userCore->values[0] = plus;
#endif
}

bool Port::PlusApplied()
{
#if RETRO_REV02
    return SKU::userCore && SKU::userCore->values[0];
#else
    return false;
#endif
}

#endif
