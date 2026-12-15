/*
 * dispatch.c -- the single wire-command switch.
 *
 * Both transports (IOCTL and shared-memory worker) call KbCoreDispatch.
 * Validation of the header (magic/version/cmd/sizes) happens here, once,
 * so a new transport cannot accidentally skip a check.
 */
#include <ntifs.h>
#include <kernbridge/protocol.h>
#include <kernbridge/core.h>

/* Primitive implementations from primitives.c / process.c. */
NTSTATUS KbReadMemory(HANDLE pid, UINT64 address, void* output, ULONG size, ULONG* bytes_done);
NTSTATUS KbWriteMemory(HANDLE pid, UINT64 address, const void* input, ULONG size, ULONG* bytes_done);
NTSTATUS KbQueryRegion(HANDLE pid, UINT64 address, KB_REGION_INFO* info);
NTSTATUS KbProtectMemory(HANDLE pid, UINT64 address, ULONG size, ULONG new_protect, ULONG* old_protect);
NTSTATUS KbAllocMemory(HANDLE pid, ULONG size, ULONG protect, UINT64* base_out);
NTSTATUS KbFreeMemory(HANDLE pid, UINT64 address, ULONG size);
NTSTATUS KbProcInfo(HANDLE pid, KB_PROC_INFO* info);
NTSTATUS KbModuleEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used);
NTSTATUS KbThreadEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used);
NTSTATUS KbGetContext(HANDLE pid, HANDLE tid, KB_CONTEXT_VIEW* view);
NTSTATUS KbSuspendThread(HANDLE pid, HANDLE tid);
NTSTATUS KbResumeThread(HANDLE pid, HANDLE tid);
NTSTATUS KbCreateThread(HANDLE pid, UINT64 start, UINT64 arg, ULONG flags, HANDLE* tid_out);

ULONG KbCoreCapabilities(void)
{
    return KB_CAP_MEMORY | KB_CAP_PROCESS | KB_CAP_THREAD | KB_CAP_SECTION;
}

void KbCoreBuildVersion(KERNBRIDGE_VERSION_INFO* info)
{
    info->magic = KERNBRIDGE_PROTOCOL_MAGIC;
    info->version = KERNBRIDGE_PROTOCOL_VERSION;
    info->structure_size = (USHORT)sizeof(*info);
    info->capabilities = KbCoreCapabilities();
    info->reserved = 0;
}

static NTSTATUS ValidateHeader(const KB_HEADER* h, ULONG data_capacity)
{
    /* Single source of truth: the same inline validator is compiled into the
       user-mode tests, so a bound cannot exist here and be missing there. */
    return (NTSTATUS)KbValidateRequest(h, (uint32_t)data_capacity);
}

NTSTATUS KbCoreDispatch(KB_CORE* core, KB_HEADER* header,
                        void* data, ULONG data_capacity,
                        ULONG* bytes_written)
{
    NTSTATUS status;
    ULONG used = 0;
    PUCHAR buf = (PUCHAR)data;

    if (bytes_written != NULL) *bytes_written = 0;
    /* After KbCmdStop the core is torn down; the service facade's device
       object outlives it, so every later IOCTL must fail instead of
       dereferencing released objects. */
    if (core == NULL || core->ready == 0) return STATUS_DEVICE_NOT_READY;

    status = ValidateHeader(header, data_capacity);
    if (!NT_SUCCESS(status)) return status;

    /* Clear the response area so a failed command never leaks stale bytes.
       Never do this for commands whose payload sits in the same region:
       zeroing would destroy the data the caller just wrote. */
    if (buf != NULL && header->out_capacity != 0 &&
        !KbCmdUsesDataRegionAsInput(header->cmd)) {
        RtlZeroMemory(buf, header->out_capacity);
    }

    switch (header->cmd) {
    case KbCmdPing:
        /* nonce round-trip lives in p0; no data buffer needed. */
        break;

    case KbCmdVersion: {
        /* out_capacity was checked by KbValidateRequest. */
        KbCoreBuildVersion((KERNBRIDGE_VERSION_INFO*)buf);
        used = sizeof(KERNBRIDGE_VERSION_INFO);
        break;
    }

    case KbCmdRead:
        /* out_capacity >= p2 and p2 <= data_capacity are enforced above. */
        status = KbReadMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                              buf, (ULONG)header->p2, &used);
        break;

    case KbCmdWrite:
        status = KbWriteMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                               buf, (ULONG)header->p2, &used);
        break;

    case KbCmdQuery:
        status = KbQueryRegion((HANDLE)(ULONG_PTR)header->p0, header->p1,
                               (KB_REGION_INFO*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_REGION_INFO);
        break;

    case KbCmdProtect: {
        ULONG old_protect = 0;
        status = KbProtectMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                                 (ULONG)header->p2, (ULONG)header->p3, &old_protect);
        if (NT_SUCCESS(status)) header->p3 = old_protect;
        break;
    }

    case KbCmdAlloc: {
        UINT64 base = 0;
        status = KbAllocMemory((HANDLE)(ULONG_PTR)header->p0,
                               (ULONG)header->p1, (ULONG)header->p2, &base);
        if (NT_SUCCESS(status)) header->p1 = base;
        break;
    }

    case KbCmdFree:
        status = KbFreeMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                              (ULONG)header->p2);
        break;

    case KbCmdThread: {
        HANDLE tid = NULL;
        status = KbCreateThread((HANDLE)(ULONG_PTR)header->p0, header->p1,
                                header->p2, (ULONG)header->p3, &tid);
        if (NT_SUCCESS(status)) header->p3 = (UINT64)(ULONG_PTR)tid;
        break;
    }

    case KbCmdProcInfo:
        /* out_capacity checked by KbValidateRequest. */
        status = KbProcInfo((HANDLE)(ULONG_PTR)header->p0, (KB_PROC_INFO*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_PROC_INFO);
        break;

    case KbCmdModuleEnum:
        /* Single path: MEM_IMAGE VAD scan. No PEB/LDR offsets and no
           compatibility command. Partial results are kept on buffer growth. */
        status = KbModuleEnum((HANDLE)(ULONG_PTR)header->p0, buf,
                              header->out_capacity, &used);
        break;

    case KbCmdThreadEnum:
        status = KbThreadEnum((HANDLE)(ULONG_PTR)header->p0, buf,
                              header->out_capacity, &used);
        break;

    case KbCmdGetContext:
        /* out_capacity checked by KbValidateRequest. */
        status = KbGetContext((HANDLE)(ULONG_PTR)header->p0,
                              (HANDLE)(ULONG_PTR)header->p1,
                              (KB_CONTEXT_VIEW*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_CONTEXT_VIEW);
        break;

    case KbCmdSuspend:
        status = KbSuspendThread((HANDLE)(ULONG_PTR)header->p0,
                                 (HANDLE)(ULONG_PTR)header->p1);
        break;

    case KbCmdResume:
        status = KbResumeThread((HANDLE)(ULONG_PTR)header->p0,
                                (HANDLE)(ULONG_PTR)header->p1);
        break;

    case KbCmdStop:
        /* Do not tear down here: the worker sees KbCmdStop after dispatch,
           signals the reply, then calls KbCoreStop(core, from_worker=1).
           Releasing resources in this frame would double-free. */
        status = STATUS_SUCCESS;
        break;

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    header->status = status;
    header->out_size = used;
    if (bytes_written != NULL) *bytes_written = used;
    return status;
}
