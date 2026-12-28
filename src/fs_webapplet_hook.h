#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Progress stages reported in /api/health. */
enum {
    WEBAPPLET_HOOK_STAGE_NOT_RUN = 0,
    WEBAPPLET_HOOK_STAGE_SERVICES = 1,
    WEBAPPLET_HOOK_STAGE_PATCH_SERVICE = 2,
    WEBAPPLET_HOOK_STAGE_FS_IMAGE = 3,
    WEBAPPLET_HOOK_STAGE_SCRATCH = 4,
    WEBAPPLET_HOOK_STAGE_CAVES = 5,
    WEBAPPLET_HOOK_STAGE_INSTALL_CAVES = 6,
    WEBAPPLET_HOOK_STAGE_INSTALL_SITES = 7,
    WEBAPPLET_HOOK_STAGE_DONE = 8,
};

typedef struct {
    bool installed;
    uint32_t stage;
    uint32_t result; /* Last failing Result, or 0 when installed. */
} WebappletHookStatus;

/* Values the installed caves record in FS scratch memory. Used to diagnose
 * whether a launch reaches the Read hook and recognises the applet header. */
typedef struct {
    uint64_t readCount;
    uint64_t headerMatches;
    uint64_t patchedReads;
    uint64_t lastReadOffset;
    uint64_t lastReadCount;
    uint64_t lastHeaderWord;
    uint64_t lastTarget;
    uint64_t targetReads;
    uint64_t lastTargetWrapper;
    uint64_t targetRangeHits;
    uint64_t lastTargetWord;
    uint64_t lastHeaderWrapper;
    uint64_t flagWrites;
} WebappletHookDebug;

/* Installs the in-memory FS hook that turns the Web Applet's unavailable
 * state into a normal launch. Takes FS's process handle through kaiHEN's
 * ldr:ro/homebrew session and patches FS through ro:dmnt. The ro:dmnt
 * session stays open for the plugin lifetime so RO keeps the patches; when
 * the plugin exits RO restores the two original instructions. */
WebappletHookStatus fsWebappletHookInstall(void);

/* Reads the counter block from FS scratch memory. Only valid after a
 * successful fsWebappletHookInstall() and must run on one thread at a time. */
bool fsWebappletHookReadDebug(WebappletHookDebug *out);
