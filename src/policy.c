#include "policy.h"

#include <string.h>

static char asciiLower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static bool asciiEqualFoldN(const char* a, size_t aLen, const char* b) {
    const size_t bLen = strlen(b);
    if (aLen != bLen) {
        return false;
    }
    for (size_t i = 0; i < aLen; i++) {
        if (asciiLower(a[i]) != asciiLower(b[i])) {
            return false;
        }
    }
    return true;
}

static PolicyError validateComponent(const char* name, size_t length) {
    if (length == 0) {
        return POLICY_ERR_EMPTY_COMPONENT;
    }
    if (length > 255) {
        return POLICY_ERR_TOO_LONG;
    }
    if ((length == 1 && name[0] == '.') ||
        (length == 2 && name[0] == '.' && name[1] == '.')) {
        return POLICY_ERR_DOT_COMPONENT;
    }
    for (size_t i = 0; i < length; i++) {
        const unsigned char c = (unsigned char)name[i];
        if (c < 0x20 || c == 0x7f || c == '\\' || c == '/') {
            return POLICY_ERR_INVALID_CHAR;
        }
    }
    if (name[length - 1] == '.' || name[length - 1] == ' ') {
        return POLICY_ERR_TRAILING_DOT_SPACE;
    }
    return POLICY_OK;
}

PolicyError policyValidateName(const char* name) {
    if (name == NULL) {
        return POLICY_ERR_INVALID_NAME;
    }
    return validateComponent(name, strlen(name));
}

PolicyError policyValidatePath(const char* path) {
    if (path == NULL || path[0] != '/') {
        return POLICY_ERR_NOT_ABSOLUTE;
    }
    const size_t length = strlen(path);
    if (length >= POLICY_PATH_MAX) {
        return POLICY_ERR_TOO_LONG;
    }
    if (length == 1) {
        return POLICY_OK;
    }

    size_t start = 1;
    for (size_t i = 1; i <= length; i++) {
        if (i == length || path[i] == '/') {
            const PolicyError error = validateComponent(path + start, i - start);
            if (error != POLICY_OK) {
                return error;
            }
            start = i + 1;
        }
    }
    return POLICY_OK;
}

bool policyJoin(const char* dir, const char* name, char* out, size_t cap) {
    if (dir == NULL || name == NULL || out == NULL || cap == 0) {
        return false;
    }
    const PolicyError dirError = policyValidatePath(dir);
    if (dirError != POLICY_OK) {
        return false;
    }
    const PolicyError nameError = policyValidateName(name);
    if (nameError != POLICY_OK) {
        return false;
    }

    const size_t dirLength = strlen(dir);
    const size_t nameLength = strlen(name);
    const bool atRoot = dirLength == 1;
    const size_t needed = dirLength + (atRoot ? 0 : 1) + nameLength + 1;
    if (needed > cap || needed > POLICY_PATH_MAX) {
        return false;
    }

    memcpy(out, dir, dirLength);
    size_t at = dirLength;
    if (!atRoot) {
        out[at++] = '/';
    }
    memcpy(out + at, name, nameLength);
    out[at + nameLength] = '\0';
    return true;
}

bool policyIsSameOrChild(const char* path, const char* ancestor) {
    if (strcmp(ancestor, "/") == 0) {
        return true;
    }
    const size_t length = strlen(ancestor);
    return strlen(path) >= length && (path[length] == '\0' || path[length] == '/') &&
           asciiEqualFoldN(path, length, ancestor);
}

void policyParent(const char* path, char* out, size_t cap) {
    if (out == NULL || cap == 0) {
        return;
    }
    if (path == NULL || path[0] != '/' || path[1] == '\0') {
        out[0] = '/';
        if (cap > 1) {
            out[1] = '\0';
        }
        return;
    }
    const char* slash = NULL;
    for (const char* p = path + 1; *p != '\0'; p++) {
        if (*p == '/') {
            slash = p;
        }
    }
    if (slash == NULL) {
        out[0] = '/';
        if (cap > 1) {
            out[1] = '\0';
        }
        return;
    }
    size_t length = (size_t)(slash - path);
    if (length >= cap) {
        length = cap - 1;
    }
    memcpy(out, path, length);
    out[length] = '\0';
}

const char* policyBaseName(const char* path) {
    if (path == NULL) {
        return "";
    }
    const char* base = path;
    for (const char* p = path; *p != '\0'; p++) {
        if (*p == '/') {
            base = p + 1;
        }
    }
    return base;
}

/* Length of the first path component starting at path+1, or 0 at the root. */
static size_t firstComponent(const char* path, const char** startOut) {
    if (path == NULL || path[0] != '/' || path[1] == '\0') {
        return 0;
    }
    const char* start = path + 1;
    size_t length = 0;
    while (start[length] != '\0' && start[length] != '/') {
        length++;
    }
    if (startOut != NULL) {
        *startOut = start;
    }
    return length;
}

static bool firstIs(const char* path, const char* name) {
    const char* start = NULL;
    const size_t length = firstComponent(path, &start);
    return length != 0 && asciiEqualFoldN(start, length, name);
}

/* Second component when the path has at least two components, else false. */
static bool secondComponent(const char* path, const char** startOut,
                            size_t* lengthOut) {
    const char* start = NULL;
    const size_t first = firstComponent(path, &start);
    if (first == 0 || start[first] != '/') {
        return false;
    }
    start += first + 1;
    size_t length = 0;
    while (start[length] != '\0' && start[length] != '/') {
        length++;
    }
    if (length == 0) {
        return false;
    }
    *startOut = start;
    *lengthOut = length;
    return true;
}

static bool isProtectedName(const char* name, size_t length) {
    // kaiHEN starts plugins from the SD card without user confirmation.
    return asciiEqualFoldN(name, length, "kaihen") ||
           asciiEqualFoldN(name, length, "main") ||
           asciiEqualFoldN(name, length, "main.npdm");
}

bool policyIsProtectedRootName(const char* name) {
    if (name == NULL) {
        return false;
    }
    return isProtectedName(name, strlen(name));
}

bool policyIsHidden(const char* path) {
    if (path == NULL || policyValidatePath(path) != POLICY_OK) {
        return true;
    }
    if (firstIs(path, ".webfile-manager")) {
        return true;
    }
    if (firstIs(path, "Nintendo")) {
        const char* second = NULL;
        size_t secondLength = 0;
        if (!secondComponent(path, &second, &secondLength)) {
            return false;
        }
        return !asciiEqualFoldN(second, secondLength, "Album");
    }
    return false;
}

bool policyCanWrite(const char* path) {
    if (path == NULL || path[0] != '/' || path[1] == '\0') {
        return false;
    }
    if (policyIsHidden(path)) {
        return false;
    }
    if (firstIs(path, "Nintendo")) {
        return false;
    }
    const char* start = NULL;
    const size_t length = firstComponent(path, &start);
    return !isProtectedName(start, length);
}

bool policyCanDownload(const char* path) {
    if (path == NULL || policyIsHidden(path)) {
        return false;
    }
    if (firstIs(path, "Nintendo")) {
        return false;
    }
    return true;
}

static bool hasExtension(const char* name, const char* extension) {
    const size_t nameLength = strlen(name);
    const size_t extensionLength = strlen(extension);
    if (nameLength < extensionLength) {
        return false;
    }
    const char* tail = name + nameLength - extensionLength;
    for (size_t i = 0; i < extensionLength; i++) {
        if (asciiLower(tail[i]) != asciiLower(extension[i])) {
            return false;
        }
    }
    return true;
}

bool policyCanViewText(const char* path) {
    if (!policyCanDownload(path)) {
        return false;
    }
    const char* name = policyBaseName(path);
    if (name[0] == '\0' || (name == path + 1 && policyIsProtectedRootName(name))) {
        return false;
    }
    static const char* const binaries[] = {
        ".bin", ".nso", ".nro", ".npdm", ".kip", ".elf", ".o", ".a",
        ".so", ".dll", ".exe", ".wasm",
    };
    for (size_t i = 0; i < sizeof(binaries) / sizeof(binaries[0]); i++) {
        if (hasExtension(name, binaries[i])) {
            return false;
        }
    }
    return true;
}

bool policyCanLaunchNso(const char* path) {
    return path != NULL && policyCanDownload(path) && !firstIs(path, "kaihen") &&
           hasExtension(policyBaseName(path), ".nso");
}

bool policyCanCreateIn(const char* dir) {
    if (dir == NULL || policyValidatePath(dir) != POLICY_OK) {
        return false;
    }
    if (dir[1] == '\0') {
        return true;
    }
    return policyCanWrite(dir);
}
