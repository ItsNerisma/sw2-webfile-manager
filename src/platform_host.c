#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

// Host backend used by the integration tests and local browser runs. All
// API paths are translated under g_root; policy rejects traversal first, and
// the translation refuses anything that is not a clean absolute path.

typedef struct PlatFile {
    FILE* stream;
} PlatFile;

static char g_root[4096] = "";
static bool g_rootPresent = false;
static uint32_t g_lastRaw = 0;

void platHostSetRoot(const char* root) {
    if (root == NULL) {
        g_root[0] = '\0';
        return;
    }
    snprintf(g_root, sizeof(g_root), "%s", root);
    size_t length = strlen(g_root);
    while (length > 1 && g_root[length - 1] == '/') {
        g_root[--length] = '\0';
    }
}

static bool translatePath(const char* path, char* out, size_t cap) {
    if (path == NULL || path[0] != '/') {
        return false;
    }
    if (g_root[0] == '\0') {
        return false;
    }
    // Reject any dot-dot component even though policy already validates.
    const char* cursor = path;
    while (*cursor != '\0') {
        if (cursor[0] == '/' && cursor[1] == '.' && cursor[2] == '.' &&
            (cursor[3] == '\0' || cursor[3] == '/')) {
            return false;
        }
        cursor++;
    }
    const int written =
        snprintf(out, cap, "%s%s", g_root, strcmp(path, "/") == 0 ? "" : path);
    if (written < 0 || (size_t)written >= cap) {
        return false;
    }
    return true;
}

static PlatStatus errnoStatus(void) {
    switch (errno) {
    case ENOENT:
    case ENOTDIR:
        return PLAT_NOT_FOUND;
    case EEXIST:
        return PLAT_EXISTS;
    case ENOSPC:
        return PLAT_NO_SPACE;
    case EACCES:
    case EPERM:
    case EROFS:
        return PLAT_DENIED;
    case ENOTEMPTY:
        return PLAT_EXISTS;
    case EINVAL:
        return PLAT_INVALID;
    default:
        return PLAT_IO_ERROR;
    }
}

uint32_t platLastRaw(void) {
    return g_lastRaw;
}

bool platFsInit(uint32_t* outRaw) {
    struct stat info;
    g_lastRaw = 0;
    if (g_root[0] == '\0' || stat(g_root, &info) != 0 ||
        !S_ISDIR(info.st_mode)) {
        g_rootPresent = false;
        g_lastRaw = (uint32_t)(errno != 0 ? errno : ENOENT);
        if (outRaw != NULL) {
            *outRaw = g_lastRaw;
        }
        return false;
    }
    g_rootPresent = true;
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

void platFsExit(void) {
    platSdClose();
}

bool platSdOpen(uint32_t* outRaw) {
    struct stat info;
    if (!g_rootPresent || stat(g_root, &info) != 0 ||
        !S_ISDIR(info.st_mode)) {
        g_lastRaw = (uint32_t)(errno != 0 ? errno : ENOENT);
        if (outRaw != NULL) {
            *outRaw = g_lastRaw;
        }
        return false;
    }
    g_lastRaw = 0;
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

void platSdClose(void) {
}

bool platSdIsOpen(void) {
    return g_rootPresent;
}

bool platSdInserted(bool* outInserted, uint32_t* outRaw) {
    if (outInserted != NULL) {
        *outInserted = g_rootPresent;
    }
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

PlatStatus platStat(const char* path, PlatStat* out) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    struct stat info;
    if (stat(full, &info) != 0) {
        return errnoStatus();
    }
    out->isDir = S_ISDIR(info.st_mode);
    out->size = out->isDir ? 0 : (int64_t)info.st_size;
    return PLAT_OK;
}

PlatFileTimes platFileTimes(const char* path) {
    PlatFileTimes times = {-1, -1, -1};
    char full[4200];
    if (!g_rootPresent || !translatePath(path, full, sizeof(full))) {
        return times;
    }
    // POSIX ctime records metadata changes, not creation.
#if defined(__linux__) && defined(STATX_BTIME)
    struct statx data;
    if (statx(AT_FDCWD, full, 0, STATX_BTIME | STATX_MTIME | STATX_ATIME, &data) == 0) {
        if (data.stx_mask & STATX_BTIME) {
            times.created = data.stx_btime.tv_sec;
        }
        if (data.stx_mask & STATX_MTIME) {
            times.modified = data.stx_mtime.tv_sec;
        }
        if (data.stx_mask & STATX_ATIME) {
            times.accessed = data.stx_atime.tv_sec;
        }
        return times;
    }
#endif
    struct stat info;
    if (stat(full, &info) == 0) {
#if defined(__APPLE__)
        times.created = info.st_birthtimespec.tv_sec;
#endif
        times.modified = info.st_mtime;
        times.accessed = info.st_atime;
    }
    return times;
}

PlatStatus platDirVisit(const char* path,
                        bool (*visit)(const char* name, bool isDir,
                                      int64_t size, void* context),
                        void* context) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || visit == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    DIR* dir = opendir(full);
    if (dir == NULL) {
        return errnoStatus();
    }
    PlatStatus status = PLAT_OK;
    for (;;) {
        errno = 0;
        struct dirent* entry = readdir(dir);
        if (entry == NULL) {
            if (errno != 0) {
                g_lastRaw = (uint32_t)errno;
                status = errnoStatus();
            }
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[4200];
        const int written = snprintf(child, sizeof(child), "%s/%s", full,
                                     entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child)) {
            continue;
        }
        struct stat info;
        if (stat(child, &info) != 0) {
            continue;
        }
        const bool isDir = S_ISDIR(info.st_mode);
        const int64_t size = isDir ? 0 : (int64_t)info.st_size;
        if (!visit(entry->d_name, isDir, size, context)) {
            break;
        }
    }
    closedir(dir);
    return status;
}

PlatStatus platFileOpenRead(const char* path, PlatFile** out) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    FILE* stream = fopen(full, "rb");
    if (stream == NULL) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fclose(stream);
        return PLAT_IO_ERROR;
    }
    handle->stream = stream;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platFileOpenWrite(const char* path, int64_t size, PlatFile** out) {
    (void)size;
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    FILE* stream = fopen(full, "wb");
    if (stream == NULL) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    PlatFile* handle = malloc(sizeof(*handle));
    if (handle == NULL) {
        fclose(stream);
        return PLAT_IO_ERROR;
    }
    handle->stream = stream;
    *out = handle;
    return PLAT_OK;
}

PlatStatus platFileRead(PlatFile* file, int64_t offset, void* buffer,
                        size_t length, size_t* outRead) {
    if (file == NULL || buffer == NULL || outRead == NULL) {
        return PLAT_INVALID;
    }
    if (fseeko(file->stream, (off_t)offset, SEEK_SET) != 0) {
        return PLAT_IO_ERROR;
    }
    const size_t got = fread(buffer, 1, length, file->stream);
    if (got < length && ferror(file->stream)) {
        return PLAT_IO_ERROR;
    }
    *outRead = got;
    return PLAT_OK;
}

PlatStatus platFileWrite(PlatFile* file, int64_t offset, const void* buffer,
                         size_t length) {
    if (file == NULL || (buffer == NULL && length != 0)) {
        return PLAT_INVALID;
    }
    if (fseeko(file->stream, (off_t)offset, SEEK_SET) != 0) {
        return PLAT_IO_ERROR;
    }
    const size_t written = fwrite(buffer, 1, length, file->stream);
    if (written != length) {
        g_lastRaw = (uint32_t)(errno != 0 ? errno : ENOSPC);
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platFileClose(PlatFile* file) {
    if (file == NULL) {
        return PLAT_OK;
    }
    const int result = fclose(file->stream);
    free(file);
    if (result != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platMkdir(const char* path) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    if (mkdir(full, 0755) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platDeleteFile(const char* path) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    if (unlink(full) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

static bool removeTree(const char* full) {
    struct stat info;
    if (lstat(full, &info) != 0) {
        return false;
    }
    if (!S_ISDIR(info.st_mode)) {
        return unlink(full) == 0;
    }
    DIR* dir = opendir(full);
    if (dir == NULL) {
        return false;
    }
    bool ok = true;
    for (;;) {
        struct dirent* entry = readdir(dir);
        if (entry == NULL) {
            break;
        }
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char child[4200];
        const int written =
            snprintf(child, sizeof(child), "%s/%s", full, entry->d_name);
        if (written < 0 || (size_t)written >= sizeof(child) ||
            !removeTree(child)) {
            ok = false;
            break;
        }
    }
    closedir(dir);
    if (!ok) {
        return false;
    }
    return rmdir(full) == 0;
}

PlatStatus platDeleteDirRecursive(const char* path) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    if (strcmp(full, g_root) == 0) {
        return PLAT_INVALID;
    }
    if (!removeTree(full)) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platRename(const char* from, const char* to) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (from == NULL || to == NULL) {
        return PLAT_INVALID;
    }
    char source[4200];
    char target[4200];
    if (!translatePath(from, source, sizeof(source)) ||
        !translatePath(to, target, sizeof(target))) {
        return PLAT_INVALID;
    }
    if (rename(source, target) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platSpace(const char* path, int64_t* outFree, int64_t* outTotal) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || outFree == NULL || outTotal == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    struct statvfs info;
    if (statvfs(full, &info) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    *outFree = (int64_t)info.f_bavail * (int64_t)info.f_frsize;
    *outTotal = (int64_t)info.f_blocks * (int64_t)info.f_frsize;
    return PLAT_OK;
}

uint64_t platNowMs(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000ull +
           (uint64_t)now.tv_nsec / 1000000ull;
}

void platSleepMs(uint32_t ms) {
    struct timespec delay;
    delay.tv_sec = (time_t)(ms / 1000u);
    delay.tv_nsec = (long)(ms % 1000u) * 1000000l;
    nanosleep(&delay, NULL);
}

bool platNetInit(uint32_t* outRaw) {
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

void platNetExit(void) {
}

int platListen(uint16_t port, int* outErrno) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (outErrno != NULL) {
            *outErrno = errno;
        }
        return -1;
    }
    const int reuse = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0 ||
        listen(fd, 8) != 0) {
        if (outErrno != NULL) {
            *outErrno = errno;
        }
        close(fd);
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    if (outErrno != NULL) {
        *outErrno = 0;
    }
    return fd;
}

void platClose(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

int platAccept(int listenFd) {
    const int fd = accept(listenFd, NULL, NULL);
    if (fd < 0) {
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

int platPoll(struct pollfd* fds, size_t count, int timeoutMs) {
    return poll(fds, (nfds_t)count, timeoutMs);
}

int platRecv(int fd, void* buffer, size_t length) {
    const ssize_t got = recv(fd, buffer, length, MSG_DONTWAIT);
    if (got >= 0) {
        return (int)got;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return -1;
    }
    return -2;
}

int platSend(int fd, const void* buffer, size_t length) {
    const ssize_t sent = send(fd, buffer, length, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (sent >= 0) {
        return (int)sent;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return -1;
    }
    return -2;
}

int platConnect(uint16_t port, bool* outConnected, int* outErrno) {
    if (outConnected != NULL) {
        *outConnected = false;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (outErrno != NULL) {
            *outErrno = errno;
        }
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        if (outErrno != NULL) {
            *outErrno = errno;
        }
        close(fd);
        return -1;
    }
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
        if (errno != EINPROGRESS) {
            if (outErrno != NULL) {
                *outErrno = errno;
            }
            close(fd);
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
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0) {
        return errno;
    }
    return error;
}
