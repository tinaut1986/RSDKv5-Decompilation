#include "RSDK/Core/RetroEngine.hpp"
#include "RSDK/Dev/CTR/Upstream.hpp"
#if RETRO_PLATFORM == RETRO_VITA
#include "RSDK/Graphics/Vita/VitaDev.hpp"
#include <psp2/io/fcntl.h>
#include <strings.h>
#include <psp2/kernel/processmgr.h>
#endif

using namespace RSDK;

RSDKFileInfo RSDK::dataFileList[DATAFILE_COUNT];
RSDKContainer RSDK::dataPacks[DATAPACK_COUNT];

uint8 RSDK::dataPackCount      = 0;
uint16 RSDK::dataFileListCount = 0;

char RSDK::gameLogicName[0x200];

bool32 RSDK::useDataPack = false;

#if RETRO_PLATFORM == RETRO_3DS
bool32 RSDK::useRomfs = false;
const char* romfsLabel = "data";
#endif

#if RETRO_REV0U
void RSDK::DetectEngineVersion()
{
    bool32 readDataPack = useDataPack;
#if RETRO_USE_MOD_LOADER
    // mods can manually set their target engine versions if needed
    if (modSettings.versionOverride) {
        engine.version = modSettings.versionOverride;
        return;
    }

    // check if we have any mods with gameconfigs
    int32 m = 0;
    for (m = 0; m < modList.size(); ++m) {
        if (!modList[m].active)
            break;
        SetActiveMod(m);

        FileInfo checkInfo;
        InitFileInfo(&checkInfo);
        if (LoadFile(&checkInfo, "Data/Game/GameConfig.bin", FMODE_RB)) {
            readDataPack = false;
            CloseFile(&checkInfo);
            m = 0; // found one, just sets this to 0 again
            break;
        }
    }

    if (m) // didn't find a gameconfig
        SetActiveMod(-1);
#endif

    FileInfo info;
    InitFileInfo(&info);
    if (!readDataPack) {
        if (LoadFile(&info, "Data/Game/GameConfig.bin", FMODE_RB)) {
#if RETRO_USE_MOD_LOADER
            SetActiveMod(-1);
#endif
            uint32 sig = ReadInt32(&info, false);

            // GameConfig has "CFG" signature, its RSDKv5 formatted
            if (sig == RSDK_SIGNATURE_CFG) {
                engine.version = 5;
            }
            else {
                // else, assume its RSDKv4 for now
                engine.version = 4;

                // Go back to the start of the file to check v3's "Data" string, that way we can tell if its v3 or v4
                Seek_Set(&info, 0);

                uint8 length = ReadInt8(&info);
                char buffer[0x40];
                ReadBytes(&info, buffer, length);

                // the "Data" thing is actually a string, but lets treat it as a "signature" for simplicity's sake shall we?
                length     = ReadInt8(&info);
                uint32 sig = ReadInt32(&info, false);
                if (sig == RSDK_SIGNATURE_DATA && length == 4)
                    engine.version = 3;
            }

            CloseFile(&info);
        }
    }
    else {
        info.externalFile = true;
        if (LoadFile(&info, dataPacks[dataPackCount - 1].name, FMODE_RB)) {
            uint32 sig = ReadInt32(&info, false);
            if (sig == RSDK_SIGNATURE_RSDK) {
                ReadInt8(&info); // 'v'
                uint8 version = ReadInt8(&info);

                switch (version) {
                    default: break;
                    case '3': engine.version = 3; break;
                    case '4': engine.version = 4; break;
                    case '5': engine.version = 5; break;
                }
            }
            else {
                // v3 has no 'RSDK' signature
                engine.version = 3;
            }

            CloseFile(&info);
        }
    }
}
#endif

bool32 RSDK::LoadDataPack(const char *filePath, size_t fileOffset, bool32 useBuffer)
{
    MEM_ZERO(dataPacks[dataPackCount]);
    useDataPack = false;
    FileInfo info;

    char dataPackPath[0x100];
    sprintf_s(dataPackPath, sizeof(dataPackPath), "%s%s", SKU::userFileDir, filePath);
#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA
    {
        // Our folder first; without the pack there, the original port's folder, read in place (Upstream.hpp)
        char found[0x100];
        if (Port::UpstreamFallback(dataPackPath, filePath, found, sizeof(found)))
            strcpy(dataPackPath, found);
    }
#endif

    InitFileInfo(&info);
    info.externalFile = true;
    if (LoadFile(&info, dataPackPath, FMODE_RB)) {
        uint32 sig = ReadInt32(&info, false);
        if (sig != RSDK_SIGNATURE_RSDK)
            return false;

        useDataPack = true;

        ReadInt8(&info); // 'v'
        ReadInt8(&info); // version

        strcpy(dataPacks[dataPackCount].name, dataPackPath);

        dataPacks[dataPackCount].fileCount = ReadInt16(&info);
        for (int32 f = 0; f < dataPacks[dataPackCount].fileCount; ++f) {
            uint8 b[4];
            for (int32 y = 0; y < 4; y++) {
                ReadBytes(&info, b, 4);
                dataFileList[f].hash[y] = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | (b[3] << 0);
            }

            dataFileList[f].offset = ReadInt32(&info, false);
            dataFileList[f].size   = ReadInt32(&info, false);

            dataFileList[f].encrypted = (dataFileList[f].size & 0x80000000) != 0;
            dataFileList[f].size &= 0x7FFFFFFF;
            dataFileList[f].useFileBuffer = useBuffer;
            dataFileList[f].packID        = dataPackCount;
        }

        dataPacks[dataPackCount].fileBuffer = NULL;
        if (useBuffer) {
            dataPacks[dataPackCount].fileBuffer = (uint8 *)malloc(info.fileSize);
            Seek_Set(&info, 0);
            ReadBytes(&info, dataPacks[dataPackCount].fileBuffer, info.fileSize);
        }

        dataFileListCount += dataPacks[dataPackCount].fileCount;
        dataPackCount++;

        CloseFile(&info);

        return true;
    }
    else {
        useDataPack = false;
        return false;
    }
}

#if RETRO_PLATFORM == RETRO_3DS
// referenced in mounting a RomFS from file:
// https://github.com/ds-sloth/TheXTech3DS/blob/master/libs/AppPath/app_path.cpp#L83-L128
bool32 RSDK::MountRomFS(const char* filePath) {
  char romfsPath[0x100];
  sprintf_s(romfsPath, sizeof(romfsPath), "%s%s", SKU::userFileDir, filePath);

  Handle fd;

  useRomfs = true;

  FS_Path archPath = fsMakePath(PATH_EMPTY, "");
  FS_Path fPath    = fsMakePath(PATH_ASCII, romfsPath);

  Result ret = FSUSER_OpenFileDirectly(&fd, ARCHIVE_SDMC, archPath, fPath,
                                       FS_OPEN_READ, 0);
  if (ret) {
    useRomfs = false;
    //PrintResultDescription(ret);
    //PrintLog(PRINT_NORMAL, "Failed to mount romfs: %s", filePath);
    return false;
  }

  ret = romfsMountFromFile(fd, 0, romfsLabel);
  if (ret) {
    useRomfs = false;
    //PrintResultDescription(ret);
    //PrintLog(PRINT_NORMAL, "Failed to mount romfs: %s", filePath);
    return false;
  }

  useDataPack = false;
  return true;
}

#endif

#if !RETRO_USE_ORIGINAL_CODE && RETRO_REV0U
inline bool ends_with(std::string const &value, std::string const &ending)
{
    if (ending.size() > value.size())
        return false;
    return std::equal(ending.rbegin(), ending.rend(), value.rbegin());
}
#endif

#if RETRO_PLATFORM == RETRO_3DS
ReaderStats readerStats;

size_t TimedRead(void *buffer, size_t size, size_t count, FILE *file)
{
    const u64 t0 = svcGetSystemTick();
    const size_t n = fread(buffer, size, count, file);
    readerStats.readTicks += svcGetSystemTick() - t0;
    ++readerStats.reads;
    readerStats.bytes += (unsigned long)(n * size);
    return n;
}

int TimedSeek(FILE *file, long offset, int whence)
{
    const u64 t0 = svcGetSystemTick();
    const int r  = fseek(file, offset, whence);
    readerStats.seekTicks += svcGetSystemTick() - t0;
    ++readerStats.seeks;
    return r;
}

// The engine reads a file a few bytes at a time (ReadInt8 / ReadInt16: a sound effect sample by sample, a GIF byte
// by byte), each one an fread: a zone's load was 1-2 million calls of ~3 bytes, ~10 s of a 25 s load on the New 3DS
// (a read-ahead buffer under fread did not help: the cost is the call, not the card). A pack's file up to 1 MB is
// read whole with one fread and served from memory, as the engine does for a pack held in memory (usingFileBuffer);
// CloseFile frees it (iocache). Bigger files (music) and a malloc that fails keep the FILE.
static bool LoadPackFileWhole(FileInfo *info, const char *packName, int32 offset, int32 size)
{
    if (size <= 0 || size > 1024 * 1024)
        return false;
    // One handle on the pack for the whole run, read at each file's offset: opening the 200 MB pack anew for every file
    // (as the engine does) and seeking into it cost ~90 ms a file, the card walking the file's clusters from its start
    // each time (the card itself reads ~9 MB/s).
    static Handle sPack;
    static char sPackName[0x100];
    if (strcmp(sPackName, packName)) {
        if (sPack)
            FSFILE_Close(sPack);
        sPack           = 0;
        const char *rel = !strncmp(packName, "sdmc:", 5) ? packName + 5 : packName;
        if (R_FAILED(FSUSER_OpenFileDirectly(&sPack, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, rel), FS_OPEN_READ, 0)))
            sPack = 0;
        snprintf(sPackName, sizeof(sPackName), "%s", packName);
    }
    if (!sPack)
        return false;
    uint8 *buf = (uint8 *)malloc((size_t)size);
    if (!buf)
        return false;
    const u64 t0 = svcGetSystemTick();
    u32 got      = 0;
    const bool ok = R_SUCCEEDED(FSFILE_Read(sPack, &got, (u64)offset, buf, (u32)size)) && got == (u32)size;
    readerStats.readTicks += svcGetSystemTick() - t0;
    ++readerStats.reads;
    readerStats.bytes += got;
    if (!ok) {
        free(buf);
        return false;
    }
    info->iocache         = buf;
    info->file            = (FileIO *)buf;
    info->fileBuffer      = buf;
    info->usingFileBuffer = true;
    ++readerStats.wholeFiles;
    readerStats.wholeKB += (unsigned long)(size >> 10);
    return true;
}
#endif

#if RETRO_PLATFORM == RETRO_VITA
ReaderStats readerStats;
unsigned long long VitaNowUs() { return (unsigned long long)sceKernelGetProcessTimeWide(); }

// As the 3DS (LoadPackFileWhole above): the engine reads a file a few bytes at a time through a FILE it opens anew on
// the pack for every file, and decrypts each byte as it reads it. A pack's file is read whole here with one read on a
// handle kept open for the run, then decrypted at once (OpenDataFile); CloseFile frees it (iocache). A video is read a
// little at a time while it plays, so it keeps the FILE, as does a file over 32 MB or a malloc that fails.
static bool LoadPackFileWhole(FileInfo *info, const char *packName, const char *filename, int32 offset, int32 size)
{
    const size_t len = strlen(filename);
    if (!VitaDev::wholeFiles || size <= 0 || size > 32 * 1024 * 1024 || (len > 4 && !strcasecmp(filename + len - 4, ".ogv")))
        return false;
    static SceUID sPack = -1;
    static char sPackName[0x100];
    if (strcmp(sPackName, packName)) {
        if (sPack >= 0)
            sceIoClose(sPack);
        sPack = sceIoOpen(packName, SCE_O_RDONLY, 0);
        snprintf(sPackName, sizeof(sPackName), "%s", packName);
    }
    if (sPack < 0)
        return false;
    uint8 *buf = (uint8 *)malloc((size_t)size);
    if (!buf)
        return false;
    const SceInt64 t0 = sceKernelGetProcessTimeWide();
    const int got     = sceIoPread(sPack, buf, (SceSize)size, (SceOff)offset);
    readerStats.readUs += sceKernelGetProcessTimeWide() - t0;
    if (got != size) {
        free(buf);
        return false;
    }
    info->iocache         = buf;
    info->file            = (FileIO *)buf;
    info->fileBuffer      = buf;
    info->usingFileBuffer = true;
    ++readerStats.wholeFiles;
    readerStats.wholeKB += (unsigned long)(size >> 10);
    return true;
}
#endif

bool32 RSDK::OpenDataFile(FileInfo *info, const char *filename)
{
    char hashBuffer[0x400];
    StringLowerCase(hashBuffer, filename);
    RETRO_HASH_MD5(hash);
    GEN_HASH_MD5_BUFFER(hashBuffer, hash);

    for (int32 f = 0; f < dataFileListCount; ++f) {
        RSDKFileInfo *file = &dataFileList[f];

        if (!HASH_MATCH_MD5(hash, file->hash))
            continue;

        info->usingFileBuffer = file->useFileBuffer;
#if RETRO_PLATFORM == RETRO_3DS
        if (!file->useFileBuffer && LoadPackFileWhole(info, dataPacks[file->packID].name, file->offset, file->size)) {
        }
        else
#elif RETRO_PLATFORM == RETRO_VITA
        if (!file->useFileBuffer && LoadPackFileWhole(info, dataPacks[file->packID].name, filename, file->offset, file->size)) {
        }
        else
#endif
        if (!file->useFileBuffer) {
#if RETRO_PLATFORM == RETRO_VITA
            ++readerStats.streamed;
#endif
            info->file = fOpen(dataPacks[file->packID].name, "rb");
            if (!info->file) {
                PrintLog(PRINT_NORMAL, "File not found (Unable to open datapack): %s", filename);
                return false;
            }

#if USE_SETVBUF
            // A video is read a little at a time while it plays: a buffer the size of the file (the intro is 30 MB)
            // would not fit in memory and would be filled whole by the first read.
            size_t bufSize = file->size;
            const size_t nameLen = strlen(filename);
            if (nameLen > 4 && !strcmp(filename + nameLen - 4, ".ogv") && bufSize > 0x10000)
              bufSize = 0x10000;
            if (!info->iocache)
              info->iocache = (uint8*)malloc(bufSize);
            setvbuf(info->file, (char*)info->iocache, _IOFBF, bufSize);
#endif
            fSeek(info->file, file->offset, SEEK_SET);
        }
        else {
            // a bit of a hack, but it is how it is in the original
            info->file = (FileIO *)&dataPacks[file->packID].fileBuffer[file->offset];

            uint8 *fileBuffer = (uint8 *)info->file;
            info->fileBuffer  = fileBuffer;
        }

        info->fileSize   = file->size;
        info->readPos    = 0;
        info->fileOffset = file->offset;
        info->encrypted  = file->encrypted;
        memset(info->encryptionKeyA, 0, 0x10 * sizeof(uint8));
        memset(info->encryptionKeyB, 0, 0x10 * sizeof(uint8));
        if (info->encrypted) {
            GenerateELoadKeys(info, filename, info->fileSize);
            info->eKeyNo      = (info->fileSize / 4) & 0x7F;
            info->eKeyPosA    = 0;
            info->eKeyPosB    = 8;
            info->eNybbleSwap = false;
#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA
            // A file read whole into its own buffer is decrypted there once: the engine decrypted it a byte at a time
            // as it read (a call per ReadInt8), 2-4 s of a load. Then it reads as plain data; Seek_Set's re-keying is
            // skipped with it. (Not a pack held in memory: that buffer is shared.)
            if (info->usingFileBuffer && info->iocache && info->fileBuffer == info->iocache) {
#if RETRO_PLATFORM == RETRO_VITA
                const SceInt64 t0 = sceKernelGetProcessTimeWide();
#endif
                DecryptBytes(info, info->iocache, (size_t)info->fileSize);
#if RETRO_PLATFORM == RETRO_VITA
                readerStats.decryptUs += sceKernelGetProcessTimeWide() - t0;
#endif
                info->encrypted = false;
            }
#endif
        }

#if !RETRO_USE_ORIGINAL_CODE
        PrintLog(PRINT_NORMAL, "Loaded data file %s", filename);
#endif
        return true;
    }

#if !RETRO_USE_ORIGINAL_CODE
    PrintLog(PRINT_NORMAL, "Data file not found: %s", filename);
#else
    PrintLog(PRINT_NORMAL, "File not found: %s", filename);
#endif
    return false;
}

bool32 RSDK::LoadFile(FileInfo *info, const char *filename, uint8 fileMode)
{
    if (info->file)
        return false;

    char fullFilePath[0x100];
    memset(fullFilePath, 0, 0x100 * sizeof(char));
    strcpy(fullFilePath, filename);

#if RETRO_USE_MOD_LOADER
    char pathLower[0x100];
    memset(pathLower, 0, sizeof(pathLower));
    for (int32 c = 0; c < strlen(filename); ++c) pathLower[c] = tolower(filename[c]);

    bool32 addPath = false;
    int32 m        = modSettings.activeMod != -1 ? modSettings.activeMod : 0;
    for (; m < modList.size(); ++m) {
        if (modList[m].active) {
            std::map<std::string, std::string>::const_iterator iter = modList[m].fileMap.find(pathLower);
            if (iter != modList[m].fileMap.cend()) {
                if (std::find(modList[m].excludedFiles.begin(), modList[m].excludedFiles.end(), pathLower) == modList[m].excludedFiles.end()) {
                    strcpy(fullFilePath, iter->second.c_str());
                    info->externalFile = true;
                    break;
                }
                else {
                    PrintLog(PRINT_NORMAL, "[MOD] Excluded File: %s", filename);
                }
            }
        }
        if (modSettings.activeMod != -1) {
            PrintLog(PRINT_NORMAL, "[MOD] Failed to find file %s in active mod %s", filename, modList[m].id.c_str());
            // TODO return false? check original impl later
        }
    }

#if RETRO_REV0U
    if (modSettings.forceScripts && !info->externalFile) {
        if (std::string(fullFilePath).rfind("Data/Scripts/", 0) == 0 && ends_with(std::string(fullFilePath), "txt")) {
            // is a script, since those dont exist normally, load them from "scripts/"
            info->externalFile = true;
            addPath            = true;
            std::string fStr   = std::string(fullFilePath);
            fStr.erase(fStr.begin(), fStr.begin() + 5); // remove "Data/"
            StrCopy(fullFilePath, fStr.c_str());
        }
    }
#endif

#if RETRO_PLATFORM == RETRO_OSX || RETRO_PLATFORM == RETRO_ANDROID || RETRO_PLATFORM == RETRO_3DS

#if RETRO_USE_MOD_LOADER
    addPath = true;
#else
    bool32 addPath = true;
#endif
    char pathBuf[0x100];

    if (addPath) {
        sprintf_s(pathBuf, sizeof(pathBuf), "%s%s", SKU::userFileDir, fullFilePath);
        sprintf_s(fullFilePath, sizeof(fullFilePath), "%s", pathBuf);
    }
#else
    (void)addPath;
#endif // ! RETRO_PLATFORM
#endif // ! RETRO_MOD_LOADER

#if RETRO_PLATFORM == RETRO_3DS
    char pathBuf[0x100];

    if (useRomfs && !info->externalFile) {
      sprintf_s(pathBuf, sizeof(pathBuf), "%s:/%s", romfsLabel, fullFilePath);
      sprintf_s(fullFilePath, sizeof(fullFilePath), "%s", pathBuf);
    } else if (!info->externalFile) {
      sprintf_s(pathBuf, sizeof(pathBuf), "%s%s", SKU::userFileDir, fullFilePath);
      sprintf_s(fullFilePath, sizeof(fullFilePath), "%s", pathBuf);
    }
#elif !RETRO_USE_ORIGNAL_CODE
    // somewhat hacky that also pleases the mod gods
    if (!info->externalFile) {
        char pathBuf[0x100];
        sprintf_s(pathBuf, sizeof(pathBuf), "%s%s", SKU::userFileDir, fullFilePath);
        sprintf_s(fullFilePath, sizeof(fullFilePath), "%s", pathBuf);
    }
#endif

    if (!info->externalFile && fileMode == FMODE_RB && useDataPack) {
        return OpenDataFile(info, filename);
    }

    if (fileMode == FMODE_RB || fileMode == FMODE_WB || fileMode == FMODE_RB_PLUS) {
        info->file = fOpen(fullFilePath, openModes[fileMode - 1]);
    }

    if (!info->file) {
#if !RETRO_USE_ORIGINAL_CODE
        PrintLog(PRINT_NORMAL, "File not found: %s", fullFilePath);
#endif
        return false;
    }

    info->readPos  = 0;
    info->fileSize = 0;

    if (fileMode != FMODE_WB) {
        fSeek(info->file, 0, SEEK_END);
        info->fileSize = (int32)fTell(info->file);
        fSeek(info->file, 0, SEEK_SET);
    }
#if !RETRO_USE_ORIGINAL_CODE
    PrintLog(PRINT_NORMAL, "Loaded file %s", fullFilePath);
#endif
    return true;
}

void RSDK::GenerateELoadKeys(FileInfo *info, const char *key1, int32 key2)
{
    // This function splits hashes into bytes by casting their integers to byte arrays,
    // which only works as intended on little-endian CPUs.
#if !RETRO_USE_ORIGINAL_CODE
    RETRO_HASH_MD5(hash);
#else
    uint8 hash[0x10];
#endif
    char hashBuffer[0x400];

    // KeyA
    StringUpperCase(hashBuffer, key1);
#if !RETRO_USE_ORIGINAL_CODE
    GEN_HASH_MD5_BUFFER(hashBuffer, hash);

    for (int32 i = 0; i < 4; ++i)
        for (int32 j = 0; j < 4; ++j) info->encryptionKeyA[i * 4 + j] = (hash[i] >> (8 * (j ^ 3))) & 0xFF;
#else
    GEN_HASH_MD5_BUFFER(hashBuffer, (uint32 *)hash);

    for (int32 y = 0; y < 0x10; y += 4) {
        info->encryptionKeyA[y + 3] = hash[y + 0];
        info->encryptionKeyA[y + 2] = hash[y + 1];
        info->encryptionKeyA[y + 1] = hash[y + 2];
        info->encryptionKeyA[y + 0] = hash[y + 3];
    }
#endif

    // KeyB
    sprintf_s(hashBuffer, sizeof(hashBuffer), "%d", key2);
#if !RETRO_USE_ORIGINAL_CODE
    GEN_HASH_MD5_BUFFER(hashBuffer, hash);

    for (int32 i = 0; i < 4; ++i)
        for (int32 j = 0; j < 4; ++j) info->encryptionKeyB[i * 4 + j] = (hash[i] >> (8 * (j ^ 3))) & 0xFF;
#else
    GEN_HASH_MD5_BUFFER(hashBuffer, (uint32 *)hash);

    for (int32 y = 0; y < 0x10; y += 4) {
        info->encryptionKeyB[y + 3] = hash[y + 0];
        info->encryptionKeyB[y + 2] = hash[y + 1];
        info->encryptionKeyB[y + 1] = hash[y + 2];
        info->encryptionKeyB[y + 0] = hash[y + 3];
    }
#endif
}

void RSDK::DecryptBytes(FileInfo *info, void *buffer, size_t size)
{
#if RETRO_PLATFORM == RETRO_3DS
    const u64 tDecrypt = svcGetSystemTick();
#endif
    // The key state in locals (one call decrypts a whole file now: OpenDataFile), written back at the end
    uint8 *data = (uint8 *)buffer;
    uint8 keyNo = info->eKeyNo, posA = info->eKeyPosA, posB = info->eKeyPosB, swap = info->eNybbleSwap;
    const uint8 *keyA = info->encryptionKeyA, *keyB = info->encryptionKeyB;
    while (size > 0) {
        uint8 d = *data ^ keyNo ^ keyB[posB];
        if (swap)
            d = (uint8)((d << 4) | (d >> 4));
        *data = d ^ keyA[posA];

        posA++;
        posB++;

        if (posA <= 15) {
            if (posB > 12) {
                posB = 0;
                swap ^= 1;
            }
        }
        else if (posB <= 8) {
            posA = 0;
            swap ^= 1;
        }
        else {
            keyNo = (keyNo + 2) & 0x7F;
            if (swap) {
                swap = false;
                posA = keyNo % 7;
                posB = (keyNo % 12) + 2;
            }
            else {
                swap = true;
                posA = (keyNo % 12) + 3;
                posB = keyNo % 7;
            }
        }

        ++data;
        --size;
    }
    info->eKeyNo = keyNo, info->eKeyPosA = posA, info->eKeyPosB = posB, info->eNybbleSwap = swap;
#if RETRO_PLATFORM == RETRO_3DS
    readerStats.decryptTicks += svcGetSystemTick() - tDecrypt;
#endif
}

void RSDK::SkipBytes(FileInfo *info, int32 size)
{
    if (size) {
        while (size > 0) {
            info->eKeyPosA++;
            info->eKeyPosB++;

            if (info->eKeyPosA <= 15) {
                if (info->eKeyPosB > 12) {
                    info->eKeyPosB = 0;
                    info->eNybbleSwap ^= 1;
                }
            }
            else if (info->eKeyPosB <= 8) {
                info->eKeyPosA = 0;
                info->eNybbleSwap ^= 1;
            }
            else {
                info->eKeyNo += 2;
                info->eKeyNo &= 0x7F;

                if (info->eNybbleSwap) {
                    info->eNybbleSwap = false;

                    info->eKeyPosA = info->eKeyNo % 7;
                    info->eKeyPosB = (info->eKeyNo % 12) + 2;
                }
                else {
                    info->eNybbleSwap = true;

                    info->eKeyPosA = (info->eKeyNo % 12) + 3;
                    info->eKeyPosB = info->eKeyNo % 7;
                }
            }

            --size;
        }
    }
}
