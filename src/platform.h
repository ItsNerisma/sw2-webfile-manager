#pragma once

#include <poll.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    PLAT_OK = 0,
    PLAT_NOT_FOUND,
    PLAT_EXISTS,
    PLAT_NOT_DIR,
    PLAT_IS_DIR,
    PLAT_NO_SPACE,
    PLAT_DENIED,
    PLAT_UNAVAILABLE,
    PLAT_INVALID,
    PLAT_IO_ERROR,
} PlatStatus;

typedef struct {
    bool isDir;
    int64_t size;
} PlatStat;

// POSIX seconds. A negative value means the filesystem didn't report that date.
typedef struct {
    int64_t created;
    int64_t modified;
    int64_t accessed;
} PlatFileTimes;

typedef struct PlatFile PlatFile;

// Filesystem lifecycle. Initialization results are Result codes on the
// console and 0 on the host; the last failing call's raw code stays readable
// through platLastRaw() for diagnostics.
bool platFsInit(uint32_t* outRaw);
void platFsExit(void);

bool platSdOpen(uint32_t* outRaw);
void platSdClose(void);
bool platSdIsOpen(void);

// Reports whether a card is physically detected when the backend can tell.
// Returns false when the query itself is unavailable.
bool platSdInserted(bool* outInserted, uint32_t* outRaw);

uint32_t platLastRaw(void);

typedef struct PlatSaveReader PlatSaveReader;

// Save data types the browser handles, matching FsSaveDataType numeric values
// so the console backend can pass them straight into a save-data attribute.
// Account saves are per-user and read-write; the others are per-application
// and exposed read-only (they hold opaque application data).
enum {
    PLAT_SAVE_ACCOUNT = 1,
    PLAT_SAVE_BCAT    = 2,
    PLAT_SAVE_DEVICE  = 3,
    PLAT_SAVE_CACHE   = 5,
};

typedef struct {
    bool primaryUserAccount;
    uint8_t saveType;       // One of PLAT_SAVE_*.
    uint64_t saveDataId;
    uint64_t applicationId;
    uint64_t uid[2];        // Zero for every non-Account type.
    uint64_t imageBytes;
    uint16_t index;         // SaveDataIndex; distinguishes Cache storages.
} PlatSaveInfo;

// Metadata only. A successful read with count == 0 ends the enumeration.
#define PLAT_SAVE_BATCH 8
// Opens an Account enumeration (primary, User space). Kept for the diagnostic.
PlatStatus platSaveReaderOpen(PlatSaveReader** out);
// Opens an enumeration filtered to one PLAT_SAVE_* type in User space.
PlatStatus platSaveReaderOpenType(PlatSaveReader** out, uint8_t saveType);
PlatStatus platSaveReaderRead(PlatSaveReader* reader,
                              PlatSaveInfo entries[PLAT_SAVE_BATCH], size_t* count);
void platSaveReaderClose(PlatSaveReader* reader);

PlatStatus platStat(const char* path, PlatStat* out);
PlatFileTimes platFileTimes(const char* path);

// Returning false stops the directory walk without reporting an error.
typedef bool (*PlatDirVisitor)(const char* name, bool isDir, int64_t size,
                               void* context);
PlatStatus platDirVisit(const char* path, PlatDirVisitor visit, void* context);

// Only pass freshly enumerated primary Account saves. A directory walk owns
// its mount until it returns. A file keeps its mount until platFileClose.
PlatStatus platSaveDirVisit(const PlatSaveInfo* info, const char* path,
                            PlatDirVisitor visit, void* context);
PlatStatus platSaveOpenRead(const PlatSaveInfo* info, const char* path,
                            PlatFile** out, int64_t* size);
PlatStatus platSaveStat(const PlatSaveInfo* info, const char* path,
                        PlatStat* out);

// A read-write save mount belongs to one session. Changes are visible to the
// save filesystem only after platSaveSessionCommit succeeds; closing without
// committing does not report success. Commit always releases the session.
typedef struct PlatSaveSession PlatSaveSession;
PlatStatus platSaveSessionOpen(const PlatSaveInfo* info, PlatSaveSession** out);
PlatStatus platSaveSessionStat(PlatSaveSession* session, const char* path,
                               PlatStat* out);
PlatStatus platSaveSessionSpace(PlatSaveSession* session, int64_t* outFree);
PlatStatus platSaveSessionCreateFile(PlatSaveSession* session, const char* path,
                                     int64_t size, PlatFile** out);
PlatStatus platSaveSessionMkdir(PlatSaveSession* session, const char* path);
PlatStatus platSaveSessionDelete(PlatSaveSession* session, const char* path);
PlatStatus platSaveSessionRename(PlatSaveSession* session, const char* from,
                                 const char* to);
PlatStatus platSaveSessionCommit(PlatSaveSession* session);
void platSaveSessionClose(PlatSaveSession* session);

// Read-only filesystem volumes the console exposes to a loader child. Each owns
// one private FsFileSystem handle and offers browse, stat, read and capacity
// only: no create, write, delete, rename, flush or commit path is reachable, so
// a raw write to NAND-managed data cannot originate here. A handle, once open,
// lives until platFsExit and is never lent to another provider. Reading these
// is a measured-safe operation (loader research FSDUMP-01/03/05); console
// qualification of these opens from this NSO is still pending.
typedef enum {
    PLAT_ROFS_USER = 0,       // FsBisPartitionId_User (30): the USER partition.
    PLAT_ROFS_SYSTEM,         // FsBisPartitionId_System (31): the System partition.
    PLAT_ROFS_CONTENT_SYSTEM, // FsContentStorageId_System (0): system NCA storage.
    PLAT_ROFS_CONTENT_USER,   // FsContentStorageId_User (1): user NCA storage.
    PLAT_ROFS_COUNT,
} PlatRoVolume;

bool platRoOpen(PlatRoVolume vol, uint32_t* outRaw);
bool platRoIsOpen(PlatRoVolume vol);
PlatStatus platRoStat(PlatRoVolume vol, const char* path, PlatStat* out);
PlatStatus platRoDirVisit(PlatRoVolume vol, const char* path,
                          PlatDirVisitor visit, void* context);
PlatStatus platRoOpenRead(PlatRoVolume vol, const char* path, PlatFile** out);
PlatStatus platRoSpace(PlatRoVolume vol, const char* path, int64_t* outFree,
                       int64_t* outTotal);

PlatStatus platFileOpenRead(const char* path, PlatFile** out);
// Creates (or replaces) path with a preallocated size when the backend needs
// one before writing. The final size is whatever was written.
PlatStatus platFileOpenWrite(const char* path, int64_t size, PlatFile** out);
PlatStatus platFileRead(PlatFile* file, int64_t offset, void* buffer,
                        size_t length, size_t* outRead);
PlatStatus platFileWrite(PlatFile* file, int64_t offset, const void* buffer,
                         size_t length);
PlatStatus platFileClose(PlatFile* file);

PlatStatus platMkdir(const char* path);
PlatStatus platDeleteFile(const char* path);
PlatStatus platDeleteDirRecursive(const char* path);
PlatStatus platRename(const char* from, const char* to);
PlatStatus platSpace(const char* path, int64_t* outFree, int64_t* outTotal);

// Zero means the loader PID could not be determined.
uint32_t platProcessId(void);
uint64_t platNowMs(void);
void platSleepMs(uint32_t ms);

// Network. platRecv/platSend return the byte count, 0 for peer close on recv,
// -1 when the call would block, and -2 on error.
bool platNetInit(uint32_t* outRaw);
void platNetExit(void);

// A state event can survive a disconnect/reconnect to the same IPv4 address.
// Zero means no address was readable. Monitoring is optional, even with BSD up.
typedef struct {
    uint32_t address;
    bool stateChanged;
    bool watchingEvents;
} PlatNetSample;

bool platNetSample(PlatNetSample* out);
int platListen(uint16_t port, int* outErrno);
void platClose(int fd);
int platAccept(int listenFd);
int platPoll(struct pollfd* fds, size_t count, int timeoutMs);
int platRecv(int fd, void* buffer, size_t length);
int platSend(int fd, const void* buffer, size_t length);

// Starts a non-blocking TCP connection to 127.0.0.1:port. Returns a socket
// descriptor when the connect is in progress or already complete, -1 on an
// immediate failure. *outConnected is true when the link is already up.
int platConnect(uint16_t port, bool* outConnected, int* outErrno);

// Returns the pending socket error and clears it; 0 means connected.
int platSocketError(int fd);
