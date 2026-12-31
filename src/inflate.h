#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Decodes a raw DEFLATE stream (RFC 1951, no zlib or gzip header). Stops with
// success once out is full, so a caller can decode only the start of a stream.
bool inflateRaw(const uint8_t* in, size_t inLength, uint8_t* out,
                size_t outCapacity, size_t* outLength);
