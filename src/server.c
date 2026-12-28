#include "server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assets.h"
#include "http.h"
#include "sw2log.h"
#include "platform.h"
#include "policy.h"
#include "saves.h"

#define SERVER_VERSION "0.1.0"

#define MAX_CONNECTIONS 8
#define READ_TIMEOUT_MS 10000ull
#define TRANSFER_TIMEOUT_MS 30000ull
#define SAVE_MOUNT_TIMEOUT_MS 300000ull
#define IO_BUFFER_BYTES (64u * 1024u)
#define UPLOAD_RESERVE_BYTES (64ll * 1024ll * 1024ll)
#define SD_OPEN_RETRY_MS 2000ull
#define LISTEN_RETRY_MS 500ull
#define NET_INIT_RETRY_MS 5000ull
#define NET_SAMPLE_MS 1000ull
#define LONG_POLL_MS 3000ull
#define LISTENER_REFRESH_MS 30000ull
#define UNWATCHED_REFRESH_MS 5000ull
#define PORT_FALLBACK_COUNT 4u
#define LIST_MAX_ENTRIES 512u
#define TEXT_PREVIEW_MAX_BYTES (256u * 1024u)
#define LAUNCH_PORT 6767u
#define LAUNCH_TIMEOUT_MS 60000ull
#define LAUNCH_RESPONSE_BYTES 0x800u

#define STAGING_DIR "/.webfile-manager"
#define STAGING_TEMP "/.webfile-manager/upload.tmp"
#define STAGING_BACKUP "/.webfile-manager/backup.tmp"
#define STAGING_JOURNAL "/.webfile-manager/journal"

typedef enum {
    CONN_FREE = 0,
    CONN_READ_HEADER,
    CONN_UPLOAD,
    CONN_LAUNCH,
    CONN_SEND_HEADER,
    CONN_SEND_FILE,
} ConnState;

typedef enum {
    LAUNCH_IDLE = 0,
    LAUNCH_CONNECTING,
    LAUNCH_SENDING,
    LAUNCH_RECEIVING,
} LaunchStage;

typedef struct {
    ConnState state;
    int fd;
    uint64_t lastActivityMs;
    uint64_t saveDeadlineMs;
    uint8_t headerBuffer[HTTP_MAX_HEADER_BYTES];
    size_t headerLength;
    HttpRequest request;
    HttpBuffer outgoing;
    size_t outgoingSent;
    PlatFile* file;
    int64_t fileSize;
    int64_t fileOffset;
    size_t chunkLength;
    size_t chunkSent;
    uint64_t uploadTotal;
    uint64_t uploadReceived;
    bool uploadOverwrite;
    bool uploadTargetExisted;
    bool uploadInProgress;
    bool uploadIsSave;
    SaveUpload* saveUpload;
    char uploadPath[POLICY_PATH_MAX];
    int launcherFd;
    PlatFile* launchFile;
    int64_t launchFileSize;
    int64_t launchFileOffset;
    size_t launchChunkLength;
    size_t launchChunkSent;
    LaunchStage launchStage;
    uint8_t launchResponse[12u + LAUNCH_RESPONSE_BYTES];
    size_t launchResponseLength;
    char launchPath[POLICY_PATH_MAX];
} Connection;

typedef struct {
    char name[256];
    bool isDir;
    int64_t size;
} ListEntry;

typedef enum {
    VOL_SD = 0,
    VOL_SAVE,
    // Read-only filesystem volumes, each backed by a PlatRoVolume.
    VOL_INTERNAL,
    VOL_SYSTEM,
    VOL_CONTENT_SYS,
    VOL_CONTENT_USER,
} Volume;

typedef struct {
    const char* id;
    const char* label;
} RoVolumeInfo;

// Indexed by PlatRoVolume. The order and names the UI and routes use.
static const RoVolumeInfo g_roVolumeInfo[PLAT_ROFS_COUNT] = {
    [PLAT_ROFS_USER] = {"internal", "Internal (USER)"},
    [PLAT_ROFS_SYSTEM] = {"system", "System (BIS)"},
    [PLAT_ROFS_CONTENT_SYSTEM] = {"content-sys", "Content (System)"},
    [PLAT_ROFS_CONTENT_USER] = {"content-user", "Content (User)"},
};

static bool volumeIsRoFs(Volume vol) {
    return vol == VOL_INTERNAL || vol == VOL_SYSTEM || vol == VOL_CONTENT_SYS ||
           vol == VOL_CONTENT_USER;
}

static PlatRoVolume roVolumeOf(Volume vol) {
    switch (vol) {
    case VOL_SYSTEM:
        return PLAT_ROFS_SYSTEM;
    case VOL_CONTENT_SYS:
        return PLAT_ROFS_CONTENT_SYSTEM;
    case VOL_CONTENT_USER:
        return PLAT_ROFS_CONTENT_USER;
    case VOL_INTERNAL:
    default:
        return PLAT_ROFS_USER;
    }
}

typedef struct {
    const char* dir;
    bool save;
    Volume vol;
    ListEntry* items;
    size_t count;
    bool truncated;
} ListCollector;

static Connection g_connections[MAX_CONNECTIONS];
// A preview must pass validation before we send HTTP 200. Only one transfer
// owns this buffer, so keep the entire preview here instead of reading it twice.
_Static_assert(TEXT_PREVIEW_MAX_BYTES >= IO_BUFFER_BYTES, "Transfer buffer too small");
static _Alignas(4096) uint8_t g_ioBuffer[TEXT_PREVIEW_MAX_BYTES];

static int g_listener = -1;
static int g_transferConn = -1;
static uint16_t g_port = 0;
static uint16_t g_launchPort = LAUNCH_PORT;

static uint32_t g_fsInitRc = 0;
static bool g_netReady = false;
static bool g_netAttempted = false;
static uint32_t g_netInitRc = 0;
static uint64_t g_lastNetAttemptMs = 0;
static bool g_listenAttempted = false;
static uint64_t g_lastListenAttemptMs = 0;
static uint64_t g_listenerOpenedMs = 0;
static const char* g_networkWatch = "off";
static uint32_t g_networkRefreshes = 0;
static int g_listenErrno = 0;
static uint32_t g_listenFailures = 0;
static uint32_t g_sdOpenRc = 0;
static bool g_sdOpenAttempted = false;
static uint64_t g_lastSdOpenAttemptMs = 0;
static uint32_t g_roOpenRc[PLAT_ROFS_COUNT];
static bool g_roOpenAttempted[PLAT_ROFS_COUNT];
static uint64_t g_lastRoOpenAttemptMs[PLAT_ROFS_COUNT];
static uint32_t g_loggedRoOpenRc[PLAT_ROFS_COUNT];
static bool g_stagingRecovered = false;
static uint64_t g_bootMs = 0;
static uint64_t g_requests = 0;
static bool g_smProxyActive = false;
static uint32_t g_loggedSdOpenRc = 0xffffffffu;
static uint32_t g_loggedNetInitRc = 0xffffffffu;
static bool g_netReadyLogged = false;
static int g_loggedListenErrno = 0;
static uint16_t g_loggedListenPort = 0;
static uint32_t g_smStage = 0;
static uint32_t g_smResult = 0;
static bool g_smHasFs = false;
static bool g_smHasFsProcess = false;
static bool g_webappletHookInstalled = false;
static uint32_t g_webappletHookStage = 0;
static uint32_t g_webappletHookResult = 0;

void serverSetSmDiagnostics(bool active, uint32_t stage, uint32_t rawResult,
                            bool hasFs, bool hasFsProcess) {
    g_smProxyActive = active;
    g_smStage = stage;
    g_smResult = rawResult;
    g_smHasFs = hasFs;
    g_smHasFsProcess = hasFsProcess;
}

void serverSetWebappletHookDiagnostics(bool installed, uint32_t stage,
                                       uint32_t rawResult) {
    g_webappletHookInstalled = installed;
    g_webappletHookStage = stage;
    g_webappletHookResult = rawResult;
}

void serverSetLauncherPort(uint16_t port) {
    if (port != 0) {
        g_launchPort = port;
    }
}

static const char* jsonBool(bool value) {
    return value ? "true" : "false";
}

static int connIndex(const Connection* connection) {
    return (int)(connection - g_connections);
}

static int statusForPlat(PlatStatus status) {
    switch (status) {
    case PLAT_NOT_FOUND: return 404;
    case PLAT_EXISTS: return 409;
    case PLAT_NOT_DIR: return 400;
    case PLAT_IS_DIR: return 409;
    case PLAT_NO_SPACE: return 507;
    case PLAT_DENIED: return 403;
    case PLAT_UNAVAILABLE: return 503;
    case PLAT_INVALID: return 400;
    default: return 500;
    }
}

static uint32_t currentFailureRaw(PlatStatus status) {
    if (status == PLAT_UNAVAILABLE) {
        return g_sdOpenRc;
    }
    return platLastRaw();
}

static void connectionReset(Connection* connection);
static void sendErrorJsonRaw(Connection* connection, int status,
                             const char* code, const char* message,
                             uint32_t rawResult);
static void uploadCleanup(Connection* connection);
static void launchRelease(Connection* connection);
static void recoverStaging(void);
static void finalizeUpload(Connection* connection);

/* ----- Response helpers ----- */

static void sendResponse(Connection* connection, HttpBuffer* response) {
    if (response == NULL || response->failed || response->data == NULL) {
        if (response != NULL) {
            httpBufFree(response);
        }
        connectionReset(connection);
        return;
    }
    httpBufFree(&connection->outgoing);
    connection->outgoing = *response;
    response->data = NULL;
    response->length = 0;
    response->capacity = 0;
    response->failed = false;
    connection->outgoingSent = 0;
    connection->state = CONN_SEND_HEADER;
}

static void sendErrorJsonRaw(Connection* connection, int status,
                             const char* code, const char* message,
                             uint32_t rawResult) {
    HttpBuffer out;
    httpBufInit(&out);
    if (!httpBuildJsonError(&out, status, code, message, rawResult)) {
        httpBufFree(&out);
        connectionReset(connection);
        return;
    }
    sendResponse(connection, &out);
}

static void sendError(Connection* connection, int status, const char* code,
                      const char* message) {
    sendErrorJsonRaw(connection, status, code, message, 0);
}

static void sendPlatError(Connection* connection, PlatStatus status,
                          const char* code, const char* message) {
    sendErrorJsonRaw(connection, statusForPlat(status), code, message,
                     currentFailureRaw(status));
}

static void sendJsonBody(Connection* connection, int status,
                         HttpBuffer* body) {
    HttpBuffer out;
    httpBufInit(&out);
    const bool ok =
        !body->failed &&
        httpBuildJson(&out, status, body->data != NULL ? body->data : "",
                      body->length);
    httpBufFree(body);
    if (!ok) {
        httpBufFree(&out);
        connectionReset(connection);
        return;
    }
    sendResponse(connection, &out);
}

static void sendPathJson(Connection* connection, int status, const char* key,
                         const char* path) {
    HttpBuffer body;
    httpBufInit(&body);
    if (!httpBufAppendString(&body, "{\"") ||
        !httpBufAppendString(&body, key) ||
        !httpBufAppendString(&body, "\":") ||
        !httpBufAppendJsonString(&body, path) ||
        !httpBufAppendString(&body, "}")) {
        httpBufFree(&body);
        connectionReset(connection);
        return;
    }
    sendJsonBody(connection, status, &body);
}

static void serveAsset(Connection* connection, const char* contentType,
                       const unsigned char* start, const unsigned char* end) {
    HttpBuffer out;
    httpBufInit(&out);
    if (!httpBuildResponse(&out, 200, contentType, start,
                           (size_t)(end - start))) {
        httpBufFree(&out);
        connectionReset(connection);
        return;
    }
    sendResponse(connection, &out);
}

/* ----- Staging and recovery ----- */

static bool stagingEnsureDir(void) {
    PlatStat stat;
    PlatStatus status = platStat(STAGING_DIR, &stat);
    if (status == PLAT_OK) {
        return stat.isDir;
    }
    if (status != PLAT_NOT_FOUND) {
        return false;
    }
    status = platMkdir(STAGING_DIR);
    if (status == PLAT_OK) {
        return true;
    }
    if (status == PLAT_EXISTS) {
        return platStat(STAGING_DIR, &stat) == PLAT_OK && stat.isDir;
    }
    return false;
}

static bool readJournal(char* out, size_t capacity) {
    PlatStat stat;
    if (platStat(STAGING_JOURNAL, &stat) != PLAT_OK || stat.isDir) {
        return false;
    }
    if (stat.size <= 0 || (uint64_t)stat.size >= capacity) {
        return false;
    }
    PlatFile* file = NULL;
    if (platFileOpenRead(STAGING_JOURNAL, &file) != PLAT_OK) {
        return false;
    }
    size_t got = 0;
    const PlatStatus status =
        platFileRead(file, 0, out, (size_t)stat.size, &got);
    (void)platFileClose(file);
    if (status != PLAT_OK || got != (size_t)stat.size) {
        return false;
    }
    out[got] = '\0';
    return policyValidatePath(out) == POLICY_OK;
}

static bool writeJournal(const char* target) {
    if (!stagingEnsureDir()) {
        return false;
    }
    (void)platDeleteFile(STAGING_JOURNAL);
    const size_t length = strlen(target);
    PlatFile* file = NULL;
    if (platFileOpenWrite(STAGING_JOURNAL, (int64_t)length, &file) !=
        PLAT_OK) {
        return false;
    }
    bool ok =
        platFileWrite(file, 0, target, length) == PLAT_OK;
    if (platFileClose(file) != PLAT_OK) {
        ok = false;
    }
    if (!ok) {
        (void)platDeleteFile(STAGING_JOURNAL);
    }
    return ok;
}

static void recoverStaging(void) {
    g_stagingRecovered = true;
    PlatStat staging;
    if (platStat(STAGING_DIR, &staging) != PLAT_OK || !staging.isDir) {
        return;
    }

    char target[POLICY_PATH_MAX];
    const bool haveJournal = readJournal(target, sizeof(target));
    PlatStat backupStat;
    const bool backupExists =
        platStat(STAGING_BACKUP, &backupStat) == PLAT_OK &&
        !backupStat.isDir;
    if (haveJournal) {
        PlatStat targetStat;
        const bool targetExists = platStat(target, &targetStat) == PLAT_OK;
        if (backupExists) {
            if (targetExists) {
                (void)platDeleteFile(STAGING_BACKUP);
            } else {
                (void)platRename(STAGING_BACKUP, target);
            }
        }
        (void)platDeleteFile(STAGING_JOURNAL);
    } else {
        if (backupExists) {
            (void)platDeleteFile(STAGING_BACKUP);
        }
        (void)platDeleteFile(STAGING_JOURNAL);
    }
    (void)platDeleteFile(STAGING_TEMP);
}

static void uploadCleanup(Connection* connection) {
    if (connection->file != NULL) {
        (void)platFileClose(connection->file);
        connection->file = NULL;
    }
    if (connection->saveUpload != NULL) {
        saveUploadAbort(connection->saveUpload);
        connection->saveUpload = NULL;
    }
    if (connection->uploadInProgress && !connection->uploadIsSave) {
        (void)platDeleteFile(STAGING_TEMP);
    }
    connection->uploadInProgress = false;
    connection->uploadIsSave = false;
    connection->saveDeadlineMs = 0;
    if (g_transferConn == connIndex(connection)) {
        g_transferConn = -1;
    }
}

static void launchRelease(Connection* connection) {
    if (connection->launcherFd >= 0) {
        platClose(connection->launcherFd);
        connection->launcherFd = -1;
    }
    if (connection->launchFile != NULL) {
        (void)platFileClose(connection->launchFile);
        connection->launchFile = NULL;
    }
    if (g_transferConn == connIndex(connection)) {
        g_transferConn = -1;
    }
    connection->launchStage = LAUNCH_IDLE;
}

static bool sdEnsureOpen(void) {
    if (platSdIsOpen()) {
        return true;
    }
    const uint64_t now = platNowMs();
    if (g_sdOpenAttempted &&
        now - g_lastSdOpenAttemptMs < SD_OPEN_RETRY_MS) {
        return false;
    }
    g_sdOpenAttempted = true;
    g_lastSdOpenAttemptMs = now;
    uint32_t raw = 0;
    const bool opened = platSdOpen(&raw);
    g_sdOpenRc = opened ? 0 : raw;
    if (opened) {
        if (g_loggedSdOpenRc != 0) {
            g_loggedSdOpenRc = 0;
            logLine("webfile: sd opened");
        }
        recoverStaging();
    } else if (raw != g_loggedSdOpenRc) {
        g_loggedSdOpenRc = raw;
        logLine("webfile: sd open failed rc=0x%08x", (unsigned)raw);
    }
    return opened;
}

// Opens a read-only filesystem volume on demand, with the same retry spacing as
// the SD card so an unavailable partition is distinguished from a transient
// failure rather than retried on every request.
static bool roEnsureOpen(PlatRoVolume vol) {
    if (platRoIsOpen(vol)) {
        return true;
    }
    const uint64_t now = platNowMs();
    if (g_roOpenAttempted[vol] &&
        now - g_lastRoOpenAttemptMs[vol] < SD_OPEN_RETRY_MS) {
        return false;
    }
    g_roOpenAttempted[vol] = true;
    g_lastRoOpenAttemptMs[vol] = now;
    uint32_t raw = 0;
    const bool opened = platRoOpen(vol, &raw);
    g_roOpenRc[vol] = opened ? 0 : raw;
    if (opened) {
        if (g_loggedRoOpenRc[vol] != 0) {
            g_loggedRoOpenRc[vol] = 0;
            logLine("webfile: %s opened", g_roVolumeInfo[vol].id);
        }
    } else if (raw != g_loggedRoOpenRc[vol]) {
        g_loggedRoOpenRc[vol] = raw;
        logLine("webfile: %s open failed rc=0x%08x", g_roVolumeInfo[vol].id,
                (unsigned)raw);
    }
    return opened;
}

static const char* volumeIdString(Volume vol) {
    if (vol == VOL_SAVE) {
        return "save";
    }
    if (volumeIsRoFs(vol)) {
        return g_roVolumeInfo[roVolumeOf(vol)].id;
    }
    return "sd";
}

static void connectionReset(Connection* connection) {
    if (connection->state == CONN_FREE) {
        return;
    }
    launchRelease(connection);
    const int index = connIndex(connection);
    if (connection->saveUpload != NULL) {
        saveUploadAbort(connection->saveUpload);
        connection->saveUpload = NULL;
    }
    if (connection->file != NULL) {
        (void)platFileClose(connection->file);
        connection->file = NULL;
    }
    if (connection->uploadInProgress && !connection->uploadIsSave) {
        (void)platDeleteFile(STAGING_TEMP);
    }
    connection->uploadInProgress = false;
    connection->uploadIsSave = false;
    connection->saveDeadlineMs = 0;
    if (g_transferConn == index) {
        g_transferConn = -1;
    }
    if (connection->fd >= 0) {
        platClose(connection->fd);
        connection->fd = -1;
    }
    httpBufFree(&connection->outgoing);
    connection->state = CONN_FREE;
    connection->headerLength = 0;
    connection->outgoingSent = 0;
    connection->fileSize = 0;
    connection->fileOffset = 0;
    connection->chunkLength = 0;
    connection->chunkSent = 0;
}

/* ----- Request parameter helpers ----- */

static bool requirePathParam(const HttpRequest* request, char* out,
                             size_t capacity) {
    bool found = false;
    if (!httpQueryGet(request->query, "path", out, capacity, &found) ||
        !found) {
        return false;
    }
    return policyValidatePath(out) == POLICY_OK;
}

static bool queryBoolParam(const HttpRequest* request, const char* key,
                           bool* outValue, bool* outValid) {
    char value[8];
    bool found = false;
    if (!httpQueryGet(request->query, key, value, sizeof(value), &found)) {
        *outValid = false;
        return false;
    }
    *outValid = true;
    if (!found || strcmp(value, "0") == 0) {
        *outValue = false;
        return true;
    }
    if (strcmp(value, "1") == 0) {
        *outValue = true;
        return true;
    }
    *outValid = false;
    return false;
}

/* ----- Handlers ----- */

static void handleHealth(Connection* connection) {
    HttpBuffer body;
    httpBufInit(&body);
    const uint64_t uptimeMs = platNowMs() - g_bootMs;
    const bool ok = httpBufAppendFormat(
        &body,
        "{\"status\":\"ok\",\"version\":\"%s\",\"uptimeMs\":%llu,"
        "\"requests\":%llu,\"fsInitResult\":\"0x%x\","
        "\"bsdInitResult\":\"0x%x\",\"netReady\":%s,\"listener\":%s,"
        "\"networkWatch\":\"%s\",\"networkRefreshes\":%u,"
        "\"port\":%u,\"pid\":%u,\"listenErrno\":%d,\"listenFailures\":%u,"
        "\"sdOpen\":%s,\"sdOpenResult\":\"0x%x\","
        "\"stagingRecovered\":%s,\"smProxy\":%s,\"smStage\":%u,"
        "\"smResult\":\"0x%x\",\"smHasFs\":%s,\"smHasFsProcess\":%s,"
        "\"webappletHook\":%s,\"webappletHookStage\":%u,"
        "\"webappletHookResult\":\"0x%x\"}",
        SERVER_VERSION, (unsigned long long)uptimeMs,
        (unsigned long long)g_requests, (unsigned)g_fsInitRc,
        (unsigned)g_netInitRc, jsonBool(g_netReady),
        jsonBool(g_listener >= 0), g_networkWatch, (unsigned)g_networkRefreshes,
        (unsigned)g_port, (unsigned)platProcessId(),
        g_listenErrno, (unsigned)g_listenFailures, jsonBool(platSdIsOpen()),
        (unsigned)g_sdOpenRc, jsonBool(g_stagingRecovered),
        jsonBool(g_smProxyActive), (unsigned)g_smStage,
        (unsigned)g_smResult, jsonBool(g_smHasFs),
        jsonBool(g_smHasFsProcess), jsonBool(g_webappletHookInstalled),
        (unsigned)g_webappletHookStage, (unsigned)g_webappletHookResult);
    if (!ok) {
        httpBufFree(&body);
        connectionReset(connection);
        return;
    }
    sendJsonBody(connection, 200, &body);
}

static void appendSaveInfo(const PlatSaveInfo* info, unsigned index, void* context) {
    httpBufAppendFormat(
        context, "%s{\"applicationId\":\"%016llx\",\"saveDataId\":\"%016llx\","
        "\"uid\":[\"%016llx\",\"%016llx\"],\"index\":%u,\"imageBytes\":%llu}",
        index == 0 ? "" : ",", (unsigned long long)info->applicationId,
        (unsigned long long)info->saveDataId, (unsigned long long)info->uid[0],
        (unsigned long long)info->uid[1], (unsigned)info->index,
        (unsigned long long)info->imageBytes);
}

static void handleSaveDiagnostic(Connection* connection) {
    if (g_fsInitRc != 0) {
        sendErrorJsonRaw(connection, 503, "fs_unavailable",
                         "Filesystem initialization failed.", g_fsInitRc);
        return;
    }
    HttpBuffer body;
    httpBufInit(&body);
    httpBufAppendString(&body, "{\"space\":\"User\",\"type\":\"Account\","
                               "\"rank\":\"Primary\",\"entries\":[");
    SaveScan scan;
    PlatStatus status = saveEnumerate(64, appendSaveInfo, &body, &scan);
    if (status == PLAT_UNAVAILABLE || status == PLAT_INVALID) {
        httpBufFree(&body);
        sendError(connection, 500, "save_reader_failed", "Cannot read save metadata.");
        return;
    }
    bool ok = httpBufAppendFormat(&body, "],\"openResult\":\"0x%x\",\"readResult\":",
                                  (unsigned)scan.openResult);
    if (scan.openResult == 0) {
        ok = ok && httpBufAppendFormat(&body, "\"0x%x\"", (unsigned)scan.readResult);
    } else {
        ok = ok && httpBufAppendString(&body, "null");
    }
    ok = ok && httpBufAppendFormat(
        &body, ",\"count\":%u,\"scanned\":%u,\"truncated\":%s,\"complete\":%s}",
        scan.count, scan.scanned, jsonBool(scan.truncated),
        jsonBool(status == PLAT_OK && !scan.truncated));
    if (!ok) {
        httpBufFree(&body);
        sendError(connection, 500, "out_of_memory", "Cannot build save diagnostic.");
        return;
    }
    sendJsonBody(connection, 200, &body);
}

static void handleVolumes(Connection* connection) {
    (void)sdEnsureOpen();
    const bool open = platSdIsOpen();
    bool insertedKnown = false;
    bool inserted = false;
    uint32_t insertedRaw = 0;
    if (!open) {
        insertedKnown = platSdInserted(&inserted, &insertedRaw);
    }

    int64_t freeBytes = 0;
    int64_t totalBytes = 0;
    PlatStatus spaceStatus = PLAT_UNAVAILABLE;
    if (open) {
        spaceStatus = platSpace("/", &freeBytes, &totalBytes);
    }
    const bool ready = open && spaceStatus == PLAT_OK;
    const char* state =
        !open ? "unavailable" : (ready ? "ready" : "capacity_unavailable");

    HttpBuffer body;
    httpBufInit(&body);
    bool ok = httpBufAppendString(&body, "{\"volumes\":[{\"id\":\"sd\",") &&
              httpBufAppendString(&body, "\"label\":\"SD card\",") &&
              httpBufAppendString(&body, "\"state\":") &&
              httpBufAppendJsonString(&body, state) &&
              httpBufAppendString(&body, ",\"writable\":true");
    if (ok && ready) {
        ok = httpBufAppendFormat(&body,
                                 ",\"freeBytes\":%lld,\"totalBytes\":%lld",
                                 (long long)freeBytes,
                                 (long long)totalBytes);
    }
    if (ok) {
        const uint32_t raw =
            !open ? g_sdOpenRc : (ready ? 0 : currentFailureRaw(spaceStatus));
        if (raw != 0) {
            ok = httpBufAppendFormat(&body, ",\"result\":\"0x%x\"",
                                     (unsigned)raw);
        }
    }
    if (ok && insertedKnown) {
        ok = httpBufAppendFormat(&body, ",\"inserted\":%s",
                                 jsonBool(inserted));
    } else if (ok && !open && insertedRaw != 0) {
        ok = httpBufAppendFormat(&body, ",\"insertResult\":\"0x%x\"",
                                 (unsigned)insertedRaw);
    }
    if (ok) {
        ok = httpBufAppendFormat(&body,
            "},{\"id\":\"save\",\"label\":\"Game saves\",\"state\":\"%s\",\"writable\":true}",
            g_fsInitRc == 0 ? "ready" : "unavailable");
    }

    // Read-only filesystem volumes. Capacity is reported like the SD card when
    // the backend has it, but none is ever writable.
    for (int roVol = 0; ok && roVol < PLAT_ROFS_COUNT; roVol++) {
        (void)roEnsureOpen(roVol);
        const bool roOpen = platRoIsOpen(roVol);
        int64_t roFree = 0;
        int64_t roTotal = 0;
        PlatStatus roSpaceStatus = PLAT_UNAVAILABLE;
        if (roOpen) {
            roSpaceStatus = platRoSpace(roVol, "/", &roFree, &roTotal);
        }
        const bool roReady = roOpen && roSpaceStatus == PLAT_OK;
        const char* roState = !roOpen ? "unavailable"
                              : (roReady ? "ready" : "capacity_unavailable");
        ok = httpBufAppendString(&body, ",{\"id\":") &&
             httpBufAppendJsonString(&body, g_roVolumeInfo[roVol].id) &&
             httpBufAppendString(&body, ",\"label\":") &&
             httpBufAppendJsonString(&body, g_roVolumeInfo[roVol].label) &&
             httpBufAppendString(&body, ",\"state\":") &&
             httpBufAppendJsonString(&body, roState) &&
             httpBufAppendString(&body, ",\"writable\":false");
        if (ok && roReady) {
            ok = httpBufAppendFormat(&body,
                                     ",\"freeBytes\":%lld,\"totalBytes\":%lld",
                                     (long long)roFree, (long long)roTotal);
        }
        if (ok) {
            const uint32_t raw = !roOpen ? g_roOpenRc[roVol]
                                         : (roReady ? 0 : platLastRaw());
            if (raw != 0) {
                ok = httpBufAppendFormat(&body, ",\"result\":\"0x%x\"",
                                         (unsigned)raw);
            }
        }
        if (ok) {
            ok = httpBufAppendString(&body, "}");
        }
    }
    if (ok) {
        ok = httpBufAppendString(&body, "]}");
    }
    if (!ok) {
        httpBufFree(&body);
        connectionReset(connection);
        return;
    }
    sendJsonBody(connection, 200, &body);
}

static bool collectEntry(const char* name, bool isDir, int64_t size,
                         void* context) {
    ListCollector* collector = (ListCollector*)context;
    if (collector->truncated) {
        return false;
    }
    if (policyValidateName(name) != POLICY_OK) {
        return true;
    }
    char child[POLICY_PATH_MAX];
    if (!policyJoin(collector->dir, name, child, sizeof(child))) {
        return true;
    }
    // Hidden paths (staging dir, console-managed Nintendo data) are an SD
    // policy. The internal volume exposes its whole tree; saves are virtual.
    if (collector->vol == VOL_SD && policyIsHidden(child)) {
        return true;
    }
    if (collector->save && isDir && strchr(collector->dir + 1, '/') == NULL) {
        // Several profiles may contribute the same virtual game folder.
        for (size_t i = 0; i < collector->count; i++) {
            if (strcmp(collector->items[i].name, name) == 0) {
                return true;
            }
        }
    }
    if (collector->count >= LIST_MAX_ENTRIES) {
        collector->truncated = true;
        return false;
    }
    const size_t length = strlen(name);
    if (length >= sizeof(collector->items[0].name)) {
        return true;
    }
    ListEntry* entry = &collector->items[collector->count];
    memcpy(entry->name, name, length + 1);
    entry->isDir = isDir;
    entry->size = isDir ? 0 : size;
    collector->count++;
    return true;
}

static int foldByte(unsigned char c) {
    if (c >= 'A' && c <= 'Z') {
        return (int)(c - 'A' + 'a');
    }
    return (int)c;
}

static int compareListEntries(const void* left, const void* right) {
    const ListEntry* a = (const ListEntry*)left;
    const ListEntry* b = (const ListEntry*)right;
    if (a->isDir != b->isDir) {
        return a->isDir ? -1 : 1;
    }
    const unsigned char* pa = (const unsigned char*)a->name;
    const unsigned char* pb = (const unsigned char*)b->name;
    while (*pa != '\0' && *pb != '\0') {
        const int ca = foldByte(*pa);
        const int cb = foldByte(*pb);
        if (ca != cb) {
            return ca - cb;
        }
        pa++;
        pb++;
    }
    if (*pa != *pb) {
        return *pa == '\0' ? -1 : 1;
    }
    return strcmp(a->name, b->name);
}

static bool appendTimestamp(HttpBuffer* body, const char* field, int64_t seconds) {
    if (seconds < 0) {
        return httpBufAppendFormat(body, ",\"%s\":null", field);
    }
    return httpBufAppendFormat(body, ",\"%s\":%lld", field, (long long)seconds);
}

static void sendSaveError(Connection* connection, PlatStatus status) {
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "Save or entry not found.");
    } else if (status == PLAT_IS_DIR) {
        sendError(connection, 400, "is_directory", "Path is a directory.");
    } else if (status == PLAT_NOT_DIR) {
        sendError(connection, 400, "not_directory", "Path is not a directory.");
    } else if (status == PLAT_UNAVAILABLE || status == PLAT_INVALID) {
        sendError(connection, statusForPlat(status), "save_unavailable",
                  "Cannot read this save entry.");
    } else {
        sendErrorJsonRaw(connection, statusForPlat(status), "save_open_failed",
                         "Cannot read this save. Close the game and retry.", platLastRaw());
    }
}

static void handleList(Connection* connection, Volume vol) {
    const bool save = vol == VOL_SAVE;
    if (vol == VOL_SD && !sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    if (volumeIsRoFs(vol) && !roEnsureOpen(roVolumeOf(vol))) {
        sendErrorJsonRaw(connection, 503, "volume_unavailable",
                         "This volume is not available.",
                         g_roOpenRc[roVolumeOf(vol)]);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid path.");
        return;
    }
    if (!save) {
        if (vol == VOL_SD && policyIsHidden(path)) {
            sendError(connection, 404, "not_found", "No such directory.");
            return;
        }
        PlatStat stat;
        PlatStatus status = volumeIsRoFs(vol)
                                ? platRoStat(roVolumeOf(vol), path, &stat)
                                : platStat(path, &stat);
        if (status == PLAT_NOT_FOUND) {
            sendError(connection, 404, "not_found", "No such directory.");
            return;
        }
        if (status != PLAT_OK) {
            sendPlatError(connection, status, "list_failed", "Cannot open the directory.");
            return;
        }
        if (!stat.isDir) {
            sendError(connection, 400, "not_directory", "Path is not a directory.");
            return;
        }
    }

    ListEntry* items =
        malloc(LIST_MAX_ENTRIES * sizeof(ListEntry));
    if (items == NULL) {
        sendError(connection, 500, "out_of_memory",
                  "Cannot allocate the listing.");
        return;
    }
    ListCollector collector;
    memset(&collector, 0, sizeof(collector));
    collector.dir = path;
    collector.items = items;
    collector.save = save;
    collector.vol = vol;
    bool scanTruncated = false;
    PlatStatus status =
        vol == VOL_SAVE   ? saveList(path, collectEntry, &collector, &scanTruncated)
        : volumeIsRoFs(vol) ? platRoDirVisit(roVolumeOf(vol), path, collectEntry, &collector)
                            : platDirVisit(path, collectEntry, &collector);
    if (status != PLAT_OK) {
        free(items);
        if (save) {
            sendSaveError(connection, status);
        } else {
            sendPlatError(connection, status, "list_failed", "Cannot read the directory.");
        }
        return;
    }
    qsort(items, collector.count, sizeof(ListEntry), compareListEntries);

    HttpBuffer body;
    httpBufInit(&body);
    const bool canCreate = volumeIsRoFs(vol) ? false
                           : save            ? saveCanCreateIn(path)
                                             : policyCanCreateIn(path);
    const bool canWrite = volumeIsRoFs(vol) ? false
                          : save            ? saveCanWritePath(path)
                                            : policyCanWrite(path);
    bool ok =
        httpBufAppendFormat(&body, "{\"volumeId\":\"%s\",\"path\":", volumeIdString(vol)) &&
        httpBufAppendJsonString(&body, path) &&
        httpBufAppendFormat(&body, ",\"canCreate\":%s,\"canWrite\":%s,",
                            jsonBool(canCreate), jsonBool(canWrite)) &&
        httpBufAppendString(&body, "\"entries\":[");
    bool firstEntry = true;
    for (size_t i = 0; ok && i < collector.count; i++) {
        const ListEntry* entry = &items[i];
        char child[POLICY_PATH_MAX];
        if (!policyJoin(path, entry->name, child, sizeof(child))) {
            continue;
        }
        const bool entryCanWrite = volumeIsRoFs(vol) ? false
                                   : save            ? saveCanWritePath(child)
                                                     : policyCanWrite(child);
        // A read-only filesystem volume is browse-only, so every file is
        // downloadable as raw bytes; nothing from it is ever launchable.
        const bool canDownload =
            !entry->isDir && (volumeIsRoFs(vol) ? true
                              : save            ? saveCanDownload(child)
                                                : policyCanDownload(child));
        const bool canView = canDownload && policyCanViewText(child);
        const bool canLaunch =
            vol == VOL_SD && !entry->isDir && policyCanLaunchNso(child);
        if (!firstEntry) {
            ok = httpBufAppendString(&body, ",");
        }
        if (ok) {
            const PlatFileTimes times = vol == VOL_SD ? platFileTimes(child)
                                                      : (PlatFileTimes){-1, -1, -1};
            ok = httpBufAppendString(&body, "{\"name\":") &&
                 httpBufAppendJsonString(&body, entry->name) &&
                 httpBufAppendFormat(
                     &body,
                     ",\"type\":\"%s\",\"size\":%lld,\"canWrite\":%s,"
                     "\"canDownload\":%s,\"canView\":%s,\"canLaunch\":%s",
                     entry->isDir ? "dir" : "file",
                     (long long)(entry->isDir ? 0 : entry->size),
                     jsonBool(entryCanWrite), jsonBool(canDownload),
                     jsonBool(canView), jsonBool(canLaunch)) &&
                 appendTimestamp(&body, "created", times.created) &&
                 appendTimestamp(&body, "modified", times.modified) &&
                 appendTimestamp(&body, "accessed", times.accessed) &&
                 httpBufAppendString(&body, "}");
            firstEntry = false;
        }
    }
    free(items);
    if (ok) {
        ok = httpBufAppendFormat(&body, "],\"truncated\":%s}",
                                 jsonBool(collector.truncated || scanTruncated));
    }
    if (!ok) {
        httpBufFree(&body);
        connectionReset(connection);
        return;
    }
    sendJsonBody(connection, 200, &body);
}

static void sanitizeAsciiFilename(const char* name, char* out,
                                  size_t capacity) {
    size_t written = 0;
    for (const unsigned char* p = (const unsigned char*)name; *p != '\0' &&
                                                                  written + 1 <
                                                                      capacity;
         p++) {
        unsigned char c = *p;
        if (c < 0x20 || c > 0x7e || c == '"' || c == '\\') {
            c = '_';
        }
        out[written++] = (char)c;
    }
    out[written] = '\0';
}

static void sendText(Connection* connection, PlatFile* file, int64_t size);

static void handleFileRead(Connection* connection, Volume vol, bool preview) {
    const bool save = vol == VOL_SAVE;
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path", "Missing or invalid path.");
        return;
    }
    if (vol == VOL_SD && policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such file.");
        return;
    }
    if (preview && !policyCanViewText(path)) {
        sendError(connection, 403, "read_forbidden",
                  "Text preview is not available for this file.");
        return;
    }
    if (vol == VOL_SD && !policyCanDownload(path)) {
        sendError(connection, 403, "download_forbidden", "This location is browse-only.");
        return;
    }
    if (g_transferConn != -1) {
        sendError(connection, 503, "busy", "Another transfer is already in progress.");
        return;
    }
    PlatFile* file = NULL;
    int64_t size = 0;
    if (save) {
        PlatStatus status = saveOpenRead(path, &file, &size);
        if (status != PLAT_OK) {
            sendSaveError(connection, status);
            return;
        }
        // A slow client must not keep an exclusive save mount indefinitely.
        connection->saveDeadlineMs = platNowMs() + SAVE_MOUNT_TIMEOUT_MS;
    } else {
        const bool roFs = volumeIsRoFs(vol);
        if (roFs) {
            if (!roEnsureOpen(roVolumeOf(vol))) {
                sendErrorJsonRaw(connection, 503, "volume_unavailable",
                                 "This volume is not available.",
                                 g_roOpenRc[roVolumeOf(vol)]);
                return;
            }
        } else if (!sdEnsureOpen()) {
            sendErrorJsonRaw(connection, 503, "sd_unavailable",
                             "The SD card is not available.", g_sdOpenRc);
            return;
        }
        PlatStat stat;
        PlatStatus status = roFs ? platRoStat(roVolumeOf(vol), path, &stat)
                                 : platStat(path, &stat);
        if (status == PLAT_OK && stat.isDir) {
            sendError(connection, 400, "is_directory", "Path is a directory.");
            return;
        }
        if (status == PLAT_OK) {
            size = stat.size;
            status = roFs ? platRoOpenRead(roVolumeOf(vol), path, &file)
                          : platFileOpenRead(path, &file);
        }
        if (status == PLAT_NOT_FOUND) {
            sendError(connection, 404, "not_found", "No such file.");
            return;
        }
        if (status != PLAT_OK) {
            sendPlatError(connection, status, preview ? "read_failed" : "download_failed",
                          "Cannot open the file.");
            return;
        }
    }
    if (preview) {
        sendText(connection, file, size);
        return;
    }
    const char* base = policyBaseName(path);
    char encoded[POLICY_PATH_MAX * 3u];
    if (!httpUrlEncode(base, encoded, sizeof(encoded))) {
        (void)platFileClose(file);
        sendError(connection, 500, "name_too_long",
                  "Cannot encode the file name.");
        return;
    }
    char ascii[128];
    sanitizeAsciiFilename(base, ascii, sizeof(ascii));

    HttpBuffer headers;
    httpBufInit(&headers);
    const bool ok = httpBufAppendFormat(
        &headers,
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/octet-stream\r\n"
        "Content-Length: %lld\r\n"
        "Content-Disposition: attachment; filename=\"%s\"; "
        "filename*=UTF-8''%s\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "\r\n",
        (long long)size, ascii, encoded);
    if (!ok) {
        httpBufFree(&headers);
        (void)platFileClose(file);
        sendError(connection, 500, "response_failed",
                  "Cannot build the response.");
        return;
    }

    g_transferConn = connIndex(connection);
    connection->file = file;
    connection->fileSize = size;
    connection->fileOffset = 0;
    connection->chunkLength = 0;
    connection->chunkSent = 0;
    sendResponse(connection, &headers);
}

// Reject binary controls and malformed UTF-8. Only a preview cut short by
// the size limit may end in a partial character; omit it from the response.
static bool validateTextPreview(const uint8_t* bytes, size_t* length, bool truncated) {
    size_t i = 0;
    while (i < *length) {
        const size_t start = i;
        const uint8_t first = bytes[i++];
        if (first < 0x80) {
            if (first == '\t' || first == '\n' || first == '\r' || first == '\f') continue;
            if (first < 0x20 || first == 0x7f) return false;
            continue;
        }
        if (first < 0xc2 || first > 0xf4) return false;
        const size_t extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        for (size_t j = 0; j < extra; j++) {
            if (i == *length) {
                if (!truncated) return false;
                *length = start;
                return true;
            }
            const uint8_t next = bytes[i++];
            if (next < 0x80 || next > 0xbf) return false;
            // Exclude overlong sequences, surrogates and values above U+10FFFF.
            if (j == 0 && ((first == 0xe0 && next < 0xa0) ||
                           (first == 0xed && next >= 0xa0) ||
                           (first == 0xf0 && next < 0x90) ||
                           (first == 0xf4 && next >= 0x90))) return false;
        }
    }
    return true;
}

static void sendText(Connection* connection, PlatFile* file, int64_t size) {
    if (size < 0) {
        (void)platFileClose(file);
        sendError(connection, 500, "read_failed", "Invalid file size.");
        return;
    }
    const bool truncated = size > (int64_t)TEXT_PREVIEW_MAX_BYTES;
    size_t previewSize = truncated ? TEXT_PREVIEW_MAX_BYTES : (size_t)size;
    size_t offset = 0;
    while (offset < previewSize) {
        const size_t remaining = previewSize - offset;
        const size_t want = remaining > IO_BUFFER_BYTES ? IO_BUFFER_BYTES : remaining;
        size_t got = 0;
        const PlatStatus status = platFileRead(file, (int64_t)offset, g_ioBuffer + offset,
                                               want, &got);
        if (status != PLAT_OK || got == 0 || got > want) {
            (void)platFileClose(file);
            sendError(connection, 500, "read_failed", "Cannot read the preview.");
            return;
        }
        offset += got;
    }
    // Release a save mount before waiting for the browser to receive the preview.
    (void)platFileClose(file);
    connection->saveDeadlineMs = 0;
    if (!validateTextPreview(g_ioBuffer, &previewSize, truncated)) {
        sendError(connection, 403, "not_text", "This file is not UTF-8 text.");
        return;
    }

    HttpBuffer headers;
    httpBufInit(&headers);
    const bool ok = httpBufAppendFormat(
        &headers,
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: %lld\r\n"
        "Content-Disposition: inline\r\n"
        "X-File-Size: %lld\r\n"
        "X-Preview-Truncated: %s\r\n"
        "Connection: close\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "\r\n",
        (long long)previewSize, (long long)size,
        truncated ? "true" : "false");
    if (!ok) {
        httpBufFree(&headers);
        sendError(connection, 500, "response_failed",
                  "Cannot build the response.");
        return;
    }

    g_transferConn = connIndex(connection);
    connection->chunkLength = previewSize;
    connection->chunkSent = 0;
    sendResponse(connection, &headers);
}

/* ----- NSO launch ----- */

static uint32_t readLe32(const uint8_t* data) {
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

// The loader reads exactly the bytes covered by the NSO header segment table;
// trailing bytes would stay in the stream and can block its reply.
static bool nsoImageSizeFromHeader(const uint8_t* header, uint64_t* sizeOut) {
    if (memcmp(header, "NSO0", 4) != 0) {
        return false;
    }
    const uint32_t flags = readLe32(header + 0x0c);
    uint64_t end = 0x100u;
    for (uint32_t index = 0; index < 3u; index++) {
        const uint32_t fileOffset =
            readLe32(header + 0x10u + index * 0x10u);
        const uint32_t memorySize =
            readLe32(header + 0x18u + index * 0x10u);
        const uint32_t compressedSize =
            readLe32(header + 0x60u + index * 4u);
        const uint32_t fileSize =
            (flags & (1u << index)) != 0 ? compressedSize : memorySize;
        const uint64_t segmentEnd =
            (uint64_t)fileOffset + (uint64_t)fileSize;
        if (segmentEnd > 0xffffffffull) {
            return false;
        }
        if (segmentEnd > end) {
            end = segmentEnd;
        }
    }
    if (end <= 0x100u) {
        return false;
    }
    *sizeOut = end;
    return true;
}

static void launchFail(Connection* connection, int status, const char* code,
                       const char* message) {
    logLine("webfile: launch failed path=%s status=%d code=%s",
            connection->launchPath[0] != '\0' ? connection->launchPath : "-",
            status, code);
    launchRelease(connection);
    sendError(connection, status, code, message);
}

static bool parseLoaderPid(const uint8_t* payload, size_t length,
                           uint32_t* pidOut) {
    if (length < 5u || memcmp(payload, "pid=", 4) != 0) {
        return false;
    }
    size_t at = 4;
    uint64_t value = 0;
    bool digits = false;
    while (at < length && payload[at] >= '0' && payload[at] <= '9') {
        digits = true;
        value = value * 10u + (uint64_t)(payload[at] - '0');
        if (value > 0xffffffffull) {
            return false;
        }
        at++;
    }
    if (!digits) {
        return false;
    }
    while (at < length && (payload[at] == '\n' || payload[at] == '\r')) {
        at++;
    }
    if (at != length) {
        return false;
    }
    *pidOut = (uint32_t)value;
    return true;
}

static void copyLoaderDetail(const uint8_t* payload, size_t length, char* out,
                             size_t capacity) {
    if (capacity == 0) {
        return;
    }
    size_t start = 0;
    size_t end = length;
    while (start < end &&
           (payload[start] == ' ' || payload[start] == '\t' ||
            payload[start] == '\r' || payload[start] == '\n')) {
        start++;
    }
    while (end > start &&
           (payload[end - 1] == ' ' || payload[end - 1] == '\t' ||
            payload[end - 1] == '\r' || payload[end - 1] == '\n')) {
        end--;
    }
    size_t copy = end - start;
    if (copy >= capacity) {
        copy = capacity - 1;
    }
    for (size_t i = 0; i < copy; i++) {
        const uint8_t c = payload[start + i];
        out[i] = (c >= 0x20 && c <= 0x7e) ? (char)c : '?';
    }
    out[copy] = '\0';
}

static void completeLaunch(Connection* connection, uint16_t loaderStatus,
                           const uint8_t* payload, uint32_t payloadLength) {
    if (loaderStatus == 0) {
        uint32_t pid = 0;
        if (!parseLoaderPid(payload, payloadLength, &pid)) {
            launchFail(connection, 502, "launch_failed",
                       "The loader returned an unexpected reply.");
            return;
        }
        logLine("webfile: launch ok path=%s pid=%u", connection->launchPath,
                (unsigned)pid);
        HttpBuffer body;
        httpBufInit(&body);
        const bool ok =
            httpBufAppendString(&body, "{\"path\":") &&
            httpBufAppendJsonString(&body, connection->launchPath) &&
            httpBufAppendFormat(&body, ",\"pid\":%u}", (unsigned)pid);
        if (!ok) {
            httpBufFree(&body);
            launchRelease(connection);
            connectionReset(connection);
            return;
        }
        launchRelease(connection);
        sendJsonBody(connection, 200, &body);
        return;
    }

    char detail[256];
    copyLoaderDetail(payload, payloadLength, detail, sizeof(detail));
    if (loaderStatus == 4u) {
        launchFail(connection, 409, "loader_busy",
                   "The console loader is busy.");
        return;
    }
    char message[320];
    if (loaderStatus == 3u) {
        if (detail[0] != '\0') {
            snprintf(message, sizeof(message),
                     "The loader rejected the NSO image: %s", detail);
        } else {
            snprintf(message, sizeof(message),
                     "The loader rejected the NSO image.");
        }
        launchFail(connection, 400, "invalid_nso", message);
        return;
    }
    if (loaderStatus == 5u) {
        if (detail[0] != '\0') {
            snprintf(message, sizeof(message), "The loader failed: %s",
                     detail);
        } else {
            snprintf(message, sizeof(message),
                     "The loader failed to start the NSO.");
        }
        launchFail(connection, 502, "launch_failed", message);
        return;
    }
    if (detail[0] != '\0') {
        snprintf(message, sizeof(message),
                 "The loader refused the request (status %u): %s",
                 (unsigned)loaderStatus, detail);
    } else {
        snprintf(message, sizeof(message),
                 "The loader refused the request (status %u).",
                 (unsigned)loaderStatus);
    }
    launchFail(connection, 502, "launch_failed", message);
}

static void handleLaunch(Connection* connection) {
    if (!sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid path.");
        return;
    }
    if (policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such file.");
        return;
    }
    if (!policyCanLaunchNso(path)) {
        sendError(connection, 403, "launch_forbidden",
                  "Only readable .nso files can be launched.");
        return;
    }
    PlatStat stat;
    PlatStatus status = platStat(path, &stat);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "No such file.");
        return;
    }
    if (status != PLAT_OK) {
        sendPlatError(connection, status, "launch_failed",
                      "Cannot check the file.");
        return;
    }
    if (stat.isDir) {
        sendError(connection, 400, "is_directory", "Path is not a file.");
        return;
    }
    if (stat.size < 0x100 || (uint64_t)stat.size > 0xffffffffull) {
        sendError(connection, 400, "invalid_nso", "Not a valid NSO image.");
        return;
    }
    if (g_transferConn != -1) {
        sendError(connection, 503, "busy",
                  "Another transfer is already in progress.");
        return;
    }
    PlatFile* file = NULL;
    status = platFileOpenRead(path, &file);
    if (status != PLAT_OK) {
        sendPlatError(connection, status, "launch_failed",
                      "Cannot open the file.");
        return;
    }
    uint8_t header[0x100];
    size_t got = 0;
    status = platFileRead(file, 0, header, sizeof(header), &got);
    uint64_t imageSize = 0;
    if (status != PLAT_OK || got != sizeof(header) ||
        !nsoImageSizeFromHeader(header, &imageSize)) {
        (void)platFileClose(file);
        sendError(connection, 400, "invalid_nso", "Not a valid NSO image.");
        return;
    }
    if (imageSize > (uint64_t)stat.size) {
        (void)platFileClose(file);
        sendError(connection, 400, "invalid_nso",
                  "The NSO file is smaller than its header declares.");
        return;
    }

    int connectError = 0;
    bool connected = false;
    const int launcherFd = platConnect(g_launchPort, &connected, &connectError);
    if (launcherFd < 0) {
        (void)platFileClose(file);
        sendError(connection, 503, "loader_unavailable",
                  "CivSwitchNativeLoader is not answering on port 6767.");
        return;
    }

    memcpy(connection->launchPath, path, strlen(path) + 1);
    connection->launcherFd = launcherFd;
    connection->launchFile = file;
    connection->launchFileSize = (int64_t)imageSize;
    connection->launchFileOffset = 0;
    connection->launchChunkLength = 0;
    connection->launchChunkSent = 0;
    connection->launchResponseLength = 0;
    connection->launchStage = connected ? LAUNCH_SENDING : LAUNCH_CONNECTING;
    connection->state = CONN_LAUNCH;
    connection->lastActivityMs = platNowMs();
    g_transferConn = connIndex(connection);
}

static void handleLaunchEvent(Connection* connection, short revents) {
    const uint64_t now = platNowMs();
    switch (connection->launchStage) {
    case LAUNCH_CONNECTING: {
        if ((revents & (POLLOUT | POLLERR | POLLHUP)) == 0) {
            return;
        }
        const int socketError = platSocketError(connection->launcherFd);
        if (socketError != 0) {
            launchFail(connection, 503, "loader_unavailable",
                       "CivSwitchNativeLoader is not answering on port 6767.");
            return;
        }
        connection->lastActivityMs = now;
        connection->launchStage = LAUNCH_SENDING;
        return;
    }
    case LAUNCH_SENDING: {
        if ((revents & (POLLOUT | POLLERR | POLLHUP)) == 0) {
            return;
        }
        if (connection->launchChunkSent < connection->launchChunkLength) {
            const int sent = platSend(
                connection->launcherFd,
                g_ioBuffer + connection->launchChunkSent,
                connection->launchChunkLength - connection->launchChunkSent);
            if (sent == -1) {
                return;
            }
            if (sent < 0) {
                launchFail(connection, 503, "loader_unavailable",
                           "The console loader closed the connection.");
                return;
            }
            connection->launchChunkSent += (size_t)sent;
            connection->lastActivityMs = now;
            if (connection->launchChunkSent < connection->launchChunkLength) {
                return;
            }
        }
        if (connection->launchFileOffset >= connection->launchFileSize) {
            connection->launchStage = LAUNCH_RECEIVING;
            connection->launchResponseLength = 0;
            connection->lastActivityMs = now;
            return;
        }
        const int64_t remaining =
            connection->launchFileSize - connection->launchFileOffset;
        const size_t want = remaining > (int64_t)IO_BUFFER_BYTES
                                ? IO_BUFFER_BYTES
                                : (size_t)remaining;
        size_t got = 0;
        const PlatStatus status = platFileRead(
            connection->launchFile, connection->launchFileOffset, g_ioBuffer,
            want, &got);
        if (status != PLAT_OK || got == 0) {
            launchFail(connection, 500, "launch_read_failed",
                       "Cannot read the NSO file.");
            return;
        }
        connection->launchFileOffset += (int64_t)got;
        connection->launchChunkLength = got;
        connection->launchChunkSent = 0;
        connection->lastActivityMs = now;
        return;
    }
    case LAUNCH_RECEIVING: {
        if ((revents & (POLLIN | POLLERR | POLLHUP)) == 0) {
            return;
        }
        const size_t capacity = sizeof(connection->launchResponse) -
                                connection->launchResponseLength;
        if (capacity == 0) {
            launchFail(connection, 502, "launch_failed",
                       "The loader response is too large.");
            return;
        }
        const int got = platRecv(
            connection->launcherFd,
            connection->launchResponse + connection->launchResponseLength,
            capacity);
        if (got == -1) {
            return;
        }
        if (got <= 0) {
            launchFail(connection, 502, "launch_failed",
                       "The loader closed the connection without a response.");
            return;
        }
        connection->launchResponseLength += (size_t)got;
        connection->lastActivityMs = now;
        if (connection->launchResponseLength < 12u) {
            return;
        }
        const uint8_t* frame = connection->launchResponse;
        if (memcmp(frame, "CNL1", 4) != 0) {
            launchFail(connection, 502, "launch_failed",
                       "The loader sent an unexpected response.");
            return;
        }
        const uint16_t status =
            (uint16_t)(frame[4] | ((uint16_t)frame[5] << 8));
        const uint16_t reserved =
            (uint16_t)(frame[6] | ((uint16_t)frame[7] << 8));
        const uint32_t length = readLe32(frame + 8);
        if (reserved != 0 || length > LAUNCH_RESPONSE_BYTES) {
            launchFail(connection, 502, "launch_failed",
                       "The loader sent an invalid response header.");
            return;
        }
        const size_t total = 12u + (size_t)length;
        if (connection->launchResponseLength < total) {
            return;
        }
        completeLaunch(connection, status, frame + 12, length);
        return;
    }
    default:
        break;
    }
}

static void handleUploadReadable(Connection* connection);

static void abortUploadWithError(Connection* connection, PlatStatus status,
                                 const char* code, const char* message) {
    const uint32_t raw = connection->uploadIsSave ? platLastRaw()
                                                    : currentFailureRaw(status);
    const int httpStatus = statusForPlat(status);
    uploadCleanup(connection);
    sendErrorJsonRaw(connection, httpStatus, code, message, raw);
}

static void finalizeUpload(Connection* connection) {
    if (connection->uploadIsSave) {
        const PlatStatus status = saveUploadFinish(connection->saveUpload);
        connection->saveUpload = NULL;
        connection->uploadInProgress = false;
        connection->uploadIsSave = false;
        connection->saveDeadlineMs = 0;
        if (g_transferConn == connIndex(connection)) {
            g_transferConn = -1;
        }
        if (status != PLAT_OK) {
            sendErrorJsonRaw(connection, statusForPlat(status), "save_write_failed",
                             "Cannot finish writing the save file.", platLastRaw());
            return;
        }
        HttpBuffer body;
        httpBufInit(&body);
        if (!httpBufAppendString(&body, "{\"path\":") ||
            !httpBufAppendJsonString(&body, connection->uploadPath) ||
            !httpBufAppendFormat(&body, ",\"size\":%llu,\"replaced\":%s}",
                                 (unsigned long long)connection->uploadTotal,
                                 jsonBool(connection->uploadTargetExisted))) {
            httpBufFree(&body);
            connectionReset(connection);
            return;
        }
        sendJsonBody(connection, connection->uploadTargetExisted ? 200 : 201, &body);
        return;
    }
    PlatStatus status = platFileClose(connection->file);
    connection->file = NULL;
    if (status != PLAT_OK) {
        abortUploadWithError(connection, status, "upload_close_failed",
                             "Cannot finish writing the upload.");
        return;
    }

    PlatStat targetStat;
    PlatStatus targetStatus = platStat(connection->uploadPath, &targetStat);
    const bool targetExists = targetStatus == PLAT_OK;
    if (targetStatus != PLAT_OK && targetStatus != PLAT_NOT_FOUND) {
        abortUploadWithError(connection, targetStatus, "target_stat_failed",
                             "Cannot check the destination.");
        return;
    }
    if (targetExists && targetStat.isDir) {
        uploadCleanup(connection);
        sendError(connection, 409, "is_directory",
                  "The destination is a directory.");
        return;
    }
    if (targetExists && !connection->uploadOverwrite) {
        uploadCleanup(connection);
        sendError(connection, 409, "exists",
                  "The destination file already exists.");
        return;
    }

    if (targetExists) {
        if (!writeJournal(connection->uploadPath)) {
            abortUploadWithError(connection, PLAT_IO_ERROR, "journal_failed",
                                 "Cannot record the replacement.");
            return;
        }
        status = platRename(connection->uploadPath, STAGING_BACKUP);
        if (status != PLAT_OK) {
            (void)platDeleteFile(STAGING_JOURNAL);
            abortUploadWithError(connection, status, "backup_failed",
                                 "Cannot move the previous file aside.");
            return;
        }
        status = platRename(STAGING_TEMP, connection->uploadPath);
        if (status != PLAT_OK) {
            const uint32_t raw = platLastRaw();
            (void)platRename(STAGING_BACKUP, connection->uploadPath);
            (void)platDeleteFile(STAGING_JOURNAL);
            uploadCleanup(connection);
            sendErrorJsonRaw(connection, 500, "replace_failed",
                             "Cannot install the uploaded file.", raw);
            return;
        }
        (void)platDeleteFile(STAGING_BACKUP);
        (void)platDeleteFile(STAGING_JOURNAL);
    } else {
        status = platRename(STAGING_TEMP, connection->uploadPath);
        if (status != PLAT_OK) {
            abortUploadWithError(connection, status, "finalize_failed",
                                 "Cannot move the uploaded file into place.");
            return;
        }
    }

    uploadCleanup(connection);
    HttpBuffer body;
    httpBufInit(&body);
    if (!httpBufAppendString(&body, "{\"path\":") ||
        !httpBufAppendJsonString(&body, connection->uploadPath) ||
        !httpBufAppendFormat(&body, ",\"size\":%llu,\"replaced\":%s}",
                             (unsigned long long)connection->uploadTotal,
                             jsonBool(connection->uploadTargetExisted))) {
        httpBufFree(&body);
        connectionReset(connection);
        return;
    }
    sendJsonBody(connection, connection->uploadTargetExisted ? 200 : 201,
                 &body);
}

static PlatStatus uploadWriteChunk(Connection* connection, int64_t offset,
                                   const void* buffer, size_t length) {
    if (connection->uploadIsSave) {
        return saveUploadWrite(connection->saveUpload, offset, buffer, length);
    }
    return platFileWrite(connection->file, offset, buffer, length);
}

static void handleSaveUpload(Connection* connection, size_t headerBytes) {
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid destination path.");
        return;
    }
    if (!saveCanWritePath(path)) {
        sendError(connection, 403, "write_forbidden",
                  "This location is read-only.");
        return;
    }
    bool overwrite = false;
    bool overwriteValid = true;
    if (!queryBoolParam(&connection->request, "overwrite", &overwrite,
                        &overwriteValid) ||
        !overwriteValid) {
        sendError(connection, 400, "invalid_query",
                  "overwrite must be 0 or 1.");
        return;
    }
    if (g_transferConn != -1) {
        sendError(connection, 503, "busy",
                  "Another transfer is already in progress.");
        return;
    }
    SaveUpload* upload = NULL;
    bool targetExists = false;
    const PlatStatus status = saveUploadOpen(
        path, overwrite, connection->request.contentLength, &upload,
        &targetExists);
    if (status != PLAT_OK) {
        switch (status) {
        case PLAT_EXISTS:
            sendError(connection, 409, "exists",
                      "The destination file already exists.");
            break;
        case PLAT_IS_DIR:
            sendError(connection, 409, "is_directory",
                      "The destination is a directory.");
            break;
        case PLAT_NO_SPACE:
            sendError(connection, 507, "no_space",
                      "Not enough free space in the save.");
            break;
        case PLAT_NOT_FOUND:
            sendError(connection, 404, "parent_not_found",
                      "The destination folder does not exist.");
            break;
        case PLAT_NOT_DIR:
            sendError(connection, 409, "not_directory",
                      "The destination parent is not a folder.");
            break;
        default:
            sendErrorJsonRaw(connection, statusForPlat(status),
                             "upload_open_failed",
                             "Cannot open the save for writing.",
                             platLastRaw());
            break;
        }
        return;
    }

    g_transferConn = connIndex(connection);
    connection->saveUpload = upload;
    connection->uploadInProgress = true;
    connection->uploadIsSave = true;
    connection->uploadTotal = (uint64_t)connection->request.contentLength;
    connection->uploadReceived = 0;
    connection->uploadOverwrite = overwrite;
    connection->uploadTargetExisted = targetExists;
    memcpy(connection->uploadPath, path, strlen(path) + 1);
    connection->saveDeadlineMs = platNowMs() + SAVE_MOUNT_TIMEOUT_MS;

    const size_t leftover = connection->headerLength > headerBytes
                                ? connection->headerLength - headerBytes : 0;
    if (leftover > 0 && connection->uploadTotal > 0) {
        size_t take = leftover;
        if ((uint64_t)take > connection->uploadTotal) {
            take = (size_t)connection->uploadTotal;
        }
        if (take > 0) {
            const PlatStatus writeStatus = uploadWriteChunk(
                connection, 0, connection->headerBuffer + headerBytes, take);
            if (writeStatus != PLAT_OK) {
                abortUploadWithError(connection, writeStatus,
                                     "upload_write_failed",
                                     "Cannot write upload data.");
                return;
            }
            connection->uploadReceived = take;
        }
    }
    connection->headerLength = 0;
    if (connection->uploadReceived >= connection->uploadTotal) {
        finalizeUpload(connection);
    } else {
        connection->state = CONN_UPLOAD;
        connection->lastActivityMs = platNowMs();
    }
}

static void handleUpload(Connection* connection, size_t headerBytes, bool save) {
    if (!connection->request.hasContentLength) {
        sendError(connection, 411, "length_required",
                  "Content-Length is required.");
        return;
    }
    if (connection->request.contentLength < 0) {
        sendError(connection, 400, "invalid_length",
                  "Content-Length is out of range.");
        return;
    }
    if (save) {
        handleSaveUpload(connection, headerBytes);
        return;
    }
    if (!sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid destination path.");
        return;
    }
    if (policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such location.");
        return;
    }
    if (!policyCanWrite(path)) {
        sendError(connection, 403, "write_forbidden",
                  "This location is read-only.");
        return;
    }

    bool overwrite = false;
    bool overwriteValid = true;
    if (!queryBoolParam(&connection->request, "overwrite", &overwrite,
                        &overwriteValid) ||
        !overwriteValid) {
        sendError(connection, 400, "invalid_query",
                  "overwrite must be 0 or 1.");
        return;
    }

    PlatStat destStat;
    PlatStatus destStatus = platStat(path, &destStat);
    bool targetExists = false;
    if (destStatus == PLAT_OK) {
        if (destStat.isDir) {
            sendError(connection, 409, "is_directory",
                      "The destination is a directory.");
            return;
        }
        targetExists = true;
    } else if (destStatus != PLAT_NOT_FOUND) {
        sendPlatError(connection, destStatus, "upload_failed",
                      "Cannot check the destination.");
        return;
    }
    if (targetExists && !overwrite) {
        sendError(connection, 409, "exists",
                  "The destination file already exists.");
        return;
    }

    char parent[POLICY_PATH_MAX];
    policyParent(path, parent, sizeof(parent));
    PlatStat parentStat;
    PlatStatus parentStatus = platStat(parent, &parentStat);
    if (parentStatus != PLAT_OK) {
        if (parentStatus == PLAT_NOT_FOUND) {
            sendError(connection, 404, "parent_not_found",
                      "The destination folder does not exist.");
        } else {
            sendPlatError(connection, parentStatus, "upload_failed",
                          "Cannot check the destination folder.");
        }
        return;
    }
    if (!parentStat.isDir) {
        sendError(connection, 409, "not_directory",
                  "The destination parent is not a folder.");
        return;
    }

    int64_t freeBytes = 0;
    int64_t totalBytes = 0;
    PlatStatus spaceStatus = platSpace(parent, &freeBytes, &totalBytes);
    if (spaceStatus != PLAT_OK) {
        sendErrorJsonRaw(connection, 503, "capacity_unavailable",
                         "Free space is unavailable.",
                         currentFailureRaw(spaceStatus));
        return;
    }
    if (freeBytes < UPLOAD_RESERVE_BYTES ||
        (uint64_t)connection->request.contentLength >
            (uint64_t)(freeBytes - UPLOAD_RESERVE_BYTES)) {
        sendError(connection, 507, "no_space",
                  "Not enough free space (a 64 MiB reserve is kept).");
        return;
    }
    if (g_transferConn != -1) {
        sendError(connection, 503, "busy",
                  "Another transfer is already in progress.");
        return;
    }
    if (!stagingEnsureDir()) {
        sendErrorJsonRaw(connection, 500, "staging_unavailable",
                         "Cannot create the staging directory.",
                         platLastRaw());
        return;
    }
    PlatFile* temp = NULL;
    PlatStatus openStatus = platFileOpenWrite(
        STAGING_TEMP, connection->request.contentLength, &temp);
    if (openStatus != PLAT_OK) {
        sendPlatError(connection, openStatus, "upload_open_failed",
                      "Cannot create the staging file.");
        return;
    }

    g_transferConn = connIndex(connection);
    connection->file = temp;
    connection->uploadInProgress = true;
    connection->uploadTotal = (uint64_t)connection->request.contentLength;
    connection->uploadReceived = 0;
    connection->uploadOverwrite = overwrite;
    connection->uploadTargetExisted = targetExists;
    memcpy(connection->uploadPath, path, strlen(path) + 1);

    const size_t leftover = connection->headerLength > headerBytes
                                ? connection->headerLength - headerBytes
                                : 0;
    if (leftover > 0 && connection->uploadTotal > 0) {
        size_t take = leftover;
        if ((uint64_t)take > connection->uploadTotal) {
            take = (size_t)connection->uploadTotal;
        }
        if (take > 0) {
            PlatStatus writeStatus = platFileWrite(
                connection->file, 0, connection->headerBuffer + headerBytes,
                take);
            if (writeStatus != PLAT_OK) {
                abortUploadWithError(connection, writeStatus,
                                     "upload_write_failed",
                                     "Cannot write upload data.");
                return;
            }
            connection->uploadReceived = take;
        }
    }
    connection->headerLength = 0;
    if (connection->uploadReceived >= connection->uploadTotal) {
        finalizeUpload(connection);
    } else {
        connection->state = CONN_UPLOAD;
        connection->lastActivityMs = platNowMs();
    }
}

static void handleUploadReadable(Connection* connection) {
    if (connection->uploadReceived >= connection->uploadTotal) {
        finalizeUpload(connection);
        return;
    }
    const uint64_t remaining =
        connection->uploadTotal - connection->uploadReceived;
    const size_t want = remaining > IO_BUFFER_BYTES
                            ? IO_BUFFER_BYTES
                            : (size_t)remaining;
    const int got = platRecv(connection->fd, g_ioBuffer, want);
    if (got == -1) {
        return;
    }
    if (got <= 0) {
        uploadCleanup(connection);
        connectionReset(connection);
        return;
    }
    const PlatStatus writeStatus = uploadWriteChunk(
        connection, (int64_t)connection->uploadReceived, g_ioBuffer,
        (size_t)got);
    if (writeStatus != PLAT_OK) {
        abortUploadWithError(connection, writeStatus, "upload_write_failed",
                             "Cannot write upload data.");
        return;
    }
    connection->uploadReceived += (uint64_t)got;
    connection->lastActivityMs = platNowMs();
    if (connection->uploadReceived >= connection->uploadTotal) {
        finalizeUpload(connection);
    }
}

static void handleSaveFolder(Connection* connection) {
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid folder path.");
        return;
    }
    if (!saveCanWritePath(path)) {
        sendError(connection, 403, "write_forbidden",
                  "The save container itself cannot be changed.");
        return;
    }
    PlatStat existing;
    PlatStatus status = saveStat(path, &existing);
    if (status == PLAT_OK) {
        sendError(connection, 409, "exists", "This entry already exists.");
        return;
    }
    if (status != PLAT_NOT_FOUND) {
        sendErrorJsonRaw(connection, statusForPlat(status), "folder_failed",
                         "Cannot check the folder path.", platLastRaw());
        return;
    }
    char parent[POLICY_PATH_MAX];
    policyParent(path, parent, sizeof(parent));
    PlatStat parentStat;
    status = saveStat(parent, &parentStat);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "parent_not_found",
                  "The parent folder does not exist.");
        return;
    }
    if (status != PLAT_OK) {
        sendErrorJsonRaw(connection, statusForPlat(status), "folder_failed",
                         "Cannot check the parent folder.", platLastRaw());
        return;
    }
    if (!parentStat.isDir) {
        sendError(connection, 409, "not_directory",
                  "The parent is not a folder.");
        return;
    }
    status = saveMkdir(path);
    if (status != PLAT_OK) {
        sendErrorJsonRaw(connection, statusForPlat(status), "folder_failed",
                         "Cannot create the folder.", platLastRaw());
        return;
    }
    sendPathJson(connection, 201, "path", path);
}

static void handleFolder(Connection* connection, bool save) {
    if (save) {
        handleSaveFolder(connection);
        return;
    }
    if (!sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid folder path.");
        return;
    }
    if (policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such location.");
        return;
    }
    if (!policyCanWrite(path)) {
        sendError(connection, 403, "write_forbidden",
                  "This location is read-only.");
        return;
    }
    PlatStat existing;
    PlatStatus status = platStat(path, &existing);
    if (status == PLAT_OK) {
        sendError(connection, 409, "exists", "This entry already exists.");
        return;
    }
    if (status != PLAT_NOT_FOUND) {
        sendPlatError(connection, status, "folder_failed",
                      "Cannot check the folder path.");
        return;
    }
    char parent[POLICY_PATH_MAX];
    policyParent(path, parent, sizeof(parent));
    PlatStat parentStat;
    PlatStatus parentStatus = platStat(parent, &parentStat);
    if (parentStatus == PLAT_NOT_FOUND) {
        sendError(connection, 404, "parent_not_found",
                  "The parent folder does not exist.");
        return;
    }
    if (parentStatus != PLAT_OK) {
        sendPlatError(connection, parentStatus, "folder_failed",
                      "Cannot check the parent folder.");
        return;
    }
    if (!parentStat.isDir) {
        sendError(connection, 409, "not_directory",
                  "The parent is not a folder.");
        return;
    }
    status = platMkdir(path);
    if (status != PLAT_OK) {
        sendPlatError(connection, status, "folder_failed",
                      "Cannot create the folder.");
        return;
    }
    sendPathJson(connection, 201, "path", path);
}

// A move changes the parent, a rename changes the basename. Both use a
// single filesystem rename, never a copy followed by a recursive delete.
static void handleSaveRename(Connection* connection, bool move) {
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid source path.");
        return;
    }
    if (!saveCanWritePath(path)) {
        sendError(connection, 403, "write_forbidden",
                  "The save container itself cannot be changed.");
        return;
    }
    char parent[POLICY_PATH_MAX];
    char newName[256];
    const char* name = policyBaseName(path);
    bool found = false;
    if (move) {
        if (!httpQueryGet(connection->request.query, "destination", parent,
                          sizeof(parent), &found) || !found ||
            policyValidatePath(parent) != POLICY_OK) {
            sendError(connection, 400, "invalid_destination",
                      "Missing or invalid destination folder.");
            return;
        }
        if (!saveCanCreateIn(parent)) {
            sendError(connection, 403, "write_forbidden",
                      "The destination is read-only.");
            return;
        }
        if (!saveSameContainer(path, parent)) {
            sendError(connection, 409, "invalid_destination",
                      "Entries cannot move to another save.");
            return;
        }
        if (policyIsSameOrChild(parent, path)) {
            sendError(connection, 409, "invalid_destination",
                      "A folder cannot be moved into itself.");
            return;
        }
    } else {
        if (!httpQueryGet(connection->request.query, "name", newName,
                          sizeof(newName), &found) || !found ||
            policyValidateName(newName) != POLICY_OK) {
            sendError(connection, 400, "invalid_name",
                      "Missing or invalid new name.");
            return;
        }
        name = newName;
        policyParent(path, parent, sizeof(parent));
    }
    char newPath[POLICY_PATH_MAX];
    if (!policyJoin(parent, name, newPath, sizeof(newPath))) {
        sendError(connection, 400, "invalid_name",
                  "The destination path is too long.");
        return;
    }
    if (!saveCanWritePath(newPath)) {
        sendError(connection, 403, "write_forbidden",
                  "That name is reserved or read-only.");
        return;
    }
    if (!saveSameContainer(path, newPath)) {
        sendError(connection, 409, "invalid_destination",
                  "Entries cannot move to another save.");
        return;
    }
    if (move) {
        if (g_transferConn != -1) {
            sendError(connection, 503, "busy",
                      "Wait for the transfer to finish.");
            return;
        }
        PlatStat folder;
        const PlatStatus folderStatus = saveStat(parent, &folder);
        if (folderStatus != PLAT_OK) {
            sendErrorJsonRaw(connection, statusForPlat(folderStatus), "move_failed",
                             "Cannot open the destination folder.", platLastRaw());
            return;
        }
        if (!folder.isDir) {
            sendError(connection, 409, "not_directory",
                      "The destination is not a folder.");
            return;
        }
    }
    const char* failure = move ? "move_failed" : "rename_failed";
    PlatStat sourceStat;
    PlatStatus status = saveStat(path, &sourceStat);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (status != PLAT_OK) {
        sendErrorJsonRaw(connection, statusForPlat(status), failure,
                         "Cannot check the source.", platLastRaw());
        return;
    }
    PlatStat destStat;
    status = saveStat(newPath, &destStat);
    if (status == PLAT_OK) {
        sendError(connection, 409, "exists",
                  "An entry with that name already exists.");
        return;
    }
    if (status != PLAT_NOT_FOUND) {
        sendErrorJsonRaw(connection, statusForPlat(status), failure,
                         "Cannot check the destination.", platLastRaw());
        return;
    }
    status = saveRename(path, newPath);
    if (status != PLAT_OK) {
        sendErrorJsonRaw(connection, statusForPlat(status), failure,
                         move ? "Cannot move the entry." : "Cannot rename the entry.",
                         platLastRaw());
        return;
    }
    sendPathJson(connection, 200, "path", newPath);
}

static void handleRename(Connection* connection, bool move, bool save) {
    if (save) {
        handleSaveRename(connection, move);
        return;
    }
    if (!sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid source path.");
        return;
    }
    if (policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (!policyCanWrite(path)) {
        sendError(connection, 403, "write_forbidden",
                  "This location is read-only.");
        return;
    }
    char parent[POLICY_PATH_MAX];
    char newName[256];
    const char* name = policyBaseName(path);
    bool found = false;
    if (move) {
        if (!httpQueryGet(connection->request.query, "destination", parent,
                          sizeof(parent), &found) || !found ||
            policyValidatePath(parent) != POLICY_OK) {
            sendError(connection, 400, "invalid_destination",
                      "Missing or invalid destination folder.");
            return;
        }
        if (policyIsHidden(parent)) {
            sendError(connection, 404, "not_found", "No such folder.");
            return;
        }
        if (!policyCanCreateIn(parent)) {
            sendError(connection, 403, "write_forbidden",
                      "The destination is read-only.");
            return;
        }
        if (policyIsSameOrChild(parent, path)) {
            sendError(connection, 409, "invalid_destination",
                      "A folder cannot be moved into itself.");
            return;
        }
    } else {
        if (!httpQueryGet(connection->request.query, "name", newName,
                          sizeof(newName), &found) || !found ||
            policyValidateName(newName) != POLICY_OK) {
            sendError(connection, 400, "invalid_name",
                      "Missing or invalid new name.");
            return;
        }
        name = newName;
        policyParent(path, parent, sizeof(parent));
    }
    char newPath[POLICY_PATH_MAX];
    if (!policyJoin(parent, name, newPath, sizeof(newPath))) {
        sendError(connection, 400, "invalid_name",
                  "The destination path is too long.");
        return;
    }
    if (policyIsHidden(newPath) || !policyCanWrite(newPath)) {
        sendError(connection, 403, "write_forbidden",
                  "That name is reserved or read-only.");
        return;
    }
    if (move) {
        if (g_transferConn != -1) {
            sendError(connection, 503, "busy", "Wait for the transfer to finish.");
            return;
        }
        PlatStat folder;
        const PlatStatus folderStatus = platStat(parent, &folder);
        if (folderStatus != PLAT_OK) {
            sendPlatError(connection, folderStatus, "move_failed",
                          "Cannot open the destination folder.");
            return;
        }
        if (!folder.isDir) {
            sendError(connection, 409, "not_directory",
                      "The destination is not a folder.");
            return;
        }
    }
    const char* failure = move ? "move_failed" : "rename_failed";
    PlatStat sourceStat;
    PlatStatus status = platStat(path, &sourceStat);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (status != PLAT_OK) {
        sendPlatError(connection, status, failure, "Cannot check the source.");
        return;
    }
    PlatStat destStat;
    status = platStat(newPath, &destStat);
    if (status == PLAT_OK) {
        sendError(connection, 409, "exists",
                  "An entry with that name already exists.");
        return;
    }
    if (status != PLAT_NOT_FOUND) {
        sendPlatError(connection, status, failure, "Cannot check the destination.");
        return;
    }
    status = platRename(path, newPath);
    if (status != PLAT_OK) {
        sendPlatError(connection, status, failure,
                      move ? "Cannot move the entry." : "Cannot rename the entry.");
        return;
    }
    sendPathJson(connection, 200, "path", newPath);
}

static void handleSaveDelete(Connection* connection) {
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid path.");
        return;
    }
    if (!saveCanWritePath(path)) {
        sendError(connection, 403, "write_forbidden",
                  "The save container itself cannot be deleted.");
        return;
    }
    const PlatStatus status = saveDelete(path);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (status != PLAT_OK) {
        sendErrorJsonRaw(connection, statusForPlat(status), "delete_failed",
                         "Cannot delete the entry.", platLastRaw());
        return;
    }
    sendPathJson(connection, 200, "deleted", path);
}

static void handleDelete(Connection* connection, bool save) {
    if (save) {
        handleSaveDelete(connection);
        return;
    }
    if (!sdEnsureOpen()) {
        sendErrorJsonRaw(connection, 503, "sd_unavailable",
                         "The SD card is not available.", g_sdOpenRc);
        return;
    }
    char path[POLICY_PATH_MAX];
    if (!requirePathParam(&connection->request, path, sizeof(path))) {
        sendError(connection, 400, "invalid_path",
                  "Missing or invalid path.");
        return;
    }
    if (policyIsHidden(path)) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (!policyCanWrite(path)) {
        sendError(connection, 403, "write_forbidden",
                  "This location is read-only or reserved.");
        return;
    }
    PlatStat stat;
    PlatStatus status = platStat(path, &stat);
    if (status == PLAT_NOT_FOUND) {
        sendError(connection, 404, "not_found", "No such entry.");
        return;
    }
    if (status != PLAT_OK) {
        sendPlatError(connection, status, "delete_failed",
                      "Cannot check the entry.");
        return;
    }
    if (stat.isDir) {
        status = platDeleteDirRecursive(path);
    } else {
        status = platDeleteFile(path);
    }
    if (status != PLAT_OK) {
        sendPlatError(connection, status, "delete_failed",
                      "Cannot delete the entry.");
        return;
    }
    sendPathJson(connection, 200, "deleted", path);
}

/* ----- Routing ----- */

enum {
    EP_ROOT = 0,
    EP_INDEX,
    EP_STYLES,
    EP_SCRIPT,
    EP_FAVICON,
    EP_HEALTH,
    EP_VOLUMES,
    EP_SAVE_DIAGNOSTIC,
    EP_LIST,
    EP_DOWNLOAD,
    EP_TEXT,
    EP_UPLOAD,
    EP_LAUNCH,
    EP_FOLDER,
    EP_RENAME,
    EP_MOVE,
    EP_FILE,
    EP_COUNT,
};

typedef struct {
    const char* path;
    const char* method;
} Endpoint;

static const Endpoint g_endpoints[EP_COUNT] = {
    [EP_ROOT] = {"/", "GET"},
    [EP_INDEX] = {"/index.html", "GET"},
    [EP_STYLES] = {"/styles.css", "GET"},
    [EP_SCRIPT] = {"/app.js", "GET"},
    [EP_FAVICON] = {"/favicon.ico", "GET"},
    [EP_HEALTH] = {"/api/health", "GET"},
    [EP_VOLUMES] = {"/api/volumes", "GET"},
    [EP_SAVE_DIAGNOSTIC] = {"/api/saves/diagnostic", "GET"},
    [EP_LIST] = {"/api/list", "GET"},
    [EP_DOWNLOAD] = {"/api/download", "GET"},
    [EP_TEXT] = {"/api/text", "GET"},
    [EP_UPLOAD] = {"/api/upload", "POST"},
    [EP_LAUNCH] = {"/api/launch", "POST"},
    [EP_FOLDER] = {"/api/folder", "POST"},
    [EP_RENAME] = {"/api/rename", "POST"},
    [EP_MOVE] = {"/api/move", "POST"},
    [EP_FILE] = {"/api/file", "DELETE"},
};

static void handleRequest(Connection* connection, size_t headerBytes) {
    g_requests++;
    const HttpRequest* request = &connection->request;
    if (request->chunked) {
        sendError(connection, 400, "chunked_encoding",
                  "Chunked request bodies are not supported.");
        return;
    }
    int index = -1;
    for (int i = 0; i < EP_COUNT; i++) {
        if (strcmp(request->path, g_endpoints[i].path) == 0) {
            index = i;
            break;
        }
    }
    if (index < 0) {
        sendError(connection, 404, "not_found", "No such resource.");
        return;
    }
    if (strcmp(request->method, g_endpoints[index].method) != 0) {
        sendError(connection, 405, "method_not_allowed",
                  "Method not allowed for this resource.");
        return;
    }
    // A missing selector keeps old SD links and the hot reload client working.
    // Never pass a request for a different volume to a legacy SD handler.
    char volume[16];
    bool hasVolume = false;
    if (!httpQueryGet(request->query, "volume", volume, sizeof(volume), &hasVolume)) {
        sendError(connection, 400, "invalid_volume", "Invalid storage location.");
        return;
    }
    Volume vol = VOL_SD;
    // A missing selector keeps old SD links and the hot reload client working.
    bool volumeKnown = !hasVolume;
    if (hasVolume) {
        if (strcmp(volume, "sd") == 0) {
            vol = VOL_SD;
            volumeKnown = true;
        } else if (strcmp(volume, "save") == 0) {
            vol = VOL_SAVE;
            volumeKnown = true;
        } else {
            for (int roVol = 0; roVol < PLAT_ROFS_COUNT; roVol++) {
                if (strcmp(volume, g_roVolumeInfo[roVol].id) == 0) {
                    // Map the PlatRoVolume back to its Volume.
                    vol = (Volume)(VOL_INTERNAL + roVol);
                    volumeKnown = true;
                    break;
                }
            }
        }
    }
    if (!volumeKnown) {
        sendError(connection, 400, "invalid_volume", "Invalid storage location.");
        return;
    }
    const bool save = vol == VOL_SAVE;
    // A read-only filesystem volume refuses every mutating request and the
    // launch path at the volume boundary, before any filesystem call, so no
    // write can reach the partition regardless of the backend handle.
    if (volumeIsRoFs(vol) &&
        (index == EP_UPLOAD || index == EP_FOLDER || index == EP_RENAME ||
         index == EP_MOVE || index == EP_FILE || index == EP_LAUNCH)) {
        sendError(connection, 403, "read_only", "This location is read-only.");
        return;
    }
    if (save) {
        if (index == EP_LAUNCH) {
            sendError(connection, 403, "launch_forbidden",
                      "Launching is only available from the SD card.");
            return;
        }
        if (g_fsInitRc != 0) {
            sendErrorJsonRaw(connection, 503, "fs_unavailable",
                             "Filesystem initialization failed.", g_fsInitRc);
            return;
        }
        if (g_transferConn >= 0 && g_connections[g_transferConn].saveDeadlineMs != 0) {
            sendError(connection, 503, "busy", "A save transfer is in progress.");
            return;
        }
    }
    const bool isUpload = index == EP_UPLOAD;
    if (!isUpload && request->hasContentLength &&
        request->contentLength > 0) {
        sendError(connection, 400, "unexpected_body",
                  "This endpoint takes no request body.");
        return;
    }

    switch (index) {
    case EP_ROOT:
    case EP_INDEX:
        serveAsset(connection, "text/html; charset=utf-8", index_html,
                   index_html_end);
        break;
    case EP_STYLES:
        serveAsset(connection, "text/css; charset=utf-8", styles_css,
                   styles_css_end);
        break;
    case EP_SCRIPT:
        serveAsset(connection, "application/javascript; charset=utf-8",
                   app_js, app_js_end);
        break;
    case EP_FAVICON: {
        HttpBuffer out;
        httpBufInit(&out);
        if (!httpBuildResponse(&out, 204, NULL, NULL, 0)) {
            httpBufFree(&out);
            connectionReset(connection);
            break;
        }
        sendResponse(connection, &out);
        break;
    }
    case EP_HEALTH:
        handleHealth(connection);
        break;
    case EP_VOLUMES:
        handleVolumes(connection);
        break;
    case EP_SAVE_DIAGNOSTIC:
        handleSaveDiagnostic(connection);
        break;
    case EP_LIST:
        handleList(connection, vol);
        break;
    case EP_DOWNLOAD:
    case EP_TEXT:
        handleFileRead(connection, vol, index == EP_TEXT);
        break;
    case EP_UPLOAD:
        handleUpload(connection, headerBytes, save);
        break;
    case EP_LAUNCH:
        handleLaunch(connection);
        break;
    case EP_FOLDER:
        handleFolder(connection, save);
        break;
    case EP_RENAME:
    case EP_MOVE:
        handleRename(connection, index == EP_MOVE, save);
        break;
    case EP_FILE:
        handleDelete(connection, save);
        break;
    default:
        sendError(connection, 404, "not_found", "No such resource.");
        break;
    }
}

/* ----- Connection events ----- */

static void handleReadHeader(Connection* connection) {
    const size_t space =
        sizeof(connection->headerBuffer) - connection->headerLength;
    if (space == 0) {
        sendError(connection, 431, "header_too_large",
                  "Request headers are too large.");
        return;
    }
    const int got = platRecv(connection->fd,
                             connection->headerBuffer +
                                 connection->headerLength,
                             space);
    if (got == -1) {
        return;
    }
    if (got <= 0) {
        connectionReset(connection);
        return;
    }
    connection->headerLength += (size_t)got;
    connection->lastActivityMs = platNowMs();

    size_t headerBytes = 0;
    const HttpParseResult result = httpParseRequest(
        (const char*)connection->headerBuffer, connection->headerLength,
        &connection->request, &headerBytes);
    if (result == HTTP_PARSE_INCOMPLETE) {
        return;
    }
    if (result == HTTP_PARSE_TOO_LARGE) {
        sendError(connection, 431, "header_too_large",
                  "Request headers are too large.");
        return;
    }
    if (result == HTTP_PARSE_BAD_REQUEST) {
        sendError(connection, 400, "bad_request",
                  "Malformed HTTP request.");
        return;
    }
    handleRequest(connection, headerBytes);
}

static void handleSendHeader(Connection* connection) {
    const size_t remaining =
        connection->outgoing.length - connection->outgoingSent;
    if (remaining > 0) {
        const int sent = platSend(connection->fd,
                                  connection->outgoing.data + connection->outgoingSent,
                                  remaining);
        if (sent == -1) {
            return;
        }
        if (sent < 0) {
            connectionReset(connection);
            return;
        }
        connection->outgoingSent += (size_t)sent;
        connection->lastActivityMs = platNowMs();
        if (connection->outgoingSent < connection->outgoing.length) {
            return;
        }
    }
    httpBufFree(&connection->outgoing);
    if (connection->file != NULL || connection->chunkLength > 0) {
        connection->state = CONN_SEND_FILE;
    } else {
        connectionReset(connection);
    }
}

static void handleSendFile(Connection* connection) {
    if (connection->chunkSent < connection->chunkLength) {
        const size_t pending = connection->chunkLength - connection->chunkSent;
        const int sent = platSend(connection->fd, g_ioBuffer + connection->chunkSent,
                                  pending > IO_BUFFER_BYTES ? IO_BUFFER_BYTES : pending);
        if (sent == -1) {
            return;
        }
        if (sent < 0) {
            connectionReset(connection);
            return;
        }
        connection->chunkSent += (size_t)sent;
        connection->lastActivityMs = platNowMs();
        if (connection->chunkSent < connection->chunkLength) {
            return;
        }
    }
    if (connection->file == NULL || connection->fileOffset >= connection->fileSize) {
        connectionReset(connection);
        return;
    }
    const int64_t remaining = connection->fileSize - connection->fileOffset;
    const size_t want = remaining > (int64_t)IO_BUFFER_BYTES
                            ? IO_BUFFER_BYTES
                            : (size_t)remaining;
    size_t got = 0;
    const PlatStatus status = platFileRead(connection->file,
                                           connection->fileOffset, g_ioBuffer,
                                           want, &got);
    if (status != PLAT_OK || got == 0) {
        connectionReset(connection);
        return;
    }
    connection->fileOffset += (int64_t)got;
    connection->chunkLength = got;
    connection->chunkSent = 0;
}

static void initConnection(Connection* connection, int fd, uint64_t now) {
    memset(connection, 0, sizeof(*connection));
    connection->fd = fd;
    connection->launcherFd = -1;
    connection->state = CONN_READ_HEADER;
    connection->lastActivityMs = now;
    httpBufInit(&connection->outgoing);
}

/* ----- Event loop ----- */

typedef struct {
    uint64_t nextSampleMs;
    bool sampled;
    bool watchingEvents;
    uint32_t address;
} NetworkWatch;

static void checkNetwork(NetworkWatch* watch, uint64_t now, bool longPoll) {
    if (!longPoll && now < watch->nextSampleMs) {
        return;
    }
    watch->nextSampleMs = now + NET_SAMPLE_MS;
    const char* reason = longPoll ? "poll gap" : NULL;
    PlatNetSample sample;
    if (platNetSample(&sample)) {
        g_networkWatch = sample.watchingEvents ? "event+ip" : "ip";
        watch->watchingEvents = sample.watchingEvents;
        if (watch->sampled && sample.address != watch->address) {
            reason = sample.address == 0 ? "address lost" : "address acquired";
        } else if (sample.stateChanged) {
            reason = "request event";
        }
        watch->sampled = true;
        watch->address = sample.address;
    } else {
        g_networkWatch = "off";
        watch->watchingEvents = false;
    }
    if (reason == NULL) {
        return;
    }

    // Only the listening socket needs a new bind. Accepted clients own their
    // file handles and keep their usual progress deadlines across a transition.
    if (g_listener >= 0) {
        platClose(g_listener);
        g_listener = -1;
    }
    g_listenAttempted = false;
    g_networkRefreshes++;
    logLine("webfile: listener refresh reason=%s count=%u", reason,
            (unsigned)g_networkRefreshes);
}

int serverRun(uint16_t port, uint32_t fsInitRc) {
    g_port = port;
    g_fsInitRc = fsInitRc;
    g_bootMs = platNowMs();
    NetworkWatch watch = {0};
    bool longPoll = false;
    g_listener = -1;
    g_transferConn = -1;
    g_sdOpenAttempted = false;
    g_netAttempted = false;
    g_listenAttempted = false;
    g_netReady = false;
    logLine("webfile: server start port=%u fs_init_rc=0x%08x",
            (unsigned)port, (unsigned)fsInitRc);
    (void)sdEnsureOpen();

    for (;;) {
        const uint64_t now = platNowMs();
        if (!g_netReady &&
            (!g_netAttempted ||
             now - g_lastNetAttemptMs >= NET_INIT_RETRY_MS)) {
            g_netAttempted = true;
            g_lastNetAttemptMs = now;
            uint32_t raw = 0;
            g_netReady = platNetInit(&raw);
            g_netInitRc = raw;
            if (g_netReady && !g_netReadyLogged) {
                g_netReadyLogged = true;
                logLine("webfile: net ready");
            } else if (!g_netReady && raw != g_loggedNetInitRc) {
                g_loggedNetInitRc = raw;
                logLine("webfile: net init failed rc=0x%08x", (unsigned)raw);
            }
        }
        if (!g_netReady) {
            platSleepMs(200);
            continue;
        }
        checkNetwork(&watch, now, longPoll);
        longPoll = false;
        if (g_listener < 0 &&
            (!g_listenAttempted ||
             now - g_lastListenAttemptMs >= LISTEN_RETRY_MS)) {
            g_listenAttempted = true;
            g_lastListenAttemptMs = now;
            int error = 0;
            int fd = -1;
            // A previous instance can still hold 7777 during development
            // (loader children are independent). Try the next ports so the
            // rebuilt NSO can still be reached; /api/health reports the port.
            for (uint32_t offset = 0; offset < PORT_FALLBACK_COUNT;
                 offset++) {
                const uint32_t candidate = (uint32_t)port + offset;
                if (candidate > 65535u) {
                    break;
                }
                fd = platListen((uint16_t)candidate, &error);
                if (fd >= 0) {
                    g_port = (uint16_t)candidate;
                    break;
                }
            }
            if (fd < 0) {
                g_listenErrno = error;
                g_listenFailures++;
                if (error != g_loggedListenErrno) {
                    g_loggedListenErrno = error;
                    logLine("webfile: listen failed port=%u errno=%d",
                            (unsigned)port, error);
                }
            } else {
                g_listener = fd;
                g_listenErrno = 0;
                g_listenerOpenedMs = now;
                if (g_port != g_loggedListenPort) {
                    g_loggedListenPort = g_port;
                    logLine("webfile: listening port=%u", (unsigned)g_port);
                }
            }
        }

        bool anyConnection = false;
        for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
            if (g_connections[i].state != CONN_FREE) {
                anyConnection = true;
            }
        }
        // Without events, a brief outage can leave the same IP and no POLLERR.
        const uint64_t refreshMs = watch.watchingEvents ? LISTENER_REFRESH_MS
                                                        : UNWATCHED_REFRESH_MS;
        if (g_listener >= 0 && !anyConnection &&
            now - g_listenerOpenedMs >= refreshMs) {
            platClose(g_listener);
            g_listener = -1;
            g_listenAttempted = false;
            continue;
        }
        if (g_listener < 0 && !anyConnection) {
            platSleepMs(200);
            continue;
        }

        struct pollfd fds[2 + MAX_CONNECTIONS];
        memset(fds, 0, sizeof(fds));
        for (size_t i = 0; i < 2 + MAX_CONNECTIONS; i++) {
            fds[i].fd = -1;
            fds[i].events = 0;
            fds[i].revents = 0;
        }
        fds[0].fd = g_listener;
        if (g_listener >= 0) {
            fds[0].events = POLLIN;
        }
        int launchIndex = -1;
        for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
            const Connection* connection = &g_connections[i];
            if (connection->state == CONN_FREE) {
                continue;
            }
            if (connection->state == CONN_LAUNCH) {
                launchIndex = (int)i;
            }
            fds[2 + i].fd = connection->fd;
            fds[2 + i].events =
                connection->state == CONN_READ_HEADER ||
                        connection->state == CONN_UPLOAD
                    ? POLLIN
                    : (connection->state == CONN_LAUNCH ? 0 : POLLOUT);
        }
        if (launchIndex >= 0) {
            const Connection* launch = &g_connections[launchIndex];
            if (launch->launcherFd >= 0) {
                fds[1].fd = launch->launcherFd;
                if (launch->launchStage == LAUNCH_CONNECTING ||
                    launch->launchStage == LAUNCH_SENDING) {
                    fds[1].events = POLLOUT;
                } else if (launch->launchStage == LAUNCH_RECEIVING) {
                    fds[1].events = POLLIN;
                }
            }
        }

        const uint64_t pollStartMs = platNowMs();
        const int timeoutMs = watch.nextSampleMs > pollStartMs
                                  ? (int)(watch.nextSampleMs - pollStartMs)
                                  : 0;
        const int ready = platPoll(fds, 2 + MAX_CONNECTIONS, timeoutMs);
        longPoll = platNowMs() - pollStartMs >= LONG_POLL_MS;
        if (ready < 0) {
            if (g_listener >= 0) {
                platClose(g_listener);
                g_listener = -1;
                g_listenErrno = -1;
                g_listenFailures++;
            }
            for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
                connectionReset(&g_connections[i]);
            }
            platSleepMs(100);
            continue;
        }
        if (ready > 0) {
            if (g_listener >= 0) {
                const short revents = fds[0].revents;
                if ((revents & (POLLERR | POLLNVAL | POLLHUP)) != 0) {
                    platClose(g_listener);
                    g_listener = -1;
                    g_listenErrno = -2;
                    g_listenFailures++;
                } else if ((revents & POLLIN) != 0) {
                    const int client = platAccept(g_listener);
                    if (client < 0) {
                        platClose(g_listener);
                        g_listener = -1;
                        g_listenErrno = -3;
                        g_listenFailures++;
                    } else {
                        int slot = -1;
                        for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
                            if (g_connections[i].state == CONN_FREE) {
                                slot = (int)i;
                                break;
                            }
                        }
                        if (slot < 0) {
                            platClose(client);
                        } else {
                            initConnection(&g_connections[slot], client, platNowMs());
                        }
                    }
                }
            }
            if (launchIndex >= 0 &&
                g_connections[launchIndex].state == CONN_LAUNCH &&
                fds[1].revents != 0) {
                handleLaunchEvent(&g_connections[launchIndex], fds[1].revents);
            }
            for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
                Connection* connection = &g_connections[i];
                if (connection->state == CONN_FREE) {
                    continue;
                }
                const short revents = fds[2 + i].revents;
                if (revents == 0) {
                    continue;
                }
                if ((revents & (POLLERR | POLLNVAL)) != 0) {
                    connectionReset(connection);
                    continue;
                }
                switch (connection->state) {
                case CONN_READ_HEADER:
                    if ((revents & (POLLIN | POLLHUP)) != 0) {
                        handleReadHeader(connection);
                    }
                    break;
                case CONN_UPLOAD:
                    if ((revents & (POLLIN | POLLHUP)) != 0) {
                        handleUploadReadable(connection);
                    }
                    break;
                case CONN_LAUNCH:
                    break;
                case CONN_SEND_HEADER:
                    if ((revents & (POLLOUT | POLLHUP)) != 0) {
                        handleSendHeader(connection);
                    }
                    break;
                case CONN_SEND_FILE:
                    if ((revents & (POLLOUT | POLLHUP)) != 0) {
                        handleSendFile(connection);
                    }
                    break;
                default:
                    connectionReset(connection);
                    break;
                }
            }
        }

        const uint64_t after = platNowMs();
        for (size_t i = 0; i < MAX_CONNECTIONS; i++) {
            Connection* connection = &g_connections[i];
            if (connection->state == CONN_FREE) {
                continue;
            }
            const uint64_t limit =
                connection->state == CONN_READ_HEADER
                    ? READ_TIMEOUT_MS
                    : (connection->state == CONN_LAUNCH ? LAUNCH_TIMEOUT_MS
                                                        : TRANSFER_TIMEOUT_MS);
            if (after - connection->lastActivityMs > limit ||
                (connection->saveDeadlineMs != 0 && after >= connection->saveDeadlineMs)) {
                if (connection->state == CONN_LAUNCH) {
                    launchRelease(connection);
                    sendErrorJsonRaw(connection, 504, "loader_timeout",
                                     "The console loader did not answer.",
                                     0);
                } else {
                    connectionReset(connection);
                }
            }
        }
    }
    return 0;
}
