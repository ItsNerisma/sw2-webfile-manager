#include <switch.h>
#include <kaihen/plugin.h>

#include "fs_webapplet_hook.h"
#include "platform.h"
#include "server.h"
#include "startup_notification.h"
#include "sw2log.h"

// Only the plugin runtime can install the service sessions from bootstrap.
u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x200000;

void __appInit(void) {}
void __appExit(void) {}

int main(void) {
    Handle ready = INVALID_HANDLE;
    Result rc = pluginRuntimeInitialize(&ready);
    if (R_FAILED(rc)) {
        return (int)rc;
    }

    uint32_t fsInitRc = 0;
    const bool fsOpen = platFsInit(&fsInitRc);
    serverSetSmDiagnostics(true, 0, 0, true, false);

    const WebappletHookStatus hook = fsWebappletHookInstall();
    serverSetWebappletHookDiagnostics(hook.installed, hook.stage,
                                      hook.result);

    // HEN waits only five seconds. Network retries and SD diagnostics
    // belong to the HTTP loop, not the plugin startup handshake.
    rc = svcSignalEvent(ready);
    int result = (int)rc;
    if (R_SUCCEEDED(rc)) {
        logLine("webfile: kaiHEN plugin fs init rc=0x%08x", (unsigned)fsInitRc);
        serverSetReadyCallback(startupNotificationShow);
        result = serverRun(7777, fsInitRc);
        logLine("webfile: server exit result=%d", result);
        startupNotificationExit();
        logClose();
    }
    if (fsOpen) {
        platFsExit();
    }
    pluginRuntimeExit();
    return result;
}
