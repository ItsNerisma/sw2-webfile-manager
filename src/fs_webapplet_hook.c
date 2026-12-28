#include <string.h>

#include <switch.h>
#include <kaihen.h>
#include <kaihen/patch.h>

#include "fs_webapplet_hook.h"
#include "sw2log.h"
#include "webapplet_hook_code.h"

#define FS_PROGRAM_ID 0x0400000000000000ULL
#define HOOK_PATCH_COUNT 40u

/*
 * 16-byte zero blocks in the FS 23.0.1 exFAT text, each preceded by RET,
 * RETAB or B so it is padding after a terminal instruction in the unmodified
 * image. The installer still reads each block and skips any that another
 * patch has changed.
 */
static const uint32_t g_caveCandidates[] = {
    0x1430u, 0x1a10u, 0xe510u, 0xe830u, 0x2d350u, 0x2dfd0u,
    0x45830u, 0x45ad0u, 0x48890u, 0x53110u, 0x6b410u, 0x6c450u,
    0x79230u, 0x7c570u, 0x7f570u, 0x82af0u, 0x82d70u, 0x83630u,
    0x84a10u, 0x85e50u, 0x90cb0u, 0x96730u, 0xa3b50u, 0xa44d0u,
    0xab030u, 0xac890u, 0xae810u, 0xafeb0u, 0xb4890u, 0xb5170u,
    0xba730u, 0xc3470u, 0x11c110u, 0x1203f0u, 0x136850u, 0x1371d0u,
    0x13cd10u, 0x154590u, 0x154ab0u, 0x1568f0u, 0x162310u, 0x1631d0u,
    0x16add0u, 0x16f850u, 0x177190u, 0x17b870u, 0x17ca90u, 0x17e250u,
    0x17f4f0u, 0x180230u, 0x1847b0u, 0x1a9df0u, 0x1ac410u, 0x1af410u,
    0x1b15d0u, 0x1b18d0u, 0x1bb2f0u, 0x1c86d0u, 0x1d2a70u, 0x1d2b50u,
    0x1d3c90u, 0x1d5870u, 0x1e3390u, 0x1edc70u, 0x1f0030u, 0x1f83f0u,
    0x1f8e70u, 0x1fff90u, 0x20ab30u, 0x20b4f0u, 0x21a2d0u, 0x21c8b0u,
    0x220e70u, 0x22b090u, 0x237e70u, 0x2396d0u, 0x23b2f0u, 0x23b8f0u,
    0x244bf0u, 0x249710u, 0x249e90u,
};

#define CAVE_CANDIDATE_COUNT 81u
/* Keep each program's caves inside one 19-bit conditional-branch window
 * (range is +/-1 MiB), so b.ne/cbz targets inside the program always fit. */
#define CAVE_GROUP_SPAN 0xf0000u

_Static_assert(sizeof(g_caveCandidates) / sizeof(g_caveCandidates[0]) ==
               CAVE_CANDIDATE_COUNT, "cave candidate count");

static Service g_patchService;
static Handle g_fsProcess = INVALID_HANDLE;
static uint64_t g_scratch = 0;
static bool g_installed = false;

static Result badInput(void) {
    return MAKERESULT(Module_Libnx, LibnxError_BadInput);
}

static Result notFound(void) {
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

/* HEN's homebrew session for this plugin gives FS's process handle, which
 * kaihen/patch.h's calls require. */
static Result openFilesystemProcess(Handle *outProcess) {
    Service ldrRo;
    Result rc = smGetService(&ldrRo, "ldr:ro");
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = kaihenAttachProcess(&ldrRo);
    Service hen = {0};
    if (R_SUCCEEDED(rc)) {
        rc = kaihenOpenHomebrewSession(&ldrRo, &hen);
    }
    serviceClose(&ldrRo);
    if (R_FAILED(rc)) {
        return rc;
    }
    rc = henGetFilesystemProcess(&hen, outProcess);
    serviceClose(&hen);
    return rc;
}

/* Same mapping search as LayeredFS's findText: the FS text is the executable
 * CodeStatic region whose size selects the 23.0.1 exFAT build. */
static Result findTextBase(Service *ro, Handle fsProcess, uint64_t *outBase) {
    uint64_t address = 0;
    for (u32 region = 0; region < 4096; region++) {
        MemoryInfo info = {0};
        const Result rc =
            ouncehenQueryFsMemory(ro, fsProcess, address, &info);
        if (R_FAILED(rc)) {
            return rc;
        }
        if (info.type == MemType_CodeStatic && (info.perm & Perm_X)) {
            /* LayeredFS changes the last text page permission, which splits
             * the 0x24e000 text mapping into 0x24d000 + 0x1000 pages. Both
             * layouts cover every hook site and cave candidate. */
            if (info.size == WEBAPPLET_HOOK_FS_TEXT_SIZE ||
                info.size == WEBAPPLET_HOOK_FS_TEXT_SIZE - 0x1000u) {
                *outBase = info.addr;
                return 0;
            }
        }
        if (info.size == 0 || info.addr > UINT64_MAX - info.size ||
            info.addr + info.size <= address) {
            return notFound();
        }
        address = info.addr + info.size;
    }
    return notFound();
}

static Result verifySites(Service *ro, Handle fsProcess, uint64_t textBase) {
    const WebappletHookProgramInfo *info = webappletHookProgramInfo();
    for (unsigned i = 0; i < WEBAPPLET_HOOK_PROGRAM_COUNT; i++) {
        uint32_t word = 0;
        const uint64_t site = textBase + info[i].offset;
        Result rc = ouncehenReadFsCode(ro, fsProcess, site, &word,
                                       sizeof(word));
        if (R_SUCCEEDED(rc) && word != info[i].original) {
            logLine("webfile: webapplet hook site %u word 0x%08x != 0x%08x",
                    i, (unsigned)word, (unsigned)info[i].original);
            rc = badInput();
        }
        if (R_FAILED(rc)) {
            return rc;
        }
    }
    return 0;
}

/* The scratch area is unused padding in FS's last BSS page. Clear stale
 * counters left by an earlier install whose hooks are gone. */
static Result prepareScratch(Service *ro, Handle fsProcess, uint64_t scratch) {
    MemoryInfo info = {0};
    Result rc = ouncehenQueryFsMemory(ro, fsProcess, scratch, &info);
    if (R_FAILED(rc)) {
        return rc;
    }
    if (info.type != MemType_CodeMutable || (info.perm & Perm_Rw) == 0 ||
        info.attr != 0 || info.size < WEBAPPLET_HOOK_SCRATCH_BYTES ||
        scratch < info.addr ||
        info.size - WEBAPPLET_HOOK_SCRATCH_BYTES < scratch - info.addr) {
        return badInput();
    }
    uint8_t current[WEBAPPLET_HOOK_SCRATCH_BYTES];
    rc = ouncehenReadFsCode(ro, fsProcess, scratch, current,
                            sizeof(current));
    if (R_FAILED(rc)) {
        return rc;
    }
    static const uint8_t zeros[WEBAPPLET_HOOK_SCRATCH_BYTES] = {0};
    if (memcmp(current, zeros, sizeof(zeros)) == 0) {
        return 0;
    }
    return ouncehenReplaceFsMutable(ro, fsProcess, scratch, current, zeros,
                                    sizeof(zeros));
}

static uint32_t totalCaves(const WebappletHookProgramInfo *info) {
    uint32_t count = 0;
    for (unsigned i = 0; i < WEBAPPLET_HOOK_PROGRAM_COUNT; i++) {
        count += info[i].cave_count;
    }
    return count;
}

/* Reads every candidate block and keeps the ones that are still zero. Other
 * patches installed in FS first (home-tiles uses its own caves) make some
 * candidates dirty; those are skipped. */
static Result collectZeroCaves(Service *ro, Handle fsProcess,
                               uint64_t textBase, uint64_t *pool,
                               size_t *outCount) {
    static const uint8_t zeros[WEBAPPLET_HOOK_CAVE_BYTES] = {0};
    size_t count = 0;
    for (unsigned i = 0; i < CAVE_CANDIDATE_COUNT; i++) {
        const uint64_t address = textBase + g_caveCandidates[i];
        uint8_t bytes[WEBAPPLET_HOOK_CAVE_BYTES];
        const Result rc = ouncehenReadFsCode(ro, fsProcess, address, bytes,
                                             sizeof(bytes));
        if (R_FAILED(rc)) {
            return rc;
        }
        if (memcmp(bytes, zeros, sizeof(zeros)) == 0) {
            pool[count++] = address;
        }
    }
    *outCount = count;
    return 0;
}

/* Assigns each program a group of nearby zero caves, in program order, and
 * writes them contiguously into caves[] at each program's offset. */
static Result chooseCaveGroups(const WebappletHookProgramInfo *info,
                               uint64_t textBase, const uint64_t *pool,
                               size_t poolCount, uint64_t *caves) {
    bool used[CAVE_CANDIDATE_COUNT] = {false};
    uint8_t blocks[WEBAPPLET_HOOK_MAX_CAVES * WEBAPPLET_HOOK_CAVE_BYTES];
    size_t caveOffset = 0;
    for (unsigned program = 0; program < WEBAPPLET_HOOK_PROGRAM_COUNT;
         program++) {
        const size_t wanted = info[program].cave_count;
        bool found = false;
        for (size_t start = 0; start < poolCount && !found; start++) {
            if (used[start]) {
                continue;
            }
            size_t pick[WEBAPPLET_HOOK_MAX_CAVES];
            size_t pickCount = 0;
            for (size_t j = start; j < poolCount && pickCount < wanted;
                 j++) {
                if (used[j]) {
                    continue;
                }
                if (pool[j] - pool[start] > CAVE_GROUP_SPAN) {
                    break;
                }
                pick[pickCount++] = j;
            }
            if (pickCount != wanted) {
                continue;
            }
            uint64_t group[WEBAPPLET_HOOK_MAX_CAVES];
            for (size_t k = 0; k < wanted; k++) {
                group[k] = pool[pick[k]];
            }
            /* Also checks conditional branches to the original FS sites. */
            if (!webappletHookBuildProgram(
                    program, textBase,
                    textBase + WEBAPPLET_HOOK_SCRATCH_OFFSET, group, wanted,
                    blocks)) {
                continue;
            }
            for (size_t k = 0; k < wanted; k++) {
                used[pick[k]] = true;
                caves[caveOffset + k] = group[k];
            }
            caveOffset += wanted;
            found = true;
        }
        if (!found) {
            return notFound();
        }
    }
    return 0;
}

static void rollbackPatches(Service *ro, OuncehenCodePatch *patches,
                            size_t count) {
    while (count > 0) {
        OuncehenCodePatch *patch = &patches[--count];
        if (patch->active) {
            const Result rc = ouncehenRemoveFsCodePatch(ro, patch);
            if (R_FAILED(rc)) {
                logLine("webfile: webapplet hook rollback rc=0x%08x",
                        (unsigned)rc);
            }
        }
    }
}

static Result installCaves(Service *ro, Handle fsProcess, uint64_t textBase,
                           const uint64_t *caves,
                           const WebappletHookProgramInfo *info,
                           OuncehenCodePatch *patches, size_t *patchCount) {
    static const uint8_t zeros[WEBAPPLET_HOOK_CAVE_BYTES] = {0};
    uint32_t caveIndex = 0;
    for (unsigned program = 0; program < WEBAPPLET_HOOK_PROGRAM_COUNT;
         program++) {
        const unsigned count = info[program].cave_count;
        uint8_t blocks[WEBAPPLET_HOOK_MAX_CAVES][WEBAPPLET_HOOK_CAVE_BYTES];
        if (!webappletHookBuildProgram(
                program, textBase,
                textBase + WEBAPPLET_HOOK_SCRATCH_OFFSET, &caves[caveIndex],
                count, &blocks[0][0])) {
            logLine("webfile: hook build failed program=%u count=%u first=0x%llx last=0x%llx",
                    program, count,
                    (unsigned long long)caves[caveIndex],
                    (unsigned long long)caves[caveIndex + count - 1]);
            return badInput();
        }
        for (unsigned block = 0; block < count; block++) {
            OuncehenCodePatch *patch = &patches[*patchCount];
            const Result rc = ouncehenInstallFsCodePatch(
                ro, fsProcess, caves[caveIndex + block], zeros, blocks[block],
                sizeof(blocks[block]), patch);
            if (R_SUCCEEDED(rc) || patch->active) {
                (*patchCount)++;
            }
            if (R_FAILED(rc)) {
                logLine("webfile: hook cave patch failed program=%u block=%u addr=0x%llx rc=0x%08x",
                        program, block, (unsigned long long)caves[caveIndex + block],
                        (unsigned)rc);
                return rc;
            }
        }
        caveIndex += count;
    }
    return 0;
}

static Result installSites(Service *ro, Handle fsProcess, uint64_t textBase,
                           const uint64_t *caves,
                           const WebappletHookProgramInfo *info,
                           OuncehenCodePatch *patches, size_t *patchCount) {
    uint32_t caveIndex = 0;
    for (unsigned program = 0; program < WEBAPPLET_HOOK_PROGRAM_COUNT;
         program++) {
        const uint64_t site = textBase + info[program].offset;
        uint32_t replacement = 0;
        if (!webappletHookMakeBranch(info[program].branch_opcode, site,
                                     caves[caveIndex], &replacement)) {
            return badInput();
        }
        const uint32_t original = info[program].original;
        OuncehenCodePatch *patch = &patches[*patchCount];
        const Result rc = ouncehenInstallFsCodePatch(
            ro, fsProcess, site, &original, &replacement, sizeof(original),
            patch);
        if (R_SUCCEEDED(rc) || patch->active) {
            (*patchCount)++;
        }
        if (R_FAILED(rc)) {
            return rc;
        }
        caveIndex += info[program].cave_count;
    }
    return 0;
}

static Result installHook(Handle fsProcess, uint32_t *stage) {
    const WebappletHookProgramInfo *info = webappletHookProgramInfo();
    *stage = WEBAPPLET_HOOK_STAGE_FS_IMAGE;

    uint64_t programId = 0;
    Result rc = svcGetInfo(&programId, InfoType_ProgramId, fsProcess, 0);
    if (R_SUCCEEDED(rc) && programId != FS_PROGRAM_ID) {
        rc = badInput();
    }
    uint64_t textBase = 0;
    if (R_SUCCEEDED(rc)) {
        rc = findTextBase(&g_patchService, fsProcess, &textBase);
    }
    if (R_SUCCEEDED(rc)) {
        rc = verifySites(&g_patchService, fsProcess, textBase);
    }
    if (R_FAILED(rc)) {
        return rc;
    }

    *stage = WEBAPPLET_HOOK_STAGE_SCRATCH;
    const uint64_t scratch = textBase + WEBAPPLET_HOOK_SCRATCH_OFFSET;
    rc = prepareScratch(&g_patchService, fsProcess, scratch);
    if (R_FAILED(rc)) {
        return rc;
    }

    *stage = WEBAPPLET_HOOK_STAGE_CAVES;
    uint32_t needed = totalCaves(info);
    if (needed > HOOK_PATCH_COUNT -
                     WEBAPPLET_HOOK_PROGRAM_COUNT) {
        return badInput();
    }
    uint64_t pool[CAVE_CANDIDATE_COUNT];
    size_t poolCount = 0;
    rc = collectZeroCaves(&g_patchService, fsProcess, textBase, pool,
                          &poolCount);
    if (R_FAILED(rc)) {
        return rc;
    }
    uint64_t caves[HOOK_PATCH_COUNT];
    rc = chooseCaveGroups(info, textBase, pool, poolCount, caves);
    if (R_FAILED(rc)) {
        logLine("webfile: hook cave selection failed pool=%u needed=%u", (unsigned)poolCount, (unsigned)needed);
        return rc;
    }
    logLine("webfile: hook caves first=0x%llx last=0x%llx pool=%u",
            (unsigned long long)caves[0],
            (unsigned long long)caves[needed - 1], (unsigned)poolCount);

    *stage = WEBAPPLET_HOOK_STAGE_INSTALL_CAVES;
    OuncehenCodePatch patches[HOOK_PATCH_COUNT];
    memset(patches, 0, sizeof(patches));
    size_t patchCount = 0;
    rc = installCaves(&g_patchService, fsProcess, textBase, caves, info,
                      patches, &patchCount);
    if (R_SUCCEEDED(rc)) {
        *stage = WEBAPPLET_HOOK_STAGE_INSTALL_SITES;
        rc = installSites(&g_patchService, fsProcess, textBase, caves, info,
                          patches, &patchCount);
    }
    if (R_FAILED(rc)) {
        rollbackPatches(&g_patchService, patches, patchCount);
        return rc;
    }
    g_scratch = scratch;
    logLine("webfile: webapplet hook installed text=0x%llx caves=%u",
            (unsigned long long)textBase, (unsigned)needed);
    return 0;
}

bool fsWebappletHookReadDebug(WebappletHookDebug *out) {
    if (!out || !g_installed || g_fsProcess == INVALID_HANDLE) {
        return false;
    }
    uint8_t bytes[0x70];
    if (R_FAILED(ouncehenReadFsCode(&g_patchService, g_fsProcess, g_scratch,
                                    bytes, sizeof(bytes)))) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    memcpy(&out->readCount, bytes + 0x00, sizeof(uint64_t));
    memcpy(&out->headerMatches, bytes + 0x08, sizeof(uint64_t));
    memcpy(&out->patchedReads, bytes + 0x10, sizeof(uint64_t));
    memcpy(&out->lastReadOffset, bytes + 0x18, sizeof(uint64_t));
    memcpy(&out->lastReadCount, bytes + 0x20, sizeof(uint64_t));
    memcpy(&out->lastHeaderWord, bytes + 0x28, sizeof(uint64_t));
    memcpy(&out->lastTarget, bytes + 0x30, sizeof(uint64_t));
    memcpy(&out->targetReads, bytes + 0x38, sizeof(uint64_t));
    memcpy(&out->lastTargetWrapper, bytes + 0x40, sizeof(uint64_t));
    memcpy(&out->targetRangeHits, bytes + 0x48, sizeof(uint64_t));
    memcpy(&out->lastTargetWord, bytes + 0x50, sizeof(uint64_t));
    memcpy(&out->lastHeaderWrapper, bytes + 0x58, sizeof(uint64_t));
    memcpy(&out->flagWrites, bytes + 0x68, sizeof(uint64_t));
    return true;
}

WebappletHookStatus fsWebappletHookInstall(void) {
    WebappletHookStatus status = {false, WEBAPPLET_HOOK_STAGE_SERVICES, 0};
    Handle fsProcess = INVALID_HANDLE;
    status.result = openFilesystemProcess(&fsProcess);
    if (R_FAILED(status.result)) {
        logLine("webfile: webapplet hook services rc=0x%08x",
                (unsigned)status.result);
        return status;
    }

    status.stage = WEBAPPLET_HOOK_STAGE_PATCH_SERVICE;
    status.result = ouncehenOpenCodePatchService(&g_patchService);
    if (R_SUCCEEDED(status.result)) {
        status.result = installHook(fsProcess, &status.stage);
        if (R_SUCCEEDED(status.result)) {
            status.installed = true;
            status.stage = WEBAPPLET_HOOK_STAGE_DONE;
            g_fsProcess = fsProcess;
            g_installed = true;
            return status;
        }
        logLine("webfile: webapplet hook failed stage=%u rc=0x%08x",
                (unsigned)status.stage, (unsigned)status.result);
        serviceClose(&g_patchService);
    } else {
        logLine("webfile: webapplet hook patch service rc=0x%08x",
                (unsigned)status.result);
    }
    svcCloseHandle(fsProcess);
    return status;
}
