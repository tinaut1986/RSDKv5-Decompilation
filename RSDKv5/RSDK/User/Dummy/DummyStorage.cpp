#if RETRO_REV02
int32 DummyUserStorage::TryAuth()
{
    if (authStatus == STATUS_CONTINUE) {
        std::string str = __FILE__;
        str += ": TryAuth() # WARNING TryAuth() when auth currently in progress. \r\n";
        PrintLog(PRINT_NORMAL, str.c_str());
    }

    if (!authStatus) {
        authStatus = STATUS_CONTINUE;
        authTime   = GetAPIValue(GetAPIValueID("SYSTEM_USERSTORAGE_AUTH_TIME", 0));
    }
    return authStatus;
}
int32 DummyUserStorage::TryInitStorage()
{
    if (storageStatus == STATUS_CONTINUE) {
        std::string str = __FILE__;
        str += ": TryInitStorage() # WARNING TryInitStorage() when auth currently in progress. \r\n";
        PrintLog(PRINT_NORMAL, str.c_str());
    }
    else {
        storageStatus   = STATUS_CONTINUE;
        storageInitTime = GetAPIValue(GetAPIValueID("SYSTEM_USERSTORAGE_STORAGE_INIT_TIME", 0));
    }
    return storageStatus;
}
#if RETRO_PLATFORM == RETRO_VITA
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#include <string.h>

// The console's user name (the PSN online ID or the local account's name, UTF-8), read once. The menu font has ASCII
// only, so other characters are left out; 16 characters at most (an online ID's length); empty when nothing is left.
static const char *ConsoleNickname()
{
    static char nick[17];
    static bool read;
    if (!read) {
        read = true;
        SceAppUtilInitParam init;
        SceAppUtilBootParam boot;
        memset(&init, 0, sizeof(init));
        memset(&boot, 0, sizeof(boot));
        sceAppUtilInit(&init, &boot); // an error when something already did it: the read below works either way
        char name[SCE_SYSTEM_PARAM_USERNAME_MAXSIZE] = {};
        if (sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, (SceChar8 *)name, sizeof(name)) >= 0) {
            int len = 0;
            for (int i = 0; name[i] && len < 16; ++i)
                if ((unsigned char)name[i] >= 0x20 && (unsigned char)name[i] < 0x7F)
                    nick[len++] = name[i];
            while (len > 0 && nick[len - 1] == ' ')
                --len;
            nick[len] = 0;
        }
    }
    return nick;
}
#endif

#if RETRO_PLATFORM == RETRO_3DS
// The nickname of the console's profile (config block 0xA0000: UTF-16, 10 characters at most), read once. The menu font
// has ASCII only, so other characters are left out; empty when nothing is left.
static const char *ConsoleNickname()
{
    static char nick[11];
    static bool read;
    if (!read) {
        read = true;
        u16 utf16[0x1C / 2] = {};
        if (R_SUCCEEDED(cfguInit())) {
            if (R_SUCCEEDED(CFGU_GetConfigInfoBlk2(sizeof(utf16), 0xA0000, utf16))) {
                int len = 0;
                for (int i = 0; i < 10 && utf16[i]; ++i)
                    if (utf16[i] >= 0x20 && utf16[i] < 0x7F)
                        nick[len++] = (char)utf16[i];
                while (len > 0 && nick[len - 1] == ' ')
                    --len;
                nick[len] = 0;
            }
            cfguExit();
        }
    }
    return nick;
}
#endif

bool32 DummyUserStorage::GetUsername(String *name)
{
#if !RETRO_USE_ORIGINAL_CODE
    if (strlen(customSettings.username) > 0)
        InitString(name, customSettings.username, 0);
#if RETRO_PLATFORM == RETRO_3DS || RETRO_PLATFORM == RETRO_VITA
    else if (ConsoleNickname()[0])
        InitString(name, ConsoleNickname(), 0);
#endif
    else
        InitString(name, "IntegerGeorge802", 0);
#else
    InitString(name, "IntegerGeorge802", 0);
#endif
    return true;
}
void DummyUserStorage::ClearPrerollErrors()
{
    if (authStatus != STATUS_OK)
        authStatus = STATUS_NONE;

    authTime = 0;
    if (storageStatus != STATUS_OK)
        storageStatus = STATUS_NONE;
}

void DummyUserStorage::ProcessFileLoadTime()
{
    for (int32 f = fileList.Count() - 1; f >= 0; --f) {
        DummyFileInfo *file = fileList.At(f);
        if (!file)
            continue;

        if (!file->storageTime) {
            int32 status   = 0;
            bool32 success = false;
            switch (file->type) {
                case 1:
                    success = LoadUserFile(file->path, file->fileBuffer, file->fileSize);
                    status  = STATUS_NOTFOUND;

                    if (file->fileSize >= 4) {
                        uint8 *bufTest = (uint8 *)file->fileBuffer;
                        // quick and dirty zlib check
                        if (bufTest[0] == 0x78 && (bufTest[1] == 0x01 || bufTest[1] == 0x9C)) {
                            uint8 *cBuffer = NULL;
                            AllocateStorage((void **)&cBuffer, file->fileSize, DATASET_TMP, false);
                            memcpy(cBuffer, file->fileBuffer, file->fileSize);

                            Uncompress(&cBuffer, file->fileSize, (uint8 **)&file->fileBuffer, file->fileSize);

                            RemoveStorageEntry((void **)&cBuffer);
                        }
                    }
                    break;

                case 2:
                    success = SaveUserFile(file->path, file->fileBuffer, file->fileSize);
                    status  = STATUS_ERROR;

                    if (file->compressed)
                        RemoveStorageEntry((void **)&file->fileBuffer);
                    break;

                case 3:
                    success = DeleteUserFile(file->path);
                    status  = STATUS_ERROR;
                    break;
            }

            if (success)
                status = STATUS_OK;

            if (file->callback)
                file->callback(status);

            fileList.Remove(f);
        }
        else {
            --file->storageTime;
        }
    }
}

bool32 DummyUserStorage::TryLoadUserFile(const char *filename, void *buffer, uint32 size, void (*callback)(int32 status))
{
    bool32 success = false;
    memset(buffer, 0, size);

    if (!noSaveActive) {
        DummyFileInfo *file = fileList.Append();
        file->callback      = callback;
        memset(file->path, 0, sizeof(file->path));
        file->fileBuffer = buffer;
        file->fileSize   = size;
        file->type       = 1;
        strncpy(file->path, filename, sizeof(file->path));
        file->storageTime = GetAPIValue(GetAPIValueID("SYSTEM_USERSTORAGE_STORAGE_LOAD_TIME", 0));

        success = true;
    }
    else {
        std::string str = __FILE__;
        str += ": TryLoadUserFile() # TryLoadUserFile(";
        str += filename;
        str += ", ...) failing due to noSave \r\n";
        PrintLog(PRINT_NORMAL, str.c_str());

        if (callback)
            callback(STATUS_ERROR);
    }

    return success;
}
bool32 DummyUserStorage::TrySaveUserFile(const char *filename, void *buffer, uint32 size, void (*callback)(int32 status), bool32 compressed)
{
    bool32 success = false;
    if (!noSaveActive) {
        DummyFileInfo *file = fileList.Append();
        file->callback      = callback;
        memset(file->path, 0, sizeof(file->path));
        file->type = 2;
        strncpy(file->path, filename, sizeof(file->path));
        file->storageTime = GetAPIValue(GetAPIValueID("SYSTEM_USERSTORAGE_STORAGE_SAVE_TIME", 0));

        if (compressed) {
            AllocateStorage((void **)&file->fileBuffer, size, DATASET_TMP, false);

            uLongf clen = size;
            compress((Bytef *)file->fileBuffer, &clen, (Bytef *)buffer, (uLong)size);
            file->fileSize   = (int32)clen;
            file->compressed = true;
        }
        else {
            file->fileBuffer = buffer;
            file->fileSize   = size;
        }

        success = true;
    }
    else {
        std::string str = __FILE__;
        str += ": TrySaveUserFile() # TrySaveUserFile(";
        str += filename;
        str += ", ...) failing due to noSave \r\n";
        PrintLog(PRINT_NORMAL, str.c_str());

        if (callback)
            callback(STATUS_ERROR);
    }

    return success;
}
bool32 DummyUserStorage::TryDeleteUserFile(const char *filename, void (*callback)(int32 status))
{
    if (!noSaveActive) {
        DummyFileInfo *file = fileList.Append();
        file->callback      = callback;
        memset(file->path, 0, sizeof(file->path));
        file->fileBuffer = NULL;
        file->fileSize   = 0;
        file->type       = 3;
        strncpy(file->path, filename, sizeof(file->path));
        file->storageTime = GetAPIValue(GetAPIValueID("SYSTEM_USERSTORAGE_STORAGE_DELETE_TIME", 0));
    }
    else {
        std::string str = __FILE__;
        str += ": TryDeleteUserFile() # TryDeleteUserFile(";
        str += filename;
        str += ", ...) failing due to noSave \r\n";
        PrintLog(PRINT_NORMAL, str.c_str());

        if (callback)
            callback(STATUS_ERROR);
    }

    return true;
}
#endif
