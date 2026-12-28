#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "webapplet_hook_code.h"

static int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,   \
                    #condition);                                               \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static uint32_t readLe32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint64_t caveAt(uint64_t base, unsigned index) {
    return base + 0x20000u + (uint64_t)index * 0x1000u;
}

static void testProgramInfo(void) {
    const WebappletHookProgramInfo *info = webappletHookProgramInfo();
    CHECK(info[0].offset == 0x104740u);
    CHECK(info[0].original == 0xb4000740u);
    CHECK(info[0].branch_opcode == WEBAPPLET_HOOK_ARM_B);
    CHECK(info[0].cave_count == 5);
    CHECK(info[1].offset == 0x104fb0u);
    CHECK(info[1].original == 0xf9400fa8u);
    CHECK(info[1].branch_opcode == WEBAPPLET_HOOK_ARM_B);
    CHECK(info[1].cave_count == 28);
}

static void testMakeBranch(void) {
    const uint64_t base = 0x7100000000ull;
    uint32_t word = 0;
    CHECK(webappletHookMakeBranch(WEBAPPLET_HOOK_ARM_B, base + 0x104740u,
                                  caveAt(base, 0), &word));
    CHECK(word == 0x17fc6e30u);
    CHECK(webappletHookMakeBranch(WEBAPPLET_HOOK_ARM_B, base + 0x104fb0u,
                                  caveAt(base, 1), &word));
    CHECK(word == 0x17fc7014u);
    CHECK(!webappletHookMakeBranch(WEBAPPLET_HOOK_ARM_B, base + 2,
                                   caveAt(base, 0), &word));
    CHECK(!webappletHookMakeBranch(WEBAPPLET_HOOK_ARM_B, base, base +
                                   (1ull << 27), &word));
}

static void testBuildPrograms(void) {
    const uint64_t base = 0x7100000000ull;
    const uint64_t scratch = base + WEBAPPLET_HOOK_SCRATCH_OFFSET;
    const WebappletHookProgramInfo *info = webappletHookProgramInfo();
    uint64_t caves[64];
    for (unsigned i = 0; i < 64; i++) {
        caves[i] = caveAt(base, i);
    }
    uint8_t out[WEBAPPLET_HOOK_MAX_CAVES * WEBAPPLET_HOOK_CAVE_BYTES];

    unsigned firstCave = 0;
    for (unsigned program = 0; program < WEBAPPLET_HOOK_PROGRAM_COUNT;
         program++) {
        const unsigned count = info[program].cave_count;
        CHECK(webappletHookBuildProgram(program, base, scratch,
                                        &caves[firstCave], count, out));
        firstCave += count;
    }

    CHECK(webappletHookBuildProgram(0, base, scratch, &caves[0], 5, out));
    CHECK(readLe32(out) == 0xb9001edfu); /* str wzr, [x22, #0x1c] */
    CHECK(webappletHookBuildProgram(1, base, scratch, &caves[5], 28, out));
    CHECK(readLe32(out) == 0xf9400fa8u); /* ldr x8, [x29, #0x18] */

    CHECK(!webappletHookBuildProgram(1, base, scratch, &caves[5], 27, out));
    CHECK(!webappletHookBuildProgram(WEBAPPLET_HOOK_PROGRAM_COUNT, base,
                                     scratch, &caves[0], 5, out));

    uint64_t duplicate[28];
    for (unsigned i = 0; i < 28; i++) {
        duplicate[i] = caves[i];
    }
    duplicate[3] = duplicate[2];
    CHECK(!webappletHookBuildProgram(1, base, scratch, duplicate, 28, out));

    uint64_t unaligned[28];
    for (unsigned i = 0; i < 28; i++) {
        unaligned[i] = caves[i];
    }
    unaligned[0] += 4;
    CHECK(!webappletHookBuildProgram(1, base, scratch, unaligned, 28, out));

    uint64_t tooFar[28];
    for (unsigned i = 0; i < 28; i++) {
        tooFar[i] = caves[0] + (uint64_t)i * 0x20000u;
    }
    CHECK(!webappletHookBuildProgram(1, base, scratch, tooFar, 28, out));
}

int main(void) {
    testProgramInfo();
    testMakeBranch();
    testBuildPrograms();
    if (g_failures != 0) {
        fprintf(stderr, "%d webapplet hook check(s) failed\n", g_failures);
        return 1;
    }
    printf("test_webapplet_hook: all checks passed\n");
    return 0;
}
