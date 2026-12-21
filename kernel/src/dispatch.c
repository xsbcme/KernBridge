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
NTSTATUS KbProcessIdentity(HANDLE pid, KB_PROCESS_IDENTITY* info);
NTSTATUS KbModuleEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used);
NTSTATUS KbRegionEnum(HANDLE pid, UINT64 start, void* output, ULONG capacity,
                      ULONG* used, UINT64* next_address);
NTSTATUS KbThreadEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used);
NTSTATUS KbThreadInfo(HANDLE pid, HANDLE tid, KB_THREAD_INFO* info);
NTSTATUS KbGetContext(HANDLE pid, HANDLE tid, KB_CONTEXT_VIEW* view);
NTSTATUS KbSetContext(HANDLE pid, HANDLE tid, const KB_CONTEXT_VIEW* view);
NTSTATUS KbStashContext(HANDLE pid, HANDLE tid, UINT64 user_va);
NTSTATUS KbSuspendThread(HANDLE pid, HANDLE tid);
NTSTATUS KbResumeThread(HANDLE pid, HANDLE tid);
NTSTATUS KbCreateThread(HANDLE pid, UINT64 start, UINT64 arg, ULONG flags, HANDLE* tid_out);
/* Unrestricted primitives from unrestricted.c. */
NTSTATUS KbKernelRead(UINT64 address, void* output, ULONG size, ULONG* bytes_done);
NTSTATUS KbKernelWrite(UINT64 address, const void* input, ULONG size, ULONG* bytes_done);
NTSTATUS KbCallKernel(const KB_CALL_ARGS* args, KB_CALL_RESULT* result);
ULONG KbCoreCapabilities(void)
{
    return KB_CAP_MEMORY | KB_CAP_PROCESS | KB_CAP_THREAD | KB_CAP_SECTION |
           KB_CAP_KERNEL_RW | KB_CAP_CALL | KB_CAP_PROCESS_DETAIL |
           KB_CAP_REGION_ENUM | KB_CAP_THREAD_DETAIL | KB_CAP_CONTEXT;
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
    /* After KbDrvCmdStop the core is torn down; the service facade's device
       object outlives it, so every later IOCTL must fail instead of
       dereferencing released objects. */
    if (core == NULL || core->ready == 0) {
        if (header != NULL) header->status = STATUS_DEVICE_NOT_READY;
        return STATUS_DEVICE_NOT_READY;
    }
    if (header == NULL) return STATUS_INVALID_PARAMETER;

    status = ValidateHeader(header, data_capacity);
    if (!NT_SUCCESS(status)) {
        /* Keep the reply header consistent on early exit: the IOCTL facade
           has no worker to overwrite status from the return value. */
        if (header != NULL) header->status = status;
        return status;
    }

    /* A declared input or output region must have an actual buffer behind
       it. Several cases (Version, Read, ProcInfo, ...) write through buf
       before their primitive can check it; a NULL view would be a kernel-mode
       write to address 0. Reject at the single boundary instead of relying on
       every primitive to repeat the check. */
    if (data == NULL && (header->out_capacity != 0 || header->in_size != 0)) {
        header->status = STATUS_INVALID_PARAMETER;
        header->out_size = 0;
        if (bytes_written != NULL) *bytes_written = 0;
        return STATUS_INVALID_PARAMETER;
    }

    /* Clear the response area so a failed command never leaks stale bytes.
       Never do this for commands whose payload sits in the same region:
       zeroing would destroy the data the caller just wrote. */
    if (buf != NULL && header->out_capacity != 0 &&
        !KbDrvUsesDataRegionAsInput(header->cmd)) {
        RtlZeroMemory(buf, header->out_capacity);
    }

    switch (header->cmd) {
    case KbDrvCmdPing:
        /* nonce round-trip lives in p0; no data buffer needed. */
        break;

    case KbDrvCmdVersion: {
        /* out_capacity was checked by KbValidateRequest. */
        KbCoreBuildVersion((KERNBRIDGE_VERSION_INFO*)buf);
        used = sizeof(KERNBRIDGE_VERSION_INFO);
        break;
    }

    case KbDrvCmdReadMemory:
        /* out_capacity >= p2 and p2 <= data_capacity are enforced above. */
        status = KbReadMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                              buf, (ULONG)header->p2, &used);
        break;

    case KbDrvCmdWriteMemory:
        status = KbWriteMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                               buf, (ULONG)header->p2, &used);
        break;

    case KbDrvCmdQueryRegion:
        status = KbQueryRegion((HANDLE)(ULONG_PTR)header->p0, header->p1,
                               (KB_REGION_INFO*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_REGION_INFO);
        break;

    case KbDrvCmdProtectMemory: {
        ULONG old_protect = 0;
        status = KbProtectMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                                 (ULONG)header->p2, (ULONG)header->p3, &old_protect);
        if (NT_SUCCESS(status)) header->p3 = old_protect;
        break;
    }

    case KbDrvCmdAllocMemory: {
        UINT64 base = 0;
        status = KbAllocMemory((HANDLE)(ULONG_PTR)header->p0,
                               (ULONG)header->p1, (ULONG)header->p2, &base);
        if (NT_SUCCESS(status)) header->p1 = base;
        break;
    }

    case KbDrvCmdFreeMemory:
        status = KbFreeMemory((HANDLE)(ULONG_PTR)header->p0, header->p1,
                              (ULONG)header->p2);
        break;

    case KbDrvCmdCreateThread: {
        HANDLE tid = NULL;
        status = KbCreateThread((HANDLE)(ULONG_PTR)header->p0, header->p1,
                                header->p2, (ULONG)header->p3, &tid);
        if (NT_SUCCESS(status)) header->p3 = (UINT64)(ULONG_PTR)tid;
        break;
    }

    case KbDrvCmdProcInfo:
        /* out_capacity checked by KbValidateRequest. */
        status = KbProcInfo((HANDLE)(ULONG_PTR)header->p0, (KB_PROC_INFO*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_PROC_INFO);
        break;

    case KbDrvCmdProcessIdentity:
        status = KbProcessIdentity((HANDLE)(ULONG_PTR)header->p0,
                                   (KB_PROCESS_IDENTITY*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_PROCESS_IDENTITY);
        break;

    case KbDrvCmdModuleEnum:
        /* Single path: MEM_IMAGE VAD scan. No PEB/LDR offsets and no
           compatibility command. Partial results are kept on buffer growth. */
        status = KbModuleEnum((HANDLE)(ULONG_PTR)header->p0, buf,
                              header->out_capacity, &used);
        break;

    case KbDrvCmdRegionEnum: {
        UINT64 next_address = 0;
        status = KbRegionEnum((HANDLE)(ULONG_PTR)header->p0, header->p1, buf,
                              header->out_capacity, &used, &next_address);
        if (NT_SUCCESS(status)) header->p1 = next_address;
        break;
    }

    case KbDrvCmdThreadEnum:
        status = KbThreadEnum((HANDLE)(ULONG_PTR)header->p0, buf,
                              header->out_capacity, &used);
        break;

    case KbDrvCmdThreadInfo:
        status = KbThreadInfo((HANDLE)(ULONG_PTR)header->p0,
                              (HANDLE)(ULONG_PTR)header->p1,
                              (KB_THREAD_INFO*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_THREAD_INFO);
        break;

    case KbDrvCmdGetContext:
        /* out_capacity checked by KbValidateRequest. */
        status = KbGetContext((HANDLE)(ULONG_PTR)header->p0,
                              (HANDLE)(ULONG_PTR)header->p1,
                              (KB_CONTEXT_VIEW*)buf);
        if (NT_SUCCESS(status)) used = sizeof(KB_CONTEXT_VIEW);
        break;

    case KbDrvCmdSetContext:
        /* in_size checked by KbValidateRequest; buf holds the KB_CONTEXT_VIEW.
           Not zeroed on entry (KbDrvUsesDataRegionAsInput keeps it intact). */
        status = KbSetContext((HANDLE)(ULONG_PTR)header->p0,
                              (HANDLE)(ULONG_PTR)header->p1,
                              (const KB_CONTEXT_VIEW*)buf);
        break;

    case KbDrvCmdStashContext:
        status = KbStashContext((HANDLE)(ULONG_PTR)header->p0,
                                (HANDLE)(ULONG_PTR)header->p1,
                                header->p2);
        break;

    case KbDrvCmdSuspendThread:
        status = KbSuspendThread((HANDLE)(ULONG_PTR)header->p0,
                                 (HANDLE)(ULONG_PTR)header->p1);
        break;

    case KbDrvCmdResumeThread:
        status = KbResumeThread((HANDLE)(ULONG_PTR)header->p0,
                                (HANDLE)(ULONG_PTR)header->p1);
        break;

    case KbDrvCmdStop:
        /* Do not tear down here: the worker sees KbDrvCmdStop after dispatch,
           signals the reply, then calls KbCoreStop(core, from_worker=1).
           Releasing resources in this frame would double-free. */
        status = STATUS_SUCCESS;
        break;

    case KbDrvCmdKernelRead:
        /* p0 is an absolute VA now, not a pid. Bounds were enforced by
           KbValidateRequest exactly as for the typed Read command. */
        status = KbKernelRead(header->p0, buf, (ULONG)header->p2, &used);
        break;

    case KbDrvCmdKernelWrite:
        status = KbKernelWrite(header->p0, buf, (ULONG)header->p2, &used);
        break;

    case KbDrvCmdCallKernel: {
        /* Data region carries KB_CALL_ARGS in and KB_CALL_RESULT out. It is
           not zeroed by the preamble (KbDrvUsesDataRegionAsInput), so args
           survive until KbCallKernel copies them to locals. */
        KB_CALL_RESULT result;
        status = KbCallKernel((const KB_CALL_ARGS*)buf, &result);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(buf, &result, sizeof(result));
            used = sizeof(result);
        }
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    header->status = status;
    header->out_size = used;
    if (bytes_written != NULL) *bytes_written = used;
    return status;
}
