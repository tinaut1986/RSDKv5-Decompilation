#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Net/NetPlay.hpp"
#include "RSDK/Dev/CTR/BottomUi.hpp"
#include "RSDK/Dev/CTR/DevTools.hpp"
#include "RSDK/Graphics/CTR/GpuFrame.hpp"
#include "RSDK/Dev/CTR/GameInfo.h"
#if RETRO_PLATFORM == RETRO_VITA
#include "RSDK/Dev/Vita/VitaPort.hpp"
#include "RSDK/Graphics/Vita/VitaDev.hpp"
#endif

using namespace RSDK;

#if RETRO_PLATFORM == RETRO_VITA && RETRO_GPUFRAME
// PIXEL PERFECT (OPTIONS > SCALING): a stage is drawn 960x544 (or 480x272), but the pause menu, its dialog, the title
// card, the act's results and the game over were made for 424x240: they place themselves from the screen's size and
// centre (PAUSED 96 lines above the centre, the buttons beside it) and came out small, PAUSED halfway down. They are drawn
// here as on a 424x240 screen centred on the same spot of the stage, into the GPU's UI layer, which the display scales
// over the stage as it scales the menus (GpuRender, VitaRenderDevice). The game reads screen 0 directly (ScreenInfo), so
// screen 0 itself takes that size while they are made, update and draw.
namespace
{
// UI_DRAW: only drawn on the 424x240 screen. ActClear's states also move the players by the screen's edges (they run off
// it after the results): those keep the stage's screen; it reads the screen in its drawing only.
enum { UI_NONE, UI_DRAW, UI_ALL };
const struct {
    const char *name;
    int32 kind;
} kUiClasses[] = { { "PauseMenu", UI_ALL }, { "UIControl", UI_ALL }, { "UIButton", UI_ALL }, { "UIDialog", UI_ALL },
                   { "TitleCard", UI_ALL }, { "GameOver", UI_ALL }, { "ActClear", UI_DRAW } };
const int32 kUiClassCount = sizeof(kUiClasses) / sizeof(kUiClasses[0]);
uint32 sUiHash[kUiClassCount][4];
bool sUiHashed;

// Whether the UI layer is used now: a stage at a PIXEL PERFECT size.
bool UiViewOn() { return VitaDev::uiLayer && Port::stageView && (screens[0].size.x != 424 || screens[0].size.y != SCREEN_YSIZE); }

int32 UiClassKind(uint16 classID)
{
    if (!sUiHashed) {
        for (int32 i = 0; i < kUiClassCount; ++i) {
            GEN_HASH_MD5(kUiClasses[i].name, sUiHash[i]);
        }
        sUiHashed = true;
    }
    if (!classID || classID >= sceneInfo.classCount)
        return UI_NONE;
    const uint32 *h = objectClassList[stageObjectIDs[classID]].hash;
    for (int32 i = 0; i < kUiClassCount; ++i)
        if (HASH_MATCH_MD5(sUiHash[i], h))
            return kUiClasses[i].kind;
    return UI_NONE;
}

// Screen 0 as a 424x240 screen with the same centre while an entity of a UI class is made, updates or draws (in a stage
// those classes are only the ones above). All three: the pause menu places its buttons in its update, the title card its
// pieces when it is made, from the screen's centre. Drawn, the commands go to the UI layer (only while they are recorded:
// drawn at once by the software, they keep the stage's screen).
struct UiView {
    bool on = false;
    Vector2 position, size, center;
    int32 clip[4];

    UiView(uint16 classID, bool draw)
    {
        if ((draw && !GpuFrame::active) || !UiViewOn())
            return;
        const int32 kind = UiClassKind(classID);
        if (kind == UI_NONE || (kind == UI_DRAW && !draw))
            return;
        Begin(draw);
    }
    void Begin(bool draw)
    {
        ScreenInfo &s = screens[0];
        on            = true;
        position = s.position, size = s.size, center = s.center;
        clip[0] = s.clipBound_X1, clip[1] = s.clipBound_Y1, clip[2] = s.clipBound_X2, clip[3] = s.clipBound_Y2;
        GpuFrame::uiMain.position = position;
        GpuFrame::uiMain.size     = size;
        for (int32 i = 0; i < 4; ++i) GpuFrame::uiMain.clip[i] = clip[i];
        s.size.x = 424, s.size.y = SCREEN_YSIZE;
        s.center.x = 212, s.center.y = SCREEN_YSIZE / 2;
        s.position.x = position.x + center.x - s.center.x;
        s.position.y = position.y + center.y - s.center.y;
        s.clipBound_X1 = 0, s.clipBound_Y1 = 0, s.clipBound_X2 = s.size.x, s.clipBound_Y2 = s.size.y;
        GpuFrame::uiLayer = draw;
    }
    ~UiView()
    {
        if (!on)
            return;
        ScreenInfo &s     = screens[0];
        s.position        = position, s.size = size, s.center = center;
        s.clipBound_X1 = clip[0], s.clipBound_Y1 = clip[1], s.clipBound_X2 = clip[2], s.clipBound_Y2 = clip[3];
        GpuFrame::uiLayer = false;
    }
};
} // namespace

#endif
#if RETRO_PLATFORM == RETRO_VITA && RETRO_GPUFRAME
#define UI_VIEW_UPDATE()        UiView uiView(sceneInfo.entity->classID, false)
#define UI_VIEW_CREATE(classID) UiView uiView(classID, false)
#else
#define UI_VIEW_UPDATE()        do {} while (0)
#define UI_VIEW_CREATE(classID) do {} while (0)
#endif

// Vita (OPTIONS > SCALING, PIXEL PERFECT): a view wider than 424 sees farther, so the objects active within a radius (the
// special stages' rings, spheres, boxes...) stay active out to the same share of the screen, not popping in mid-screen.
static inline int32 RBoundsLimit(int32 limit)
{
#if RETRO_PLATFORM == RETRO_VITA
    const long long w = screens[0].size.x;
    if (w > 424) {
        const long long l = (long long)limit * w * w / (424 * 424);
        return l > 0x7FFFFFFF ? 0x7FFFFFFF : (int32)l;
    }
#endif
    return limit;
}

// The same for the box-bounded objects (ACTIVE_BOUNDS, XBOUNDS, YBOUNDS) of a camera that is not the screen's size: the
// special stages' camera (UFO_Player: 16 px) with their decorations and springboards (ranges of 1024 and 1280 px), which
// popped in and out mid-screen. A stage camera (the screen's centre) already grows with the view.
static inline int32 BoundsLimit(int32 limit, int32 cameraOffset) // cameraOffset: the camera's x offset, for both axes
{
#if RETRO_PLATFORM == RETRO_VITA
    const long long w = screens[0].size.x;
    if (w > 424 && cameraOffset < TO_FIXED(screens[0].center.x)) {
        const long long l = (long long)limit * w / 424;
        return l > 0x7FFFFFFF ? 0x7FFFFFFF : (int32)l;
    }
#endif
    (void)cameraOffset;
    return limit;
}

#if RETRO_REV0U
#include "Legacy/ObjectLegacy.cpp"
#endif

ObjectClass RSDK::objectClassList[OBJECT_COUNT];
int32 RSDK::objectClassCount = 0;

void Port_SetLateUpdate(unsigned short classID, void (*lateUpdate)(void))
{
    if (classID && classID < sceneInfo.classCount)
        objectClassList[stageObjectIDs[classID]].lateUpdate = lateUpdate;
}

void Port_SetUpdate(unsigned short classID, void (*update)(void))
{
    if (classID && classID < sceneInfo.classCount)
        objectClassList[stageObjectIDs[classID]].update = update;
}

void Port_SetDraw(unsigned short classID, void (*draw)(void))
{
    if (classID && classID < sceneInfo.classCount)
        objectClassList[stageObjectIDs[classID]].draw = draw;
}

int Port_DrawMuted(void)
{
#if RETRO_GPUFRAME
    return GpuFrame::muted;
#else
    return 0;
#endif
}

int32 RSDK::globalObjectCount = 0;
int32 RSDK::globalObjectIDs[OBJECT_COUNT];
int32 RSDK::stageObjectIDs[OBJECT_COUNT];

EntityBase RSDK::objectEntityList[ENTITY_COUNT];
uint16 RSDK::entityClassShadow[ENTITY_COUNT];
uint32 RSDK::entityShadowMiss;
bool RSDK::entityShadowValid;
bool RSDK::entityShadowOff; // SITE SHADOW 0: foreach_all searches the entities (to tell a fault of the shadow from others)

EditableVarInfo *RSDK::editableVarList;
int32 RSDK::editableVarCount = 0;

TypeGroupList RSDK::typeGroups[TYPEGROUP_COUNT];

bool32 RSDK::validDraw = false;

ForeachStackInfo RSDK::foreachStackList[FOREACH_STACK_COUNT];
ForeachStackInfo *RSDK::foreachStackPtr = NULL;

#if RETRO_REV0U
#if RETRO_USE_MOD_LOADER
void RSDK::RegisterObject(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, void (*update)(),
                          void (*lateUpdate)(), void (*staticUpdate)(), void (*draw)(), void (*create)(void *), void (*stageLoad)(),
                          void (*editorLoad)(), void (*editorDraw)(), void (*serialize)(), void (*staticLoad)(Object *))
{
    return RegisterObject_STD(staticVars, name, entityClassSize, staticClassSize, update, lateUpdate, staticUpdate, draw, create, stageLoad,
                              editorLoad, editorDraw, serialize, staticLoad);
}

void RSDK::RegisterObject_STD(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, std::function<void()> update,
                              std::function<void()> lateUpdate, std::function<void()> staticUpdate, std::function<void()> draw,
                              std::function<void(void *)> create, std::function<void()> stageLoad, std::function<void()> editorLoad,
                              std::function<void()> editorDraw, std::function<void()> serialize, std::function<void(Object *)> staticLoad)
#else
void RSDK::RegisterObject(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, void (*update)(),
                          void (*lateUpdate)(), void (*staticUpdate)(), void (*draw)(), void (*create)(void *), void (*stageLoad)(),
                          void (*editorLoad)(), void (*editorDraw)(), void (*serialize)(), void (*staticLoad)(Object *))
#endif
#else
#if RETRO_USE_MOD_LOADER
void RSDK::RegisterObject(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, void (*update)(),
                          void (*lateUpdate)(), void (*staticUpdate)(), void (*draw)(), void (*create)(void *), void (*stageLoad)(),
                          void (*editorLoad)(), void (*editorDraw)(), void (*serialize)())
{
    return RegisterObject_STD(staticVars, name, entityClassSize, staticClassSize, update, lateUpdate, staticUpdate, draw, create, stageLoad,
                              editorLoad, editorDraw, serialize);
}

void RSDK::RegisterObject_STD(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, std::function<void()> update,
                              std::function<void()> lateUpdate, std::function<void()> staticUpdate, std::function<void()> draw,
                              std::function<void(void *)> create, std::function<void()> stageLoad, std::function<void()> editorLoad,
                              std::function<void()> editorDraw, std::function<void()> serialize)
#else
void RSDK::RegisterObject(Object **staticVars, const char *name, uint32 entityClassSize, uint32 staticClassSize, void (*update)(),
                          void (*lateUpdate)(), void (*staticUpdate)(), void (*draw)(), void (*create)(void *), void (*stageLoad)(),
                          void (*editorLoad)(), void (*editorDraw)(), void (*serialize)())
#endif
#endif
{
    if (objectClassCount < OBJECT_COUNT) {
        if (entityClassSize > sizeof(EntityBase))
            PrintLog(PRINT_NORMAL, "Class exceeds max entity memory: %s", name);

        ObjectClass *classInfo = &objectClassList[objectClassCount];
        GEN_HASH_MD5(name, classInfo->hash);
        classInfo->staticVars      = staticVars;
        classInfo->entityClassSize = entityClassSize;
        classInfo->staticClassSize = staticClassSize;
        classInfo->update          = update;
        classInfo->lateUpdate      = lateUpdate;
        classInfo->staticUpdate    = staticUpdate;
        classInfo->draw            = draw;
        classInfo->create          = create;
        classInfo->stageLoad       = stageLoad;
        classInfo->editorLoad      = editorLoad;
        classInfo->editorDraw      = editorDraw;
        classInfo->serialize       = serialize;
#if RETRO_REV0U
        classInfo->staticLoad = staticLoad;
#endif

#if !RETRO_USE_ORIGINAL_CODE
        classInfo->name = name;
#endif

        ++objectClassCount;
    }
}

#if RETRO_REV02 || RETRO_USE_MOD_LOADER
void RSDK::RegisterStaticVariables(void **staticVars, const char *name, uint32 classSize)
{
    RETRO_HASH_MD5(hash);
    GEN_HASH_MD5(name, hash);
    AllocateStorage((void **)staticVars, classSize, DATASET_STG, true);
    LoadStaticVariables((uint8 *)*staticVars, hash, 0);
}
#endif

#define ALIGN_TO(type)                                                                                                                               \
    aligned = dataPos & -(int32)sizeof(type);                                                                                                        \
    if (aligned < dataPos)                                                                                                                           \
        dataPos = aligned + sizeof(type);

inline void ReadInStaticVariable(StaticVarRef* varRef, uint8_t* ptr) {}

// The cached static files are packed byte after byte, so their words sit at any address: read them a byte at a time.
// (The word loads read them rotated, as the ARM11 does unaligned: counts came out huge, the values were skipped, and
// tables such as the Blue Spheres rings' scales stayed zero: no rings.)
static inline uint32 CacheU32(const uint8_t *p) { return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24); }
static inline uint16 CacheU16(const uint8_t *p) { return (uint16)(p[0] | (p[1] << 8)); }

void RSDK::LoadStaticVariables(uint8 *classPtr, uint32 *hash, int32 readOffset)
{
    char fullFilePath[0x40];

    const char *hexChars = "0123456789ABCDEF";
    volatile char classHash[]     = "00000000000000000000000000000000";

    int32 strPos = 0;
    for (int32 i = 0; i < 32; i += 4) classHash[strPos++] = hexChars[(hash[0] >> i) & 0xF];
    for (int32 i = 0; i < 32; i += 4) classHash[strPos++] = hexChars[(hash[1] >> i) & 0xF];
    for (int32 i = 0; i < 32; i += 4) classHash[strPos++] = hexChars[(hash[2] >> i) & 0xF];
    for (int32 i = 0; i < 32; i += 4) classHash[strPos++] = hexChars[(hash[3] >> i) & 0xF];

    //sprintf_s(fullFilePath, sizeof(fullFilePath), "Data/Objects/Static/%s.bin", classHash);

    //FileInfo info;
    //InitFileInfo(&info);

    // TODO: add file reading support back in at some point
    StaticVarRef* varRef = NULL;
    GetCachedStaticVar((char*) classHash, &varRef);
    
    if (varRef) {
        //uint32 sig = ReadInt32(&info, false);
        uint8_t* ptr = varRef->ref;
        volatile uint32 sig = CacheU32(ptr);

        ptr += 4;

        if (sig != RSDK_SIGNATURE_OBJ) {
            //CloseFile(&info);
            return;
        }

        int32 dataPos = 4;
        int32 cachePos = 4;
        // Until the file's end (it compared the object's offset with the file's size: a class whose variables reach past
        // the file's length stopped early, e.g. BSS_Collectable after its 24 animators, before the rings' scale tables)
        while (cachePos < varRef->size) {
            //int32 type      = ReadInt8(&info);
            //int32 arraySize = ReadInt32(&info, false);
            int32 type = *((uint8_t*) ptr);
            ptr++;
            cachePos++;

            int32 arraySize = (int32)CacheU32(ptr);
            ptr += 4;
            cachePos += 4;

            bool32 hasValues = (type & 0x80) != 0;

            type &= 0x7F;

            int32 aligned = 0;
            if (hasValues) {
                //uint32 count = ReadInt32(&info, false);
                uint32 count = CacheU32(ptr);
                ptr += 4;
                cachePos += 4;

                switch (type) {
                    default:
#if !RETRO_USE_ORIGINAL_CODE
                        PrintLog(PRINT_NORMAL, "Invalid static variable type: %d", type);
#endif
                        break;

                    case SVAR_UINT8:
                    case SVAR_INT8:
                        //if (info.readPos + (count * sizeof(uint8)) <= info.fileSize && &classPtr[dataPos]) {
                        if (cachePos + (count * sizeof(uint8)) <= varRef->size && &classPtr[dataPos]) {
                        if (dataPos)
                            for (int32 i = 0; i < count * sizeof(uint8); i += sizeof(uint8)) {
                              //ReadBytes(&info, &classPtr[dataPos + i], sizeof(uint8));
                              *(uint8_t*) &classPtr[dataPos + i] = *((uint8_t*) ptr);
                              ptr++;
                              cachePos++;
                            }
                        }
                        else {
                            //info.readPos += count * sizeof(uint8);
                            cachePos += count * sizeof(uint8_t);
                            ptr += count * sizeof(uint8_t);
                        }

                        dataPos += count * sizeof(uint8);
                        break;

                    case SVAR_UINT16:
                    case SVAR_INT16: {
                        ALIGN_TO(int16);

                        //if (info.readPos + (count * sizeof(int16)) <= info.fileSize && &classPtr[dataPos]) {
                        if (cachePos + (count * sizeof(int16)) <= varRef->size && &classPtr[dataPos]) {
                            for (int32 i = 0; i < count * sizeof(int16); i += sizeof(int16)) {
#if !RETRO_USE_ORIGINAL_CODE
                                //*(int16 *)&classPtr[dataPos + i] = ReadInt16(&info);
                                *(int16*) &classPtr[dataPos + i] = (int16)CacheU16(ptr);
                                ptr += 2;
                                cachePos += 2;
#else
                                // This only works as intended on little-endian CPUs.
                                ReadBytes(&info, &classPtr[dataPos + i], sizeof(int16));

#endif
                            }
                        }
                        else {
                            //info.readPos += count * sizeof(int16);
                            cachePos += count * sizeof(int16);
                            ptr += count * sizeof(int16);
                        }

                        dataPos += sizeof(int16) * count;
                        break;
                    }

                    case SVAR_UINT32:
                    case SVAR_INT32: {
                        ALIGN_TO(int32);

                        //if (info.readPos + (count * sizeof(int32)) <= info.fileSize && &classPtr[dataPos]) {
                        if (cachePos + (count * sizeof(int32)) <= varRef->size && &classPtr[dataPos]) {
                            for (int32 i = 0; i < count * sizeof(int32); i += sizeof(int32)) {
#if !RETRO_USE_ORIGINAL_CODE
                                //*(int32 *)&classPtr[dataPos + i] = ReadInt32(&info, false);
                                *(int32*) &classPtr[dataPos + i] = (int32)CacheU32(ptr);
                                ptr += 4;
                                cachePos += 4;
#else
                                // This only works as intended on little-endian CPUs.
                                ReadBytes(&info, &classPtr[dataPos + i], sizeof(int32));

#endif
                            }
                        }
                        else {
                            //info.readPos += count * sizeof(int32);
                            cachePos += count * sizeof(int32);
                            ptr += count * sizeof(int32);
                        }

                        dataPos += sizeof(int32) * count;
                        break;
                    }

                    case SVAR_BOOL: {
                        ALIGN_TO(bool32);

                        //if (info.readPos + (count * sizeof(bool32)) <= info.fileSize && &classPtr[dataPos]) {
                        if (cachePos + (count * sizeof(bool32)) <= varRef->size && &classPtr[dataPos]) {
                            for (int32 i = 0; i < count * sizeof(bool32); i += sizeof(bool32)) {
#if !RETRO_USE_ORIGINAL_CODE
                                //*(bool32 *)&classPtr[dataPos + i] = (bool32)ReadInt32(&info, false);
                                *(bool32*) &classPtr[dataPos + i] = (bool32)CacheU32(ptr);
                                ptr += 4;
                                cachePos += 4;
#else
                                // This only works as intended on little-endian CPUs.
                                ReadBytes(&info, &classPtr[dataPos + i], sizeof(bool32));

#endif
                            }
                        }
                        else {
                            //info.readPos += count * sizeof(bool32);
                            cachePos += count * sizeof(bool32);
                            ptr += count * sizeof(bool32);
                        }

                        dataPos += sizeof(bool32) * count;
                        break;
                    }
                }
            }
            else {
                switch (type) {
                    case SVAR_UINT8:
                    case SVAR_INT8: dataPos += sizeof(uint8) * arraySize; break;

                    case SVAR_UINT16:
                    case SVAR_INT16:
                        ALIGN_TO(int16);

                        dataPos += sizeof(int16) * arraySize;
                        break;

                    case SVAR_UINT32:
                    case SVAR_INT32:
                        ALIGN_TO(int32);

                        dataPos += sizeof(int32) * arraySize;
                        break;

                    case SVAR_BOOL:
                        ALIGN_TO(bool32);

                        dataPos += sizeof(bool32) * arraySize;
                        break;

                    case SVAR_POINTER:
                        ALIGN_TO(void *);

                        dataPos += sizeof(void *) * arraySize;
                        break;

                    case SVAR_VECTOR2:
                        ALIGN_TO(int32);

                        dataPos += sizeof(Vector2) * arraySize;
                        break;

                    case SVAR_STRING:
                        ALIGN_TO(void *);

                        dataPos += sizeof(String) * arraySize;
                        break;

                    case SVAR_ANIMATOR:
                        ALIGN_TO(void *);

                        dataPos += sizeof(Animator) * arraySize;
                        break;

                    case SVAR_HITBOX:
                        ALIGN_TO(int16);

                        dataPos += sizeof(Hitbox) * arraySize;
                        break;

                    case SVAR_SPRITEFRAME:
                        ALIGN_TO(int16);

                        dataPos += sizeof(GameSpriteFrame) * arraySize;
                        break;

                    default:
#if !RETRO_USE_ORIGINAL_CODE
                        PrintLog(PRINT_NORMAL, "Invalid data type: %d", type);
#endif
                        break;
                }
            }
        }

        //CloseFile(&info);
    }
}

void RSDK::InitObjects()
{
    sceneInfo.entitySlot = 0;
    sceneInfo.createSlot = ENTITY_COUNT - 0x100;
    cameraCount          = 0;

    BottomUi::LoadPhase("Objects", 0.5f, 1.0f);
#if RETRO_PLATFORM == RETRO_3DS
    const unsigned long long tStageLoad = svcGetSystemTick();
#endif
    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
#if RETRO_USE_MOD_LOADER
        currentObjectID = o;
#endif
        BottomUi::LoadItem(o, sceneInfo.classCount);

        if (objectClassList[stageObjectIDs[o]].stageLoad)
            objectClassList[stageObjectIDs[o]].stageLoad();
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONSTAGELOAD, NULL);
#endif
#if RETRO_PLATFORM == RETRO_3DS
    readerStats.stageLoadTicks += svcGetSystemTick() - tStageLoad;
    TicksTo timedCreate(readerStats.createTicks);
#endif

    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entitySlot = e;
        sceneInfo.entity     = &objectEntityList[e];

        if (sceneInfo.entity->classID) {
            if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].create) {
                sceneInfo.entity->interaction = true;
                UI_VIEW_UPDATE();
                objectClassList[stageObjectIDs[sceneInfo.entity->classID]].create(NULL);
            }
        }
    }

    sceneInfo.state = ENGINESTATE_REGULAR;

    if (!cameraCount)
        AddCamera(&screens[0].position, TO_FIXED(screens[0].center.x), TO_FIXED(screens[0].center.y), false);
}
void RSDK::ProcessObjects()
{
    DEV_STAGE(STAGE_UPDATE);
#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA
    PortGame_Tick();
#endif
    for (int32 i = 0; i < DRAWGROUP_COUNT; ++i) drawGroups[i].entityCount = 0;

    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
#if RETRO_USE_MOD_LOADER
        currentObjectID = o;
#endif

        ObjectClass *classInfo = &objectClassList[stageObjectIDs[o]];
        if ((*classInfo->staticVars)->active == ACTIVE_ALWAYS || (*classInfo->staticVars)->active == ACTIVE_NORMAL) {
            if (classInfo->staticUpdate)
                classInfo->staticUpdate();
        }
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONSTATICUPDATE, INT_TO_VOID(ENGINESTATE_REGULAR));
#endif

    for (int32 s = 0; s < cameraCount; ++s) {
        CameraInfo *camera = &cameras[s];

        if (camera->targetPos) {
            if (camera->worldRelative) {
                camera->position.x = camera->targetPos->x;
                camera->position.y = camera->targetPos->y;
            }
            else {
                camera->position.x = TO_FIXED(camera->targetPos->x);
                camera->position.y = TO_FIXED(camera->targetPos->y);
            }
        }
    }

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];
        if (entityClassShadow[e] != sceneInfo.entity->classID && sceneInfo.entity->classID)
        {
            ++entityShadowMiss; // a classID written behind the engine's back: the frame's foreach_all missed it
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
            if (entityShadowMiss <= 32)
                DevTools::Log("shadow miss: slot %d class %s (shadow %d)", e, objectClassList[stageObjectIDs[sceneInfo.entity->classID]].name, entityClassShadow[e]);
#endif
        }
        entityClassShadow[e] = sceneInfo.entity->classID;
        if (sceneInfo.entity->classID) {
            switch (sceneInfo.entity->active) {
                default:
                case ACTIVE_DISABLED: break;

                case ACTIVE_NEVER:
                case ACTIVE_PAUSED: sceneInfo.entity->inRange = false; break;

                case ACTIVE_ALWAYS:
                case ACTIVE_NORMAL: sceneInfo.entity->inRange = true; break;

                case ACTIVE_BOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = abs(sceneInfo.entity->position.x - cameras[s].position.x);
                        int32 sy = abs(sceneInfo.entity->position.y - cameras[s].position.y);

                        if (sx <= BoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x, cameras[s].offset.x)
                            && sy <= BoundsLimit(sceneInfo.entity->updateRange.y + cameras[s].offset.y, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_XBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = abs(sceneInfo.entity->position.x - cameras[s].position.x);

                        if (sx <= BoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_YBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sy = abs(sceneInfo.entity->position.y - cameras[s].position.y);

                        if (sy <= BoundsLimit(sceneInfo.entity->updateRange.y + cameras[s].offset.y, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_RBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = FROM_FIXED(abs(sceneInfo.entity->position.x - cameras[s].position.x));
                        int32 sy = FROM_FIXED(abs(sceneInfo.entity->position.y - cameras[s].position.y));

                        if (sx * sx + sy * sy <= RBoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;
            }

            if (sceneInfo.entity->inRange) {
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
                const u64 tObj = svcGetSystemTick();
#endif
                if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update)
                    { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update(); }
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
                DevTools::objTicks[stageObjectIDs[sceneInfo.entity->classID]] += (uint32)(svcGetSystemTick() - tObj);
#endif

                if (sceneInfo.entity->drawGroup < DRAWGROUP_COUNT)
                    drawGroups[sceneInfo.entity->drawGroup].entries[drawGroups[sceneInfo.entity->drawGroup].entityCount++] = sceneInfo.entitySlot;
            }
        }
        else {
            sceneInfo.entity->inRange = false;
        }

        sceneInfo.entitySlot++;
    }
    entityShadowValid = true; // from here the shadow has seen every slot (the load and the first frame search the entities)

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONUPDATE, INT_TO_VOID(ENGINESTATE_REGULAR));
#endif

    for (int32 i = 0; i < TYPEGROUP_COUNT; ++i) typeGroups[i].entryCount = 0;

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->inRange && sceneInfo.entity->interaction) {
            typeGroups[GROUP_ALL].entries[typeGroups[GROUP_ALL].entryCount++] = e; // All active objects

            typeGroups[sceneInfo.entity->classID].entries[typeGroups[sceneInfo.entity->classID].entryCount++] = e; // class-based groups

            if (sceneInfo.entity->group >= TYPE_COUNT)
                typeGroups[sceneInfo.entity->group].entries[typeGroups[sceneInfo.entity->group].entryCount++] = e; // extra groups
        }

        sceneInfo.entitySlot++;
    }

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->inRange) {
            if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate)
                { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate(); }
        }

        sceneInfo.entity->onScreen = 0;
        sceneInfo.entitySlot++;
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONLATEUPDATE, INT_TO_VOID(ENGINESTATE_REGULAR));
#endif
}
void RSDK::ProcessPausedObjects()
{
    for (int32 i = 0; i < DRAWGROUP_COUNT; ++i) drawGroups[i].entityCount = 0;

    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
#if RETRO_USE_MOD_LOADER
        currentObjectID = o;
#endif

        ObjectClass *classInfo = &objectClassList[stageObjectIDs[o]];
        if ((*classInfo->staticVars)->active == ACTIVE_ALWAYS || (*classInfo->staticVars)->active == ACTIVE_PAUSED) {
            if (classInfo->staticUpdate)
                classInfo->staticUpdate();
        }
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONSTATICUPDATE, INT_TO_VOID(ENGINESTATE_PAUSED));
#endif

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->classID) {
            if (sceneInfo.entity->active == ACTIVE_ALWAYS || sceneInfo.entity->active == ACTIVE_PAUSED) {
                if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update)
                    { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update(); }

                if (sceneInfo.entity->drawGroup < DRAWGROUP_COUNT)
                    drawGroups[sceneInfo.entity->drawGroup].entries[drawGroups[sceneInfo.entity->drawGroup].entityCount++] = sceneInfo.entitySlot;
            }
        }
        else {
            sceneInfo.entity->inRange = false;
        }

        sceneInfo.entitySlot++;
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONUPDATE, INT_TO_VOID(ENGINESTATE_PAUSED));
#endif

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->active == ACTIVE_ALWAYS || sceneInfo.entity->active == ACTIVE_PAUSED) {
            if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate)
                { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate(); }
        }

        sceneInfo.entity->onScreen = 0;
        sceneInfo.entitySlot++;
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONLATEUPDATE, INT_TO_VOID(ENGINESTATE_PAUSED));
#endif
}
void RSDK::ProcessFrozenObjects()
{
    for (int32 i = 0; i < DRAWGROUP_COUNT; ++i) drawGroups[i].entityCount = 0;

    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
#if RETRO_USE_MOD_LOADER
        currentObjectID = o;
#endif

        ObjectClass *classInfo = &objectClassList[stageObjectIDs[o]];
        if ((*classInfo->staticVars)->active == ACTIVE_ALWAYS || (*classInfo->staticVars)->active == ACTIVE_PAUSED) {
            if (classInfo->staticUpdate)
                classInfo->staticUpdate();
        }
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONSTATICUPDATE, INT_TO_VOID(ENGINESTATE_FROZEN));
#endif

    for (int32 s = 0; s < cameraCount; ++s) {
        CameraInfo *camera = &cameras[s];

        if (camera->targetPos) {
            if (camera->worldRelative) {
                camera->position.x = camera->targetPos->x;
                camera->position.y = camera->targetPos->y;
            }
            else {
                camera->position.x = TO_FIXED(camera->targetPos->x);
                camera->position.y = TO_FIXED(camera->targetPos->y);
            }
        }
    }

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->classID) {
            switch (sceneInfo.entity->active) {
                default:
                case ACTIVE_DISABLED: break;

                case ACTIVE_NEVER:
                case ACTIVE_PAUSED: sceneInfo.entity->inRange = false; break;

                case ACTIVE_ALWAYS:
                case ACTIVE_NORMAL: sceneInfo.entity->inRange = true; break;

                case ACTIVE_BOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = abs(sceneInfo.entity->position.x - cameras[s].position.x);
                        int32 sy = abs(sceneInfo.entity->position.y - cameras[s].position.y);

                        if (sx <= BoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x, cameras[s].offset.x)
                            && sy <= BoundsLimit(sceneInfo.entity->updateRange.y + cameras[s].offset.y, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_XBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = abs(sceneInfo.entity->position.x - cameras[s].position.x);

                        if (sx <= BoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_YBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sy = abs(sceneInfo.entity->position.y - cameras[s].position.y);

                        if (sy <= BoundsLimit(sceneInfo.entity->updateRange.y + cameras[s].offset.y, cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;

                case ACTIVE_RBOUNDS:
                    sceneInfo.entity->inRange = false;

                    for (int32 s = 0; s < cameraCount; ++s) {
                        int32 sx = FROM_FIXED(abs(sceneInfo.entity->position.x - cameras[s].position.x));
                        int32 sy = FROM_FIXED(abs(sceneInfo.entity->position.y - cameras[s].position.y));

                        if (sx * sx + sy * sy <= RBoundsLimit(sceneInfo.entity->updateRange.x + cameras[s].offset.x)) {
                            sceneInfo.entity->inRange = true;
                            break;
                        }
                    }
                    break;
            }

            if (sceneInfo.entity->inRange) {
                if (sceneInfo.entity->active == ACTIVE_ALWAYS || sceneInfo.entity->active == ACTIVE_PAUSED) {
                    if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update)
                        { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].update(); }
                }

                if (sceneInfo.entity->drawGroup < DRAWGROUP_COUNT)
                    drawGroups[sceneInfo.entity->drawGroup].entries[drawGroups[sceneInfo.entity->drawGroup].entityCount++] = sceneInfo.entitySlot;
            }
        }
        else {
            sceneInfo.entity->inRange = false;
        }

        sceneInfo.entitySlot++;
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONUPDATE, INT_TO_VOID(ENGINESTATE_FROZEN));
#endif

    for (int32 i = 0; i < TYPEGROUP_COUNT; ++i) typeGroups[i].entryCount = 0;

    sceneInfo.entitySlot = 0;
    for (int32 e = 0; e < ENTITY_COUNT; ++e) {
        sceneInfo.entity = &objectEntityList[e];

        if (sceneInfo.entity->inRange) {
            if (sceneInfo.entity->active == ACTIVE_ALWAYS || sceneInfo.entity->active == ACTIVE_PAUSED) {
                if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate)
                    { UI_VIEW_UPDATE(); objectClassList[stageObjectIDs[sceneInfo.entity->classID]].lateUpdate(); }
            }

            if (sceneInfo.entity->interaction) {
                typeGroups[GROUP_ALL].entries[typeGroups[GROUP_ALL].entryCount++] = e; // All active entities

                typeGroups[sceneInfo.entity->classID].entries[typeGroups[sceneInfo.entity->classID].entryCount++] = e; // type-based groups

                if (sceneInfo.entity->group >= TYPE_COUNT)
                    typeGroups[sceneInfo.entity->group].entries[typeGroups[sceneInfo.entity->group].entryCount++] = e; // extra groups
            }
        }

        sceneInfo.entity->onScreen = 0;
        sceneInfo.entitySlot++;
    }

#if RETRO_USE_MOD_LOADER
    RunModCallbacks(MODCB_ONLATEUPDATE, INT_TO_VOID(ENGINESTATE_FROZEN));
#endif
}
#if !RETRO_USE_ORIGINAL_CODE
// The order the original's bubble sort gives (deepest zdepth first, equal ones as they were: it is stable), by a merge
// sort over the depths read once. The bubble sort read two entities' zdepth for each of its n^2 / 2 steps: a Special
// Stage+ with hundreds of rings and spheres in one sorted group spent 5 ms of a Vita frame there.
static void SortDrawList(DrawList *list)
{
    static int32 key[ENTITY_COUNT], keyTmp[ENTITY_COUNT];
    static uint16 tmp[ENTITY_COUNT];
    const int32 n = list->entityCount;
    if (n < 2)
        return;
    uint16 *a = list->entries;
    for (int32 i = 0; i < n; ++i) key[i] = objectEntityList[a[i]].zdepth;
    int32 *ka = key, *kb = keyTmp;
    uint16 *va = a, *vb = tmp;
    for (int32 width = 1; width < n; width *= 2) {
        for (int32 lo = 0; lo < n; lo += 2 * width) {
            const int32 mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
            int32 i = lo, j = mid, k = lo;
            while (i < mid && j < hi) {
                if (ka[j] > ka[i]) // a later one goes first only when deeper
                    kb[k] = ka[j], vb[k++] = va[j++];
                else
                    kb[k] = ka[i], vb[k++] = va[i++];
            }
            while (i < mid) kb[k] = ka[i], vb[k++] = va[i++];
            while (j < hi) kb[k] = ka[j], vb[k++] = va[j++];
        }
        int32 *kt = ka;
        ka = kb, kb = kt;
        uint16 *vt = va;
        va = vb, vb = vt;
    }
    if (va != a)
        memcpy(a, va, n * sizeof(uint16));
}
#endif

void RSDK::ProcessObjectDrawLists()
{
    DEV_STAGE(STAGE_DRAW);
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
    DevTools::OrderBegin();
#endif
#if RETRO_PLATFORM == RETRO_3DS
    // In a netplay match a skipped picture's draw lists run all the same, muted: the objects' Draw functions and onScreen
    // are part of the game, and the other console may well be drawing this one.
    const bool netMatch = NetPlay::Playing(), noPicture = RenderDevice::CheckForFrameSkip() || !DEV_SW_DRAW;
    if (noPicture && !netMatch)
      return;
#elif RETRO_PLATFORM == RETRO_VITA
    const bool netMatch = NetPlay::Playing(), noPicture = RenderDevice::CheckForFrameSkip(); // (the same, and FRAME SKIP's late passes)
    if (noPicture && !netMatch)
        return;
#endif

    if (sceneInfo.state != ENGINESTATE_LOAD && sceneInfo.state != (ENGINESTATE_LOAD | ENGINESTATE_STEPOVER)) {
#if RETRO_GPUFRAME
        viewScreen    = NetPlay::ViewScreen(videoSettings.screenCount);
        currentScreen = &screens[viewScreen];
        if (!netMatch)
            GpuFrame::Begin();
#endif
        for (int32 s = 0; s < videoSettings.screenCount; ++s) {
            currentScreen             = &screens[s];
            sceneInfo.currentScreenID = s;
#if RETRO_GPUFRAME
            GpuFrame::muted = netMatch && (noPicture || s != viewScreen);
            if (netMatch && !GpuFrame::muted)
                GpuFrame::Begin();
#endif

            for (int32 l = 0; l < DRAWGROUP_COUNT; ++l) drawGroups[l].layerCount = 0;

            for (int32 t = 0; t < LAYER_COUNT; ++t) {
                uint8 drawGroup = tileLayers[t].drawGroup[s];

                if (drawGroup < DRAWGROUP_COUNT)
                    drawGroups[drawGroup].layerDrawList[drawGroups[drawGroup].layerCount++] = t;
            }

            sceneInfo.currentDrawGroup = 0;
            for (int32 l = 0; l < DRAWGROUP_COUNT; ++l) {
                if (engine.drawGroupVisible[l]) {
                    DrawList *list = &drawGroups[l];

                    if (list->hookCB)
                        list->hookCB();

                    if (list->sorted) {
#if RETRO_USE_ORIGINAL_CODE
                        for (int32 e = 0; e < list->entityCount; ++e) {
                            for (int32 i = list->entityCount - 1; i > e; --i) {
                                int32 slot1 = list->entries[i - 1];
                                int32 slot2 = list->entries[i];
                                if (objectEntityList[slot2].zdepth > objectEntityList[slot1].zdepth) {
                                    list->entries[i - 1] = slot2;
                                    list->entries[i]     = slot1;
                                }
                            }
                        }
#else
                        SortDrawList(list);
#endif
                    }

                    for (int32 i = 0; i < list->entityCount; ++i) {
                        sceneInfo.entitySlot = list->entries[i];
                        validDraw            = false;
#if RETRO_GPUFRAME
                        GpuFrame::onScreen   = false;
#endif
                        sceneInfo.entity     = &objectEntityList[list->entries[i]];
#if RETRO_PLATFORM == RETRO_3DS
                        if (sceneInfo.entity->visible && !DEV_HIDE_CLASS(sceneInfo.entity->classID)) {
#else
                        if (sceneInfo.entity->visible) {
#endif
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
                            const u64 tDraw = svcGetSystemTick();
#endif
#if RETRO_PLATFORM == RETRO_VITA && RETRO_GPUFRAME
                            UiView uiView(sceneInfo.entity->classID, true);
#endif
                            if (objectClassList[stageObjectIDs[sceneInfo.entity->classID]].draw)
                                objectClassList[stageObjectIDs[sceneInfo.entity->classID]].draw();
#if RETRO_PLATFORM == RETRO_3DS && MANIA_DEV_TOOLS
                            DevTools::objDrawTicks[stageObjectIDs[sceneInfo.entity->classID]] += (uint32)(svcGetSystemTick() - tDraw);
#endif

#if RETRO_VER_EGS || RETRO_USE_DUMMY_ACHIEVEMENTS
#if RETRO_GPUFRAME
                            const bool onScreen = GpuFrame::onScreen; // the notice is this console's own
#endif
                            if (i == list->entityCount - 1)
                                SKU::DrawAchievements();
#if RETRO_GPUFRAME
                            GpuFrame::onScreen = onScreen;
#endif
#endif
#if RETRO_GPUFRAME
                            if (netMatch)
                                validDraw = GpuFrame::onScreen;
#endif

                            sceneInfo.entity->onScreen |= validDraw << sceneInfo.currentScreenID;
                        }
#if RETRO_PLATFORM == RETRO_3DS
                        else if (sceneInfo.entity->visible)
                            PortGame_HiddenDraw(sceneInfo.entity->classID); // the hidden HUD's draw also counts down the swap cooldown
#endif
                    }

                    for (int32 i = 0; i < list->layerCount; ++i) {
                        TileLayer *layer = &tileLayers[list->layerDrawList[i]];

#if RETRO_USE_MOD_LOADER
                        RunModCallbacks(MODCB_ONSCANLINECB, (void *)layer->scanlineCallback);
#endif
                        if (layer->scanlineCallback && scanlines)
                            layer->scanlineCallback(scanlines);
#if RETRO_GPUFRAME
                        else if (!GpuFrame::muted) // (it only fills the scanlines, which nobody draws now)
#else
                        else
#endif
                            ProcessParallax(layer);

                        switch (layer->type) {
                            case LAYER_HSCROLL: DrawLayerHScroll(layer); break;
                            case LAYER_VSCROLL: DrawLayerVScroll(layer); break;
                            case LAYER_ROTOZOOM: DrawLayerRotozoom(layer); break;
                            case LAYER_BASIC: DrawLayerBasic(layer); break;
                            default: break;
                        }
                    }

#if RETRO_USE_MOD_LOADER
                    RunModCallbacks(MODCB_ONDRAW, INT_TO_VOID(l));
#endif

                    if (currentScreen->clipBound_X1 > 0)
                        currentScreen->clipBound_X1 = 0;

                    if (currentScreen->clipBound_Y1 > 0)
                        currentScreen->clipBound_Y1 = 0;

                    if (currentScreen->size.x >= 0) {
                        if (currentScreen->clipBound_X2 < currentScreen->size.x)
                            currentScreen->clipBound_X2 = currentScreen->size.x;
                    }
                    else {
                        currentScreen->clipBound_X2 = 0;
                    }

                    if (currentScreen->size.y >= 0) {
                        if (currentScreen->clipBound_Y2 < currentScreen->size.y)
                            currentScreen->clipBound_Y2 = currentScreen->size.y;
                    }
                    else {
                        currentScreen->clipBound_Y2 = 0;
                    }
                }

                sceneInfo.currentDrawGroup++;
            }

#if !RETRO_USE_ORIGINAL_CODE
            if (engine.showUpdateRanges) {
                for (int32 l = 0; l < DRAWGROUP_COUNT; ++l) {
                    if (engine.drawGroupVisible[l]) {
                        DrawList *list = &drawGroups[l];
                        for (int32 i = 0; i < list->entityCount; ++i) {
                            Entity *entity     = &objectEntityList[list->entries[i]];

                            if (entity->visible || (engine.showUpdateRanges & 2)) {
                                switch (entity->active) {
                                    default:
                                    case ACTIVE_DISABLED:
                                    case ACTIVE_NEVER: break;

                                    case ACTIVE_ALWAYS:
                                    case ACTIVE_NORMAL: 
                                    case ACTIVE_PAUSED:
                                        DrawRectangle(entity->position.x, entity->position.y, TO_FIXED(1), TO_FIXED(1), 0x0000FF, 0xFF, INK_NONE,
                                                      false);
                                        break;

                                    case ACTIVE_BOUNDS:
                                        DrawLine(entity->position.x - entity->updateRange.x, entity->position.y - entity->updateRange.y,
                                                 entity->position.x + entity->updateRange.x, entity->position.y - entity->updateRange.y, 0x0000FF,
                                                 0xFF, INK_NONE, false);

                                        DrawLine(entity->position.x - entity->updateRange.x, entity->position.y + entity->updateRange.y,
                                                 entity->position.x + entity->updateRange.x, entity->position.y + entity->updateRange.y, 0x0000FF,
                                                 0xFF, INK_NONE, false);

                                        DrawLine(entity->position.x - entity->updateRange.x, entity->position.y - entity->updateRange.y,
                                                 entity->position.x - entity->updateRange.x, entity->position.y + entity->updateRange.y, 0x0000FF,
                                                 0xFF, INK_NONE, false);

                                        DrawLine(entity->position.x + entity->updateRange.x, entity->position.y - entity->updateRange.y,
                                                 entity->position.x + entity->updateRange.x, entity->position.y + entity->updateRange.y, 0x0000FF,
                                                 0xFF, INK_NONE, false);
                                        break;

                                    case ACTIVE_XBOUNDS:
                                        DrawLine(entity->position.x - entity->updateRange.x, TO_FIXED(currentScreen->position.y),
                                                 entity->position.x - entity->updateRange.x,
                                                 TO_FIXED(currentScreen->position.y + currentScreen->size.y), 0x0000FF, 0xFF, INK_NONE, false);

                                        DrawLine(entity->position.x + entity->updateRange.x, TO_FIXED(currentScreen->position.y),
                                                 entity->position.x + entity->updateRange.x,
                                                 TO_FIXED(currentScreen->position.y + currentScreen->size.y), 0x0000FF, 0xFF, INK_NONE, false);
                                        break;

                                    case ACTIVE_YBOUNDS:
                                        DrawLine(TO_FIXED(currentScreen->position.x), entity->position.y - entity->updateRange.y,
                                                 TO_FIXED(currentScreen->position.x + currentScreen->size.x),
                                                 entity->position.y - entity->updateRange.y, 0x0000FF, 0xFF, INK_NONE, false);

                                        DrawLine(TO_FIXED(currentScreen->position.x), entity->position.y + entity->updateRange.y,
                                                 TO_FIXED(currentScreen->position.x + currentScreen->size.x),
                                                 entity->position.y + entity->updateRange.y, 0x0000FF, 0xFF, INK_NONE, false);
                                        break;

                                    case ACTIVE_RBOUNDS:
                                        DrawCircleOutline(entity->position.x, entity->position.y, FROM_FIXED(entity->updateRange.x),
                                                          FROM_FIXED(entity->updateRange.x) + 1, 0x0000FF, 0xFF, INK_NONE, false);
                                        break;
                                }
                            }
                        }
                    }
                }
            }

            if (engine.showEntityInfo) {
                for (int32 l = 0; l < DRAWGROUP_COUNT; ++l) {
                    if (engine.drawGroupVisible[l]) {
                        DrawList *list = &drawGroups[l];
                        for (int32 i = 0; i < list->entityCount; ++i) {
                            Entity *entity = &objectEntityList[list->entries[i]];

                            if (entity->visible || (engine.showEntityInfo & 2)) {
                                char buffer[0x100];
                                sprintf_s(buffer, sizeof(buffer), "%s\nx: %g\ny: %g", objectClassList[stageObjectIDs[entity->classID]].name,
                                          entity->position.x / 65536.0f, entity->position.y / 65536.0f);

                                DrawDevString(buffer, FROM_FIXED(entity->position.x) - currentScreen->position.x,
                                              FROM_FIXED(entity->position.y) - currentScreen->position.y, ALIGN_LEFT, 0xF0F0F0);
                            }
                        }
                    }
                }
            }

            if (showHitboxes) {
                for (int32 i = 0; i < debugHitboxCount; ++i) {
                    DebugHitboxInfo *info = &debugHitboxList[i];
                    int32 x               = info->pos.x + TO_FIXED(info->hitbox.left);
                    int32 y               = info->pos.y + TO_FIXED(info->hitbox.top);
                    int32 w               = abs((info->pos.x + TO_FIXED(info->hitbox.right)) - x);
                    int32 h               = abs((info->pos.y + TO_FIXED(info->hitbox.bottom)) - y);

                    switch (info->type) {
                        case H_TYPE_TOUCH: DrawRectangle(x, y, w, h, info->collision ? 0x808000 : 0xFF0000, 0x60, INK_ALPHA, false); break;

                        case H_TYPE_CIRCLE:
                            DrawCircle(info->pos.x, info->pos.y, info->hitbox.left, info->collision ? 0x808000 : 0xFF0000, 0x60, INK_ALPHA, false);
                            break;

                        case H_TYPE_BOX:
                            DrawRectangle(x, y, w, h, 0x0000FF, 0x60, INK_ALPHA, false);

                            if (info->collision & 1) // top
                                DrawRectangle(x, y, w, TO_FIXED(1), 0xFFFF00, 0xC0, INK_ALPHA, false);

                            if (info->collision & 8) // bottom
                                DrawRectangle(x, y + h, w, TO_FIXED(1), 0xFFFF00, 0xC0, INK_ALPHA, false);

                            if (info->collision & 2) { // left
                                int32 sy = y;
                                int32 sh = h;

                                if (info->collision & 1) {
                                    sy += TO_FIXED(1);
                                    sh -= TO_FIXED(1);
                                }

                                if (info->collision & 8)
                                    sh -= TO_FIXED(1);

                                DrawRectangle(x, sy, TO_FIXED(1), sh, 0xFFFF00, 0xC0, INK_ALPHA, false);
                            }

                            if (info->collision & 4) { // right
                                int32 sy = y;
                                int32 sh = h;

                                if (info->collision & 1) {
                                    sy += TO_FIXED(1);
                                    sh -= TO_FIXED(1);
                                }

                                if (info->collision & 8)
                                    sh -= TO_FIXED(1);

                                DrawRectangle(x + w, sy, TO_FIXED(1), sh, 0xFFFF00, 0xC0, INK_ALPHA, false);
                            }
                            break;

                        case H_TYPE_PLAT:
                            DrawRectangle(x, y, w, h, 0x00FF00, 0x60, INK_ALPHA, false);

                            if (info->collision & 1) // top
                                DrawRectangle(x, y, w, TO_FIXED(1), 0xFFFF00, 0xC0, INK_ALPHA, false);

                            if (info->collision & 8) // bottom
                                DrawRectangle(x, y + h, w, TO_FIXED(1), 0xFFFF00, 0xC0, INK_ALPHA, false);
                            break;
                    }
                }
            }

            if (engine.showPaletteOverlay) {
                for (int32 p = 0; p < PALETTE_BANK_COUNT; ++p) {
                    int32 x = (videoSettings.pixWidth - (0x10 << 3));
                    int32 y = (SCREEN_YSIZE - (0x10 << 2));

                    for (int32 c = 0; c < PALETTE_BANK_SIZE; ++c) {
                        uint32 clr = GetPaletteEntry(p, c);

                        DrawRectangle(x + ((c & 0xF) << 1) + ((p % (PALETTE_BANK_COUNT / 2)) * (2 * 16)),
                                      y + ((c >> 4) << 1) + ((p / (PALETTE_BANK_COUNT / 2)) * (2 * 16)), 2, 2, clr, 0xFF, INK_NONE, true);
                    }
                }
            }

#endif

#if RETRO_GPUFRAME
            if (netMatch && !GpuFrame::muted)
                GpuFrame::End(); // before the other player's screen, which is not this console's
            GpuFrame::muted = false;
#endif
            currentScreen++;
            sceneInfo.currentScreenID++;
        }
#if RETRO_GPUFRAME
        if (!netMatch)
            GpuFrame::End();
#endif
    }
}

uint16 RSDK::FindObject(const char *name)
{
    RETRO_HASH_MD5(hash);
    GEN_HASH_MD5(name, hash);

    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
        if (HASH_MATCH_MD5(hash, objectClassList[stageObjectIDs[o]].hash))
            return o;
    }

    return TYPE_DEFAULTOBJECT;
}

int32 RSDK::GetEntityCount(uint16 classID, bool32 isActive)
{
    if (classID >= TYPE_COUNT)
        return 0;
    if (isActive)
        return typeGroups[classID].entryCount;

    int32 entityCount = 0;
    for (int32 i = 0; i < ENTITY_COUNT; ++i) {
        if (objectEntityList[i].classID == classID)
            entityCount++;
    }

    return entityCount;
}

void RSDK::ResetEntity(Entity *entity, uint16 classID, void *data)
{
    if (entity) {
        ObjectClass *info = &objectClassList[stageObjectIDs[classID]];
        memset(entity, 0, info->entityClassSize);

        if (info->create) {
            Entity *curEnt = sceneInfo.entity;

            sceneInfo.entity              = entity;
            sceneInfo.entity->interaction = true;
#if RETRO_USE_MOD_LOADER
            int32 superStore          = superLevels[inheritLevel];
            superLevels[inheritLevel] = 0;
#endif
            {
                UI_VIEW_CREATE(classID);
                info->create(data);
            }
#if RETRO_USE_MOD_LOADER
            superLevels[inheritLevel] = superStore;
#endif
            sceneInfo.entity->classID = classID;
            ShadowClass(sceneInfo.entity, classID);

            sceneInfo.entity = curEnt;
        }

        entity->classID = classID;
        ShadowClass(entity, classID);
    }
}

void RSDK::ResetEntitySlot(uint16 slot, uint16 classID, void *data)
{
    ObjectClass *object = &objectClassList[stageObjectIDs[classID]];
    slot                = slot < ENTITY_COUNT ? slot : (ENTITY_COUNT - 1);

    Entity *entity = &objectEntityList[slot];
    memset(&objectEntityList[slot], 0, object->entityClassSize);

    if (object->create) {
        Entity *curEnt = sceneInfo.entity;

        sceneInfo.entity    = entity;
        entity->interaction = true;
#if RETRO_USE_MOD_LOADER
        int32 superStore          = superLevels[inheritLevel];
        superLevels[inheritLevel] = 0;
#endif
        {
            UI_VIEW_CREATE(classID);
            object->create(data);
        }
#if RETRO_USE_MOD_LOADER
        superLevels[inheritLevel] = superStore;
#endif
        entity->classID = classID;
        ShadowClass(entity, classID);

        sceneInfo.entity = curEnt;
    }
    else {
        entity->classID = classID;
        ShadowClass(entity, classID);
    }
}

Entity *RSDK::CreateEntity(uint16 classID, void *data, int32 x, int32 y)
{
    ObjectClass *object = &objectClassList[stageObjectIDs[classID]];
    Entity *entity      = &objectEntityList[sceneInfo.createSlot];

    int32 permCnt = 0, loopCnt = 0;
    while (entity->classID) {
        // after 16 loops, the game says fuck it and will start overwriting non-temp objects
        if (!entity->isPermanent && loopCnt >= 16)
            break;

        if (entity->isPermanent)
            ++permCnt;

        sceneInfo.createSlot++;
        if (sceneInfo.createSlot == ENTITY_COUNT) {
            sceneInfo.createSlot = TEMPENTITY_START;
            entity               = &objectEntityList[sceneInfo.createSlot];
        }
        else {
            entity = &objectEntityList[sceneInfo.createSlot];
        }

        if (permCnt >= TEMPENTITY_COUNT)
            break;

        ++loopCnt;
    }

    memset(entity, 0, object->entityClassSize);
    entity->position.x  = x;
    entity->position.y  = y;
    entity->interaction = true;

    if (object->create) {
        Entity *curEnt = sceneInfo.entity;

        sceneInfo.entity = entity;
#if RETRO_USE_MOD_LOADER
        int32 superStore          = superLevels[inheritLevel];
        superLevels[inheritLevel] = 0;
#endif
        {
            UI_VIEW_CREATE(classID);
            object->create(data);
        }
#if RETRO_USE_MOD_LOADER
        superLevels[inheritLevel] = superStore;
#endif
        entity->classID = classID;
        ShadowClass(entity, classID);

        sceneInfo.entity = curEnt;
    }
    else {
        entity->classID = classID;
        ShadowClass(entity, classID);
        entity->active  = ACTIVE_NORMAL;
        entity->visible = true;
    }

    return entity;
}

bool32 RSDK::GetActiveEntities(uint16 group, Entity **entity)
{
    if (group >= TYPEGROUP_COUNT)
        return false;

    if (!entity)
        return false;

    if (*entity) {
        ++foreachStackPtr->id;
    }
    else {
        foreachStackPtr++;
        foreachStackPtr->id = 0;
    }

    for (Entity *nextEntity = &objectEntityList[typeGroups[group].entries[foreachStackPtr->id]]; foreachStackPtr->id < typeGroups[group].entryCount;
         ++foreachStackPtr->id, nextEntity = &objectEntityList[typeGroups[group].entries[foreachStackPtr->id]]) {
        if (nextEntity->classID == group) {
            *entity = nextEntity;
            return true;
        }
    }

    foreachStackPtr--;

    return false;
}
bool32 RSDK::GetAllEntities(uint16 classID, Entity **entity)
{
    if (classID >= OBJECT_COUNT)
        return false;

    if (!entity)
        return false;

    if (*entity) {
        ++foreachStackPtr->id;
    }
    else {
        foreachStackPtr++;
        foreachStackPtr->id = 0;
    }

    for (; foreachStackPtr->id < ENTITY_COUNT; ++foreachStackPtr->id) {
        if (entityShadowValid && !entityShadowOff && entityClassShadow[foreachStackPtr->id] != classID)
            continue;
        Entity *nextEntity = &objectEntityList[foreachStackPtr->id];
        if (nextEntity->classID == classID) {
            *entity = nextEntity;
            return true;
        }
    }

    foreachStackPtr--;

    return false;
}

bool32 RSDK::CheckOnScreen(Entity *entity, Vector2 *range)
{
    if (!entity)
        return false;

    if (!range)
        range = &entity->updateRange;

    return CheckPosOnScreen(&entity->position, range);
}
bool32 RSDK::CheckPosOnScreen(Vector2 *position, Vector2 *range)
{
    if (!position || !range)
        return false;

    for (int32 s = 0; s < cameraCount; ++s) {
        int32 sx = abs(position->x - cameras[s].position.x);
        int32 sy = abs(position->y - cameras[s].position.y);

        if (sx <= range->x + cameras[s].offset.x && sy <= range->y + cameras[s].offset.y)
            return true;
    }

    return false;
}

void RSDK::ClearStageObjects()
{
    // Unload static object classes
    for (int32 o = 0; o < sceneInfo.classCount; ++o) {
        if (objectClassList[stageObjectIDs[o]].staticVars) {
            *objectClassList[stageObjectIDs[o]].staticVars = NULL;
        }
    }
}
