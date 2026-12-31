#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/Vita/VitaTrophies.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/CTR/PortText.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"

#if RETRO_PLATFORM == RETRO_VITA

#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/common_dialog.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/np/common.h>
#include <psp2/sysmodule.h>

// SceNpTrophy and the trophy setup dialog have no header in VitaSDK (the stubs are libSceNpTrophy_stub and
// libSceCommonDialog_stub): their declarations, as the system's SDK has them.
extern "C" {
typedef SceInt32 SceNpTrophyContext;
typedef SceInt32 SceNpTrophyHandle;
typedef SceInt32 SceNpTrophyId;
typedef struct SceNpTrophyFlagArray {
    SceUInt32 bits[4]; // 128 trophies at most
} SceNpTrophyFlagArray;
typedef struct SceNpTrophySetupDialogParam {
    SceUInt32 sdkVersion;
    SceCommonDialogParam commonParam;
    SceNpTrophyContext context;
    SceUInt32 options;
    SceUInt8 reserved[128];
} SceNpTrophySetupDialogParam;

int sceNpTrophyInit(void *opt);
int sceNpTrophyCreateContext(SceNpTrophyContext *context, const SceNpCommunicationId *commId, const SceNpCommunicationSignature *commSign,
                             SceUInt64 options);
int sceNpTrophyCreateHandle(SceNpTrophyHandle *handle);
int sceNpTrophyDestroyHandle(SceNpTrophyHandle handle);
int sceNpTrophyUnlockTrophy(SceNpTrophyContext context, SceNpTrophyHandle handle, SceNpTrophyId trophyId, SceNpTrophyId *platinumId);
int sceNpTrophyGetTrophyUnlockState(SceNpTrophyContext context, SceNpTrophyHandle handle, SceNpTrophyFlagArray *flags, SceUInt32 *count);
int sceNpTrophySetupDialogInit(SceNpTrophySetupDialogParam *param);
SceCommonDialogStatus sceNpTrophySetupDialogGetStatus(void);
int sceNpTrophySetupDialogTerm(void);
}

using namespace RSDK;

namespace
{

// The pack's communication id (make-trp.py's COMM_ID): SMNA00001_00
const SceNpCommunicationId kCommId = { { 'S', 'M', 'N', 'A', '0', '0', '0', '0', '1' }, 0, 0, 0 };
// No signature can be made for homebrew (the plugin skips its check); the system still reads its first bytes.
SceNpCommunicationSignature sSignature = { { 0xB9, 0xDD, 0xE1, 0x3B, 0x01, 0x00 } };

enum { TROPHY_OF_ACH = 1, QUEUE = 32 }; // trophy 0 is the platinum: achievement i is trophy i + 1

bool sAvailable;
SceNpTrophyContext sContext;
SceNpTrophyFlagArray sUnlocked; // asked for or unlocked; touched by the main thread only

// Unlocks wait on a thread: the main thread puts ids in the ring and signals, the thread takes them in order
SceNpTrophyId sQueue[QUEUE];
volatile int sHead, sTail; // the main thread moves sHead, the thread sTail
SceUID sSema = -1;

int UnlockThread(SceSize, void *)
{
    for (;;) {
        sceKernelWaitSema(sSema, 1, NULL);
        const SceNpTrophyId id = sQueue[sTail % QUEUE];
        SceNpTrophyHandle handle;
        int rc = sceNpTrophyCreateHandle(&handle);
        if (rc >= 0) {
            SceNpTrophyId platinum = -1;
            rc = sceNpTrophyUnlockTrophy(sContext, handle, id, &platinum);
            sceNpTrophyDestroyHandle(handle);
            DEV_LOG("trophies: unlock %d: 0x%08x%s", (int)id, (unsigned)rc, platinum >= 0 ? " (and the platinum)" : "");
        }
        else
            DEV_LOG("trophies: no handle (0x%08x)", (unsigned)rc);
        ++sTail;
    }
    return 0;
}

bool IsSet(int id) { return (sUnlocked.bits[id >> 5] >> (id & 31)) & 1; }

// ---- NoTrpDrm's install (the VPK carries it: vita/plugins/, LGPL-3.0, github.com/Rinnegatamante/NoTrpDrm)

const char kPluginSrc[]  = "app0:plugins/NoTrpDrm.suprx";
const char kPluginDst[]  = "ur0:tai/NoTrpDrm.suprx";
const char kPluginLine[] = "ur0:tai/NoTrpDrm.suprx";

bool Exists(const char *path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

// A whole file into a malloc'd buffer, 0 ended (NULL: none, or larger than max)
char *ReadAll(const char *path, int32 max, int32 *size)
{
    const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0)
        return NULL;
    const int32 len = (int32)sceIoLseek(fd, 0, SCE_SEEK_END);
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    char *buf = len >= 0 && len <= max ? (char *)malloc(len + 1) : NULL;
    if (buf && sceIoRead(fd, buf, len) != len) {
        free(buf);
        buf = NULL;
    }
    sceIoClose(fd);
    if (buf) {
        buf[len] = 0;
        *size    = len;
    }
    return buf;
}

// Written whole and read back the same
bool WriteAll(const char *path, const void *data, int32 size)
{
    const SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0)
        return false;
    const bool ok = sceIoWrite(fd, data, size) == size;
    sceIoClose(fd);
    int32 got  = 0;
    char *back = ok ? ReadAll(path, size, &got) : NULL;
    const bool same = back && got == size && !memcmp(back, data, size);
    free(back);
    return same;
}

// taiHEN reads ux0:tai/config.txt when there is one, ur0:tai/config.txt otherwise
const char *ConfigDir() { return Exists("ux0:tai/config.txt") ? "ux0:tai" : "ur0:tai"; }

// The plugin on a line of its own that is not a comment
bool Listed(const char *text)
{
    for (const char *line = text; *line;) {
        const char *end  = strchr(line, '\n');
        const char *stop = end ? end : line + strlen(line);
        const char *p    = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '#')
            for (const char *c = p; c + 14 <= stop; ++c)
                if (!strncasecmp(c, "notrpdrm.suprx", 14))
                    return true;
        if (!end)
            break;
        line = end + 1;
    }
    return false;
}

// The config with the plugin's line right under "*main" (a *main section at the end when there is none); its line
// endings as the file's
char *WithPlugin(const char *text, int32 len, int32 *outLen)
{
    const char *eol = strstr(text, "\r\n") ? "\r\n" : "\n";
    char *out       = (char *)malloc(len + 64);
    if (!out)
        return NULL;
    int32 at = -1; // where the line goes: after *main's line
    for (const char *line = text; *line;) {
        const char *end = strchr(line, '\n');
        const char *p   = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (!strncasecmp(p, "*main", 5)) {
            const char *q = p + 5;
            while (*q == ' ' || *q == '\t' || *q == '\r') ++q;
            if (*q == '\n' || !*q) {
                at = end ? (int32)(end + 1 - text) : len;
                break;
            }
        }
        if (!end)
            break;
        line = end + 1;
    }
    int32 n = 0;
    if (at < 0) { // no *main: one at the end
        memcpy(out, text, len), n = len;
        if (n && out[n - 1] != '\n')
            n += sprintf(out + n, "%s", eol);
        n += sprintf(out + n, "*main%s%s%s", eol, kPluginLine, eol);
    }
    else {
        memcpy(out, text, at), n = at;
        if (at == len && n && out[n - 1] != '\n') // *main is the last line, without an end
            n += sprintf(out + n, "%s", eol);
        n += sprintf(out + n, "%s%s", kPluginLine, eol);
        memcpy(out + n, text + at, len - at), n += len - at;
    }
    *outLen = n;
    return out;
}

// The plugin copied, the config's copy kept (config_pre_notrpdrm.txt), the config written to a new file and put in
// place of the old one. Returns NULL, or the step that failed (nothing of the config changed then).
const char *InstallPlugin()
{
    int32 size = 0;
    char *plugin = ReadAll(kPluginSrc, 1 << 20, &size);
    const bool copied = plugin && WriteAll(kPluginDst, plugin, size);
    free(plugin);
    if (!copied)
        return "COPYING THE PLUGIN TO UR0:TAI";

    char path[48], backup[48], fresh[48];
    const char *dir = ConfigDir();
    snprintf(path, sizeof(path), "%s/config.txt", dir);
    snprintf(backup, sizeof(backup), "%s/config_pre_notrpdrm.txt", dir);
    snprintf(fresh, sizeof(fresh), "%s/config_notrpdrm.tmp", dir);
    int32 len  = 0;
    char *text = ReadAll(path, 1 << 18, &len);
    if (!text)
        return "READING THE TAI CONFIG";
    if (Listed(text)) {
        free(text);
        return NULL;
    }
    int32 newLen  = 0;
    char *updated = WithPlugin(text, len, &newLen);
    const char *failed = NULL;
    if (!updated)
        failed = "MEMORY";
    else if (!Exists(backup) && !WriteAll(backup, text, len))
        failed = "SAVING A COPY OF THE TAI CONFIG";
    else if (!WriteAll(fresh, updated, newLen))
        failed = "WRITING THE NEW TAI CONFIG";
    else if (sceIoRemove(path) < 0 || sceIoRename(fresh, path) < 0) {
        if (!Exists(path)) // the old one gone, the new one not in its place: the old one back
            WriteAll(path, text, len);
        failed = "REPLACING THE TAI CONFIG";
    }
    sceIoRemove(fresh);
    DEV_LOG("trophies: plugin install in %s: %s", path, failed ? failed : "done");
    free(updated);
    free(text);
    return failed;
}

// When the set cannot be used (the plugin is not running): offer to install the plugin, once (port-settings.ini
// trophynote=: 1 answered, 2 installed and waiting for a restart)
void OfferPlugin(int rc)
{
    DEV_LOG("trophies: not available (0x%08x): the NoTrpDrm plugin is not running", (unsigned)rc);
    if (Port::trophyNote == 1)
        return;
    int32 len  = 0;
    char path[48];
    snprintf(path, sizeof(path), "%s/config.txt", ConfigDir());
    char *text        = ReadAll(path, 1 << 18, &len);
    const bool listed = text && Listed(text);
    free(text);
    if (listed) { // there, but not running: a restart still to do, or a firmware it does not know
        const char *lines[] = { "NOTRPDRM IS IN THE TAI CONFIG BUT IS NOT RUNNING.",
                                "RESTART THE CONSOLE. IF IT STILL DOES NOT RUN, IT DOES NOT SUPPORT THIS FIRMWARE (IT RUNS ON 3.60 TO 3.68)." };
        if (VitaUi::Ask("TROPHIES", lines, 2, "OK", NULL) < 0)
            return;
        Port::trophyNote = 1;
        Port::Save();
        return;
    }
    if (!Exists(kPluginSrc)) // a build without it: nothing to offer
        return;
    char where[256];
    snprintf(where, sizeof(where), Port::Tr("INSTALL: THE GAME PUTS IT IN UR0:TAI AND UNDER *MAIN IN %s/CONFIG.TXT (A COPY OF THE FILE IS KEPT); "
                                            "THEN THE CONSOLE MUST RESTART."),
             ConfigDir()[1] == 'x' ? "UX0:TAI" : "UR0:TAI");
    const char *lines[] = { "THE ACHIEVEMENTS CAN BE VITA TROPHIES WITH RINNEGATAMANTE'S NOTRPDRM PLUGIN (FIRMWARE 3.60 TO 3.68).", where,
                            "NOT NOW: THEY STAY IN SELECT > ACHIEVEMENTS. THIS IS NOT ASKED AGAIN." };
    const int answer = VitaUi::Ask("TROPHIES", lines, 3, "INSTALL", "NOT NOW");
    if (answer < 0)
        return;
    Port::trophyNote = 1;
    Port::Save();
    if (answer != 1)
        return;
    const char *failed = InstallPlugin();
    if (failed) {
        char line[192];
        snprintf(line, sizeof(line), Port::Tr("THE PLUGIN COULD NOT BE INSTALLED (%s)."), Port::Tr(failed));
        const char *note[] = { line, "THE TAI CONFIG WAS NOT CHANGED." };
        VitaUi::Ask("TROPHIES", note, 2, "OK", NULL);
        return;
    }
    Port::trophyNote = 2;
    Port::Save();
    const char *done[] = { "NOTRPDRM IS INSTALLED. IT RUNS AFTER A RESTART OF THE CONSOLE.",
                           "THE ACHIEVEMENTS YOU HAVE BECOME TROPHIES AT THE NEXT START OF THE GAME." };
    if (VitaUi::Ask("TROPHIES", done, 2, "RESTART NOW", "LATER") == 1)
        scePowerRequestColdReset();
}

} // namespace

bool VitaTrophies::Available() { return sAvailable; }

void VitaTrophies::Init()
{
    if (sAvailable)
        return;
    int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NP_TROPHY);
    if (rc < 0) {
        DEV_LOG("trophies: no NpTrophy module (0x%08x)", (unsigned)rc);
        return;
    }
    rc = sceNpTrophyInit(NULL);
    if (rc < 0) {
        DEV_LOG("trophies: sceNpTrophyInit 0x%08x", (unsigned)rc);
        return;
    }
    rc = sceNpTrophyCreateContext(&sContext, &kCommId, &sSignature, 0);
    if (rc < 0) {
        OfferPlugin(rc);
        return;
    }
    if (Port::trophyNote == 2) { // installed by the game, and running now
        Port::trophyNote = 1;
        Port::Save();
    }

    // The set installed (or found installed): the system's dialog over black frames of ours
    if (Gxm::Ready()) {
        SceNpTrophySetupDialogParam setup;
        memset(&setup, 0, sizeof(setup));
        _sceCommonDialogSetMagicNumber(&setup.commonParam);
        setup.sdkVersion = PSP2_SDK_VERSION;
        setup.context    = sContext;
        rc               = sceNpTrophySetupDialogInit(&setup);
        if (rc >= 0) {
            while (sceNpTrophySetupDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) Gxm::DialogFrame();
            sceNpTrophySetupDialogTerm();
        }
        else
            DEV_LOG("trophies: setup dialog 0x%08x", (unsigned)rc);
    }

    SceNpTrophyHandle handle;
    if ((rc = sceNpTrophyCreateHandle(&handle)) >= 0) {
        SceUInt32 count = 0;
        rc              = sceNpTrophyGetTrophyUnlockState(sContext, handle, &sUnlocked, &count);
        sceNpTrophyDestroyHandle(handle);
    }
    if (rc < 0) {
        DEV_LOG("trophies: unlock state 0x%08x", (unsigned)rc);
        return;
    }

    sSema = sceKernelCreateSema("mania_trophies", 0, 0, QUEUE, NULL);
    const SceUID thread = sceKernelCreateThread("mania_trophies", UnlockThread, 0x10000100, 0x4000, 0, 0, NULL);
    if (sSema < 0 || thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        DEV_LOG("trophies: no thread");
        return;
    }
    sAvailable = true;

    // The achievements of the saves (an install of the plugin after playing, or SonicMastr's port's saves) as trophies
    int had = 0, added = 0;
    for (int i = 0; i < (int)achievementList.size(); ++i) {
        had += IsSet(i + TROPHY_OF_ACH);
        if (achievementList[i].achieved && !IsSet(i + TROPHY_OF_ACH)) {
            Unlock(i);
            ++added;
        }
    }
    DEV_LOG("trophies: ready, %d unlocked, %d from the saves", had, added);
}

void VitaTrophies::Unlock(int achievement)
{
    const int id = achievement + TROPHY_OF_ACH;
    if (!sAvailable || achievement < 0 || id >= 128 || IsSet(id))
        return;
    if (sHead - sTail >= QUEUE) // full (it cannot be: 18 of them)
        return;
    sUnlocked.bits[id >> 5] |= 1u << (id & 31);
    sQueue[sHead % QUEUE] = id;
    ++sHead;
    sceKernelSignalSema(sSema, 1);
}

#endif
