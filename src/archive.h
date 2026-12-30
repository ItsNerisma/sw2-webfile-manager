#pragma once

#include "platform.h"
#include "policy.h"

#define ARCHIVE_MAX_ENTRIES 4096u
#define ARCHIVE_MAX_PATH_BYTES (256u * 1024u)
// archiveRead needs this much room to fit any single ZIP record.
#define ARCHIVE_MIN_BUFFER 2048u

// A folder served as a ZIP that is produced while it is sent. Files are stored
// uncompressed, so the exact size is known before the first byte. Nothing is
// written to storage.
typedef struct Archive Archive;

typedef struct {
    // Visits the immediate children of dir.
    PlatStatus (*list)(void* context, const char* dir, PlatDirVisitor visit,
                       void* visitContext);
    PlatStatus (*open)(void* context, const char* path, PlatFile** out);
    // Returns false for entries to leave out. NULL keeps everything.
    bool (*include)(void* context, const char* path);
    // POSIX seconds, negative when unknown. NULL when the source has no dates.
    int64_t (*modified)(void* context, const char* path);
    void* context;
} ArchiveSource;

typedef enum {
    ARCHIVE_OK = 0,
    ARCHIVE_TOO_LARGE,     // Over ARCHIVE_MAX_ENTRIES or ARCHIVE_MAX_PATH_BYTES.
    ARCHIVE_BAD_NAME,      // An entry the server cannot address.
    ARCHIVE_SOURCE_FAILED, // A directory could not be listed; see outStatus.
    ARCHIVE_NO_MEMORY,
} ArchiveError;

// Lists the whole tree under root before returning, so a download either
// covers every included entry or does not start. prefix names the top folder
// inside the ZIP; NULL puts the children of root at the top level.
// On failure, failedPath (POLICY_PATH_MAX bytes) holds the directory or entry
// that stopped the walk. The source is copied; its context must outlive the
// archive.
ArchiveError archiveOpen(const ArchiveSource* source, const char* root,
                         const char* prefix, Archive** out,
                         PlatStatus* outStatus, char* failedPath);

// Total length of the ZIP in bytes.
uint64_t archiveSize(const Archive* archive);

// Copies the next bytes of the ZIP into buffer, opening at most one file and
// reading at most one block.
// capacity must be at least ARCHIVE_MIN_BUFFER. *outLength is 0 once the ZIP is
// complete. An error means a file could not be read in full, or became shorter
// after it was listed.
PlatStatus archiveRead(Archive* archive, uint8_t* buffer, size_t capacity,
                       size_t* outLength);

void archiveClose(Archive* archive);
