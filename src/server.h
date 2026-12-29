#pragma once

#include <stdbool.h>
#include <stdint.h>

// Records the child SM handshake outcome for /api/health before serverRun.
void serverSetSmDiagnostics(bool active, uint32_t stage, uint32_t rawResult,
                            bool hasFs, bool hasFsProcess);

// Records the FS Web Applet hook installation outcome for /api/health.
void serverSetWebappletHookDiagnostics(bool installed, uint32_t stage,
                                       uint32_t rawResult);

// Receives the console's IPv4 address, in network byte order, and the port that
// the server listens on, which can be a fallback port.
typedef void (*ServerReadyCallback)(uint32_t address, uint16_t port);

// Calls callback once per serverRun, when the server first listens while the
// console has an address. Reopening the listener after a network change does
// not call it again. It runs on the server's thread, so it must not block.
void serverSetReadyCallback(ServerReadyCallback callback);

// Runs the embedded HTTP server on port for the lifetime of the process.
// fsInitRc is reported by /api/health. Returns a non-zero code only if the
// loop cannot continue.
int serverRun(uint16_t port, uint32_t fsInitRc);
