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

PlatStatus platStat(const char* path, PlatStat* out);
PlatFileTimes platFileTimes(const char* path);

// Visits directory entries in backend order. visit returns false to stop the
// walk early; that is not an error.
PlatStatus platDirVisit(const char* path,
                        bool (*visit)(const char* name, bool isDir,
                                      int64_t size, void* context),
                        void* context);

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

uint64_t platNowMs(void);
void platSleepMs(uint32_t ms);

// Network. platRecv/platSend return the byte count, 0 for peer close on recv,
// -1 when the call would block, and -2 on error.
bool platNetInit(uint32_t* outRaw);
void platNetExit(void);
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
