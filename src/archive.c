#include "archive.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Record layouts follow PKWARE APPNOTE 6.3: each file is a local header, its
 * bytes and a data descriptor, then a central directory closes the archive.
 * The descriptor lets the CRC follow the data, so no file is read twice. */

#define ZIP64_LIMIT 0xffffffffull
#define ZIP_FLAG_DESCRIPTOR 0x0008u
#define ZIP_FLAG_UTF8 0x0800u
#define DOS_DATE_1980_01_01 0x00210000u

typedef struct {
    uint64_t size;
    uint64_t offset; // Of the local header.
    uint32_t path;   // Offset into paths.
    uint32_t crc;
    uint32_t dosTime; // Date in the high half, time in the low half.
    bool isDir;
} Entry;

typedef enum {
    PHASE_HEADER = 0,
    PHASE_DATA,
    PHASE_DESCRIPTOR,
    PHASE_CENTRAL,
    PHASE_END,
    PHASE_DONE,
} Phase;

struct Archive {
    ArchiveSource source;
    Entry* entries;
    size_t count;
    size_t capacity;
    char* paths;
    size_t pathBytes;
    size_t pathCapacity;
    size_t rootSkip;    // Bytes of each path that the ZIP name drops.
    const char* prefix; // Points to prefixStorage, or NULL.
    char prefixStorage[256];
    uint64_t centralOffset;
    uint64_t centralSize;
    uint64_t totalSize;
    Phase phase;
    size_t index;
    uint64_t fileOffset;
    PlatFile* file;
};

static uint32_t g_crcTable[256];

static void crcPrepare(void) {
    if (g_crcTable[1] != 0) {
        return;
    }
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int bit = 0; bit < 8; bit++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
        g_crcTable[i] = c;
    }
}

static uint32_t crcUpdate(uint32_t crc, const uint8_t* bytes, size_t length) {
    crc = ~crc;
    for (size_t i = 0; i < length; i++) {
        crc = g_crcTable[(crc ^ bytes[i]) & 0xffu] ^ (crc >> 8);
    }
    return ~crc;
}

/* ----- Little-endian writers ----- */

static void put16(uint8_t** at, uint32_t value) {
    *(*at)++ = (uint8_t)value;
    *(*at)++ = (uint8_t)(value >> 8);
}

static void put32(uint8_t** at, uint32_t value) {
    put16(at, value & 0xffffu);
    put16(at, value >> 16);
}

static void put64(uint8_t** at, uint64_t value) {
    put32(at, (uint32_t)value);
    put32(at, (uint32_t)(value >> 32));
}

static void putBytes(uint8_t** at, const void* bytes, size_t length) {
    memcpy(*at, bytes, length);
    *at += length;
}

/* ----- Entry names and record sizes ----- */

static const char* entryPath(const Archive* archive, const Entry* entry) {
    return archive->paths + entry->path;
}

// The part of the path kept in the ZIP, empty for the top folder itself.
static const char* relativeName(const Archive* archive, const Entry* entry) {
    const char* path = entryPath(archive, entry);
    return strlen(path) > archive->rootSkip ? path + archive->rootSkip : "";
}

static size_t nameLength(const Archive* archive, const Entry* entry) {
    const size_t relative = strlen(relativeName(archive, entry));
    size_t length = relative;
    if (archive->prefix != NULL) {
        length += strlen(archive->prefix) + (relative != 0 ? 1 : 0);
    }
    return length + (entry->isDir ? 1 : 0);
}

static void putName(uint8_t** at, const Archive* archive, const Entry* entry) {
    const char* relative = relativeName(archive, entry);
    if (archive->prefix != NULL) {
        putBytes(at, archive->prefix, strlen(archive->prefix));
        if (relative[0] != '\0') {
            *(*at)++ = '/';
        }
    }
    putBytes(at, relative, strlen(relative));
    if (entry->isDir) {
        *(*at)++ = '/';
    }
}

static bool sizeNeedsZip64(const Entry* entry) {
    return entry->size >= ZIP64_LIMIT;
}

static size_t headerSize(const Archive* archive, const Entry* entry) {
    return 30 + nameLength(archive, entry) + (sizeNeedsZip64(entry) ? 20 : 0);
}

static size_t descriptorSize(const Entry* entry) {
    if (entry->isDir) {
        return 0;
    }
    return sizeNeedsZip64(entry) ? 24 : 16;
}

static size_t centralExtraSize(const Entry* entry) {
    const size_t fields = (sizeNeedsZip64(entry) ? 2u : 0u) +
                          (entry->offset >= ZIP64_LIMIT ? 1u : 0u);
    return fields != 0 ? 4 + fields * 8 : 0;
}

static size_t centralEntrySize(const Archive* archive, const Entry* entry) {
    return 46 + nameLength(archive, entry) + centralExtraSize(entry);
}

static bool endNeedsZip64(const Archive* archive) {
    return archive->centralOffset >= ZIP64_LIMIT ||
           archive->centralSize >= ZIP64_LIMIT || archive->count >= 0xffffu;
}

static size_t endSize(const Archive* archive) {
    return endNeedsZip64(archive) ? 56 + 20 + 22 : 22;
}

/* ----- Records ----- */

static void putHeader(uint8_t** at, const Archive* archive, const Entry* entry) {
    const bool zip64 = sizeNeedsZip64(entry);
    put32(at, 0x04034b50u);
    put16(at, zip64 ? 45 : 20);
    put16(at, ZIP_FLAG_UTF8 | (entry->isDir ? 0 : ZIP_FLAG_DESCRIPTOR));
    put16(at, 0); // Stored.
    put32(at, entry->dosTime);
    put32(at, 0); // CRC, in the descriptor.
    put32(at, zip64 ? 0xffffffffu : 0);
    put32(at, zip64 ? 0xffffffffu : 0);
    put16(at, (uint32_t)nameLength(archive, entry));
    put16(at, zip64 ? 20 : 0);
    putName(at, archive, entry);
    if (zip64) {
        // Announces 8-byte sizes in the descriptor.
        put16(at, 1);
        put16(at, 16);
        put64(at, 0);
        put64(at, 0);
    }
}

static void putDescriptor(uint8_t** at, const Entry* entry) {
    put32(at, 0x08074b50u);
    put32(at, entry->crc);
    if (sizeNeedsZip64(entry)) {
        put64(at, entry->size);
        put64(at, entry->size);
    } else {
        put32(at, (uint32_t)entry->size);
        put32(at, (uint32_t)entry->size);
    }
}

static void putCentralEntry(uint8_t** at, const Archive* archive, const Entry* entry) {
    const bool bigSize = sizeNeedsZip64(entry);
    const bool bigOffset = entry->offset >= ZIP64_LIMIT;
    const size_t extra = centralExtraSize(entry);
    put32(at, 0x02014b50u);
    put16(at, 45); // Made by.
    put16(at, extra != 0 ? 45 : 20);
    put16(at, ZIP_FLAG_UTF8 | (entry->isDir ? 0 : ZIP_FLAG_DESCRIPTOR));
    put16(at, 0);
    put32(at, entry->dosTime);
    put32(at, entry->crc);
    put32(at, bigSize ? 0xffffffffu : (uint32_t)entry->size);
    put32(at, bigSize ? 0xffffffffu : (uint32_t)entry->size);
    put16(at, (uint32_t)nameLength(archive, entry));
    put16(at, (uint32_t)extra);
    put16(at, 0); // Comment.
    put16(at, 0); // Disk.
    put16(at, 0); // Internal attributes.
    put32(at, entry->isDir ? 0x10u : 0); // MS-DOS directory attribute.
    put32(at, bigOffset ? 0xffffffffu : (uint32_t)entry->offset);
    putName(at, archive, entry);
    if (extra != 0) {
        put16(at, 1);
        put16(at, (uint32_t)extra - 4);
        if (bigSize) {
            put64(at, entry->size);
            put64(at, entry->size);
        }
        if (bigOffset) {
            put64(at, entry->offset);
        }
    }
}

static void putEnd(uint8_t** at, const Archive* archive) {
    const uint64_t count = archive->count;
    if (endNeedsZip64(archive)) {
        put32(at, 0x06064b50u);
        put64(at, 44);
        put16(at, 45);
        put16(at, 45);
        put32(at, 0);
        put32(at, 0);
        put64(at, count);
        put64(at, count);
        put64(at, archive->centralSize);
        put64(at, archive->centralOffset);
        put32(at, 0x07064b50u);
        put32(at, 0);
        put64(at, archive->centralOffset + archive->centralSize);
        put32(at, 1);
    }
    put32(at, 0x06054b50u);
    put16(at, 0);
    put16(at, 0);
    put16(at, count >= 0xffffu ? 0xffffu : (uint32_t)count);
    put16(at, count >= 0xffffu ? 0xffffu : (uint32_t)count);
    put32(at, archive->centralSize >= ZIP64_LIMIT ? 0xffffffffu
                                                  : (uint32_t)archive->centralSize);
    put32(at, archive->centralOffset >= ZIP64_LIMIT ? 0xffffffffu
                                                    : (uint32_t)archive->centralOffset);
    put16(at, 0);
}

/* ----- Tree walk ----- */

static uint32_t dosTimeFrom(int64_t seconds) {
    const time_t when = (time_t)seconds;
    struct tm utc;
    if (seconds < 0 || gmtime_r(&when, &utc) == NULL || utc.tm_year < 80 ||
        utc.tm_year > 207) {
        return DOS_DATE_1980_01_01;
    }
    const uint32_t date = ((uint32_t)(utc.tm_year - 80) << 9) |
                          ((uint32_t)(utc.tm_mon + 1) << 5) | (uint32_t)utc.tm_mday;
    const uint32_t time = ((uint32_t)utc.tm_hour << 11) |
                          ((uint32_t)utc.tm_min << 5) | (uint32_t)(utc.tm_sec / 2);
    return (date << 16) | time;
}

static ArchiveError addEntry(Archive* archive, const char* path, bool isDir,
                             uint64_t size) {
    const size_t bytes = strlen(path) + 1;
    if (archive->count == ARCHIVE_MAX_ENTRIES ||
        archive->pathBytes + bytes > ARCHIVE_MAX_PATH_BYTES) {
        return ARCHIVE_TOO_LARGE;
    }
    if (archive->count == archive->capacity) {
        const size_t capacity = archive->capacity != 0 ? archive->capacity * 2 : 64;
        Entry* entries = realloc(archive->entries, capacity * sizeof(*entries));
        if (entries == NULL) {
            return ARCHIVE_NO_MEMORY;
        }
        archive->entries = entries;
        archive->capacity = capacity;
    }
    while (archive->pathBytes + bytes > archive->pathCapacity) {
        const size_t capacity = archive->pathCapacity != 0 ? archive->pathCapacity * 2 : 4096;
        char* paths = realloc(archive->paths, capacity);
        if (paths == NULL) {
            return ARCHIVE_NO_MEMORY;
        }
        archive->paths = paths;
        archive->pathCapacity = capacity;
    }
    const int64_t modified = archive->source.modified != NULL
        ? archive->source.modified(archive->source.context, path)
        : -1;
    archive->entries[archive->count++] = (Entry){
        .size = isDir ? 0 : size,
        .path = (uint32_t)archive->pathBytes,
        .dosTime = dosTimeFrom(modified),
        .isDir = isDir,
    };
    memcpy(archive->paths + archive->pathBytes, path, bytes);
    archive->pathBytes += bytes;
    return ARCHIVE_OK;
}

typedef struct {
    Archive* archive;
    const char* dir;
    size_t firstChild;
    ArchiveError error;
    char* failedPath;
} Walk;

static bool visitChild(const char* name, bool isDir, int64_t size, void* context) {
    Walk* walk = context;
    Archive* archive = walk->archive;
    // The virtual save levels keep calling after the visitor returns false.
    if (walk->error != ARCHIVE_OK) {
        return false;
    }
    char path[POLICY_PATH_MAX];
    if (!policyJoin(walk->dir, name, path, sizeof(path))) {
        // Leaving it out would hand over an incomplete copy without saying so.
        memcpy(walk->failedPath, walk->dir, strlen(walk->dir) + 1);
        walk->error = ARCHIVE_BAD_NAME;
        return false;
    }
    if (archive->source.include != NULL &&
        !archive->source.include(archive->source.context, path)) {
        return true;
    }
    if (isDir) {
        // The save index names a game once per profile.
        for (size_t i = walk->firstChild; i < archive->count; i++) {
            if (archive->entries[i].isDir &&
                strcmp(entryPath(archive, &archive->entries[i]), path) == 0) {
                return true;
            }
        }
    } else if (size < 0) {
        memcpy(walk->failedPath, path, strlen(path) + 1);
        walk->error = ARCHIVE_BAD_NAME;
        return false;
    }
    walk->error = addEntry(archive, path, isDir, (uint64_t)size);
    if (walk->error != ARCHIVE_OK) {
        memcpy(walk->failedPath, walk->dir, strlen(walk->dir) + 1);
        return false;
    }
    return true;
}

// Lists one directory and appends its children. The entry array doubles as the
// queue of directories still to list, so the walk needs no recursion.
static ArchiveError listInto(Archive* archive, const char* dir,
                             PlatStatus* outStatus, char* failedPath) {
    // addEntry may move the path storage that dir points into.
    char current[POLICY_PATH_MAX];
    const size_t length = strlen(dir);
    if (length >= sizeof(current)) {
        return ARCHIVE_BAD_NAME;
    }
    memcpy(current, dir, length + 1);
    Walk walk = {
        .archive = archive,
        .dir = current,
        .firstChild = archive->count,
        .failedPath = failedPath,
    };
    const PlatStatus status = archive->source.list(archive->source.context,
                                                   current, visitChild, &walk);
    if (walk.error != ARCHIVE_OK) {
        return walk.error;
    }
    if (status != PLAT_OK) {
        *outStatus = status;
        memcpy(failedPath, current, length + 1);
        return ARCHIVE_SOURCE_FAILED;
    }
    return ARCHIVE_OK;
}

static void computeLayout(Archive* archive) {
    uint64_t offset = 0;
    for (size_t i = 0; i < archive->count; i++) {
        Entry* entry = &archive->entries[i];
        entry->offset = offset;
        offset += headerSize(archive, entry) + entry->size + descriptorSize(entry);
    }
    archive->centralOffset = offset;
    for (size_t i = 0; i < archive->count; i++) {
        archive->centralSize += centralEntrySize(archive, &archive->entries[i]);
    }
    archive->totalSize = offset + archive->centralSize + endSize(archive);
}

ArchiveError archiveOpen(const ArchiveSource* source, const char* root,
                         const char* prefix, Archive** out,
                         PlatStatus* outStatus, char* failedPath) {
    *out = NULL;
    *outStatus = PLAT_OK;
    failedPath[0] = '\0';
    Archive* archive = calloc(1, sizeof(*archive));
    if (archive == NULL) {
        return ARCHIVE_NO_MEMORY;
    }
    crcPrepare();
    archive->source = *source;
    archive->rootSkip = strcmp(root, "/") == 0 ? 1 : strlen(root) + 1;

    ArchiveError error = ARCHIVE_OK;
    if (prefix != NULL) {
        const size_t length = strlen(prefix);
        if (length >= sizeof(archive->prefixStorage)) {
            error = ARCHIVE_BAD_NAME;
        } else {
            memcpy(archive->prefixStorage, prefix, length + 1);
            archive->prefix = archive->prefixStorage;
            // Its own entry keeps an empty folder in the ZIP.
            error = addEntry(archive, root, true, 0);
        }
    }
    if (error == ARCHIVE_OK) {
        error = listInto(archive, root, outStatus, failedPath);
    }
    for (size_t i = prefix != NULL ? 1 : 0;
         error == ARCHIVE_OK && i < archive->count; i++) {
        if (archive->entries[i].isDir) {
            error = listInto(archive, entryPath(archive, &archive->entries[i]),
                             outStatus, failedPath);
        }
    }
    if (error != ARCHIVE_OK) {
        archiveClose(archive);
        return error;
    }
    computeLayout(archive);
    archive->phase = archive->count != 0 ? PHASE_HEADER : PHASE_END;
    *out = archive;
    return ARCHIVE_OK;
}

uint64_t archiveSize(const Archive* archive) {
    return archive->totalSize;
}

/* ----- Streaming ----- */

static void nextEntry(Archive* archive) {
    archive->index++;
    archive->phase = PHASE_HEADER;
    if (archive->index == archive->count) {
        archive->index = 0;
        archive->phase = PHASE_CENTRAL;
    }
}

// Appends up to room bytes of the current file.
static PlatStatus readData(Archive* archive, uint8_t* at, size_t room,
                           size_t* outLength) {
    Entry* entry = &archive->entries[archive->index];
    const uint64_t left = entry->size - archive->fileOffset;
    const size_t want = left < room ? (size_t)left : room;
    size_t got = 0;
    const PlatStatus status = platFileRead(archive->file, (int64_t)archive->fileOffset,
                                           at, want, &got);
    if (status != PLAT_OK) {
        return status;
    }
    if (got == 0 || got > want) {
        return PLAT_IO_ERROR;
    }
    entry->crc = crcUpdate(entry->crc, at, got);
    archive->fileOffset += got;
    *outLength = got;
    return PLAT_OK;
}

PlatStatus archiveRead(Archive* archive, uint8_t* buffer, size_t capacity,
                       size_t* outLength) {
    *outLength = 0;
    if (capacity < ARCHIVE_MIN_BUFFER) {
        return PLAT_INVALID;
    }
    uint8_t* at = buffer;
    bool readDone = false;
    bool openDone = false;
    // Every record is shorter than ARCHIVE_MIN_BUFFER.
    while ((size_t)(buffer + capacity - at) >= ARCHIVE_MIN_BUFFER &&
           archive->phase != PHASE_DONE) {
        Entry* entry = archive->index < archive->count
                           ? &archive->entries[archive->index]
                           : NULL;
        switch (archive->phase) {
        case PHASE_HEADER:
            if (!entry->isDir) {
                // Opening a save file mounts its save. Bound the work per call.
                if (openDone) {
                    *outLength = (size_t)(at - buffer);
                    return PLAT_OK;
                }
                openDone = true;
                const PlatStatus status = archive->source.open(
                    archive->source.context, entryPath(archive, entry), &archive->file);
                if (status != PLAT_OK) {
                    return status;
                }
            }
            putHeader(&at, archive, entry);
            archive->fileOffset = 0;
            if (entry->isDir) {
                nextEntry(archive);
            } else {
                archive->phase = PHASE_DATA;
            }
            break;
        case PHASE_DATA:
            if (archive->fileOffset == entry->size) {
                const PlatStatus status = platFileClose(archive->file);
                archive->file = NULL;
                if (status != PLAT_OK) {
                    return status;
                }
                archive->phase = PHASE_DESCRIPTOR;
            } else if (readDone) {
                // One block per call keeps the event loop responsive.
                *outLength = (size_t)(at - buffer);
                return PLAT_OK;
            } else {
                size_t got = 0;
                const PlatStatus status = readData(
                    archive, at, (size_t)(buffer + capacity - at), &got);
                if (status != PLAT_OK) {
                    return status;
                }
                at += got;
                readDone = true;
            }
            break;
        case PHASE_DESCRIPTOR:
            putDescriptor(&at, entry);
            nextEntry(archive);
            break;
        case PHASE_CENTRAL:
            putCentralEntry(&at, archive, entry);
            if (++archive->index == archive->count) {
                archive->phase = PHASE_END;
            }
            break;
        case PHASE_END:
            putEnd(&at, archive);
            archive->phase = PHASE_DONE;
            break;
        case PHASE_DONE:
            break;
        }
    }
    *outLength = (size_t)(at - buffer);
    return PLAT_OK;
}

void archiveClose(Archive* archive) {
    if (archive == NULL) {
        return;
    }
    if (archive->file != NULL) {
        (void)platFileClose(archive->file);
    }
    free(archive->entries);
    free(archive->paths);
    free(archive);
}
