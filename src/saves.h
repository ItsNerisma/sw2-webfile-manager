#pragma once

#include "platform.h"

typedef struct {
    unsigned scanned;
    unsigned count;
    bool truncated;
    uint32_t openResult;
    uint32_t readResult;
} SaveScan;

typedef void (*SaveVisitor)(const PlatSaveInfo* info, unsigned index, void* context);
PlatStatus saveEnumerate(unsigned limit, SaveVisitor visit, void* context,
                         SaveScan* scan);

// Paths are validated before lookup. Only the first two levels are virtual.
PlatStatus saveList(const char* path, PlatDirVisitor visit, void* context,
                    bool* truncated);
PlatStatus saveOpenRead(const char* path, PlatFile** out, int64_t* size);
PlatStatus saveStat(const char* path, PlatStat* out);

// Container levels (/<applicationId>/<profileId>) belong to Horizon and cannot
// be renamed or deleted. Writes are limited to entries below them.
bool saveCanCreateIn(const char* path);
bool saveCanWritePath(const char* path);
bool saveCanDownload(const char* path);
bool saveSameContainer(const char* first, const char* second);

PlatStatus saveMkdir(const char* path);
PlatStatus saveDelete(const char* path);
PlatStatus saveRename(const char* from, const char* to);

// Uploads stream into a temporary entry inside the save, then swap and commit.
// saveUploadFinish releases the upload on every outcome. saveUploadAbort
// discards the temporary entry without committing the destination.
typedef struct SaveUpload SaveUpload;
PlatStatus saveUploadOpen(const char* path, bool overwrite, int64_t size,
                          SaveUpload** out, bool* outReplaced);
PlatStatus saveUploadWrite(SaveUpload* upload, int64_t offset,
                           const void* buffer, size_t length);
PlatStatus saveUploadFinish(SaveUpload* upload);
void saveUploadAbort(SaveUpload* upload);
