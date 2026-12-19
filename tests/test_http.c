#include <stdio.h>
#include <string.h>

#include "http.h"

static int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,   \
                    #condition);                                               \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void testParseGet(void) {
    const char* raw =
        "GET /api/list?path=%2Fnso HTTP/1.1\r\n"
        "Host: console\r\n"
        "User-Agent: test\r\n"
        "\r\n";
    HttpRequest request;
    size_t headerBytes = 0;
    CHECK(httpParseRequest(raw, strlen(raw), &request, &headerBytes) ==
          HTTP_PARSE_OK);
    CHECK(strcmp(request.method, "GET") == 0);
    CHECK(strcmp(request.path, "/api/list") == 0);
    CHECK(strcmp(request.query, "path=%2Fnso") == 0);
    CHECK(!request.hasContentLength);
    CHECK(!request.chunked);
    CHECK(headerBytes == strlen(raw));
}

static void testParsePostBody(void) {
    const char* raw =
        "POST /api/upload?path=%2Fa&overwrite=1 HTTP/1.1\r\n"
        "Content-Length: 5\r\n"
        "Host: x\r\n"
        "\r\n"
        "hello";
    HttpRequest request;
    size_t headerBytes = 0;
    CHECK(httpParseRequest(raw, strlen(raw), &request, &headerBytes) ==
          HTTP_PARSE_OK);
    CHECK(strcmp(request.method, "POST") == 0);
    CHECK(strcmp(request.path, "/api/upload") == 0);
    CHECK(request.hasContentLength);
    CHECK(request.contentLength == 5);
    CHECK(headerBytes == strlen(raw) - 5);
    CHECK(memcmp(raw + headerBytes, "hello", 5) == 0);
}

static void testParseIncompleteAndErrors(void) {
    const char* partial = "GET / HTTP/1.1\r\nHost: x\r\n";
    HttpRequest request;
    size_t headerBytes = 0;
    CHECK(httpParseRequest(partial, strlen(partial), &request, &headerBytes) ==
          HTTP_PARSE_INCOMPLETE);

    const char* relative = "GET nope HTTP/1.1\r\n\r\n";
    CHECK(httpParseRequest(relative, strlen(relative), &request, &headerBytes) ==
          HTTP_PARSE_BAD_REQUEST);

    const char* badVersion = "GET / SPARTAN/1.1\r\n\r\n";
    CHECK(httpParseRequest(badVersion, strlen(badVersion), &request,
                           &headerBytes) == HTTP_PARSE_BAD_REQUEST);

    const char* badLength =
        "POST /api/upload HTTP/1.1\r\nContent-Length: abc\r\n\r\n";
    CHECK(httpParseRequest(badLength, strlen(badLength), &request,
                           &headerBytes) == HTTP_PARSE_BAD_REQUEST);

    const char* duplicateLength =
        "POST /api/upload HTTP/1.1\r\nContent-Length: 1\r\n"
        "Content-Length: 2\r\n\r\n";
    CHECK(httpParseRequest(duplicateLength, strlen(duplicateLength), &request,
                           &headerBytes) == HTTP_PARSE_BAD_REQUEST);

    const char* chunked =
        "POST /api/upload HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
    CHECK(httpParseRequest(chunked, strlen(chunked), &request, &headerBytes) ==
          HTTP_PARSE_OK);
    CHECK(request.chunked);

    const char* badPercent = "GET /api/list?path=%2 HTTP/1.1\r\n\r\n";
    CHECK(httpParseRequest(badPercent, strlen(badPercent), &request,
                           &headerBytes) == HTTP_PARSE_OK);
    char queryValue[32];
    bool queryFound = false;
    CHECK(!httpQueryGet(request.query, "path", queryValue,
                        sizeof(queryValue), &queryFound));

    const char* nulPercent = "GET /api/list?path=%00 HTTP/1.1\r\n\r\n";
    CHECK(httpParseRequest(nulPercent, strlen(nulPercent), &request,
                           &headerBytes) == HTTP_PARSE_OK);
    CHECK(!httpQueryGet(request.query, "path", queryValue,
                        sizeof(queryValue), &queryFound));

    char big[HTTP_MAX_HEADER_BYTES + 100];
    memset(big, 'a', sizeof(big));
    CHECK(httpParseRequest(big, sizeof(big), &request, &headerBytes) ==
          HTTP_PARSE_TOO_LARGE);
}

static void testQuery(void) {
    char out[POLICY_PATH_MAX];
    bool found = false;
    CHECK(httpQueryGet("path=%2Fnso%2Fhello.nso&overwrite=1", "path", out,
                       sizeof(out), &found));
    CHECK(found);
    CHECK(strcmp(out, "/nso/hello.nso") == 0);

    CHECK(httpQueryGet("path=%2Fnso%2Fhello.nso&overwrite=1", "overwrite", out,
                       sizeof(out), &found));
    CHECK(found);
    CHECK(strcmp(out, "1") == 0);

    CHECK(httpQueryGet("path=%2Fnso&overwrite=1", "missing", out, sizeof(out),
                       &found));
    CHECK(!found);

    CHECK(!httpQueryGet("path=%2", "path", out, sizeof(out), &found));
    CHECK(!httpQueryGet("path=%00", "path", out, sizeof(out), &found));

    char small[4];
    CHECK(!httpQueryGet("path=%2Fnso", "path", small, sizeof(small), &found));

    CHECK(httpUrlDecode("%2Ffoo%20bar", out, sizeof(out)));
    CHECK(strcmp(out, "/foo bar") == 0);
    CHECK(!httpUrlDecode("%00", out, sizeof(out)));
    CHECK(!httpUrlDecode("%zz", out, sizeof(out)));
    CHECK(!httpUrlDecode("abc%", out, sizeof(out)));

    CHECK(httpUrlEncode("a b/n?c", out, sizeof(out)));
    CHECK(strcmp(out, "a%20b%2Fn%3Fc") == 0);
}

static void testBuffers(void) {
    HttpBuffer buffer;
    httpBufInit(&buffer);
    CHECK(httpBufAppendString(&buffer, "abc"));
    CHECK(httpBufAppendString(&buffer, "def"));
    CHECK(buffer.length == 6);
    CHECK(strcmp(buffer.data, "abcdef") == 0);

    HttpBuffer json;
    httpBufInit(&json);
    CHECK(httpBufAppendJsonString(&json, "a\"b\\c\n\x01"));
    CHECK(strcmp(json.data, "\"a\\\"b\\\\c\\n\\u0001\"") == 0);

    HttpBuffer error;
    httpBufInit(&error);
    CHECK(httpBuildJsonError(&error, 403, "write_forbidden", "Nope", 0x2ee202));
    CHECK(error.data != NULL);
    CHECK(strstr(error.data, "HTTP/1.1 403 Forbidden\r\n") == error.data);
    CHECK(strstr(error.data, "\"code\":\"write_forbidden\"") != NULL);
    CHECK(strstr(error.data, "\"result\":\"0x2ee202\"") != NULL);
    CHECK(strstr(error.data, "\"message\":\"Nope\"") != NULL);

    httpBufFree(&buffer);
    httpBufFree(&buffer);
    httpBufFree(&json);
    httpBufFree(&error);
}

int main(void) {
    testParseGet();
    testParsePostBody();
    testParseIncompleteAndErrors();
    testQuery();
    testBuffers();
    if (g_failures != 0) {
        fprintf(stderr, "test_http: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_http: ok\n");
    return 0;
}
