/* Sonic Mania Updater (SMNU00001): installs Sonic Mania again, from scratch, so the system takes its new LiveArea.
 *
 * The system copies an app's LiveArea (icon, background, gate) to ur0:appmeta/<TITLE_ID>/ only at a fresh install:
 * an install over the app refreshes the icon at most, and an app cannot uninstall itself while it runs. So when the
 * game finds that the pictures it carries in app0:livearea/ (every VPK brings them, the in-game updater too) are not
 * the system's, it installs this small app, opens it and closes (VitaUpdater.cpp, RefreshLiveArea). This app:
 *   1. makes sure the game is closed;
 *   2. puts the new pictures in the game's sce_sys/ (what the system reads at an install);
 *   3. moves the game's folder aside (ux0:temp/app, as VitaShell's "Refresh LiveArea"), deletes the game from the
 *      system (its bubble and LiveArea) and installs the folder again;
 *   4. opens the game, which then uninstalls this app (as VSA does with its own updater).
 * The saves and settings are in ux0:data/SonicMania/, which an uninstall does not touch. On a failure the folder goes
 * back to ux0:app/SMNA00001 (VitaShell's "Refresh LiveArea" brings the bubble back). Log:
 * ux0:data/SonicMania/livearea-log.txt. Built by platforms/Vita.cmake, shipped in the VPK as app0:helper/. */

#include <psp2/apputil.h>
#include <psp2/appmgr.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/system_param.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <vita2d.h>

#include "pkg.h"

#define GAME_ID  "SMNA00001"
#define APP_DIR  "ux0:app/" GAME_ID
#define STAGE    "ux0:temp/app"
#define LOG_PATH "ux0:data/SonicMania/livearea-log.txt"

#define C_BG     RGBA8(255, 150, 0, 255)
#define C_CARD   RGBA8(20, 40, 120, 255)
#define C_TRACK  RGBA8(10, 22, 70, 255)
#define C_ACCENT RGBA8(255, 214, 0, 255)
#define C_TEXT   RGBA8(255, 255, 255, 255)
#define C_MUTED  RGBA8(170, 190, 240, 255)
#define C_BAD    RGBA8(255, 110, 110, 255)

void log_line(const char *fmt, ...)
{
    SceUID fd = sceIoOpen(LOG_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd < 0)
        return;
    char line[256];
    int n = snprintf(line, sizeof(line), "[%u ms] ", (unsigned int)(sceKernelGetProcessTimeWide() / 1000));
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2)
        n = sizeof(line) - 2;
    line[n++] = '\n';
    sceIoWrite(fd, line, n);
    sceIoClose(fd);
}

static int exists(const char *path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

static volatile int done, failed;

/* The pictures the game carries outside sce_sys/ (its livearea/ folder), into its sce_sys/. */
static void take_pictures(void)
{
    static const char *const files[] = { "icon0.png", "pic0.png", "livearea/contents/bg0.png", "livearea/contents/startup.png",
                                         "livearea/contents/template.xml" };
    sceIoMkdir(APP_DIR "/sce_sys/livearea", 0777);
    sceIoMkdir(APP_DIR "/sce_sys/livearea/contents", 0777);
    for (unsigned int i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char from[160], to[160];
        snprintf(from, sizeof(from), APP_DIR "/livearea/%s", files[i]);
        snprintf(to, sizeof(to), APP_DIR "/sce_sys/%s", files[i]);
        if (exists(from))
            log_line("%s: 0x%08X", files[i], pkg_copy_file(from, to));
    }
}

static int reinstall_thread(SceSize args, void *argp)
{
    if (!exists(APP_DIR "/eboot.bin") || !exists(APP_DIR "/sce_sys/package/head.bin")) {
        log_line("no game to install again in " APP_DIR);
        failed = 1, done = 1;
        return sceKernelExitDeleteThread(0);
    }
    take_pictures();
    sceIoRemove(APP_DIR "/sce_sys/package/work.bin"); /* homebrew: no licence (as VitaShell's refresh) */
    pkg_remove_tree(STAGE);
    int ret = sceIoRename(APP_DIR, STAGE);
    log_line("move " APP_DIR " to " STAGE ": 0x%08X", ret);
    if (ret < 0) {
        failed = 1, done = 1;
        return sceKernelExitDeleteThread(0);
    }
    ret = pkg_uninstall(GAME_ID);
    log_line("delete " GAME_ID ": 0x%08X", ret);
    ret = pkg_promote(STAGE);
    if (ret < 0) {
        ret = pkg_promote(STAGE); /* once more */
        log_line("install again: 0x%08X", ret);
    }
    if (ret < 0 || exists(STAGE)) {
        if (!exists(APP_DIR))
            log_line("folder back to " APP_DIR ": 0x%08X", sceIoRename(STAGE, APP_DIR));
        failed = ret < 0;
    }
    done = 1;
    return sceKernelExitDeleteThread(0);
}

static vita2d_pgf *pgf;
static int spanish;
static const char *L(const char *en, const char *es)
{
    return spanish ? es : en;
}

static void frame(const char *title, const char *line, unsigned int line_color, int busy)
{
    vita2d_start_drawing();
    vita2d_clear_screen();
    int w = 640, h = 170, x = (960 - w) / 2, y = (544 - h) / 2;
    vita2d_draw_rectangle(x, y, w, h, C_CARD);
    vita2d_pgf_draw_text(pgf, x + 30, y + 40, C_MUTED, 0.8f, "SONIC MANIA");
    vita2d_pgf_draw_text(pgf, x + 30, y + 74, C_TEXT, 1.2f, title);
    vita2d_pgf_draw_text(pgf, x + 30, y + 108, line_color, 1.0f, line);
    vita2d_draw_rectangle(x + 30, y + 128, w - 60, 10, C_TRACK);
    if (busy) {
        unsigned int ms = (unsigned int)(sceKernelGetProcessTimeWide() / 1000);
        int bw = (w - 60) / 4, span = w - 60 - bw, t = (int)(ms % 1600);
        int pos = t < 800 ? span * t / 800 : span * (1600 - t) / 800;
        vita2d_draw_rectangle(x + 30 + pos, y + 128, bw, 10, C_ACCENT);
    }
    else
        vita2d_draw_rectangle(x + 30, y + 128, w - 60, 10, line_color == (unsigned int)C_BAD ? C_BAD : C_ACCENT);
    vita2d_end_drawing();
    vita2d_swap_buffers();
}

int main(void)
{
    log_line("Sonic Mania Updater: the LiveArea");
    int ret = sceAppMgrDestroyOtherApp(); /* the game closes itself after opening us; make sure it is gone */
    log_line("close the game: 0x%08X", ret);

    vita2d_init();
    vita2d_set_clear_color(C_BG);
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    sceAppUtilInit(&init, &boot);
    int lang = 0;
    sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
    spanish = lang == SCE_SYSTEM_PARAM_LANG_SPANISH;
    pgf = vita2d_load_default_pgf();

    const char *title = L("Updating the LiveArea...", "Actualizando el LiveArea...");
    for (int i = 0; i < 20; i++) /* ~0.3 s for the game to finish closing */
        frame(title, L("Closing the game", "Cerrando el juego"), C_MUTED, 1);
    SceUID th = sceKernelCreateThread("mania_reinstall", reinstall_thread, 0x10000100, 0x10000, 0, 0, NULL);
    if (th >= 0)
        sceKernelStartThread(th, 0, NULL);
    else
        failed = 1, done = 1;
    while (!done)
        frame(title, L("Installing the game again (your saves stay)", "Instalando de nuevo el juego (tus partidas se quedan)"), C_MUTED, 1);

    const char *msg = failed ? L("Could not do it: try VitaShell's Refresh LiveArea", "No se pudo: prueba Refresh LiveArea de VitaShell")
                             : L("Done. Opening Sonic Mania...", "Hecho. Abriendo Sonic Mania...");
    for (int i = 0; i < (failed ? 300 : 40); i++) /* 5 s to read an error, else ~0.7 s */
        frame(failed ? L("LiveArea not updated", "LiveArea sin actualizar") : L("LiveArea updated", "LiveArea actualizado"), msg,
              failed ? C_BAD : C_TEXT, 0);

    vita2d_wait_rendering_done();
    vita2d_free_pgf(pgf);
    vita2d_fini();
    ret = sceAppMgrLaunchAppByUri(0xFFFFF, "psgm:play?titleid=" GAME_ID);
    log_line("open the game: 0x%08X", ret);
    sceKernelExitProcess(0);
    return 0;
}
