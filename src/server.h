#pragma once

#include <stdbool.h>
#include <stdint.h>

// Records the child SM handshake outcome for /api/health before serverRun.
void serverSetSmDiagnostics(bool active, uint32_t stage, uint32_t rawResult,
                            bool hasFs, bool hasFsProcess);

// Overrides the loader port (6767 by default); host tests use this to bind a
// fake loader on an ephemeral port.
void serverSetLauncherPort(uint16_t port);

// Runs the embedded HTTP server on port for the lifetime of the process.
// fsInitRc is reported by /api/health. Returns a non-zero code only if the
// loop cannot continue.
int serverRun(uint16_t port, uint32_t fsInitRc);
