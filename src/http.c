#include "http.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char asciiLower(char c) {
    if (c >= 'A' && c <= 'Z') {
        return (char)(c - 'A' + 'a');
    }
    return c;
}

static bool headerNameEquals(const char* name, size_t length,
                             const char* expected) {
    const size_t expectedLength = strlen(expected);
    if (length != expectedLength) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if (asciiLower(name[i]) != asciiLower(expected[i])) {
            return false;
        }
    }
    return true;
}

static int hexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool httpUrlDecode(const char* src, char* out, size_t cap) {
    if (src == NULL || out == NULL || cap == 0) {
        return false;
    }
    size_t written = 0;
    for (const char* p = src; *p != '\0'; p++) {
        unsigned char value = (unsigned char)*p;
        if (value == '%') {
            const int high = hexValue(p[1]);
            const int low = p[1] != '\0' ? hexValue(p[2]) : -1;
            if (high < 0 || low < 0) {
                return false;
            }
            value = (unsigned char)((high << 4) | low);
            if (value == 0) {
                return false;
            }
            p += 2;
        }
        if (written + 1 >= cap) {
            return false;
        }
        out[written++] = (char)value;
    }
    out[written] = '\0';
    return true;
}

bool httpUrlEncode(const char* src, char* out, size_t cap) {
    if (src == NULL || out == NULL || cap == 0) {
        return false;
    }
    static const char hex[] = "0123456789ABCDEF";
    size_t written = 0;
    for (const unsigned char* p = (const unsigned char*)src; *p != '\0';
         p++) {
        const unsigned char c = *p;
        const bool unreserved = (c >= 'A' && c <= 'Z') ||
                                (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' ||
                                c == '.' || c == '_' || c == '~';
        if (unreserved) {
            if (written + 1 >= cap) {
                return false;
            }
            out[written++] = (char)c;
        } else {
            if (written + 3 >= cap) {
                return false;
            }
            out[written++] = '%';
            out[written++] = hex[c >> 4];
            out[written++] = hex[c & 0x0f];
        }
    }
    out[written] = '\0';
    return true;
}

bool httpQueryGet(const char* query, const char* key, char* out, size_t cap,
                  bool* found) {
    if (found != NULL) {
        *found = false;
    }
    if (query == NULL || key == NULL || out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';

    const size_t keyLength = strlen(key);
    bool matched = false;
    const char* cursor = query;
    while (*cursor != '\0') {
        const char* end = strchr(cursor, '&');
        if (end == NULL) {
            end = cursor + strlen(cursor);
        }
        const char* equals = memchr(cursor, '=', (size_t)(end - cursor));
        if (equals == NULL) {
            equals = end;
        }
        const size_t nameLength = (size_t)(equals - cursor);
        // Parameter names are literal ASCII. Never overlook an encoded volume
        // selector and accidentally route an operation to the default SD card.
        if (memchr(cursor, '%', nameLength) != NULL) {
            return false;
        }
        if (nameLength == keyLength &&
            memcmp(cursor, key, keyLength) == 0) {
            if (matched) {
                return false;
            }
            matched = true;
            const char* value = equals < end ? equals + 1 : end;
            const size_t valueLength = (size_t)(end - value);
            char raw[HTTP_MAX_QUERY_BYTES];
            if (valueLength >= sizeof(raw)) {
                return false;
            }
            memcpy(raw, value, valueLength);
            raw[valueLength] = '\0';
            if (!httpUrlDecode(raw, out, cap)) {
                return false;
            }
        }
        cursor = *end == '&' ? end + 1 : end;
    }
    if (found != NULL) {
        *found = matched;
    }
    return true;
}

static bool parseContentLength(const char* text, size_t length,
                               int64_t* outLength) {
    while (length > 0 && (*text == ' ' || *text == '\t')) {
        text++;
        length--;
    }
    while (length > 0 &&
           (text[length - 1] == ' ' || text[length - 1] == '\t')) {
        length--;
    }
    if (length == 0) {
        return false;
    }
    uint64_t value = 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        const uint64_t digit = (uint64_t)(text[i] - '0');
        if (value > (uint64_t)(INT64_MAX - digit) / 10u) {
            return false;
        }
        value = value * 10u + digit;
    }
    *outLength = (int64_t)value;
    return true;
}

static HttpParseResult parseHeaderBlock(const char* block, size_t length,
                                        HttpRequest* out,
                                        size_t* headerBytes) {
    memset(out, 0, sizeof(*out));
    out->contentLength = -1;

    const char* lineEnd = NULL;
    for (size_t i = 0; i + 1 < length; i++) {
        if (block[i] == '\r' && block[i + 1] == '\n') {
            lineEnd = block + i;
            break;
        }
    }
    if (lineEnd == NULL) {
        return HTTP_PARSE_BAD_REQUEST;
    }
    const size_t lineLength = (size_t)(lineEnd - block);
    if (lineLength == 0 || lineLength >= HTTP_MAX_LINE_BYTES) {
        return HTTP_PARSE_BAD_REQUEST;
    }

    const char* methodEnd = memchr(block, ' ', lineLength);
    if (methodEnd == NULL) {
        return HTTP_PARSE_BAD_REQUEST;
    }
    const size_t methodLength = (size_t)(methodEnd - block);
    if (methodLength == 0 || methodLength >= sizeof(out->method)) {
        return HTTP_PARSE_BAD_REQUEST;
    }
    for (size_t i = 0; i < methodLength; i++) {
        const char c = block[i];
        if (c < 'A' || c > 'Z') {
            return HTTP_PARSE_BAD_REQUEST;
        }
    }
    memcpy(out->method, block, methodLength);
    out->method[methodLength] = '\0';

    const char* targetStart = methodEnd + 1;
    const char* targetEnd =
        memchr(targetStart, ' ', (size_t)(lineEnd - targetStart));
    if (targetEnd == NULL || targetEnd == targetStart) {
        return HTTP_PARSE_BAD_REQUEST;
    }
    const char* versionStart = targetEnd + 1;
    if ((size_t)(lineEnd - versionStart) < 8 ||
        memcmp(versionStart, "HTTP/1.", 7) != 0) {
        return HTTP_PARSE_BAD_REQUEST;
    }

    const size_t targetLength = (size_t)(targetEnd - targetStart);
    if (targetLength >= HTTP_MAX_LINE_BYTES) {
        return HTTP_PARSE_TOO_LARGE;
    }
    char target[HTTP_MAX_LINE_BYTES];
    memcpy(target, targetStart, targetLength);
    target[targetLength] = '\0';

    if (target[0] != '/') {
        return HTTP_PARSE_BAD_REQUEST;
    }
    char* question = strchr(target, '?');
    const char* query = "";
    if (question != NULL) {
        *question = '\0';
        query = question + 1;
    }
    if (strlen(query) >= sizeof(out->query)) {
        return HTTP_PARSE_TOO_LARGE;
    }
    strcpy(out->query, query);
    if (!httpUrlDecode(target, out->path, sizeof(out->path))) {
        return HTTP_PARSE_BAD_REQUEST;
    }

    const char* cursor = lineEnd + 2;
    const char* blockEnd = block + length;
    while (cursor < blockEnd) {
        const char* next = NULL;
        for (const char* p = cursor; p + 1 < blockEnd; p++) {
            if (p[0] == '\r' && p[1] == '\n') {
                next = p;
                break;
            }
        }
        if (next == NULL) {
            return HTTP_PARSE_BAD_REQUEST;
        }
        const size_t headerLength = (size_t)(next - cursor);
        if (headerLength == 0) {
            *headerBytes = (size_t)(next + 2 - block);
            return HTTP_PARSE_OK;
        }
        const char* colon =
            memchr(cursor, ':', headerLength);
        if (colon == NULL) {
            return HTTP_PARSE_BAD_REQUEST;
        }
        const size_t nameLength = (size_t)(colon - cursor);
        const char* value = colon + 1;
        size_t valueLength = (size_t)(next - value);
        while (valueLength > 0 &&
               (*value == ' ' || *value == '\t')) {
            value++;
            valueLength--;
        }
        while (valueLength > 0 &&
               (value[valueLength - 1] == ' ' ||
                value[valueLength - 1] == '\t')) {
            valueLength--;
        }

        if (headerNameEquals(cursor, nameLength, "content-length")) {
            int64_t parsed = 0;
            if (!parseContentLength(value, valueLength, &parsed)) {
                return HTTP_PARSE_BAD_REQUEST;
            }
            if (out->hasContentLength && out->contentLength != parsed) {
                return HTTP_PARSE_BAD_REQUEST;
            }
            out->contentLength = parsed;
            out->hasContentLength = true;
        } else if (headerNameEquals(cursor, nameLength,
                                     "transfer-encoding")) {
            if (valueLength != 0 &&
                !headerNameEquals(value, valueLength, "identity")) {
                out->chunked = true;
            }
        }
        cursor = next + 2;
    }
    return HTTP_PARSE_BAD_REQUEST;
}

HttpParseResult httpParseRequest(const char* data, size_t length,
                                 HttpRequest* out, size_t* headerBytes) {
    if (headerBytes != NULL) {
        *headerBytes = 0;
    }
    if (data == NULL || out == NULL) {
        return HTTP_PARSE_BAD_REQUEST;
    }
    const char* end = NULL;
    for (size_t i = 0; i + 3 < length; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n' && data[i + 2] == '\r' &&
            data[i + 3] == '\n') {
            end = data + i + 4;
            break;
        }
    }
    if (end == NULL) {
        return length >= HTTP_MAX_HEADER_BYTES ? HTTP_PARSE_TOO_LARGE
                                               : HTTP_PARSE_INCOMPLETE;
    }
    const size_t blockLength = (size_t)(end - data);
    if (blockLength > HTTP_MAX_HEADER_BYTES) {
        return HTTP_PARSE_TOO_LARGE;
    }
    size_t ignored = 0;
    size_t* headerOut = headerBytes != NULL ? headerBytes : &ignored;
    return parseHeaderBlock(data, blockLength, out, headerOut);
}

const char* httpReasonPhrase(int status) {
    switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 507: return "Insufficient Storage";
    default: return "Error";
    }
}

static void bufFail(HttpBuffer* buffer) {
    buffer->failed = true;
}

void httpBufInit(HttpBuffer* buffer) {
    buffer->data = NULL;
    buffer->length = 0;
    buffer->capacity = 0;
    buffer->failed = false;
}

void httpBufFree(HttpBuffer* buffer) {
    if (buffer == NULL) {
        return;
    }
    free(buffer->data);
    buffer->data = NULL;
    buffer->length = 0;
    buffer->capacity = 0;
    buffer->failed = false;
}

static bool bufReserve(HttpBuffer* buffer, size_t extra) {
    if (buffer == NULL || buffer->failed) {
        return false;
    }
    if (extra > HTTP_MAX_RESPONSE_BYTES ||
        buffer->length > HTTP_MAX_RESPONSE_BYTES - extra) {
        bufFail(buffer);
        return false;
    }
    const size_t needed = buffer->length + extra + 1;
    if (needed <= buffer->capacity) {
        return true;
    }
    size_t capacity = buffer->capacity == 0 ? 256 : buffer->capacity;
    while (capacity < needed && capacity < HTTP_MAX_RESPONSE_BYTES) {
        capacity *= 2;
    }
    if (capacity > HTTP_MAX_RESPONSE_BYTES) {
        capacity = HTTP_MAX_RESPONSE_BYTES;
    }
    if (capacity < needed) {
        bufFail(buffer);
        return false;
    }
    char* grown = realloc(buffer->data, capacity);
    if (grown == NULL) {
        bufFail(buffer);
        return false;
    }
    buffer->data = grown;
    buffer->capacity = capacity;
    return true;
}

bool httpBufAppend(HttpBuffer* buffer, const char* data, size_t length) {
    if (length == 0) {
        return buffer != NULL && !buffer->failed;
    }
    if (!bufReserve(buffer, length)) {
        return false;
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return true;
}

bool httpBufAppendString(HttpBuffer* buffer, const char* text) {
    return httpBufAppend(buffer, text, strlen(text));
}

bool httpBufAppendFormat(HttpBuffer* buffer, const char* format, ...) {
    if (buffer == NULL || buffer->failed) {
        return false;
    }
    va_list args;
    va_start(args, format);
    va_list copy;
    va_copy(copy, args);
    const int required = vsnprintf(NULL, 0, format, copy);
    va_end(copy);
    if (required < 0) {
        va_end(args);
        bufFail(buffer);
        return false;
    }
    const size_t length = (size_t)required;
    if (!bufReserve(buffer, length)) {
        va_end(args);
        return false;
    }
    vsnprintf(buffer->data + buffer->length, length + 1, format, args);
    va_end(args);
    buffer->length += length;
    return true;
}

bool httpBufAppendJsonString(HttpBuffer* buffer, const char* text) {
    if (text == NULL) {
        text = "";
    }
    if (!httpBufAppend(buffer, "\"", 1)) {
        return false;
    }
    for (const unsigned char* p = (const unsigned char*)text; *p != '\0';
         p++) {
        const unsigned char c = *p;
        if (c == '"' || c == '\\') {
            char escape[2] = {'\\', (char)c};
            if (!httpBufAppend(buffer, escape, 2)) {
                return false;
            }
        } else if (c == '\b' || c == '\f' || c == '\n' || c == '\r' ||
                   c == '\t') {
            const char* escape = NULL;
            switch (c) {
            case '\b': escape = "\\b"; break;
            case '\f': escape = "\\f"; break;
            case '\n': escape = "\\n"; break;
            case '\r': escape = "\\r"; break;
            default: escape = "\\t"; break;
            }
            if (!httpBufAppendString(buffer, escape)) {
                return false;
            }
        } else if (c < 0x20) {
            if (!httpBufAppendFormat(buffer, "\\u%04x", (unsigned)c)) {
                return false;
            }
        } else {
            if (!httpBufAppend(buffer, (const char*)p, 1)) {
                return false;
            }
        }
    }
    return httpBufAppend(buffer, "\"", 1);
}

bool httpBuildResponse(HttpBuffer* out, int status, const char* contentType,
                       const void* body, size_t bodyLength) {
    if (!httpBufAppendFormat(out, "HTTP/1.1 %d %s\r\n", status,
                             httpReasonPhrase(status))) {
        return false;
    }
    if (contentType != NULL) {
        if (!httpBufAppendFormat(out, "Content-Type: %s\r\n", contentType)) {
            return false;
        }
    }
    if (!httpBufAppendFormat(out,
                             "Content-Length: %zu\r\n"
                             "Connection: close\r\n"
                             "Cache-Control: no-store\r\n"
                             "X-Content-Type-Options: nosniff\r\n"
                             "\r\n",
                             bodyLength)) {
        return false;
    }
    return httpBufAppend(out, (const char*)body, bodyLength);
}

bool httpBuildJson(HttpBuffer* out, int status, const char* json,
                   size_t jsonLength) {
    return httpBuildResponse(out, status, "application/json; charset=utf-8",
                             json, jsonLength);
}

bool httpBuildJsonError(HttpBuffer* out, int status, const char* code,
                        const char* message, uint32_t rawResult) {
    HttpBuffer body;
    httpBufInit(&body);
    if (!httpBufAppendString(&body, "{\"error\":{\"code\":") ||
        !httpBufAppendJsonString(&body, code) ||
        !httpBufAppendString(&body, ",\"message\":") ||
        !httpBufAppendJsonString(&body, message)) {
        httpBufFree(&body);
        bufFail(out);
        return false;
    }
    if (rawResult != 0) {
        if (!httpBufAppendFormat(&body, ",\"result\":\"0x%x\"",
                                 (unsigned)rawResult)) {
            httpBufFree(&body);
            return false;
        }
    }
    if (!httpBufAppendString(&body, "}}")) {
        httpBufFree(&body);
        return false;
    }
    const bool ok = httpBuildJson(out, status, body.data ? body.data : "",
                                  body.length);
    httpBufFree(&body);
    return ok;
}
