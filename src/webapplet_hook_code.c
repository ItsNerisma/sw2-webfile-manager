#include "webapplet_hook_code.h"

#include <string.h>

#define ARM_B 0x14000000u
#define ARM_BL 0x94000000u
#define HOOK_MAX_OPS 96u

enum {
    OP_RAW,
    OP_C19,
    OP_B,
    OP_C19_BASE,
    OP_B_BASE,
    OP_ADRP,
};

typedef struct {
    uint32_t word;
    uint8_t kind;
    uint8_t target;      /* Internal op index for OP_C19 and OP_B. */
    int32_t base_offset; /* FS text offset for the *_BASE kinds. */
} HookOp;

/* Scratch layout in FS BSS at WEBAPPLET_HOOK_SCRATCH_OFFSET:
 *   +0x00 read count
 *   +0x08 /main header build ID matches
 *   +0x10 patched instruction count
 *   +0x18 last read file offset, +0x20 last read byte count
 *   +0x28 last header word inspected, +0x30 last matched target offset
 *   +0x50 last target word
 *   +0x68 header hash-flag update count
 * Diagnostics only: the hook keeps the target offset in the IFile wrapper's
 * unused +0x1c dword, initialized by the OpenFile hook. */

/* Registers at the two FS sites, from the decompiled functions:
 * OpenFile (0x104740): x22 is the newly allocated IFile wrapper and x0 the
 *   old object the original CBZ tests. The wrapper vtable methods never
 *   access the padding dword at +0x1c.
 * Read (0x104fb0): x23 is the wrapper, x22 the file offset, x20 the buffer,
 *   x8 the byte count loaded by the stolen instruction, and x9..x13 are
 *   caller-saved. The epilogue restores x20..x23 from the stack. */

static const HookOp g_programOpenFile[] = {
    {0xb9001edfu, OP_RAW, 0, 0},            /* 0 str wzr, [x22, #0x1c] */
    {0xb94002e9u, OP_RAW, 0, 0},            /* 1 ldr w9, [x23] */
    {0x528da5eau, OP_RAW, 0, 0},            /* 2 movz w10, #0x6d2f */
    {0x72ad2c2au, OP_RAW, 0, 0},            /* 3 movk w10, #0x6961 */
    {0x6b0a013fu, OP_RAW, 0, 0},            /* 4 cmp w9, w10 */
    {0x54000001u, OP_C19, 12, 0},           /* 5 b.ne B_orig */
    {0x79400ae9u, OP_RAW, 0, 0},            /* 6 ldrh w9, [x23, #4] */
    {0x7101b93fu, OP_RAW, 0, 0},            /* 7 cmp w9, #0x6e */
    {0x54000001u, OP_C19, 12, 0},           /* 8 b.ne B_orig */
    {0x529fffe9u, OP_RAW, 0, 0},            /* 9 movz w9, #0xffff */
    {0x72aa55e9u, OP_RAW, 0, 0},            /* 10 movk w9, #0x52af */
    {0xb9001ec9u, OP_RAW, 0, 0},            /* 11 str w9, [x22, #0x1c] */
    {0xb4000000u, OP_C19_BASE, 0, 0x104828}, /* 12 cbz x0, 0x104828 */
    {0x14000000u, OP_B_BASE, 0, 0x104744},   /* 13 b 0x104744 */
};

static const HookOp g_programRead[] = {
    {0xf9400fa8u, OP_RAW, 0, 0}, /* 0 ldr x8, [x29, #0x18] */
    {0x90000009u, OP_ADRP, 0, 0}, /* 1 adrp x9, SCRATCH */
    {0x91280129u, OP_RAW, 0, 0}, /* 2 add x9, x9, #0xa00 */
    {0xf940012au, OP_RAW, 0, 0}, /* 3 ldr x10, [x9] */
    {0x9100054au, OP_RAW, 0, 0}, /* 4 add x10, x10, #1 */
    {0xf900012au, OP_RAW, 0, 0}, /* 5 str x10, [x9] */
    {0xf9000d36u, OP_RAW, 0, 0}, /* 6 str x22, [x9, #0x18] */
    {0xf9001128u, OP_RAW, 0, 0}, /* 7 str x8, [x9, #0x20] */
    {0xf10102dfu, OP_RAW, 0, 0}, /* 8 cmp x22, #0x40 */
    {0x54000008u, OP_C19, 49, 0}, /* 9 b.hi skip_header */
    {0xd280080bu, OP_RAW, 0, 0}, /* 10 movz x11, #0x40 */
    {0xcb16016bu, OP_RAW, 0, 0}, /* 11 sub x11, x11, x22 */
    {0x9100216cu, OP_RAW, 0, 0}, /* 12 add x12, x11, #8 */
    {0xeb08019fu, OP_RAW, 0, 0}, /* 13 cmp x12, x8 */
    {0x54000008u, OP_C19, 49, 0}, /* 14 b.hi skip_header */
    {0xb86b6a8cu, OP_RAW, 0, 0}, /* 15 ldr w12, [x20, x11] */
    {0xb900292cu, OP_RAW, 0, 0}, /* 16 str w12, [x9, #0x28] */
    {0x5292910du, OP_RAW, 0, 0}, /* 17 movz w13, #0x9488 */
    {0x72a7e3cdu, OP_RAW, 0, 0}, /* 18 movk w13, #0x3f1e */
    {0x6b0d019fu, OP_RAW, 0, 0}, /* 19 cmp w12, w13 */
    {0x54000000u, OP_C19, 28, 0}, /* 20 b.eq header_1043 */
    {0x528d9aadu, OP_RAW, 0, 0}, /* 21 movz w13, #0x6cd5 */
    {0x72b19cadu, OP_RAW, 0, 0}, /* 22 movk w13, #0x8ce5 */
    {0x6b0d019fu, OP_RAW, 0, 0}, /* 23 cmp w12, w13 */
    {0x54000001u, OP_C19, 49, 0}, /* 24 b.ne skip_header */
    {0x5281b3eau, OP_RAW, 0, 0}, /* 25 movz w10, #0xd9f */
    {0x72aa342au, OP_RAW, 0, 0}, /* 26 movk w10, #0x51a1 */
    {0x14000000u, OP_B, 30, 0}, /* 27 b header_store */
    {0x5281c6aau, OP_RAW, 0, 0}, /* 28 header_1043: movz w10, #0xe35 */
    {0x72aa342au, OP_RAW, 0, 0}, /* 29 movk w10, #0x51a1 */
    {0xb9001eeau, OP_RAW, 0, 0}, /* 30 header_store: str w10, [x23, #0x1c] */
    {0xb900312au, OP_RAW, 0, 0}, /* 31 str w10, [x9, #0x30] */
    {0xb900612au, OP_RAW, 0, 0}, /* 32 str w10, [x9, #0x60] */
    {0xf940052bu, OP_RAW, 0, 0}, /* 33 ldr x11, [x9, #8] */
    {0x9100056bu, OP_RAW, 0, 0}, /* 34 add x11, x11, #1 */
    {0xf900052bu, OP_RAW, 0, 0}, /* 35 str x11, [x9, #8] */
    {0xf9002d37u, OP_RAW, 0, 0}, /* 36 str x23, [x9, #0x58] */
    {0xf10032dfu, OP_RAW, 0, 0}, /* 37 cmp x22, #0x0c */
    {0x54000008u, OP_C19, 49, 0}, /* 38 b.hi skip_flags */
    {0xd280018bu, OP_RAW, 0, 0}, /* 39 movz x11, #0x0c */
    {0xcb16016bu, OP_RAW, 0, 0}, /* 40 sub x11, x11, x22 */
    {0x9100116cu, OP_RAW, 0, 0}, /* 41 add x12, x11, #4 */
    {0xeb08019fu, OP_RAW, 0, 0}, /* 42 cmp x12, x8 */
    {0x54000008u, OP_C19, 49, 0}, /* 43 b.hi skip_flags */
    {0x528008ecu, OP_RAW, 0, 0}, /* 44 movz w12, #0x47 */
    {0xb82b6a8cu, OP_RAW, 0, 0}, /* 45 str w12, [x20, x11] */
    {0xf940352bu, OP_RAW, 0, 0}, /* 46 ldr x11, [x9, #0x68] */
    {0x9100056bu, OP_RAW, 0, 0}, /* 47 add x11, x11, #1 */
    {0xf900352bu, OP_RAW, 0, 0}, /* 48 str x11, [x9, #0x68] */
    {0xb9401eeau, OP_RAW, 0, 0}, /* 49 skip_flags: ldr w10, [x23, #0x1c] */
    {0x53187d4cu, OP_RAW, 0, 0}, /* 50 lsr w12, w10, #24 */
    {0x7101499fu, OP_RAW, 0, 0}, /* 51 cmp w12, #0x52 */
    {0x54000001u, OP_C19, 54, 0}, /* 52 b.ne not_marker */
    {0xb940612au, OP_RAW, 0, 0}, /* 53 ldr w10, [x9, #0x60] */
    {0x53187d4cu, OP_RAW, 0, 0}, /* 54 not_marker: lsr w12, w10, #24 */
    {0x7101459fu, OP_RAW, 0, 0}, /* 55 cmp w12, #0x51 */
    {0x54000001u, OP_C19, 84, 0}, /* 56 b.ne C_done */
    {0x1200514au, OP_RAW, 0, 0}, /* 57 and w10, w10, #0x1fffff */
    {0xf9401d2bu, OP_RAW, 0, 0}, /* 58 ldr x11, [x9, #0x38] */
    {0x9100056bu, OP_RAW, 0, 0}, /* 59 add x11, x11, #1 */
    {0xf9001d2bu, OP_RAW, 0, 0}, /* 60 str x11, [x9, #0x38] */
    {0xf9002137u, OP_RAW, 0, 0}, /* 61 str x23, [x9, #0x40] */
    {0xcb16014bu, OP_RAW, 0, 0}, /* 62 sub x11, x10, x22 */
    {0xeb08017fu, OP_RAW, 0, 0}, /* 63 cmp x11, x8 */
    {0x54000002u, OP_C19, 84, 0}, /* 64 b.hs C_done */
    {0x9100116cu, OP_RAW, 0, 0}, /* 65 add x12, x11, #4 */
    {0xeb08019fu, OP_RAW, 0, 0}, /* 66 cmp x12, x8 */
    {0x54000008u, OP_C19, 84, 0}, /* 67 b.hi C_done */
    {0xf940252cu, OP_RAW, 0, 0}, /* 68 ldr x12, [x9, #0x48] */
    {0x9100058cu, OP_RAW, 0, 0}, /* 69 add x12, x12, #1 */
    {0xf900252cu, OP_RAW, 0, 0}, /* 70 str x12, [x9, #0x48] */
    {0xb86b6a8cu, OP_RAW, 0, 0}, /* 71 ldr w12, [x20, x11] */
    {0xb900512cu, OP_RAW, 0, 0}, /* 72 str w12, [x9, #0x50] */
    {0x5280180du, OP_RAW, 0, 0}, /* 73 movz w13, #0xc0 */
    {0x72aa800du, OP_RAW, 0, 0}, /* 74 movk w13, #0x5400, lsl #16 */
    {0x6b0d019fu, OP_RAW, 0, 0}, /* 75 cmp w12, w13 */
    {0x54000001u, OP_C19, 84, 0}, /* 76 b.ne C_done */
    {0x529ffa4cu, OP_RAW, 0, 0}, /* 77 movz w12, #0xffd2 */
    {0x72a2ffecu, OP_RAW, 0, 0}, /* 78 movk w12, #0x17ff, lsl #16 */
    {0xb82b6a8cu, OP_RAW, 0, 0}, /* 79 str w12, [x20, x11] */
    {0xf940092bu, OP_RAW, 0, 0}, /* 80 ldr x11, [x9, #0x10] */
    {0x9100056bu, OP_RAW, 0, 0}, /* 81 add x11, x11, #1 */
    {0xf900092bu, OP_RAW, 0, 0}, /* 82 str x11, [x9, #0x10] */
    {0xd5033bbfu, OP_RAW, 0, 0}, /* 83 dmb ish */
    {0x14000000u, OP_B_BASE, 0, 0x104fbcu}, /* 84 C_done: b 0x104fbc */
};

static const WebappletHookProgramInfo g_programInfo[WEBAPPLET_HOOK_PROGRAM_COUNT] = {
    {0x104740u, 0xb4000740u, ARM_B, 5},
    {0x104fb0u, 0xf9400fa8u, ARM_B, 28},
};

const WebappletHookProgramInfo *webappletHookProgramInfo(void) {
    return g_programInfo;
}


static bool opIsTerminal(const HookOp *op) {
    return op->kind == OP_B || op->kind == OP_B_BASE;
}

/* Packs ops into 16-byte blocks: each block holds three free slots plus a
 * branch to the next block, unless the fourth slot is itself a terminal
 * branch. The slots do not need to be contiguous in memory. */
static int placeOps(const HookOp *ops, size_t len, int maxCaves,
                    int cave[HOOK_MAX_OPS], int slot[HOOK_MAX_OPS],
                    bool link[WEBAPPLET_HOOK_MAX_CAVES]) {
    int caveIndex = -1;
    int slotIndex = 0;
    memset(link, 0, sizeof(bool) * WEBAPPLET_HOOK_MAX_CAVES);
    for (size_t i = 0; i < len; i++) {
        if (slotIndex == 3 && i != len - 1u && !opIsTerminal(&ops[i])) {
            if (caveIndex >= 0 && caveIndex < maxCaves) {
                link[caveIndex] = true;
            }
            caveIndex++;
            slotIndex = 0;
        }
        if (caveIndex < 0) {
            caveIndex = 0;
        }
        if (caveIndex >= maxCaves) {
            return -1;
        }
        cave[i] = caveIndex;
        slot[i] = slotIndex;
        if (++slotIndex == 4) {
            caveIndex++;
            slotIndex = 0;
        }
    }
    return slotIndex != 0 ? caveIndex + 1 : caveIndex;
}

static bool encodeBranch26(uint32_t opcode, uint64_t from, uint64_t to,
                           uint32_t *out) {
    if (!out || (from & 3u) != 0u || (to & 3u) != 0u) {
        return false;
    }
    const int64_t delta = (int64_t)(to - from);
    if (delta < -((int64_t)1 << 27) || delta >= ((int64_t)1 << 27)) {
        return false;
    }
    const int64_t immediate = delta / 4;
    *out = (opcode & 0xfc000000u) | ((uint32_t)immediate & 0x03ffffffu);
    return true;
}

static bool encodeBranch19(uint32_t opcode, uint64_t from, uint64_t to,
                           uint32_t *out) {
    if (!out || (from & 3u) != 0u || (to & 3u) != 0u) {
        return false;
    }
    const int64_t delta = (int64_t)(to - from);
    if (delta < -((int64_t)1 << 20) || delta >= ((int64_t)1 << 20)) {
        return false;
    }
    const int64_t immediate = delta / 4;
    *out = (opcode & ~0x00ffffe0u) |
           (((uint32_t)immediate & 0x7ffffu) << 5);
    return true;
}

static bool encodeAdrp(uint32_t opcode, uint64_t from, uint64_t to,
                       uint32_t *out) {
    if (!out || (from & 3u) != 0u) {
        return false;
    }
    const int64_t pages =
        ((int64_t)(to & ~(uint64_t)0xfff) -
         (int64_t)(from & ~(uint64_t)0xfff)) >> 12;
    if (pages < -((int64_t)1 << 20) || pages >= ((int64_t)1 << 20)) {
        return false;
    }
    const uint32_t immlo = (uint32_t)pages & 3u;
    const uint32_t immhi = ((uint32_t)pages >> 2) & 0x7ffffu;
    *out = (opcode & ~0x60ffffe0u) | (immlo << 29) | (immhi << 5);
    return true;
}

bool webappletHookMakeBranch(uint32_t opcode, uint64_t from, uint64_t to,
                             uint32_t *out) {
    return encodeBranch26(opcode, from, to, out);
}

static void putLe32(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)(value & 0xffu);
    out[1] = (uint8_t)((value >> 8) & 0xffu);
    out[2] = (uint8_t)((value >> 16) & 0xffu);
    out[3] = (uint8_t)((value >> 24) & 0xffu);
}

static bool buildProgram(const HookOp *ops, size_t len, uint64_t textBase,
                         uint64_t scratch, const uint64_t *caves,
                         size_t caveCount, uint8_t *out) {
    if (!ops || !caves || !out || len == 0u || len > HOOK_MAX_OPS ||
        caveCount == 0u || caveCount > WEBAPPLET_HOOK_MAX_CAVES) {
        return false;
    }
    for (size_t i = 0; i < caveCount; i++) {
        if ((caves[i] & 15u) != 0u) {
            return false;
        }
        for (size_t j = 0; j < i; j++) {
            if (caves[j] == caves[i]) {
                return false;
            }
        }
    }
    int cave[HOOK_MAX_OPS];
    int slot[HOOK_MAX_OPS];
    bool link[WEBAPPLET_HOOK_MAX_CAVES];
    const int needed =
        placeOps(ops, len, (int)caveCount, cave, slot, link);
    if (needed != (int)caveCount) {
        return false;
    }

    memset(out, 0, caveCount * WEBAPPLET_HOOK_CAVE_BYTES);
    uint64_t at[HOOK_MAX_OPS];
    for (size_t i = 0; i < len; i++) {
        at[i] = caves[cave[i]] + (uint64_t)slot[i] * 4u;
    }
    for (size_t i = 0; i < len; i++) {
        const HookOp *op = &ops[i];
        uint32_t word = op->word;
        bool ok = true;
        switch (op->kind) {
        case OP_C19:
            ok = encodeBranch19(op->word, at[i], at[op->target], &word);
            break;
        case OP_B:
            ok = encodeBranch26(ARM_B, at[i], at[op->target], &word);
            break;
        case OP_C19_BASE:
            ok = encodeBranch19(op->word, at[i],
                                textBase + (uint64_t)(uint32_t)op->base_offset,
                                &word);
            break;
        case OP_B_BASE:
            ok = encodeBranch26(ARM_B, at[i],
                                textBase + (uint64_t)(uint32_t)op->base_offset,
                                &word);
            break;
        case OP_ADRP:
            ok = encodeAdrp(op->word, at[i], scratch, &word);
            break;
        case OP_RAW:
        default:
            break;
        }
        if (!ok) {
            return false;
        }
        putLe32(out + (size_t)cave[i] * WEBAPPLET_HOOK_CAVE_BYTES +
                    (size_t)slot[i] * 4u,
                word);
    }
    for (size_t c = 0; c + 1u < caveCount; c++) {
        if (!link[c]) {
            continue;
        }
        uint32_t branch = 0;
        if (!encodeBranch26(ARM_B,
                            caves[c] + WEBAPPLET_HOOK_CAVE_BYTES - 4u,
                            caves[c + 1u], &branch)) {
            return false;
        }
        putLe32(out + c * WEBAPPLET_HOOK_CAVE_BYTES +
                    WEBAPPLET_HOOK_CAVE_BYTES - 4u,
                branch);
    }
    return true;
}

bool webappletHookBuildProgram(unsigned program, uint64_t text_base,
                               uint64_t scratch, const uint64_t *caves,
                               size_t cave_count, uint8_t *out) {
    static const struct {
        const HookOp *ops;
        size_t count;
    } programs[WEBAPPLET_HOOK_PROGRAM_COUNT] = {
        {g_programOpenFile,
         sizeof(g_programOpenFile) / sizeof(g_programOpenFile[0])},
        {g_programRead, sizeof(g_programRead) / sizeof(g_programRead[0])},
    };
    if (program >= WEBAPPLET_HOOK_PROGRAM_COUNT) {
        return false;
    }
    return buildProgram(programs[program].ops, programs[program].count,
                        text_base, scratch, caves, cave_count, out);
}
