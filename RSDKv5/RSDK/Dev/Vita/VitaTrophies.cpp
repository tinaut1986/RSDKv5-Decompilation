#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/Vita/VitaTrophies.hpp"
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Dev/Vita/VitaUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Graphics/Vita/VitaGxm.hpp"

#if RETRO_PLATFORM == RETRO_VITA

#include <string.h>

#include <psp2/common_dialog.h>
#include <psp2/kernel/threadmgr.h>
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

// Once, when the set cannot be used: what the trophies need (port-settings.ini trophynote= keeps it said)
void NoteOnce(int rc)
{
    DEV_LOG("trophies: not available (0x%08x): the NoTrpDrm plugin is not running", (unsigned)rc);
    if (Port::trophyNote)
        return;
    const char *lines[] = { "THE ACHIEVEMENTS CAN ALSO BE VITA TROPHIES, WITH THE NOTRPDRM PLUGIN",
                            "(GITHUB.COM/RINNEGATAMANTE/NOTRPDRM, UNDER *MAIN IN THE TAI CONFIG).",
                            "ONCE IT IS IN, THE ACHIEVEMENTS YOU HAVE BECOME TROPHIES AT THE NEXT START.",
                            "WITHOUT IT THEY WORK AS THEY DO NOW: SELECT > ACHIEVEMENTS." };
    if (VitaUi::Ask("TROPHIES", lines, 4, "OK", NULL) < 0)
        return;
    Port::trophyNote = true;
    Port::Save();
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
        NoteOnce(rc);
        return;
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
        NoteOnce(rc);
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
