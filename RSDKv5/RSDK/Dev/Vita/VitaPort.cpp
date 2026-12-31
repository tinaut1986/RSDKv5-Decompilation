#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include "RSDK/Dev/CTR/Updater.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#include "VitaVersion.h" // PORT_IS_BETA (platforms/Vita.cmake)

#if RETRO_PLATFORM == RETRO_VITA

#include <psp2/apputil.h>
#include <psp2/io/stat.h>
#include <psp2/net/netctl.h>
#include <psp2/system_param.h>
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
    if (NetPlay::Playing()) { // the 3DS's screen, on both consoles: which objects are awake depends on it
        *w = 400, *h = 240;
        return;
    }
    const bool wide = stageView && wideView;
    // WIDE VIEW with SHARP, SMOOTH or PIXEL: 640x362, scaled 1.5x to fill the screen (more around than 424x240, less
    // small than PIXEL PERFECT's 960x544)
    *w = !wide ? 424 : scale == SCALE_PERFECT ? 960 : scale == SCALE_PERFECT2 ? 480 : 640;
    *h = !wide ? 240 : scale == SCALE_PERFECT ? 544 : scale == SCALE_PERFECT2 ? 272 : 362;
}
bool Port::wideView = false;
int32 Port::WholeScale(int32 w, int32 h)
{
    if (scale != SCALE_PERFECT && scale != SCALE_PERFECT2)
        return 0;
    // WIDE VIEW: only a stage, which took the screen's size at that scale; off: every scene's 424x240
    // (a netplay match too: the 3DS's 400x240 at the player's own scaling)
    if (wideView && !stageView && !NetPlay::Playing())
        return 0;
    const int32 k = scale == SCALE_PERFECT ? 1 : 2;
    return w * k <= 960 && h * k <= 544 ? k : 0;
}
void Port::PictureRect(int32 *x, int32 *y, int32 *w, int32 *h)
{
    const int32 k = videoSettings.screenCount ? WholeScale(screens[0].size.x, screens[0].size.y) : 0;
    *w = k ? screens[0].size.x * k : 960;
    *h = k ? screens[0].size.y * k : 544;
    if (!k && NetPlay::Playing() && videoSettings.screenCount) // 400x240 with its own shape, a thin black border at the sides
        *w = 906;
    *x = (960 - *w) / 2;
    *y = (544 - *h) / 2;
}
bool Port::plus        = false;
bool Port::plusAsked   = false;
int Port::trophyNote   = 0;
bool Port::extras      = false;
bool Port::immortal    = false;
bool Port::airJump     = false;
bool Port::ssSpeed     = false;
bool Port::hiddenBoxes = false;
int Port::character     = Port::CHAR_DEFAULT;
bool Port::cameraAhead = false;
bool Port::autoUpdate  = true;
bool Port::betas       = PORT_IS_BETA != 0;
int Port::theme        = Port::THEME_CLASSIC;
bool Port::gameFont    = false;
bool Port::loadIcon    = false;
int Port::acceptButton = Port::ACCEPT_AUTO;

bool Port::SystemCircleAccepts()
{
    static int circle = -1;
    if (circle < 0) {
        SceAppUtilInitParam init;
        SceAppUtilBootParam boot;
        memset(&init, 0, sizeof(init));
        memset(&boot, 0, sizeof(boot));
        sceAppUtilInit(&init, &boot); // an error when something already did it: the read below works either way
        int v = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
        if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &v) < 0)
            v = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
        circle = v == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE;
    }
    return circle != 0;
}
bool Port::CircleAccepts() { return acceptButton == ACCEPT_AUTO ? SystemCircleAccepts() : acceptButton == ACCEPT_CIRCLE; }
void Port::ApplyAccept()
{
    if (!NetPlay::Playing()) // a match has the same buttons on both consoles
        engine.confirmFlip = CircleAccepts();
}
bool Port::NetAcquire() { return Updater_NetUp(); }
void Port::NetRelease() {} // SceNet stays up (VitaUpdater.cpp)
bool Port::WifiConnected()
{
    int state = 0;
    return sceNetCtlInetGetState(&state) >= 0 && state == SCE_NETCTL_STATE_CONNECTED;
}
float Port::Fps() { return VitaUi::Fps(); }

static void SettingsPath(char *out, size_t size) { snprintf(out, size, "%sport-settings.ini", BASE_PATH); }

void Port::Load()
{
    char path[0x100];
    SettingsPath(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (f) {
        char key[24];
        int v;
        bool viewRead = false;
        while (fscanf(f, " %23[^=]=%d", key, &v) == 2) {
            if (!strcmp(key, "fps"))
                fps = v < 0 || v > 4 ? 0 : v;
            else if (!strcmp(key, "scale"))
                scale = v < 0 || v >= SCALE_COUNT ? 0 : v;
            else if (!strcmp(key, "view"))
                wideView = v != 0, viewRead = true;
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
            else if (!strcmp(key, "ssspeed"))
                ssSpeed = v != 0;
            else if (!strcmp(key, "hiddenboxes"))
                hiddenBoxes = v != 0;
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
            else if (!strcmp(key, "accept"))
                acceptButton = v < 0 || v >= ACCEPT_COUNT ? ACCEPT_AUTO : v;
        }
        fclose(f);
        // settings from before OPTIONS > WIDE VIEW: the pixel-perfect scalings keep their wide stages, the rest the 424x240 view
        if (!viewRead)
            wideView = scale == SCALE_PERFECT || scale == SCALE_PERFECT2;
    }
    SetExtras(extras);
    ApplyAccept();
}

void Port::Save()
{
    sceIoMkdir(BASE_PATH, 0777);
    char path[0x100];
    SettingsPath(path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "fps=%d\nscale=%d\nplus=%d\nplusasked=%d\nextras=%d\nimmortal=%d\nairjump=%d\nssspeed=%d\nhiddenboxes=%d\ncamera=%d\nframeskip=%d\nautoupdate=%d\nbetas=%d\ntheme=%d\nfont=%d\n", fps, scale, (int)plus, (int)plusAsked,
            (int)extras, (int)(extras && immortal), (int)(extras && airJump), (int)(extras && ssSpeed), (int)(extras && hiddenBoxes), (int)cameraAhead, (int)frameSkip, (int)autoUpdate, (int)betas, theme, (int)gameFont);
    fprintf(f, "trophynote=%d\ncharacter=%d\nloading=%d\nview=%d\naccept=%d\n", (int)trophyNote, extras ? character : 0, (int)loadIcon, (int)wideView,
            acceptButton);
    fclose(f);
}

void Port::SetExtras(bool on)
{
    extras = on;
    if (!on)
        immortal = airJump = ssSpeed = hiddenBoxes = false, character = CHAR_DEFAULT;
}

int Port_HasSecondPad(void) { return SDL_NumJoysticks() > 1; }

void Port::ApplyExtras()
{
    if (NetPlay::Playing()) // a match is the same game on both consoles
        return;
    PortGame_Immortal(immortal);
    PortGame_AirJump(airJump);
    PortGame_ssSpeed = ssSpeed; // read by GameInfo.c's Port_UFO_HUD_Update
    PortGame_hiddenBoxes = hiddenBoxes; // read by GameInfo.c's HiddenBoxes
    PortGame_Character(character > CHAR_DEFAULT && character < CHAR_COUNT ? 1 << (character - 1) : 0);
    PortGame_cameraAhead = cameraAhead;
}

void Port::LoadScene(int category, int scene)
{
    if (NetPlay::Playing())
        return;
    if (category < 0 || category >= sceneInfo.categoryCount || scene < 0 || scene >= sceneInfo.listCategory[category].sceneCount)
        return;
    StopFullScreen();
    // The game stops its sound before it leaves a stage; a scene with no music of its own kept the last one's
    for (int32 ch = 0; ch < CHANNEL_COUNT; ++ch) StopChannel(ch);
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
    if (NetPlay::Playing())
        return;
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
