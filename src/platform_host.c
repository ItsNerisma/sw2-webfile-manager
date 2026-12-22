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
// Simulated read-only volumes, one directory per PlatRoVolume. Read-only in the
// adapter: only the platRo* browse/read/space functions touch them, and no
// mutation helper does.
static char g_roRoot[PLAT_ROFS_COUNT][4096];
static uint32_t g_lastRaw = 0;

static void setRoot(char* slot, size_t slotCap, const char* root) {
    if (root == NULL) {
        slot[0] = '\0';
        return;
    }
    snprintf(slot, slotCap, "%s", root);
    size_t length = strlen(slot);
    while (length > 1 && slot[length - 1] == '/') {
        slot[--length] = '\0';
    }
}

void platHostSetRoVolumeRoot(int vol, const char* root) {
    if (vol >= 0 && vol < PLAT_ROFS_COUNT) {
        setRoot(g_roRoot[vol], sizeof(g_roRoot[vol]), root);
    }
}

void platHostSetRoot(const char* root) {
    setRoot(g_root, sizeof(g_root), root);
}

static bool translateUnder(const char* base, const char* path, char* out,
                           size_t cap) {
    if (path == NULL || path[0] != '/' || base[0] == '\0') {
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
        snprintf(out, cap, "%s%s", base, strcmp(path, "/") == 0 ? "" : path);
    if (written < 0 || (size_t)written >= cap) {
        return false;
    }
    return true;
}

static bool translatePath(const char* path, char* out, size_t cap) {
    return translateUnder(g_root, path, out, cap);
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

// Synthetic metadata for the host integration tests, independent of the SD root.
// A reader is filtered to one save-data type, like the console backend; the
// enumerator opens one reader per type it wants.
struct PlatSaveReader {
    const char* scenario;
    uint8_t filterType;
    size_t position;
};

static PlatStatus openReader(PlatSaveReader** out, uint8_t filterType) {
    g_lastRaw = 0;
    const char* scenario = getenv("WEBFILE_SAVE_FIXTURE");
    if (scenario != NULL && strcmp(scenario, "open-error") == 0) {
        g_lastRaw = 0x123402;
        return PLAT_IO_ERROR;
    }
    PlatSaveReader* reader = calloc(1, sizeof(*reader));
    if (reader == NULL) {
        return PLAT_UNAVAILABLE;
    }
    reader->scenario = scenario != NULL ? scenario : "empty";
    reader->filterType = filterType;
    *out = reader;
    return PLAT_OK;
}

PlatStatus platSaveReaderOpen(PlatSaveReader** out) {
    return openReader(out, PLAT_SAVE_ACCOUNT);
}

PlatStatus platSaveReaderOpenType(PlatSaveReader** out, uint8_t saveType) {
    return openReader(out, saveType);
}

// Builds every entry a scenario exposes, across all types. The caller filters
// by the reader's type, so existing Account-only scenarios are unchanged.
static size_t buildScenario(const char* scenario, PlatSaveInfo* all, size_t cap) {
    size_t n = 0;
    const uint64_t app = 0x0100000000000001ULL;
    const uint64_t base = 0xabcdef0000000000ULL;
    if (strcmp(scenario, "mixed") == 0) {
        for (size_t i = 0; i < 5 && n < cap; i++) {
            all[n++] = (PlatSaveInfo){
                .primaryUserAccount = i != 1,
                .saveType = PLAT_SAVE_ACCOUNT,
                .applicationId = i == 2 ? 0 : app,
                .saveDataId = base + i,
                .uid = {i >= 3 ? 0 : 0xfedcba9876543210ULL, i == 4 ? 1 : 0},
                .imageBytes = 8192,
                .index = (uint16_t)i,
            };
        }
    } else if (strcmp(scenario, "exact") == 0 || strcmp(scenario, "many") == 0) {
        const size_t total = strcmp(scenario, "many") == 0 ? 65 : 64;
        for (size_t i = 0; i < total && n < cap; i++) {
            all[n++] = (PlatSaveInfo){
                .primaryUserAccount = true,
                .saveType = PLAT_SAVE_ACCOUNT,
                .applicationId = app,
                .saveDataId = base + i,
                .uid = {0xfedcba9876543210ULL, 0},
                .imageBytes = 8192,
                .index = (uint16_t)i,
            };
        }
    } else if (strcmp(scenario, "types") == 0) {
        // One application with an Account save plus one each of the read-only
        // per-application types. Each has its own saveDataId fixture directory.
        if (n < cap) all[n++] = (PlatSaveInfo){.primaryUserAccount = true, .saveType = PLAT_SAVE_ACCOUNT,
            .applicationId = app, .saveDataId = base + 0, .uid = {0xfedcba9876543210ULL, 0}, .imageBytes = 8192};
        if (n < cap) all[n++] = (PlatSaveInfo){.saveType = PLAT_SAVE_BCAT,
            .applicationId = app, .saveDataId = base + 1, .imageBytes = 4096};
        if (n < cap) all[n++] = (PlatSaveInfo){.saveType = PLAT_SAVE_DEVICE,
            .applicationId = app, .saveDataId = base + 2, .imageBytes = 4096};
        if (n < cap) all[n++] = (PlatSaveInfo){.saveType = PLAT_SAVE_CACHE,
            .applicationId = app, .saveDataId = base + 3, .imageBytes = 4096, .index = 0};
    }
    return n;
}

PlatStatus platSaveReaderRead(PlatSaveReader* reader,
                              PlatSaveInfo entries[PLAT_SAVE_BATCH], size_t* count) {
    *count = 0;
    if (strcmp(reader->scenario, "read-error") == 0) {
        if (reader->position != 0) {
            g_lastRaw = 0x567802;
            return PLAT_IO_ERROR;
        }
        if (reader->filterType == PLAT_SAVE_ACCOUNT) {
            entries[(*count)++] = (PlatSaveInfo){
                .primaryUserAccount = true, .saveType = PLAT_SAVE_ACCOUNT,
                .applicationId = 0x0100000000000001ULL,
                .saveDataId = 0xabcdef0000000000ULL,
                .uid = {0xfedcba9876543210ULL, 0}, .imageBytes = 8192};
        }
        reader->position = 1;
        return PLAT_OK;
    }
    PlatSaveInfo all[65];
    const size_t total = buildScenario(reader->scenario, all, 65);
    size_t matched = 0;
    for (size_t i = 0; i < total && *count < PLAT_SAVE_BATCH; i++) {
        if (all[i].saveType != reader->filterType) {
            continue;
        }
        if (matched++ < reader->position) {
            continue;
        }
        entries[(*count)++] = all[i];
        reader->position++;
    }
    return PLAT_OK;
}

void platSaveReaderClose(PlatSaveReader* reader) {
    free(reader);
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

static PlatStatus visitDirectory(const char* full, PlatDirVisitor visit, void* context) {
    DIR* dir = opendir(full);
    if (dir == NULL) {
        g_lastRaw = (uint32_t)errno;
        return errno == ENOTDIR ? PLAT_NOT_DIR : errnoStatus();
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
        if (lstat(child, &info) != 0 || S_ISLNK(info.st_mode)) {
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

PlatStatus platDirVisit(const char* path, PlatDirVisitor visit, void* context) {
    if (!g_rootPresent) {
        return PLAT_UNAVAILABLE;
    }
    char full[4200];
    if (visit == NULL || !translatePath(path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    return visitDirectory(full, visit, context);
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

static const char* roRootFor(PlatRoVolume vol) {
    if (vol < 0 || vol >= PLAT_ROFS_COUNT || g_roRoot[vol][0] == '\0') {
        return NULL;
    }
    return g_roRoot[vol];
}

bool platRoOpen(PlatRoVolume vol, uint32_t* outRaw) {
    struct stat info;
    const char* base = roRootFor(vol);
    if (base == NULL || stat(base, &info) != 0 || !S_ISDIR(info.st_mode)) {
        g_lastRaw = (uint32_t)(errno != 0 ? errno : ENOENT);
        if (outRaw != NULL) {
            *outRaw = g_lastRaw;
        }
        return false;
    }
    if (outRaw != NULL) {
        *outRaw = 0;
    }
    return true;
}

bool platRoIsOpen(PlatRoVolume vol) {
    struct stat info;
    const char* base = roRootFor(vol);
    return base != NULL && stat(base, &info) == 0 && S_ISDIR(info.st_mode);
}

PlatStatus platRoStat(PlatRoVolume vol, const char* path, PlatStat* out) {
    const char* base = roRootFor(vol);
    if (base == NULL) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translateUnder(base, path, full, sizeof(full))) {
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

PlatStatus platRoDirVisit(PlatRoVolume vol, const char* path,
                          PlatDirVisitor visit, void* context) {
    const char* base = roRootFor(vol);
    if (base == NULL) {
        return PLAT_UNAVAILABLE;
    }
    char full[4200];
    if (visit == NULL || !translateUnder(base, path, full, sizeof(full))) {
        return PLAT_INVALID;
    }
    return visitDirectory(full, visit, context);
}

PlatStatus platRoOpenRead(PlatRoVolume vol, const char* path, PlatFile** out) {
    const char* base = roRootFor(vol);
    if (base == NULL) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translateUnder(base, path, full, sizeof(full))) {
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

PlatStatus platRoSpace(PlatRoVolume vol, const char* path, int64_t* outFree,
                       int64_t* outTotal) {
    const char* base = roRootFor(vol);
    if (base == NULL) {
        return PLAT_UNAVAILABLE;
    }
    if (path == NULL || outFree == NULL || outTotal == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    if (!translateUnder(base, path, full, sizeof(full))) {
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

static bool removeTree(const char* full);

// Save fixtures live outside the simulated SD, one directory per save data ID.
// Missing final components are allowed only for create and rename targets.
static PlatStatus savePath(const PlatSaveInfo* info, const char* path,
                           char* full, size_t capacity, bool allowMissingFinal) {
    const char* root = getenv("WEBFILE_SAVE_ROOT");
    g_lastRaw = 0;
    if (root == NULL || root[0] == '\0') {
        g_lastRaw = EACCES;
        return PLAT_DENIED;
    }
    int n = snprintf(full, capacity, "%s/%016llx", root,
                     (unsigned long long)info->saveDataId);
    if (n < 0 || (size_t)n >= capacity) {
        return PLAT_INVALID;
    }
    // Do not follow fixture symlinks across profiles or into the SD tree.
    const char* cursor = path;
    for (;;) {
        struct stat st;
        const bool exists = lstat(full, &st) == 0;
        if (!exists && errno != ENOENT) {
            g_lastRaw = (uint32_t)errno;
            return errnoStatus();
        }
        if (exists && S_ISLNK(st.st_mode)) {
            return PLAT_DENIED;
        }
        if (*cursor == '\0' || strcmp(cursor, "/") == 0) {
            if (!exists && !allowMissingFinal) {
                g_lastRaw = ENOENT;
                return PLAT_NOT_FOUND;
            }
            return PLAT_OK;
        }
        if (!exists) {
            if (!allowMissingFinal) {
                g_lastRaw = ENOENT;
                return PLAT_NOT_FOUND;
            }
        } else if (!S_ISDIR(st.st_mode)) {
            return PLAT_NOT_DIR;
        }
        const char* end = strchr(cursor + 1, '/');
        size_t length = end ? (size_t)(end - cursor) : strlen(cursor);
        if (length >= capacity - (size_t)n) {
            return PLAT_INVALID;
        }
        memcpy(full + n, cursor, length);
        n += (int)length;
        full[n] = '\0';
        cursor += length;
    }
}

PlatStatus platSaveDirVisit(const PlatSaveInfo* info, const char* path,
                            PlatDirVisitor visit, void* context) {
    char full[4200];
    PlatStatus status = savePath(info, path, full, sizeof(full), false);
    return status == PLAT_OK ? visitDirectory(full, visit, context) : status;
}

PlatStatus platSaveOpenRead(const PlatSaveInfo* info, const char* path,
                            PlatFile** out, int64_t* size) {
    char full[4200];
    PlatStatus status = savePath(info, path, full, sizeof(full), false);
    if (status != PLAT_OK) {
        return status;
    }
    FILE* stream = fopen(full, "rb");
    if (stream == NULL) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    struct stat st;
    if (fstat(fileno(stream), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(stream);
        return PLAT_INVALID;
    }
    PlatFile* file = malloc(sizeof(*file));
    if (file == NULL) {
        fclose(stream);
        return PLAT_UNAVAILABLE;
    }
    file->stream = stream;
    *out = file;
    *size = st.st_size;
    return PLAT_OK;
}

PlatStatus platSaveStat(const PlatSaveInfo* info, const char* path,
                        PlatStat* out) {
    if (out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(info, path, full, sizeof(full), false);
    if (status != PLAT_OK) {
        return status;
    }
    struct stat st;
    if (lstat(full, &st) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    if (S_ISLNK(st.st_mode)) {
        return PLAT_DENIED;
    }
    out->isDir = S_ISDIR(st.st_mode);
    out->size = out->isDir ? 0 : (int64_t)st.st_size;
    return PLAT_OK;
}

struct PlatSaveSession {
    PlatSaveInfo info;
};

PlatStatus platSaveSessionOpen(const PlatSaveInfo* info, PlatSaveSession** out) {
    if (info == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(info, "/", full, sizeof(full), false);
    if (status != PLAT_OK) {
        return status;
    }
    PlatSaveSession* session = malloc(sizeof(*session));
    if (session == NULL) {
        return PLAT_UNAVAILABLE;
    }
    session->info = *info;
    *out = session;
    return PLAT_OK;
}

PlatStatus platSaveSessionStat(PlatSaveSession* session, const char* path,
                               PlatStat* out) {
    return session == NULL ? PLAT_INVALID : platSaveStat(&session->info, path, out);
}

PlatStatus platSaveSessionSpace(PlatSaveSession* session, int64_t* outFree) {
    if (session == NULL || outFree == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(&session->info, "/", full, sizeof(full), false);
    if (status != PLAT_OK) {
        return status;
    }
    struct statvfs space;
    if (statvfs(full, &space) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    *outFree = (int64_t)space.f_bavail * (int64_t)space.f_frsize;
    return PLAT_OK;
}

PlatStatus platSaveSessionCreateFile(PlatSaveSession* session, const char* path,
                                     int64_t size, PlatFile** out) {
    (void)size;
    if (session == NULL || out == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(&session->info, path, full, sizeof(full), true);
    if (status != PLAT_OK) {
        return status;
    }
    FILE* stream = fopen(full, "wbx");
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

PlatStatus platSaveSessionMkdir(PlatSaveSession* session, const char* path) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(&session->info, path, full, sizeof(full), true);
    if (status != PLAT_OK) {
        return status;
    }
    if (mkdir(full, 0755) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platSaveSessionDelete(PlatSaveSession* session, const char* path) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char full[4200];
    PlatStatus status = savePath(&session->info, path, full, sizeof(full), false);
    if (status != PLAT_OK) {
        return status;
    }
    struct stat st;
    if (lstat(full, &st) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    if (S_ISLNK(st.st_mode)) {
        return PLAT_DENIED;
    }
    if (S_ISDIR(st.st_mode)) {
        if (!removeTree(full)) {
            g_lastRaw = (uint32_t)(errno != 0 ? errno : EIO);
            return errnoStatus();
        }
    } else if (unlink(full) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platSaveSessionRename(PlatSaveSession* session, const char* from,
                                 const char* to) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    char fullFrom[4200], fullTo[4200];
    PlatStatus status = savePath(&session->info, from, fullFrom, sizeof(fullFrom), false);
    if (status != PLAT_OK) {
        return status;
    }
    status = savePath(&session->info, to, fullTo, sizeof(fullTo), true);
    if (status != PLAT_OK) {
        return status;
    }
    struct stat st;
    if (lstat(fullTo, &st) == 0) {
        return PLAT_EXISTS;
    }
    if (rename(fullFrom, fullTo) != 0) {
        g_lastRaw = (uint32_t)errno;
        return errnoStatus();
    }
    return PLAT_OK;
}

PlatStatus platSaveSessionCommit(PlatSaveSession* session) {
    if (session == NULL) {
        return PLAT_INVALID;
    }
    free(session);
    return PLAT_OK;
}

void platSaveSessionClose(PlatSaveSession* session) {
    free(session);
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

uint32_t platProcessId(void) {
    return (uint32_t)getpid();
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

bool platNetSample(PlatNetSample* out) {
    (void)out;
    return false;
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
