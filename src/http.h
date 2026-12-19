#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "policy.h"

#define HTTP_MAX_HEADER_BYTES 8192
#define HTTP_MAX_LINE_BYTES 2048
#define HTTP_MAX_QUERY_BYTES 2048
#define HTTP_MAX_RESPONSE_BYTES (512u * 1024u)

typedef struct {
    char method[16];
    char path[POLICY_PATH_MAX];
    char query[HTTP_MAX_QUERY_BYTES];
    int64_t contentLength; // valid when hasContentLength is true
    bool hasContentLength;
    bool chunked;
} HttpRequest;

typedef enum {
    HTTP_PARSE_INCOMPLETE = 0,
    HTTP_PARSE_OK,
    HTTP_PARSE_BAD_REQUEST,
    HTTP_PARSE_TOO_LARGE,
} HttpParseResult;

// Parses one request header block from data. On HTTP_PARSE_OK, headerBytes is
// the offset of the first body byte; bytes past it belong to the request body.
HttpParseResult httpParseRequest(const char* data, size_t length,
                                 HttpRequest* out, size_t* headerBytes);

// Looks up key in the raw query string and percent-decodes its value into out.
// Returns false on a malformed encoding or when the value does not fit. The
// key is compared verbatim; keys used by this server are plain ASCII.
bool httpQueryGet(const char* query, const char* key, char* out, size_t cap,
                  bool* found);

// Percent-decodes src into out. Rejects malformed escapes and NUL bytes.
bool httpUrlDecode(const char* src, char* out, size_t cap);

// Percent-encodes src for URLs (RFC 3986 unreserved characters stay literal).
bool httpUrlEncode(const char* src, char* out, size_t cap);

typedef struct {
    char* data;
    size_t length;
    size_t capacity;
    bool failed;
} HttpBuffer;

void httpBufInit(HttpBuffer* buffer);
void httpBufFree(HttpBuffer* buffer);

bool httpBufAppend(HttpBuffer* buffer, const char* data, size_t length);
bool httpBufAppendString(HttpBuffer* buffer, const char* text);
bool httpBufAppendFormat(HttpBuffer* buffer, const char* format, ...)
    __attribute__((format(printf, 2, 3)));
bool httpBufAppendJsonString(HttpBuffer* buffer, const char* text);

const char* httpReasonPhrase(int status);

// Builds a complete response with Connection: close and Content-Length.
bool httpBuildResponse(HttpBuffer* out, int status, const char* contentType,
                       const void* body, size_t bodyLength);

// Builds a JSON response; body is the already-serialized JSON text.
bool httpBuildJson(HttpBuffer* out, int status, const char* json,
                   size_t jsonLength);

// Builds the stable {"error":{"code":"...","message":"..."}} shape.
bool httpBuildJsonError(HttpBuffer* out, int status, const char* code,
                        const char* message, uint32_t rawResult);
