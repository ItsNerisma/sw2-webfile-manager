#include "inflate.h"

#include <stdlib.h>
#include <string.h>

#define MAX_BITS 15
#define LITERAL_CODES 288
#define DISTANCE_CODES 30

typedef struct {
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[LITERAL_CODES];
} Huffman;

typedef struct {
    const uint8_t* in;
    size_t inLength;
    size_t inOffset;
    uint32_t bitBuffer;
    unsigned bitCount;
    uint8_t* out;
    size_t outCapacity;
    size_t outOffset;
    bool failed;
    Huffman literals;
    Huffman distances;
    uint8_t lengths[LITERAL_CODES + DISTANCE_CODES + 2];
} Inflate;

static unsigned takeBits(Inflate* s, unsigned count) {
    while (s->bitCount < count) {
        if (s->inOffset == s->inLength) {
            s->failed = true;
            return 0;
        }
        s->bitBuffer |= (uint32_t)s->in[s->inOffset++] << s->bitCount;
        s->bitCount += 8;
    }
    const unsigned value = s->bitBuffer & ((1u << count) - 1u);
    s->bitBuffer >>= count;
    s->bitCount -= count;
    return value;
}

// Refuses oversubscribed codes. An incomplete code is valid for a lone
// distance; an unassigned code is caught while decoding.
static bool buildHuffman(Huffman* h, const uint8_t* lengths, unsigned count) {
    memset(h->count, 0, sizeof(h->count));
    for (unsigned i = 0; i < count; i++) {
        h->count[lengths[i]]++;
    }
    h->count[0] = 0;
    int left = 1;
    uint16_t offsets[MAX_BITS + 1] = {0};
    for (unsigned bits = 1; bits <= MAX_BITS; bits++) {
        left = left * 2 - h->count[bits];
        if (left < 0) {
            return false;
        }
        if (bits < MAX_BITS) {
            offsets[bits + 1] = (uint16_t)(offsets[bits] + h->count[bits]);
        }
    }
    for (unsigned i = 0; i < count; i++) {
        if (lengths[i] != 0) {
            h->symbol[offsets[lengths[i]]++] = (uint16_t)i;
        }
    }
    return true;
}

static unsigned decodeSymbol(Inflate* s, const Huffman* h) {
    int code = 0;
    int first = 0;
    int index = 0;
    for (unsigned bits = 1; bits <= MAX_BITS && !s->failed; bits++) {
        code |= (int)takeBits(s, 1);
        const int count = h->count[bits];
        if (code - count < first) {
            return h->symbol[index + (code - first)];
        }
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    s->failed = true;
    return 0;
}

static void readStored(Inflate* s) {
    s->bitBuffer = 0;
    s->bitCount = 0;
    if (s->inLength - s->inOffset < 4) {
        s->failed = true;
        return;
    }
    const uint8_t* header = s->in + s->inOffset;
    size_t length = (size_t)header[0] | (size_t)header[1] << 8;
    const size_t check = (size_t)header[2] | (size_t)header[3] << 8;
    s->inOffset += 4;
    if ((length ^ check) != 0xffffu || s->inLength - s->inOffset < length) {
        s->failed = true;
        return;
    }
    if (length > s->outCapacity - s->outOffset) {
        length = s->outCapacity - s->outOffset;
    }
    memcpy(s->out + s->outOffset, s->in + s->inOffset, length);
    s->inOffset += length;
    s->outOffset += length;
}

static void readFixedTables(Inflate* s) {
    memset(s->lengths, 8, 144);
    memset(s->lengths + 144, 9, 112);
    memset(s->lengths + 256, 7, 24);
    memset(s->lengths + 280, 8, 8);
    (void)buildHuffman(&s->literals, s->lengths, LITERAL_CODES);
    memset(s->lengths, 5, DISTANCE_CODES);
    (void)buildHuffman(&s->distances, s->lengths, DISTANCE_CODES);
}

static void readDynamicTables(Inflate* s) {
    static const uint8_t order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                      11, 4,  12, 3, 13, 2, 14, 1, 15};
    const unsigned literals = takeBits(s, 5) + 257;
    const unsigned distances = takeBits(s, 5) + 1;
    const unsigned codes = takeBits(s, 4) + 4;
    if (s->failed || literals > 286 || distances > DISTANCE_CODES) {
        s->failed = true;
        return;
    }
    memset(s->lengths, 0, sizeof(s->lengths));
    for (unsigned i = 0; i < codes; i++) {
        s->lengths[order[i]] = (uint8_t)takeBits(s, 3);
    }
    if (s->failed || !buildHuffman(&s->literals, s->lengths, 19)) {
        s->failed = true;
        return;
    }
    memset(s->lengths, 0, sizeof(s->lengths));
    unsigned index = 0;
    while (index < literals + distances) {
        const unsigned symbol = decodeSymbol(s, &s->literals);
        uint8_t value = 0;
        unsigned repeat = 1;
        if (symbol < 16) {
            value = (uint8_t)symbol;
        } else if (symbol == 16) {
            if (index == 0) {
                s->failed = true;
                return;
            }
            value = s->lengths[index - 1];
            repeat = 3 + takeBits(s, 2);
        } else {
            repeat = symbol == 17 ? 3 + takeBits(s, 3) : 11 + takeBits(s, 7);
        }
        if (s->failed || index + repeat > literals + distances) {
            s->failed = true;
            return;
        }
        memset(s->lengths + index, value, repeat);
        index += repeat;
    }
    if (!buildHuffman(&s->literals, s->lengths, literals) ||
        !buildHuffman(&s->distances, s->lengths + literals, distances)) {
        s->failed = true;
    }
}

static void readCompressed(Inflate* s) {
    static const uint16_t lengthBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t lengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
                                            1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
                                            4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t distanceBase[DISTANCE_CODES] = {
        1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
        33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    while (s->outOffset < s->outCapacity) {
        unsigned symbol = decodeSymbol(s, &s->literals);
        if (s->failed || symbol == 256) {
            return;
        }
        if (symbol < 256) {
            s->out[s->outOffset++] = (uint8_t)symbol;
            continue;
        }
        symbol -= 257;
        if (symbol >= 29) {
            s->failed = true;
            return;
        }
        size_t length = lengthBase[symbol] + takeBits(s, lengthExtra[symbol]);
        const unsigned code = decodeSymbol(s, &s->distances);
        if (s->failed || code >= DISTANCE_CODES) {
            s->failed = true;
            return;
        }
        const unsigned extra = code < 4 ? 0 : code / 2 - 1;
        const size_t distance = distanceBase[code] + takeBits(s, extra);
        if (s->failed || distance > s->outOffset) {
            s->failed = true;
            return;
        }
        for (; length > 0 && s->outOffset < s->outCapacity; length--) {
            s->out[s->outOffset] = s->out[s->outOffset - distance];
            s->outOffset++;
        }
    }
}

bool inflateRaw(const uint8_t* in, size_t inLength, uint8_t* out,
                size_t outCapacity, size_t* outLength) {
    // On the heap: the plugin's main thread has an 8 KiB stack.
    Inflate* s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return false;
    }
    s->in = in;
    s->inLength = inLength;
    s->out = out;
    s->outCapacity = outCapacity;
    bool last = false;
    while (!last && !s->failed && s->outOffset < s->outCapacity) {
        last = takeBits(s, 1) != 0;
        const unsigned type = takeBits(s, 2);
        if (s->failed) {
            break;
        }
        if (type == 0) {
            readStored(s);
            continue;
        }
        if (type == 1) {
            readFixedTables(s);
        } else if (type == 2) {
            readDynamicTables(s);
        } else {
            s->failed = true;
        }
        if (!s->failed) {
            readCompressed(s);
        }
    }
    const bool ok = !s->failed;
    *outLength = s->outOffset;
    free(s);
    return ok;
}
