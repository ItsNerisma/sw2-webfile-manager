#include "platform.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>
#include <switch/services/bsd.h>

#ifndef MSG_DONTWAIT
#define MSG_DONTWAIT 0x80
#endif

typedef struct PlatFile {
    FsFile file;
    bool writable;
    bool written;
} PlatFile;

static FsFileSystem g_sd;
static bool g_sdOpen = false;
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

void platFsExit(void) {
    platSdClose();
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

PlatStatus platStat(const char* path, PlatStat* out) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&g_sd, path, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    out->isDir = type == FsDirEntryType_Dir;
    out->size = 0;
    if (out->isDir) {
        return PLAT_OK;
    }
    FsFile file;
    rc = fsFsOpenFile(&g_sd, path, FsOpenMode_Read, &file);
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
    if (!g_sdOpen || path == NULL ||
        R_FAILED(fsFsGetFileTimeStampRaw(&g_sd, path, &raw)) || !raw.is_valid) {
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

PlatStatus platDirVisit(const char* path,
                        bool (*visit)(const char* name, bool isDir,
                                      int64_t size, void* context),
                        void* context) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || visit == NULL) {
        return PLAT_INVALID;
    }
    FsDir dir;
    Result rc = fsFsOpenDirectory(&g_sd, path,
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

PlatStatus platFileOpenRead(const char* path, PlatFile** out) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    FsFile file;
    const Result rc = fsFsOpenFile(&g_sd, path, FsOpenMode_Read, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fsFileClose(&file);
        return PLAT_IO_ERROR;
    }
    handle->file = file;
    handle->writable = false;
    handle->written = false;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platFileOpenWrite(const char* path, int64_t size, PlatFile** out) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL || size < 0) {
        return PLAT_INVALID;
    }
    (void)fsFsDeleteFile(&g_sd, path);
    Result rc = fsFsCreateFile(&g_sd, path, (s64)size, 0);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    FsFile file;
    rc = fsFsOpenFile(&g_sd, path, FsOpenMode_Write, &file);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fsFileClose(&file);
        return PLAT_IO_ERROR;
    }
    handle->file = file;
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
    if (file == NULL || (buffer == NULL && length != 0)) {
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
    if (path == NULL) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsCreateDirectory(&g_sd, path));
}

PlatStatus platDeleteFile(const char* path) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsDeleteFile(&g_sd, path));
}

PlatStatus platDeleteDirRecursive(const char* path) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL) {
        return PLAT_INVALID;
    }
    return fsStatus(fsFsDeleteDirectoryRecursively(&g_sd, path));
}

PlatStatus platRename(const char* from, const char* to) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (from == NULL || to == NULL) {
        return PLAT_INVALID;
    }
    FsDirEntryType type;
    Result rc = fsFsGetEntryType(&g_sd, from, &type);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    if (type == FsDirEntryType_Dir) {
        rc = fsFsRenameDirectory(&g_sd, from, to);
    } else {
        rc = fsFsRenameFile(&g_sd, from, to);
    }
    return fsStatus(rc);
}

PlatStatus platSpace(const char* path, int64_t* outFree, int64_t* outTotal) {
    if (requireSd() != PLAT_OK) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || outFree == NULL || outTotal == NULL) {
        return PLAT_INVALID;
    }
    s64 freeSpace = 0;
    Result rc = fsFsGetFreeSpace(&g_sd, path, &freeSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    s64 totalSpace = 0;
    rc = fsFsGetTotalSpace(&g_sd, path, &totalSpace);
    if (R_FAILED(rc)) {
        return fsStatus(rc);
    }
    *outFree = (int64_t)freeSpace;
    *outTotal = (int64_t)totalSpace;
    return PLAT_OK;
}

uint64_t platNowMs(void) {
    return armTicksToNs(armGetSystemTick()) / 1000000ull;
}

void platSleepMs(uint32_t ms) {
    svcSleepThread((s64)ms * 1000000ll);
}

bool platNetInit(uint32_t* outRaw) {
    const Result rc = bsdInitialize(&g_bsdConfig, 1u, 2u);
    g_lastRaw = (uint32_t)rc;
    if (outRaw != NULL) {
        *outRaw = (uint32_t)rc;
    }
    return R_SUCCEEDED(rc);
}

void platNetExit(void) {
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

int platConnect(uint16_t port, bool* outConnected, int* outErrno) {
    if (outConnected != NULL) {
        *outConnected = false;
    }
    const int fd = bsdSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        if (outErrno != NULL) {
            *outErrno = g_bsdErrno;
        }
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_len = sizeof(address);
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bsdConnect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
        if (g_bsdErrno != EINPROGRESS) {
            if (outErrno != NULL) {
                *outErrno = g_bsdErrno;
            }
            (void)bsdClose(fd);
            return -1;
        }
    } else if (outConnected != NULL) {
        *outConnected = true;
    }
    if (outErrno != NULL) {
        *outErrno = 0;
    }
    return fd;
}

int platSocketError(int fd) {
    int error = 0;
    socklen_t length = sizeof(error);
    if (bsdGetSockOpt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0) {
        return g_bsdErrno;
    }
    return error;
}
