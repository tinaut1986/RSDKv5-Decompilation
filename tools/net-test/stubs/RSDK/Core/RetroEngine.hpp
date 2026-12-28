#pragma once
#include <3ds.h>
#define RETRO_3DS 1
#define RETRO_PLATFORM RETRO_3DS
#define RETRO_REV02 1
#define MANIA_DEV_TOOLS 0
#define DEV_LOG(...) ((void)0)
typedef int32_t int32;
typedef uint32_t uint32;
typedef uint16_t uint16;
typedef uint8_t uint8;
typedef uint64_t uint64;
typedef int32_t bool32;
#define GEN_HASH_MD5(s, h) (h[0] = 77, h[1] = h[2] = h[3] = 0)
#define HASH_MATCH_MD5(a, b) (a[0] == b[0])
namespace RSDK
{
struct Vector2 { int32 x, y; };
struct String { uint16 *chars; int16_t length, size; };
struct EntityBase { Vector2 position, velocity; int32 groundVel; uint16 classID; };
enum { ENTITY_COUNT = 16, SCREEN_COUNT = 4, PLAYER_COUNT = 4, CHANNEL_COUNT = 16 };
enum { CONT_ANY, CONT_P1, CONT_P2 };
enum { INPUT_AUTOASSIGN = -1, INPUT_NONE = 0 };
enum { ENGINESTATE_LOAD, ENGINESTATE_REGULAR, ENGINESTATE_VIDEOPLAYBACK, ENGINESTATE_SHOWIMAGE, ENGINESTATE_DEVMENU };
struct InputState { bool32 down, press; };
struct ControllerState { InputState keyUp, keyDown, keyLeft, keyRight, keyA, keyB, keyC, keyX, keyY, keyZ, keyStart, keySelect; };
struct InputDevice { uint32 id; bool isAssigned; };
struct ObjectClass { uint32 hash[4]; };
struct SceneListEntry { const char *name, *folder; };
struct SceneListInfo { const char *name; int sceneOffsetStart; };
struct FileEntry { uint32 hash[4]; int32 size; };
inline InputDevice padDevice = { 9, true };
inline InputDevice *inputDeviceList[1] = { &padDevice };
inline int inputDeviceCount = 1;
inline int32 inputSlots[PLAYER_COUNT];
inline InputDevice *inputSlotDevices[PLAYER_COUNT];
inline ControllerState controller[PLAYER_COUNT + 1];
inline int stickL[5], stickR[5], triggerL[5], triggerR[5];
inline struct { Vector2 position, size; } screens[SCREEN_COUNT];
inline void SetScreenSize(uint8, int, int) {}
inline int32 viewScreen;
inline struct { int screenCount; double dimMax; } videoSettings;
inline struct { int gameSpeed; bool frameStep; bool32 confirmFlip, XYFlip; } engine;
inline SceneListEntry sceneEntries[] = { { "Title Screen", "Title" }, { "Menu", "Menu" }, { "Continue", "Cont" }, { "Green Hill 1", "GHZ" }, { "Green Hill 2", "GHZ" } };
inline SceneListInfo sceneCategories[] = { { "Presentation", 0 }, { "Mania Mode", 3 } };
struct SceneInfoT {
    SceneListEntry *listData = sceneEntries;
    SceneListInfo *listCategory = sceneCategories;
    int categoryCount = 2, activeCategory = 0, listPos = 0, state = ENGINESTATE_REGULAR, classCount = 1;
    bool debugMode, timeEnabled;
};
inline SceneInfoT sceneInfo;
inline ObjectClass objectClassList[1] = { { { 1, 0, 0, 0 } } };
inline uint16 stageObjectIDs[1];
inline EntityBase objectEntityList[ENTITY_COUNT];
inline uint32 randSeed;
inline void SetRandSeed(int32 s) { randSeed = (uint32)s; }
inline FileEntry dataFileList[1];
inline int dataFileListCount = 1;
inline void StopChannel(uint32) {}
inline int hardResets, videosStopped;
inline void ForceHardReset(bool) { ++hardResets; }
inline void SetScene(const char *, const char *) { sceneInfo.activeCategory = 0, sceneInfo.listPos = 0; }
inline void StopVideo() { ++videosStopped; sceneInfo.state = ENGINESTATE_REGULAR; }
struct RenderDevice { static inline uint64 held; static void HoldPass(uint64 t) { held += t; } };
namespace SKU
{
struct List { int n; int Count() { return n; } };
struct UserStorage { int32 noSaveActive; void GetUsername(String *) {} };
struct DummyUserStorage : UserStorage { List fileList; };
inline DummyUserStorage theStorage;
inline UserStorage *userStorage = &theStorage;
struct UserCore { bool32 values[8]; };
inline UserCore theCore;
inline UserCore *userCore = &theCore;
} // namespace SKU
} // namespace RSDK
