#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <switch.h>

typedef struct {
    Result rc;
    uint32_t stage; // 1 register, 2 accept, 3 exchange, 4 unregister, 5 reinit
    Handle proxy;
    Handle fsMemory;
    // Third HipcCopy of command 1: the FS process handle, sent only when the
    // loader exported it. INVALID_HANDLE when the loader sent two copies.
    Handle fsProcess;
    bool hasFs;
    bool hasFsProcess;
} ChildSmResult;

// Performs the loader's child SM handshake: registers mig:usr, waits up to
// connectTimeoutMs for one AttachSmProxy request, unregisters the name and
// swaps libnx's sm: session for the received proxy. On failure the original
// sm: session is left intact so the caller can continue without the proxy.
ChildSmResult childSmAttachProxy(uint32_t connectTimeoutMs);
