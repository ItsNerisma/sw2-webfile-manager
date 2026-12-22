#include "saves.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "policy.h"

#define SAVE_SCAN_LIMIT 512u
#define SAVE_TEMP_PATH "/.webfile-manager.upload"
#define SAVE_BACKUP_PATH "/.webfile-manager.backup"

static unsigned componentCount(const char* path) {
    unsigned count = 0;
    for (const char* p = path; *p != '\0'; p++) {
        if (*p == '/' && p[1] != '\0') {
            count++;
        }
    }
    return count;
}

static bool reservedName(const char* path) {
    const char* base = strrchr(path, '/');
    base = base != NULL ? base + 1 : path;
    return strcmp(base, ".webfile-manager.upload") == 0 ||
           strcmp(base, ".webfile-manager.backup") == 0;
}

// The second path component names the container. An Account profile is a
// 32-hex user id; the read-only per-application types use the fixed names
// "bcat", "device" and "cache-<index>". Only Account containers are writable.
static const char* secondComponent(const char* path, size_t* lengthOut) {
    if (path == NULL || path[0] != '/') {
        return NULL;
    }
    const char* first = strchr(path + 1, '/');
    if (first == NULL) {
        return NULL;
    }
    const char* second = first + 1;
    size_t length = 0;
    while (second[length] != '\0' && second[length] != '/') {
        length++;
    }
    if (length == 0) {
        return NULL;
    }
    *lengthOut = length;
    return second;
}

static bool secondIsAccountProfile(const char* path) {
    size_t length = 0;
    const char* second = secondComponent(path, &length);
    if (second == NULL || length != 32) {
        return false;
    }
    for (size_t i = 0; i < 32; i++) {
        const char c = second[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
            return false;
        }
    }
    return true;
}

// Formats the container name an enumerated save is reached through.
static void saveContainerName(const PlatSaveInfo* info, char* out, size_t cap) {
    switch (info->saveType) {
    case PLAT_SAVE_BCAT:
        snprintf(out, cap, "bcat");
        break;
    case PLAT_SAVE_DEVICE:
        snprintf(out, cap, "device");
        break;
    case PLAT_SAVE_CACHE:
        snprintf(out, cap, "cache-%u", (unsigned)info->index);
        break;
    case PLAT_SAVE_ACCOUNT:
    default:
        snprintf(out, cap, "%016llx%016llx", (unsigned long long)info->uid[0],
                 (unsigned long long)info->uid[1]);
        break;
    }
}

// Narrows enumeration to the type a path's container names, or 0 to scan every
// type (the storage root and an application directory list all containers).
static uint8_t wantedTypeForPath(const char* path) {
    size_t length = 0;
    const char* second = secondComponent(path, &length);
    if (second == NULL) {
        return 0;
    }
    if (length == 4 && strncmp(second, "bcat", 4) == 0) {
        return PLAT_SAVE_BCAT;
    }
    if (length == 6 && strncmp(second, "device", 6) == 0) {
        return PLAT_SAVE_DEVICE;
    }
    if (length >= 7 && strncmp(second, "cache-", 6) == 0) {
        return PLAT_SAVE_CACHE;
    }
    if (secondIsAccountProfile(path)) {
        return PLAT_SAVE_ACCOUNT;
    }
    return 0;
}

bool saveCanCreateIn(const char* path) {
    return path != NULL && componentCount(path) >= 2 && secondIsAccountProfile(path);
}

bool saveCanWritePath(const char* path) {
    return path != NULL && componentCount(path) >= 3 && secondIsAccountProfile(path) &&
           !reservedName(path);
}

bool saveCanDownload(const char* path) {
    return path != NULL && componentCount(path) >= 3;
}

static size_t containerLength(const char* path) {
    if (path == NULL || path[0] != '/') {
        return 0;
    }
    const char* firstSlash = strchr(path + 1, '/');
    if (firstSlash == NULL) {
        return 0;
    }
    const char* profile = firstSlash + 1;
    if (*profile == '\0') {
        return 0;
    }
    const char* secondSlash = strchr(profile, '/');
    return secondSlash != NULL ? (size_t)(secondSlash - path) : strlen(path);
}

bool saveSameContainer(const char* first, const char* second) {
    const size_t firstLength = containerLength(first);
    const size_t secondLength = containerLength(second);
    return firstLength != 0 && firstLength == secondLength &&
           strncmp(first, second, firstLength) == 0 &&
           (first[firstLength] == '\0' || first[firstLength] == '/') &&
           (second[secondLength] == '\0' || second[secondLength] == '/');
}

static bool saveIsValid(const PlatSaveInfo* info) {
    if (info->applicationId == 0) {
        return false;
    }
    if (info->saveType == PLAT_SAVE_ACCOUNT) {
        return info->primaryUserAccount && !(info->uid[0] == 0 && info->uid[1] == 0);
    }
    return info->saveType == PLAT_SAVE_BCAT || info->saveType == PLAT_SAVE_DEVICE ||
           info->saveType == PLAT_SAVE_CACHE;
}

// Enumerates one save-data type, accumulating into scan. The scanned budget is
// shared, so several passes together never examine more than limit entries.
static PlatStatus enumerateOneType(uint8_t saveType, unsigned limit,
                                   SaveVisitor visit, void* context, SaveScan* scan) {
    PlatSaveReader* reader = NULL;
    PlatStatus status = platSaveReaderOpenType(&reader, saveType);
    if (status != PLAT_OK) {
        scan->openResult = platLastRaw();
        return status;
    }
    while (!scan->truncated) {
        PlatSaveInfo batch[PLAT_SAVE_BATCH];
        size_t received = 0;
        status = platSaveReaderRead(reader, batch, &received);
        if (status != PLAT_OK || received == 0) {
            if (status != PLAT_OK) {
                scan->readResult = platLastRaw();
            }
            break;
        }
        for (size_t i = 0; i < received; i++) {
            if (scan->scanned == limit) {
                scan->truncated = true;
                break;
            }
            scan->scanned++;
            if (!saveIsValid(&batch[i])) {
                continue;
            }
            visit(&batch[i], scan->count, context);
            scan->count++;
        }
    }
    platSaveReaderClose(reader);
    return status;
}

PlatStatus saveEnumerate(unsigned limit, SaveVisitor visit, void* context,
                         SaveScan* scan) {
    // The diagnostic is Account-only, so its output is unchanged.
    *scan = (SaveScan){0};
    return enumerateOneType(PLAT_SAVE_ACCOUNT, limit, visit, context, scan);
}

// Enumerates every type a path can reach: one type for a container path, all
// four at the storage root and application level.
static PlatStatus enumerateForPath(const char* path, unsigned limit,
                                   SaveVisitor visit, void* context, SaveScan* scan) {
    *scan = (SaveScan){0};
    static const uint8_t types[] = {PLAT_SAVE_ACCOUNT, PLAT_SAVE_BCAT,
                                    PLAT_SAVE_DEVICE, PLAT_SAVE_CACHE};
    const uint8_t only = wantedTypeForPath(path);
    PlatStatus status = PLAT_OK;
    for (size_t t = 0; t < sizeof(types) / sizeof(types[0]); t++) {
        if (only != 0 && types[t] != only) {
            continue;
        }
        const PlatStatus one = enumerateOneType(types[t], limit, visit, context, scan);
        if (one != PLAT_OK) {
            status = one;
        }
        if (scan->truncated) {
            break;
        }
    }
    return status;
}

typedef struct {
    const char* path;
    const char* inside;
    PlatDirVisitor visit;
    void* context;
    unsigned matches;
    PlatSaveInfo target;
} SaveLookup;

static void matchSave(const PlatSaveInfo* info, unsigned index, void* context) {
    (void)index;
    SaveLookup* lookup = context;
    char game[17];
    snprintf(game, sizeof(game), "%016llx", (unsigned long long)info->applicationId);
    const char* name = lookup->path + 1;
    if (*name == '\0') {
        if (lookup->visit != NULL) {
            lookup->visit(game, true, 0, lookup->context);
        }
        return;
    }
    if (strncmp(name, game, 16) != 0) {
        return;
    }
    // The container is an Account profile id or a per-application type name.
    char container[40];
    saveContainerName(info, container, sizeof(container));
    const size_t containerLen = strlen(container);
    if (name[16] == '\0') {
        lookup->matches++;
        if (lookup->visit != NULL) {
            lookup->visit(container, true, 0, lookup->context);
        }
        return;
    }
    if (name[16] != '/' || strncmp(name + 17, container, containerLen) != 0) {
        return;
    }
    const char* suffix = name + 17 + containerLen;
    if (*suffix == '\0' || *suffix == '/') {
        lookup->matches++;
        lookup->inside = *suffix ? suffix : "/";
        lookup->target = *info;
    }
}

static PlatStatus resolveSave(SaveLookup* lookup, bool* truncated) {
    // Resolve against fresh metadata, never construct mount attributes from a URL.
    SaveScan scan;
    PlatStatus status =
        enumerateForPath(lookup->path, SAVE_SCAN_LIMIT, matchSave, lookup, &scan);
    if (status != PLAT_OK) {
        return status;
    }
    *truncated = scan.truncated;
    if (lookup->path[1] != '\0' && lookup->matches == 0) {
        return PLAT_NOT_FOUND;
    }
    // Two indexes for one game/profile cannot be distinguished by this path.
    if (lookup->inside != NULL && (lookup->matches != 1 || scan.truncated)) {
        return PLAT_DENIED;
    }
    return PLAT_OK;
}

PlatStatus saveList(const char* path, PlatDirVisitor visit, void* context,
                    bool* truncated) {
    SaveLookup lookup = {.path = path, .visit = visit, .context = context};
    PlatStatus status = resolveSave(&lookup, truncated);
    if (status != PLAT_OK || lookup.inside == NULL) {
        return status;
    }
    return platSaveDirVisit(&lookup.target, lookup.inside, visit, context);
}

PlatStatus saveOpenRead(const char* path, PlatFile** out, int64_t* size) {
    SaveLookup lookup = {.path = path};
    bool truncated = false;
    PlatStatus status = resolveSave(&lookup, &truncated);
    if (status != PLAT_OK) {
        return status;
    }
    if (lookup.inside == NULL || strcmp(lookup.inside, "/") == 0) {
        return PLAT_IS_DIR;
    }
    return platSaveOpenRead(&lookup.target, lookup.inside, out, size);
}

PlatStatus saveStat(const char* path, PlatStat* out) {
    if (out == NULL) {
        return PLAT_INVALID;
    }
    SaveLookup lookup = {.path = path};
    bool truncated = false;
    PlatStatus status = resolveSave(&lookup, &truncated);
    if (status != PLAT_OK) {
        return status;
    }
    if (lookup.inside == NULL) {
        // Storage root and application directories exist only as listings.
        out->isDir = true;
        out->size = 0;
        return PLAT_OK;
    }
    return platSaveStat(&lookup.target, lookup.inside, out);
}

static PlatStatus resolveWritable(const char* path, SaveLookup* lookup) {
    if (!saveCanWritePath(path)) {
        return PLAT_DENIED;
    }
    bool truncated = false;
    PlatStatus status = resolveSave(lookup, &truncated);
    if (status != PLAT_OK) {
        return status;
    }
    return lookup->inside == NULL ? PLAT_DENIED : PLAT_OK;
}

static PlatStatus runSaveWrite(const PlatSaveInfo* info,
                               PlatStatus (*operation)(PlatSaveSession*, void*),
                               void* context) {
    PlatSaveSession* session = NULL;
    PlatStatus status = platSaveSessionOpen(info, &session);
    if (status != PLAT_OK) {
        return status;
    }
    status = operation(session, context);
    if (status == PLAT_OK) {
        return platSaveSessionCommit(session);
    }
    platSaveSessionClose(session);
    return status;
}

typedef struct {
    const char* inside;
} SavePathOp;

static PlatStatus mkdirOp(PlatSaveSession* session, void* context) {
    return platSaveSessionMkdir(session, ((SavePathOp*)context)->inside);
}

static PlatStatus deleteOp(PlatSaveSession* session, void* context) {
    return platSaveSessionDelete(session, ((SavePathOp*)context)->inside);
}

PlatStatus saveMkdir(const char* path) {
    SaveLookup lookup = {.path = path};
    PlatStatus status = resolveWritable(path, &lookup);
    if (status != PLAT_OK) {
        return status;
    }
    const SavePathOp operation = {.inside = lookup.inside};
    return runSaveWrite(&lookup.target, mkdirOp, (void*)&operation);
}

PlatStatus saveDelete(const char* path) {
    SaveLookup lookup = {.path = path};
    PlatStatus status = resolveWritable(path, &lookup);
    if (status != PLAT_OK) {
        return status;
    }
    const SavePathOp operation = {.inside = lookup.inside};
    return runSaveWrite(&lookup.target, deleteOp, (void*)&operation);
}

typedef struct {
    const char* from;
    const char* to;
} SaveRenameOp;

static PlatStatus renameOp(PlatSaveSession* session, void* context) {
    const SaveRenameOp* operation = context;
    return platSaveSessionRename(session, operation->from, operation->to);
}

PlatStatus saveRename(const char* from, const char* to) {
    if (!saveCanWritePath(from) || !saveCanWritePath(to) ||
        !saveSameContainer(from, to)) {
        return PLAT_DENIED;
    }
    SaveLookup fromLookup = {.path = from};
    SaveLookup toLookup = {.path = to};
    bool truncated = false;
    PlatStatus status = resolveSave(&fromLookup, &truncated);
    if (status != PLAT_OK) {
        return status;
    }
    status = resolveSave(&toLookup, &truncated);
    if (status != PLAT_OK) {
        return status;
    }
    if (fromLookup.inside == NULL || toLookup.inside == NULL ||
        fromLookup.target.saveDataId != toLookup.target.saveDataId ||
        fromLookup.target.applicationId != toLookup.target.applicationId ||
        fromLookup.target.index != toLookup.target.index ||
        fromLookup.target.uid[0] != toLookup.target.uid[0] ||
        fromLookup.target.uid[1] != toLookup.target.uid[1]) {
        return PLAT_DENIED;
    }
    const SaveRenameOp operation = {.from = fromLookup.inside,
                                    .to = toLookup.inside};
    return runSaveWrite(&fromLookup.target, renameOp, (void*)&operation);
}

struct SaveUpload {
    PlatSaveSession* session;
    PlatFile* file;
    PlatSaveInfo target;
    char targetInside[POLICY_PATH_MAX];
    bool targetExisted;
};

PlatStatus saveUploadOpen(const char* path, bool overwrite, int64_t size,
                          SaveUpload** out, bool* outReplaced) {
    if (out == NULL || size < 0) {
        return PLAT_INVALID;
    }
    SaveLookup lookup = {.path = path};
    PlatStatus status = resolveWritable(path, &lookup);
    if (status != PLAT_OK) {
        return status;
    }
    if (strcmp(lookup.inside, SAVE_TEMP_PATH) == 0 ||
        strcmp(lookup.inside, SAVE_BACKUP_PATH) == 0) {
        return PLAT_DENIED;
    }

    PlatSaveSession* session = NULL;
    status = platSaveSessionOpen(&lookup.target, &session);
    if (status != PLAT_OK) {
        return status;
    }

    PlatStat targetStat;
    status = platSaveSessionStat(session, lookup.inside, &targetStat);
    bool targetExisted = false;
    if (status == PLAT_OK) {
        if (targetStat.isDir) {
            platSaveSessionClose(session);
            return PLAT_IS_DIR;
        }
        if (!overwrite) {
            platSaveSessionClose(session);
            return PLAT_EXISTS;
        }
        targetExisted = true;
    } else if (status == PLAT_NOT_FOUND) {
        status = PLAT_OK;
    } else {
        platSaveSessionClose(session);
        return status;
    }

    char parent[POLICY_PATH_MAX];
    policyParent(lookup.inside, parent, sizeof(parent));
    PlatStat parentStat;
    status = platSaveSessionStat(session, parent, &parentStat);
    if (status != PLAT_OK) {
        platSaveSessionClose(session);
        return status;
    }
    if (!parentStat.isDir) {
        platSaveSessionClose(session);
        return PLAT_NOT_DIR;
    }

    // The temporary copy needs room for the complete file while the previous
    // destination, if present, still occupies the save.
    int64_t freeBytes = 0;
    status = platSaveSessionSpace(session, &freeBytes);
    if (status == PLAT_OK && freeBytes < size) {
        platSaveSessionClose(session);
        return PLAT_NO_SPACE;
    }

    PlatStat leftover;
    status = platSaveSessionStat(session, SAVE_BACKUP_PATH, &leftover);
    if (status != PLAT_NOT_FOUND) {
        platSaveSessionClose(session);
        return status == PLAT_OK ? PLAT_IO_ERROR : status;
    }
    status = platSaveSessionStat(session, SAVE_TEMP_PATH, &leftover);
    if (status == PLAT_OK) {
        status = leftover.isDir ? PLAT_DENIED
                                : platSaveSessionDelete(session, SAVE_TEMP_PATH);
        if (status != PLAT_OK) {
            platSaveSessionClose(session);
            return status;
        }
    } else if (status != PLAT_NOT_FOUND) {
        platSaveSessionClose(session);
        return status;
    }

    PlatFile* file = NULL;
    status = platSaveSessionCreateFile(session, SAVE_TEMP_PATH, size, &file);
    if (status != PLAT_OK) {
        platSaveSessionClose(session);
        return status;
    }

    SaveUpload* upload = calloc(1, sizeof(*upload));
    if (upload == NULL) {
        (void)platFileClose(file);
        (void)platSaveSessionDelete(session, SAVE_TEMP_PATH);
        platSaveSessionClose(session);
        return PLAT_UNAVAILABLE;
    }
    upload->session = session;
    upload->file = file;
    upload->target = lookup.target;
    snprintf(upload->targetInside, sizeof(upload->targetInside), "%s",
             lookup.inside);
    upload->targetExisted = targetExisted;
    *out = upload;
    if (outReplaced != NULL) {
        *outReplaced = targetExisted;
    }
    return PLAT_OK;
}

PlatStatus saveUploadWrite(SaveUpload* upload, int64_t offset,
                           const void* buffer, size_t length) {
    if (upload == NULL || upload->file == NULL) {
        return PLAT_INVALID;
    }
    return platFileWrite(upload->file, offset, buffer, length);
}

void saveUploadAbort(SaveUpload* upload) {
    if (upload == NULL) {
        return;
    }
    if (upload->file != NULL) {
        (void)platFileClose(upload->file);
        upload->file = NULL;
    }
    if (upload->session != NULL) {
        (void)platSaveSessionDelete(upload->session, SAVE_TEMP_PATH);
        platSaveSessionClose(upload->session);
        upload->session = NULL;
    }
    free(upload);
}

PlatStatus saveUploadFinish(SaveUpload* upload) {
    if (upload == NULL) {
        return PLAT_INVALID;
    }
    PlatStatus status = platFileClose(upload->file);
    upload->file = NULL;
    if (status != PLAT_OK) {
        saveUploadAbort(upload);
        return status;
    }
    if (upload->targetExisted) {
        status = platSaveSessionRename(upload->session, upload->targetInside,
                                       SAVE_BACKUP_PATH);
        if (status != PLAT_OK) {
            saveUploadAbort(upload);
            return status;
        }
    }
    status = platSaveSessionRename(upload->session, SAVE_TEMP_PATH,
                                   upload->targetInside);
    if (status != PLAT_OK) {
        if (upload->targetExisted) {
            (void)platSaveSessionRename(upload->session, SAVE_BACKUP_PATH,
                                        upload->targetInside);
        }
        saveUploadAbort(upload);
        return status;
    }
    if (upload->targetExisted) {
        (void)platSaveSessionDelete(upload->session, SAVE_BACKUP_PATH);
    }
    status = platSaveSessionCommit(upload->session);
    upload->session = NULL;
    free(upload);
    return status;
}
