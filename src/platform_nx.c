#include "platform.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>
#include <switch/services/bsd.h>
#include <switch/services/nifm.h>

#include "inflate.h"
#include "sw2log.h"

#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x80
#endif

typedef struct PlatFile {
    FsFile file;
    FsFileSystem* save;
    bool writable;
    bool written;
} PlatFile;

static FsFileSystem g_sd;
static bool g_sdOpen = false;
static FsFileSystem g_roFs[PLAT_ROFS_COUNT];
static bool g_roOpen[PLAT_ROFS_COUNT];
static uint32_t g_lastRaw = 0;

// Same shape as the loader's measured configuration: the libounce default
// transfer memory (0x234000) exceeds the 2 MiB process heap.
static const BsdInitConfig g_bsdConfig = {
    .version = 1,
    .tmem_buffer = NULL,
    .tmem_buffer_size = 0,
    .tcp_tx_buf_size = 0x8000,
    .tcp_rx_buf_size = 0x10000,
    .tcp_tx_buf_max_size = 0x8000,
    .tcp_rx_buf_max_size = 0x10000,
    .udp_tx_buf_size = 0x2400,
    .udp_rx_buf_size = 0xA500,
    .sb_efficiency = 4,
};

static PlatStatus fsStatus(Result rc) {
    if (R_SUCCEEDED(rc)) {
        return PLAT_OK;
    }
    g_lastRaw = (uint32_t)rc;
    const uint32_t value = (uint32_t)rc & 0x3fffffu;
    if (value == 0x202u || value == 0x2ee202u) {
        return PLAT_NOT_FOUND;
    }
    if (value == 0x402u) {
        return PLAT_EXISTS;
    }
    return PLAT_IO_ERROR;
}

static PlatStatus requireSd(void) {
    return g_sdOpen ? PLAT_OK : PLAT_UNAVAILABLE;
}

uint32_t platLastRaw(void) {
    return g_lastRaw;
}

bool platFsInit(uint32_t* outRaw) {
    const Result rc = fsInitialize();
    g_lastRaw = (uint32_t)rc;
    if (outRaw != NULL) {
        *outRaw = (uint32_t)rc;
    }
    return R_SUCCEEDED(rc);
}

static void roCloseAll(void) {
    for (int vol = 0; vol < PLAT_ROFS_COUNT; vol++) {
        if (g_roOpen[vol]) {
            fsFsClose(&g_roFs[vol]);
            g_roOpen[vol] = false;
        }
    }
}

void platFsExit(void) {
    platSdClose();
    roCloseAll();
    fsExit();
}

bool platSdOpen(uint32_t* outRaw) {
    if (g_sdOpen) {
        if (outRaw != NULL) {
            *outRaw = 0;
        }
        return true;
    }
    const Result rc = fsOpenSdCardFileSystem(&g_sd);
    g_lastRaw = (uint32_t)rc;
    if (outRaw != NULL) {
        *outRaw = (uint32_t)rc;
    }
    if (R_FAILED(rc)) {
        return false;
    }
    g_sdOpen = true;
    return true;
}

void platSdClose(void) {
    if (g_sdOpen) {
        fsFsClose(&g_sd);
        g_sdOpen = false;
    }
}

bool platSdIsOpen(void) {
    return g_sdOpen;
}

bool platSdInserted(bool* outInserted, uint32_t* outRaw) {
    FsDeviceOperator op;
    memset(&op, 0, sizeof(op));
    Result rc = fsOpenDeviceOperator(&op);
    if (R_FAILED(rc)) {
        g_lastRaw = (uint32_t)rc;
        if (outRaw != NULL) {
            *outRaw = (uint32_t)rc;
        }
        return false;
    }
    bool inserted = false;
    rc = fsDeviceOperatorIsSdCardInserted(&op, &inserted);
    fsDeviceOperatorClose(&op);
    if (R_FAILED(rc)) {
        g_lastRaw = (uint32_t)rc;
        if (outRaw != NULL) {
            *outRaw = (uint32_t)rc;
        }
        return false;
    }
    if (outInserted != NULL) {
        *outInserted = inserted;
    }
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

struct PlatSaveReader {
    FsSaveDataInfoReader reader;
};

PlatStatus platSaveReaderOpenType(PlatSaveReader** out, uint8_t saveType) {
    g_lastRaw = 0;
    const FsSaveDataFilter filter = {
        .filter_by_save_data_type = true,
        // Account, Bcat, Device and Cache saves are all Primary rank.
        .save_data_rank = FsSaveDataRank_Primary,
        .attr.save_data_type = saveType,
    };
    PlatSaveReader* reader = malloc(sizeof(*reader));
    if (reader == NULL) {
        return PLAT_UNAVAILABLE;
    }
    const Result rc = fsOpenSaveDataInfoReaderWithFilter(
        &reader->reader, FsSaveDataSpaceId_User, &filter);
    if (R_FAILED(rc)) {
        free(reader);
        return fsStatus(rc);
    }
    *out = reader;
    return PLAT_OK;
}

PlatStatus platSaveReaderOpen(PlatSaveReader** out) {
    return platSaveReaderOpenType(out, FsSaveDataType_Account);
}

PlatStatus platSaveReaderRead(PlatSaveReader* reader,
                              PlatSaveInfo entries[PLAT_SAVE_BATCH], size_t* count) {
    FsSaveDataInfo batch[PLAT_SAVE_BATCH];
    s64 received = 0;
    *count = 0;
    const Result rc = fsSaveDataInfoReaderRead(&reader->reader, batch,
                                               PLAT_SAVE_BATCH, &received);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    if (received < 0 || received > PLAT_SAVE_BATCH) {
        return PLAT_INVALID;
    }
    for (s64 i = 0; i < received; i++) {
        const FsSaveDataInfo* info = &batch[i];
        entries[i] = (PlatSaveInfo){
            .primaryUserAccount = info->save_data_space_id == FsSaveDataSpaceId_User &&
                                  info->save_data_type == FsSaveDataType_Account &&
                                  info->save_data_rank == FsSaveDataRank_Primary &&
                                  info->system_save_data_id == 0,
            .saveType = info->save_data_type,
            .saveDataId = info->save_data_id,
            .applicationId = info->application_id,
            .uid = {info->uid.uid[0], info->uid.uid[1]},
            .imageBytes = info->size,
            .index = info->save_data_index,
        };
    }
    *count = (size_t)received;
    return PLAT_OK;
}

void platSaveReaderClose(PlatSaveReader* reader) {
    fsSaveDataInfoReaderClose(&reader->reader);
    free(reader);
}

static bool g_titlesTried;
static NsApplicationControlData* g_controlData;

static bool openTitles(void) {
    if (g_titlesTried) {
        return g_controlData != NULL;
    }
    g_titlesTried = true;
    const Result rc = nsInitialize();
    if (R_FAILED(rc)) {
        logLine("webfile: ns unavailable rc=0x%08x", (unsigned)rc);
        return false;
    }
    g_controlData = malloc(sizeof(*g_controlData));
    if (g_controlData == NULL) {
        nsExit();
    }
    return g_controlData != NULL;
}

void platTitlesClose(void) {
    if (g_controlData != NULL) {
        free(g_controlData);
        g_controlData = NULL;
        nsExit();
    }
    g_titlesTried = false;
}

// Newer games store their names as one DEFLATE stream, which libounce does not
// decode. Its first 16 languages use the older, uncompressed layout.
static bool expandTitles(NacpStruct* nacp) {
    if (nacp->titles_data_format == 0) {
        return true;
    }
    const size_t packed = nacp->lang_data.compressed_data.buffer_size;
    if (nacp->titles_data_format != 1 ||
        packed > sizeof(nacp->lang_data.compressed_data.buffer)) {
        return false;
    }
    uint8_t* names = calloc(1, sizeof(nacp->lang_data));
    if (names == NULL) {
        return false;
    }
    size_t length = 0;
    const bool ok = inflateRaw(nacp->lang_data.compressed_data.buffer, packed,
                               names, sizeof(nacp->lang_data), &length);
    if (ok) {
        memcpy(&nacp->lang_data, names, sizeof(nacp->lang_data));
        nacp->titles_data_format = 0;
    }
    free(names);
    return ok;
}

// Copies the name out of g_controlData, in the console's language if possible.
static bool readTitle(u64 received, char* out, size_t capacity) {
    NacpStruct* nacp = &g_controlData->nacp;
    NacpLanguageEntry* entry = NULL;
    if (received < sizeof(*nacp) || !expandTitles(nacp) ||
        R_FAILED(nacpGetLanguageEntry(nacp, &entry)) || entry == NULL) {
        return false;
    }
    const size_t length = strnlen(entry->name, sizeof(entry->name));
    if (length == 0 || length >= capacity) {
        return false;
    }
    memcpy(out, entry->name, length);
    out[length] = '\0';
    return true;
}

PlatStatus platTitleName(uint64_t applicationId, char* out, size_t capacity) {
    if (out == NULL || capacity == 0) {
        return PLAT_INVALID;
    }
    if (!openTitles()) {
        return PLAT_UNAVAILABLE;
    }
    const NsApplicationControlSource source = NsApplicationControlSource_Storage;
    u64 received = 0;
    const Result base = nsGetApplicationControlData(
        source, applicationId, g_controlData, sizeof(*g_controlData), &received);
    if (R_SUCCEEDED(base) && readTitle(received, out, capacity)) {
        return PLAT_OK;
    }
    // A Switch 2 Edition keeps a second set of metadata, at index 1.
    Result indexed[2];
    for (u8 index = 0; index < 2; index++) {
        u32 unused = 0;
        received = 0;
        indexed[index] = nsGetApplicationControlData2(
            source, applicationId, g_controlData, sizeof(*g_controlData), 0,
            index, &received, &unused);
        if (R_SUCCEEDED(indexed[index]) && readTitle(received, out, capacity)) {
            return PLAT_OK;
        }
    }
    // Expected for the save of a deleted game. Every listing asks again, so
    // the log is bounded.
    static unsigned logged;
    if (logged < 32) {
        logged++;
        logLine("webfile: no console title for %016llx rc=0x%08x/0x%08x/0x%08x",
                (unsigned long long)applicationId, (unsigned)base,
                (unsigned)indexed[0], (unsigned)indexed[1]);
    }
    return PLAT_NOT_FOUND;
}

// libounce sends FS_MAX_PATH bytes over IPC, even for a short path like "/".
static bool copyFsPath(char out[FS_MAX_PATH], const char* path) {
    if (path == NULL) {
        return false;
    }
    const size_t length = strnlen(path, FS_MAX_PATH);
    if (length == FS_MAX_PATH) {
        return false;
    }
    memcpy(out, path, length);
    memset(out + length, 0, FS_MAX_PATH - length);
    return true;
}

PlatStatus platStat(const char* path, PlatStat* out) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (out == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&g_sd, fsPath, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    out->isDir = type == FsDirEntryType_Dir;
    out->size = 0;
    if (out->isDir) {
        return PLAT_OK;
    }
    FsFile file;
    rc = fsFsOpenFile(&g_sd, fsPath, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    s64 size = 0;
    rc = fsFileGetSize(&file, &size);
    fsFileClose(&file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    out->size = (int64_t)size;
    return PLAT_OK;
}

PlatFileTimes platFileTimes(const char* path) {
    PlatFileTimes times = {-1, -1, -1};
    FsTimeStampRaw raw = {0};
    char fsPath[FS_MAX_PATH];
    if (!g_sdOpen || !copyFsPath(fsPath, path) ||
        R_FAILED(fsFsGetFileTimeStampRaw(&g_sd, fsPath, &raw)) || !raw.is_valid) {
        return times;
    }
    // The SD filesystem cannot represent 1970. Don't display unset fields as dates.
    if (raw.created != 0) {
        times.created = (int64_t)raw.created;
    }
    if (raw.modified != 0) {
        times.modified = (int64_t)raw.modified;
    }
    if (raw.accessed != 0) {
        times.accessed = (int64_t)raw.accessed;
    }
    return times;
}

static PlatStatus visitDirectory(FsFileSystem* fs, const char* path,
                                 PlatDirVisitor visit, void* context) {
    char fsPath[FS_MAX_PATH];
    if (visit == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    FsDir dir;
    Result rc = fsFsOpenDirectory(fs, fsPath,
                                  FsDirOpenMode_ReadDirs |
                                      FsDirOpenMode_ReadFiles,
                                  &dir);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    // Four entries per call keep the stack buffer near 3 KiB.
    FsDirectoryEntry entries[4];
    for (;;) {
        s64 count = 0;
        rc = fsDirRead(&dir, &count, 4, entries);
        if (R_FAILED(rc)) {
            fsDirClose(&dir);
            return fsStatus(rc);
        }
        if (count <= 0) {
            break;
        }
        if (count > 4) {
            count = 4;
        }
        bool keepGoing = true;
        for (s64 i = 0; i < count; i++) {
            const bool isDir = entries[i].type == FsDirEntryType_Dir;
            const int64_t size =
                isDir ? 0 : (int64_t)entries[i].file_size;
            if (!visit(entries[i].name, isDir, size, context)) {
                keepGoing = false;
                break;
            }
        }
        if (!keepGoing) {
            break;
        }
    }
    fsDirClose(&dir);
    return PLAT_OK;
}

PlatStatus platDirVisit(const char* path, PlatDirVisitor visit, void* context) {
    if (!g_sdOpen) {
        return PLAT_UNAVAILABLE;
    }
    return visitDirectory(&g_sd, path, visit, context);
}

static PlatStatus openRead(FsFileSystem* fs, const char* path, PlatFile** out) {
    char fsPath[FS_MAX_PATH];
    if (out == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    FsFile file;
    const Result rc = fsFsOpenFile(fs, fsPath, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fsFileClose(&file);
        return PLAT_IO_ERROR;
    }
    handle->file = file;
    handle->save = NULL;
    handle->writable = false;
    handle->written = false;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platFileOpenRead(const char* path, PlatFile** out) {
    if (!g_sdOpen) {
        return PLAT_UNAVAILABLE;
    }
    return openRead(&g_sd, path, out);
}

// A read-write session is only ever opened for a primary Account save. Bcat,
// Device and Cache saves hold opaque application data and are read-only.
static PlatStatus openAccountSave(const PlatSaveInfo* info, bool writable,
                                  FsFileSystem* fs) {
    g_lastRaw = 0;
    if (!info->primaryUserAccount || info->applicationId == 0 ||
        (info->uid[0] == 0 && info->uid[1] == 0)) {
        return PLAT_DENIED;
    }
    const FsSaveDataAttribute attr = {
        .application_id = info->applicationId,
        .uid.uid = {info->uid[0], info->uid[1]},
        .save_data_type = FsSaveDataType_Account,
        .save_data_rank = FsSaveDataRank_Primary,
        .save_data_index = info->index,
    };
    return fsStatus(writable
        ? fsOpenSaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr)
        : fsOpenReadOnlySaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr));
}

// Opens any supported save read-only. Account saves carry a user id; Bcat,
// Device and Cache saves are per-application, with no user, and Cache is keyed
// by its index. A type outside the supported set is refused.
static PlatStatus openSaveForRead(const PlatSaveInfo* info, FsFileSystem* fs) {
    g_lastRaw = 0;
    if (info->applicationId == 0) {
        return PLAT_DENIED;
    }
    FsSaveDataAttribute attr = {.application_id = info->applicationId};
    switch (info->saveType) {
    case PLAT_SAVE_ACCOUNT:
        if (info->uid[0] == 0 && info->uid[1] == 0) {
            return PLAT_DENIED;
        }
        attr.uid.uid[0] = info->uid[0];
        attr.uid.uid[1] = info->uid[1];
        attr.save_data_type = FsSaveDataType_Account;
        attr.save_data_rank = FsSaveDataRank_Primary;
        attr.save_data_index = info->index;
        break;
    case PLAT_SAVE_BCAT:
        attr.save_data_type = FsSaveDataType_Bcat;
        break;
    case PLAT_SAVE_DEVICE:
        attr.save_data_type = FsSaveDataType_Device;
        break;
    case PLAT_SAVE_CACHE:
        attr.save_data_type = FsSaveDataType_Cache;
        attr.save_data_index = info->index;
        break;
    default:
        return PLAT_DENIED;
    }
    return fsStatus(fsOpenReadOnlySaveDataFileSystem(fs, FsSaveDataSpaceId_User, &attr));
}

struct PlatSaveSession {
    FsFileSystem fs;
};

PlatStatus platSaveDirVisit(const PlatSaveInfo* info, const char* path,
                            PlatDirVisitor visit, void* context) {
    FsFileSystem fs;
    PlatStatus status = openSaveForRead(info, &fs);
    if (status == PLAT_OK) {
        status = visitDirectory(&fs, path, visit, context);
        fsFsClose(&fs);
    }
    return status;
}

PlatStatus platSaveOpenRead(const PlatSaveInfo* info, const char* path,
                            PlatFile** out, int64_t* size) {
    FsFileSystem* fs = malloc(sizeof(*fs));
    if (fs == NULL) {
        return PLAT_UNAVAILABLE;
    }
    PlatStatus status = openSaveForRead(info, fs);
    if (status != PLAT_OK) {
        free(fs);
        return status;
    }
    PlatFile* file = NULL;
    status = openRead(fs, path, &file);
    if (status != PLAT_OK) {
        fsFsClose(fs);
        free(fs);
        return status;
    }
    file->save = fs;
    s64 bytes = 0;
    status = fsStatus(fsFileGetSize(&file->file, &bytes));
    if (status != PLAT_OK || bytes < 0) {
        platFileClose(file);
        return status != PLAT_OK ? status : PLAT_IO_ERROR;
    }
    *size = bytes;
    *out = file;
    return PLAT_OK;
}

static PlatStatus statWithin(FsFileSystem* fs, const char* path, PlatStat* out) {
    char fsPath[FS_MAX_PATH];
    if (out == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(fs, fsPath, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    out->isDir = type == FsDirEntryType_Dir;
    out->size = 0;
    if (out->isDir) {
        return PLAT_OK;
    }
    FsFile file;
    rc = fsFsOpenFile(fs, fsPath, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    s64 size = 0;
    rc = fsFileGetSize(&file, &size);
    fsFileClose(&file);
    if (R_FAILED(rc) || size < 0) {
        return R_FAILED(rc) ? fsStatus(rc) : PLAT_IO_ERROR;
    }
    out->size = (int64_t)size;
    return PLAT_OK;
}

PlatStatus platSaveStat(const PlatSaveInfo* info, const char* path, PlatStat* out) {
    FsFileSystem fs;
    PlatStatus status = openSaveForRead(info, &fs);
    if (status != PLAT_OK) {
        return status;
    }
    status = statWithin(&fs, path, out);
    fsFsClose(&fs);
    return status;
}

// Opens the backing filesystem for a read-only volume. BIS has no read-only
// mount variant, so read-only is a property of this provider's interface (no
// mutation call is ever made on the handle), not of the mount. System0
// (content 3, BIS 36) is deliberately never opened; the loader research
// measured it refused anyway.
static Result openRoBacking(PlatRoVolume vol, FsFileSystem* out) {
    switch (vol) {
    case PLAT_ROFS_USER:
        return fsOpenBisFileSystem(out, FsBisPartitionId_User, "");
    case PLAT_ROFS_SYSTEM:
        return fsOpenBisFileSystem(out, FsBisPartitionId_System, "");
    case PLAT_ROFS_CONTENT_SYSTEM:
        return fsOpenContentStorageFileSystem(out, FsContentStorageId_System);
    case PLAT_ROFS_CONTENT_USER:
        return fsOpenContentStorageFileSystem(out, FsContentStorageId_User);
    default:
        return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    }
}

bool platRoOpen(PlatRoVolume vol, uint32_t* outRaw) {
    if (vol < 0 || vol >= PLAT_ROFS_COUNT) {
        if (outRaw != NULL) {
            *outRaw = 0;
        }
        return false;
    }
    if (g_roOpen[vol]) {
        if (outRaw != NULL) {
            *outRaw = 0;
        }
        return true;
    }
    const Result rc = openRoBacking(vol, &g_roFs[vol]);
    g_lastRaw = (uint32_t)rc;
    if (outRaw != NULL) {
        *outRaw = (uint32_t)rc;
    }
    if (R_FAILED(rc)) {
        return false;
    }
    g_roOpen[vol] = true;
    return true;
}

bool platRoIsOpen(PlatRoVolume vol) {
    return vol >= 0 && vol < PLAT_ROFS_COUNT && g_roOpen[vol];
}

PlatStatus platRoStat(PlatRoVolume vol, const char* path, PlatStat* out) {
    if (!platRoIsOpen(vol)) {
        return PLAT_UNAVAILABLE;
    }
    return statWithin(&g_roFs[vol], path, out);
}

PlatStatus platRoDirVisit(PlatRoVolume vol, const char* path,
                          PlatDirVisitor visit, void* context) {
    if (!platRoIsOpen(vol)) {
        return PLAT_UNAVAILABLE;
    }
    return visitDirectory(&g_roFs[vol], path, visit, context);
}

PlatStatus platRoOpenRead(PlatRoVolume vol, const char* path, PlatFile** out) {
    if (!platRoIsOpen(vol)) {
        return PLAT_UNAVAILABLE;
    }
    return openRead(&g_roFs[vol], path, out);
}

PlatStatus platRoSpace(PlatRoVolume vol, const char* path, int64_t* outFree,
                       int64_t* outTotal) {
    if (!platRoIsOpen(vol)) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (outFree == NULL || outTotal == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    s64 freeSpace = 0;
    Result rc = fsFsGetFreeSpace(&g_roFs[vol], fsPath, &freeSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    s64 totalSpace = 0;
    rc = fsFsGetTotalSpace(&g_roFs[vol], fsPath, &totalSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    *outFree = (int64_t)freeSpace;
    *outTotal = (int64_t)totalSpace;
    return PLAT_OK;
}

PlatStatus platSaveSessionOpen(const PlatSaveInfo* info, PlatSaveSession** out) {
    if (info == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    PlatSaveSession* session = malloc(sizeof(*session));
    if (session == NULL) {
        return PLAT_UNAVAILABLE;
    }
    const PlatStatus status = openAccountSave(info, true, &session->fs);
    if (status != PLAT_OK) {
        free(session);
        return status;
    }
    *out = session;
    return PLAT_OK;
}

PlatStatus platSaveSessionStat(PlatSaveSession* session, const char* path,
                               PlatStat* out) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    return statWithin(&session->fs, path, out);
}

PlatStatus platSaveSessionSpace(PlatSaveSession* session, int64_t* outFree) {
    if (session == NULL || outFree == NULL) {
        return PLAT_INVALID;
    }
    char root[FS_MAX_PATH];
    if (!copyFsPath(root, "/")) {
        return PLAT_INVALID;
    }
    s64 freeSpace = 0;
    const Result rc = fsFsGetFreeSpace(&session->fs, root, &freeSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    *outFree = (int64_t)freeSpace;
    return PLAT_OK;
}

PlatStatus platSaveSessionCreateFile(PlatSaveSession* session, const char* path,
                                     int64_t size, PlatFile** out) {
    if (session == NULL || out == NULL || size < 0) {
        return PLAT_INVALID;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    Result rc = fsFsCreateFile(&session->fs, fsPath, (s64)size, 0);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    FsFile file;
    rc = fsFsOpenFile(&session->fs, fsPath, FsOpenMode_Write, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fsFileClose(&file);
        return PLAT_IO_ERROR;
    }
    handle->file = file;
    handle->save = NULL;
    handle->writable = true;
    handle->written = false;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platSaveSessionMkdir(PlatSaveSession* session, const char* path) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsCreateDirectory(&session->fs, fsPath));
}

PlatStatus platSaveSessionDelete(PlatSaveSession* session, const char* path) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&session->fs, fsPath, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    rc = type == FsDirEntryType_Dir
             ? fsFsDeleteDirectoryRecursively(&session->fs, fsPath)
             : fsFsDeleteFile(&session->fs, fsPath);
    return fsStatus(rc);
}

PlatStatus platSaveSessionRename(PlatSaveSession* session, const char* from,
                                 const char* to) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char fsFrom[FS_MAX_PATH], fsTo[FS_MAX_PATH];
    if (!copyFsPath(fsFrom, from) || !copyFsPath(fsTo, to)) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&session->fs, fsFrom, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    rc = type == FsDirEntryType_Dir
             ? fsFsRenameDirectory(&session->fs, fsFrom, fsTo)
             : fsFsRenameFile(&session->fs, fsFrom, fsTo);
    return fsStatus(rc);
}

PlatStatus platSaveSessionCommit(PlatSaveSession* session) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    const Result rc = fsFsCommit(&session->fs);
    fsFsClose(&session->fs);
    free(session);
    return fsStatus(rc);
}

void platSaveSessionClose(PlatSaveSession* session) {
    if (session == NULL) {
        return;
    }
    fsFsClose(&session->fs);
    free(session);
}

PlatStatus platFileOpenWrite(const char* path, int64_t size, PlatFile** out) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (out == NULL || size < 0 || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    (void)fsFsDeleteFile(&g_sd, fsPath);
    Result rc = fsFsCreateFile(&g_sd, fsPath, (s64)size, 0);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    FsFile file;
    rc = fsFsOpenFile(&g_sd, fsPath, FsOpenMode_Write, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fsFileClose(&file);
        return PLAT_IO_ERROR;
    }
    handle->file = file;
    handle->save = NULL;
    handle->writable = true;
    handle->written = false;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platFileRead(PlatFile* file, int64_t offset, void* buffer,
                        size_t length, size_t* outRead) {
    if (file == NULL || buffer == NULL || outRead == NULL) {
        return PLAT_INVALID;
    }
    u64 got = 0;
    const Result rc =
        fsFileRead(&file->file, (s64)offset, buffer, (u64)length,
                   FsReadOption_None, &got);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    *outRead = (size_t)got;
    return PLAT_OK;
}

PlatStatus platFileWrite(PlatFile* file, int64_t offset, const void* buffer,
                         size_t length) {
    if (file == NULL || !file->writable || (buffer == NULL && length != 0)) {
        return PLAT_INVALID;
    }
    if (length == 0) {
        return PLAT_OK;
    }
    const Result rc = fsFileWrite(&file->file, (s64)offset, buffer,
                                  (u64)length, FsWriteOption_None);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    file->written = true;
    return PLAT_OK;
}

PlatStatus platFileClose(PlatFile* file) {
    if (file == NULL) {
        return PLAT_OK;
    }
    Result rc = 0;
    if (file->writable && file->written) {
        rc = fsFileFlush(&file->file);
    }
    fsFileClose(&file->file);
    if (file->save != NULL) {
        fsFsClose(file->save);
        free(file->save);
    }
    free(file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    return PLAT_OK;
}

PlatStatus platMkdir(const char* path) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsCreateDirectory(&g_sd, fsPath));
}

PlatStatus platDeleteFile(const char* path) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsDeleteFile(&g_sd, fsPath));
}

PlatStatus platDeleteDirRecursive(const char* path) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (!copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsDeleteDirectoryRecursively(&g_sd, fsPath));
}

PlatStatus platRename(const char* from, const char* to) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsFrom[FS_MAX_PATH], fsTo[FS_MAX_PATH];
    if (!copyFsPath(fsFrom, from) || !copyFsPath(fsTo, to)) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&g_sd, fsFrom, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    if (type == FsDirEntryType_Dir) {
        rc = fsFsRenameDirectory(&g_sd, fsFrom, fsTo);
    } else {
        rc = fsFsRenameFile(&g_sd, fsFrom, fsTo);
    }
    return fsStatus(rc);
}

PlatStatus platSpace(const char* path, int64_t* outFree, int64_t* outTotal) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    char fsPath[FS_MAX_PATH];
    if (outFree == NULL || outTotal == NULL || !copyFsPath(fsPath, path)) {
        return PLAT_INVALID;
    }
    s64 freeSpace = 0;
    Result rc = fsFsGetFreeSpace(&g_sd, fsPath, &freeSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    s64 totalSpace = 0;
    rc = fsFsGetTotalSpace(&g_sd, fsPath, &totalSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    *outFree = (int64_t)freeSpace;
    *outTotal = (int64_t)totalSpace;
    return PLAT_OK;
}

uint32_t platProcessId(void) {
    u64 pid = 0;
    if (R_FAILED(svcGetProcessId(&pid, CUR_PROCESS_HANDLE)) || pid > UINT32_MAX) {
        return 0;
    }
    return (uint32_t)pid;
}

uint64_t platNowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

void platSleepMs(uint32_t ms) {
    svcSleepThread((s64)ms * 1000000ll);
}

static bool g_nifmOpen;
static bool g_requestOpen;
static bool g_requestSubmitted;
static NifmRequest g_netRequest;

static void closeNetRequest(void) {
    if (g_requestOpen) {
        if (g_requestSubmitted) {
            (void)nifmRequestCancel(&g_netRequest);
        }
        nifmRequestClose(&g_netRequest);
        g_requestOpen = false;
        g_requestSubmitted = false;
    }
}

static void startNetWatch(void) {
    // Regular titles use nifm:u; the loader's migration donor declares nifm:a.
    Result rc = nifmInitialize(NifmServiceType_User);
    if (R_FAILED(rc)) {
        rc = nifmInitialize(NifmServiceType_Admin);
    }
    if (R_FAILED(rc)) {
        logLine("webfile: nifm unavailable rc=0x%08x", (unsigned)rc);
        return;
    }
    g_nifmOpen = true;
    rc = nifmCreateRequest(&g_netRequest, true);
    g_requestOpen = R_SUCCEEDED(rc);
    logLine("webfile: nifm ready request_rc=0x%08x", (unsigned)rc);
}

static Result sampleNetEvent(PlatNetSample* sample) {
    if (g_requestSubmitted) {
        Result rc = eventWait(&g_netRequest.event_request_state, 0);
        if (rc == KERNELRESULT(TimedOut)) {
            return 0;
        }
        if (R_FAILED(rc)) {
            return rc;
        }
        sample->stateChanged = true;
        NifmRequestState state;
        rc = nifmGetRequestState(&g_netRequest, &state);
        if (R_FAILED(rc) || state != NifmRequestState_OnHold) {
            return rc;
        }
        // OnHold may never signal the return. Rearm when an IP is readable.
        g_requestSubmitted = false;
    }
    if (sample->address == 0) {
        return 0;
    }
    const Result rc = nifmRequestSubmit(&g_netRequest);
    if (R_FAILED(rc)) {
        return rc;
    }
    g_requestSubmitted = true;
    // Consume the submit notification, not a blocking wait for connectivity.
    const Result initial = eventWait(&g_netRequest.event_request_state, 0);
    return initial == KERNELRESULT(TimedOut) ? 0 : initial;
}

bool platNetSample(PlatNetSample* out) {
    if (!g_nifmOpen) {
        return false;
    }
    *out = (PlatNetSample){0};
    if (R_FAILED(nifmGetCurrentIpAddress(&out->address))) {
        out->address = 0;
    }
    if (g_requestOpen) {
        const Result rc = sampleNetEvent(out);
        if (R_FAILED(rc)) {
            logLine("webfile: nifm events unavailable rc=0x%08x", (unsigned)rc);
            closeNetRequest();
        }
    }
    // Creating the request alone does not arm it when we start offline.
    out->watchingEvents = g_requestSubmitted;
    return true;
}

bool platNetInit(uint32_t* outRaw) {
    const Result rc = bsdInitialize(&g_bsdConfig, 1u, 2u);
    if (R_SUCCEEDED(rc)) {
        startNetWatch();
    }
    g_lastRaw = (uint32_t)rc;
    if (outRaw != NULL) {
        *outRaw = (uint32_t)rc;
    }
    return R_SUCCEEDED(rc);
}

void platNetExit(void) {
    closeNetRequest();
    if (g_nifmOpen) {
        nifmExit();
        g_nifmOpen = false;
    }
    bsdExit();
}

int platListen(uint16_t port, int* outErrno) {
    const int fd = bsdSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        if (outErrno != NULL) {
            *outErrno = g_bsdErrno;
        }
        return -1;
    }
    const int reuse = 1;
    if (bsdSetSockOpt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse,
                      sizeof(reuse)) < 0) {
        if (outErrno != NULL) {
            *outErrno = g_bsdErrno;
        }
        (void)bsdClose(fd);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_len = sizeof(address);
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bsdBind(fd, (struct sockaddr*)&address, sizeof(address)) < 0) {
        if (outErrno != NULL) {
            *outErrno = g_bsdErrno;
        }
        (void)bsdClose(fd);
        return -1;
    }
    if (bsdListen(fd, 8) < 0) {
        if (outErrno != NULL) {
            *outErrno = g_bsdErrno;
        }
        (void)bsdClose(fd);
        return -1;
    }
    if (outErrno != NULL) {
        *outErrno = 0;
    }
    return fd;
}

void platClose(int fd) {
    if (fd >= 0) {
        (void)bsdClose(fd);
    }
}

int platAccept(int listenFd) {
    struct sockaddr_in peer;
    socklen_t peerLength = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
    return bsdAccept(listenFd, (struct sockaddr*)&peer, &peerLength);
}

int platPoll(struct pollfd* fds, size_t count, int timeoutMs) {
    return bsdPoll(fds, (nfds_t)count, timeoutMs);
}

int platRecv(int fd, void* buffer, size_t length) {
    const ssize_t got = bsdRecv(fd, buffer, length, MSG_DONTWAIT);
    if (got >= 0) {
        return (int)got;
    }
    if (g_bsdErrno == EAGAIN || g_bsdErrno == EWOULDBLOCK) {
        return -1;
    }
    return -2;
}

int platSend(int fd, const void* buffer, size_t length) {
    const ssize_t sent = bsdSend(fd, buffer, length, MSG_DONTWAIT);
    if (sent >= 0) {
        return (int)sent;
    }
    if (g_bsdErrno == EAGAIN || g_bsdErrno == EWOULDBLOCK) {
        return -1;
    }
    return -2;
}
