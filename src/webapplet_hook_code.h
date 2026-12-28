#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * In-memory FS hook for the Web Applet check on firmware 23.0.1 (exFAT FS
 * build). Offsets, original site words and the compressed /main byte offsets
 * come from ~/switch2-re/reports/fs/T143_fs-hook-web-applet.md.
 *
 * The hook edits two instructions in the running FS text (OpenFile and Read)
 * and places the replacement programs in unused 16-byte zero blocks of that
 * text. When the Read hook sees the Web Applet /main stream, it replaces the
 * 4-byte ns:vm state branch with an unconditional branch to the normal return
 * path of the applet. Switch 2 NSO0 headers flag the segment hashes in the
 * header flags; the hook clears those hash-valid bits in the header buffer so
 * the loader accepts the patched compressed text. Nothing is written to NAND
 * or SD.
 */
#define WEBAPPLET_HOOK_FS_TEXT_SIZE 0x24e000u
#define WEBAPPLET_HOOK_SCRATCH_OFFSET 0x11fea00u
#define WEBAPPLET_HOOK_ARM_B 0x14000000u
#define WEBAPPLET_HOOK_ARM_BL 0x94000000u
#define WEBAPPLET_HOOK_CAVE_BYTES 16u
#define WEBAPPLET_HOOK_PROGRAM_COUNT 2u
#define WEBAPPLET_HOOK_MAX_CAVES 32u
#define WEBAPPLET_HOOK_SCRATCH_BYTES 0x80u

typedef struct {
    uint32_t offset;        /* Hook site offset from the FS text base. */
    uint32_t original;      /* Instruction word in the unmodified FS text. */
    uint32_t branch_opcode; /* WEBAPPLET_HOOK_ARM_BL or WEBAPPLET_HOOK_ARM_B. */
    uint8_t cave_count;     /* 16-byte cave blocks the program needs. */
} WebappletHookProgramInfo;

/* Entry patch sites, in build order. OpenFile clears the target offset in
 * each new IFile wrapper; Read recognises the applet NSO header and patches
 * the 4-byte instruction in the compressed /main stream when the read range
 * covers it. */
const WebappletHookProgramInfo *webappletHookProgramInfo(void);

/* Builds one program's cave blocks. caves[i] are 16-byte aligned addresses
 * inside the FS text mapping; out receives cave_count * 16 bytes. text_base
 * is the start of that mapping and scratch is the absolute address of the
 * counter block in FS BSS. Returns false when the program does
 * not fit cave_count blocks, the cave addresses are not distinct and aligned,
 * or a branch would leave its immediate range. */
bool webappletHookBuildProgram(unsigned program, uint64_t text_base,
                               uint64_t scratch, const uint64_t *caves,
                               size_t cave_count, uint8_t *out);

/* Encodes a B/BL from one 4-byte aligned address to another. */
bool webappletHookMakeBranch(uint32_t opcode, uint64_t from, uint64_t to,
                             uint32_t *out);
