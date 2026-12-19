#include "child_sm.h"

#include <string.h>

#include <switch/sf/cmif.h>
#include <switch/sf/hipc.h>

// Protocol constants from CivSwitchNativeLoader's child_sm_protocol.h.
#define CHILD_SM_SERVICE_NAME "mig:usr"
#define CHILD_SM_SERVICE_SPACE 1u
#define CHILD_SM_COMMAND_ATTACH 0u
#define CHILD_SM_MAGIC 0x31484d53u // "SMH1"
#define CHILD_SM_COMMAND_ATTACH_FS 1u
#define CHILD_SM_FS_MAGIC 0x31464d53u // "SMF1"
#define CHILD_SM_FS_CONFIG_BYTES 0xb0u

#define CHILD_SM_MESSAGE_BYTES 0x100u
#define CHILD_SM_ATTACH_ATTEMPTS 250u
#define CHILD_SM_ATTACH_WAIT_NS 20000000ull
#define CHILD_SM_REQUEST_TIMEOUT_NS 5000000000ull
#define CHILD_SM_CLOSE_TIMEOUT_NS 1000000000ull
#define CHILD_SM_ALREADY_REGISTERED 0x815u

static bool childSmValidHandle(Handle handle) {
    return handle != INVALID_HANDLE && handle < 0xffff8000u;
}

static Result childSmServeAttach(Handle session, Handle* outProxy,
                                 Handle* outFsMemory, Handle* outFsProcess,
                                 bool* outHasFs, bool* outHasFsProcess) {
    *outProxy = INVALID_HANDLE;
    *outFsMemory = INVALID_HANDLE;
    *outFsProcess = INVALID_HANDLE;
    *outHasFs = false;
    *outHasFsProcess = false;

    void* message = armGetTls();
    Handle waits[1] = {session};
    s32 index = -1;
    Result rc = svcReplyAndReceive(&index, waits, 1, INVALID_HANDLE,
                                   CHILD_SM_REQUEST_TIMEOUT_NS);
    if (R_FAILED(rc)) {
        return rc;
    }

    const HipcParsedRequest hipc = hipcParseRequest(message);
    Result result = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    Handle proxy = INVALID_HANDLE;
    Handle fsMemory = INVALID_HANDLE;
    Handle fsProcess = INVALID_HANDLE;
    bool hasFs = false;
    bool hasFsProcess = false;

    const u32 copies = hipc.meta.num_copy_handles;
    if (hipc.meta.type == CmifCommandType_Request &&
        (copies == 1u || copies == 2u || copies == 3u) &&
        hipc.meta.num_move_handles == 0 &&
        hipc.meta.num_send_statics == 0 && hipc.meta.num_recv_statics == 0 &&
        hipc.meta.num_send_buffers == 0 && hipc.meta.num_recv_buffers == 0 &&
        hipc.meta.num_exch_buffers == 0 && hipc.meta.num_data_words >= 5) {
        const u8* end = (const u8*)hipc.data.data_words +
                        (u32)hipc.meta.num_data_words * 4u;
        const CmifInHeader* header = (const CmifInHeader*)
            cmifGetAlignedDataStart(hipc.data.data_words, message);
        const u8* payload = (const u8*)(header + 1);

        if (payload + sizeof(u32) <= end &&
            header->magic == CMIF_IN_HEADER_MAGIC &&
            header->version <= 1 &&
            header->command_id == CHILD_SM_COMMAND_ATTACH &&
            copies == 1u) {
            u32 magic = 0;
            memcpy(&magic, payload, sizeof(magic));
            proxy = hipc.data.copy_handles[0];
            if (magic == CHILD_SM_MAGIC && childSmValidHandle(proxy)) {
                result = 0;
            }
        } else if (payload + sizeof(u32) + CHILD_SM_FS_CONFIG_BYTES <= end &&
                   header->magic == CMIF_IN_HEADER_MAGIC &&
                   header->version <= 1 &&
                   header->command_id == CHILD_SM_COMMAND_ATTACH_FS &&
                   (copies == 2u || copies == 3u)) {
            u32 magic = 0;
            memcpy(&magic, payload, sizeof(magic));
            proxy = hipc.data.copy_handles[0];
            fsMemory = hipc.data.copy_handles[1];
            if (copies == 3u) {
                fsProcess = hipc.data.copy_handles[2];
            }
            if (magic == CHILD_SM_FS_MAGIC &&
                childSmValidHandle(proxy) &&
                childSmValidHandle(fsMemory) &&
                (copies == 2u || childSmValidHandle(fsProcess))) {
                hasFs = true;
                hasFsProcess = copies == 3u;
                result = 0;
            }
        }
    }

    memset(message, 0, CHILD_SM_MESSAGE_BYTES);
    const u32 words = (0x10u + (u32)sizeof(CmifOutHeader) + 3u) / 4u;
    const HipcRequest reply =
        hipcMakeRequestInline(message, .num_data_words = words);
    CmifOutHeader* header =
        (CmifOutHeader*)cmifGetAlignedDataStart(reply.data_words, message);
    header->magic = CMIF_OUT_HEADER_MAGIC;
    header->version = 0;
    header->result = result;
    header->token = 0;

    index = -1;
    waits[0] = session;
    (void)svcReplyAndReceive(&index, waits, 1, session,
                             CHILD_SM_CLOSE_TIMEOUT_NS);

    if (R_FAILED(result)) {
        return result;
    }
    *outProxy = proxy;
    *outFsMemory = fsMemory;
    *outFsProcess = fsProcess;
    *outHasFs = hasFs;
    *outHasFsProcess = hasFsProcess;
    return 0;
}

ChildSmResult childSmAttachProxy(uint32_t connectTimeoutMs) {
    ChildSmResult out;
    memset(&out, 0, sizeof(out));
    out.proxy = INVALID_HANDLE;
    out.fsMemory = INVALID_HANDLE;
    out.fsProcess = INVALID_HANDLE;
    const SmServiceName name = smEncodeName(CHILD_SM_SERVICE_NAME);
    Handle port = INVALID_HANDLE;
    Result lastRc = MAKERESULT(Module_Libnx, LibnxError_Timeout);

    for (u32 attempt = 0; attempt < CHILD_SM_ATTACH_ATTEMPTS; attempt++) {
        lastRc = smRegisterServiceInSpace(&port, CHILD_SM_SERVICE_SPACE,
                                          name, false, 1);
        if (R_SUCCEEDED(lastRc)) {
            break;
        }
        if ((u32)lastRc != CHILD_SM_ALREADY_REGISTERED) {
            out.stage = 1;
            out.rc = lastRc;
            return out;
        }
        port = INVALID_HANDLE;
        svcSleepThread(CHILD_SM_ATTACH_WAIT_NS);
    }
    if (port == INVALID_HANDLE) {
        out.stage = 1;
        out.rc = lastRc;
        return out;
    }

    Handle waits[1] = {port};
    s32 index = -1;
    Result rc = svcReplyAndReceive(
        &index, waits, 1, INVALID_HANDLE,
        (s64)connectTimeoutMs * 1000000ll);
    if (R_FAILED(rc)) {
        (void)smUnregisterServiceInSpace(CHILD_SM_SERVICE_SPACE, name);
        svcCloseHandle(port);
        out.stage = 2;
        out.rc = rc;
        return out;
    }

    Handle session = INVALID_HANDLE;
    rc = svcAcceptSession(&session, port);
    if (R_FAILED(rc)) {
        (void)smUnregisterServiceInSpace(CHILD_SM_SERVICE_SPACE, name);
        svcCloseHandle(port);
        out.stage = 2;
        out.rc = rc;
        return out;
    }

    Handle proxy = INVALID_HANDLE;
    Handle fsMemory = INVALID_HANDLE;
    Handle fsProcess = INVALID_HANDLE;
    bool hasFs = false;
    bool hasFsProcess = false;
    rc = childSmServeAttach(session, &proxy, &fsMemory, &fsProcess, &hasFs,
                            &hasFsProcess);
    svcCloseHandle(session);

    const Result unregistered =
        smUnregisterServiceInSpace(CHILD_SM_SERVICE_SPACE, name);
    svcCloseHandle(port);

    if (R_FAILED(rc)) {
        out.stage = 3;
        out.rc = rc;
        return out;
    }
    if (R_FAILED(unregistered)) {
        svcCloseHandle(proxy);
        if (hasFsProcess) {
            svcCloseHandle(fsProcess);
        }
        out.stage = 4;
        out.rc = unregistered;
        return out;
    }

    smExit();
    smAddOverrideHandle(smEncodeName("sm:"), proxy);
    rc = smInitialize();
    if (R_FAILED(rc)) {
        svcCloseHandle(proxy);
        if (hasFsProcess) {
            svcCloseHandle(fsProcess);
        }
        out.stage = 5;
        out.rc = rc;
        return out;
    }

    out.rc = 0;
    out.proxy = proxy;
    out.fsMemory = fsMemory;
    out.fsProcess = fsProcess;
    out.hasFs = hasFs;
    out.hasFsProcess = hasFsProcess;
    return out;
}
