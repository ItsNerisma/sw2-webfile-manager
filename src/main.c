#include <switch.h>

#include "child_sm.h"
#include "platform.h"
#include "server.h"

// Same launch shape as the loader's child probe: no applet, an explicit 2 MiB
// heap and no implicit service pre-initialization before main runs.
u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x200000;

#define SM_HANDSHAKE_TIMEOUT_MS 4000u

void __appInit(void) {
}

void __appExit(void) {
}

int main(void) {
    const Result smRc = smInitialize();
    if (R_FAILED(smRc)) {
        return (int)smRc;
    }

    // The loader waits ~5 s for this handshake after StartProcess. On a
    // timeout or failure the original sm: session stays usable, so the server
    // still starts when launched without the loader.
    const ChildSmResult handshake =
        childSmAttachProxy(SM_HANDSHAKE_TIMEOUT_MS);
    serverSetSmDiagnostics(handshake.rc == 0, handshake.stage,
                           (uint32_t)handshake.rc, handshake.hasFs,
                           handshake.hasFsProcess);

    uint32_t fsInitRc = 0;
    if (!platFsInit(&fsInitRc)) {
        // A filesystem failure must not hide the HTTP diagnostics: the server
        // still starts and reports sd_unavailable on the API.
    }

    const int result = serverRun(7777, fsInitRc);
    platFsExit();
    smExit();
    return result;
}
