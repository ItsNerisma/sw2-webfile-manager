#pragma once

#include <stdbool.h>
#include <stddef.h>

// Longest accepted canonical path, including the leading slash and the NUL.
// Kept well below the console FS limit (0x301) and the HTTP query buffer.
#define POLICY_PATH_MAX 512

typedef enum {
    POLICY_OK = 0,
    POLICY_ERR_NOT_ABSOLUTE,
    POLICY_ERR_EMPTY_COMPONENT,
    POLICY_ERR_DOT_COMPONENT,
    POLICY_ERR_INVALID_CHAR,
    POLICY_ERR_TRAILING_DOT_SPACE,
    POLICY_ERR_TOO_LONG,
    POLICY_ERR_INVALID_NAME,
} PolicyError;

// Validates an SD-relative path ("/" is the card root). Rejects empty
// components, "." and "..", backslashes, control characters, trailing dots
// or spaces (which alias on FAT), and over-long components.
PolicyError policyValidatePath(const char* path);

// Validates a single directory entry name against the same character rules.
PolicyError policyValidateName(const char* name);

// Joins a validated directory path and a single validated name into out.
// Returns false when the name is invalid or the result would not fit.
bool policyJoin(const char* dir, const char* name, char* out, size_t cap);

// Compares validated paths on component boundaries, ignoring ASCII case.
bool policyIsSameOrChild(const char* path, const char* ancestor);

// Writes the parent directory of path into out ("/a/b" -> "/a", "/a" -> "/").
void policyParent(const char* path, char* out, size_t cap);

// Returns the final component of path, or "" for the root.
const char* policyBaseName(const char* path);

// Root-level names that the loader itself reads; never writable whether they
// currently exist or not.
bool policyIsProtectedRootName(const char* name);

// Hidden paths are the server staging directory and console-managed Nintendo
// data other than the Album folder. Callers treat hidden entries as absent.
bool policyIsHidden(const char* path);

// True when writes, deletes, folder creation and renames are allowed there.
bool policyCanWrite(const char* path);

// True when the path may be read as raw bytes. Nintendo content stays
// browse-only until its container format has been reviewed.
bool policyCanDownload(const char* path);

// A readable candidate for text preview. Check the content only on open.
bool policyCanViewText(const char* path);

// True when the path is a readable .nso file the loader can receive.
bool policyCanLaunchNso(const char* path);

// True when entries may be created directly inside dir; root is special
// because creating "/nso" is allowed even though "/" itself is read-only.
bool policyCanCreateIn(const char* dir);
