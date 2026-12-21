/*
 * primitives.c -- kernel primitives. Every command's real work lives here.
 *
 * Boundary rule: the only untrusted input is (pid, address, size, prot).
 * All of it is validated here, never trusted from the wire header. No user
 * pointer is ever dereferenced directly -- MmCopyVirtualMemory is used.
 */
#include <ntifs.h>
#include <kernbridge/kb_ntdefs.h>
#include <kernbridge/protocol.h>

/* Forward declaration from wdm helpers, defined in this file. */
static NTSTATUS KbResolveProcess(HANDLE pid, PEPROCESS* process);

/* Defined in unrestricted.c. Reads the active kernel address space after its
   page-table precheck; used here for the kernel half of a typed read. */
NTSTATUS KbKernelRead(UINT64 address, void* output, ULONG size, ULONG* bytes_done);

/* ------------------------------------------------------------------ */
/* Process lookup. PsLookupProcessByProcessId takes the PID as HANDLE.   */
/* ------------------------------------------------------------------ */
static NTSTATUS KbResolveProcess(HANDLE pid, PEPROCESS* process)
{
    if (pid == 0 || process == NULL) return STATUS_INVALID_PARAMETER;
    return PsLookupProcessByProcessId(pid, process);
}

/* ------------------------------------------------------------------ */
/* Read -- any readable VA of any live process.
   User half: MmCopyVirtualMemory copies straight from the referenced EPROCESS,
   so there is no handle, PROCESS_VM_READ or protection-level filter in the
   path. Kernel half: KbKernelRead validates the mapping and uses MmCopyMemory.
   The two halves meet only through the non-canonical hole, which is rejected. */
/* ------------------------------------------------------------------ */
NTSTATUS KbReadMemory(HANDLE pid, UINT64 address, void* output,
                      ULONG size, ULONG* bytes_done)
{
    PEPROCESS process = NULL;
    SIZE_T copied = 0;
    NTSTATUS status;

    if (output == NULL || size == 0) return STATUS_INVALID_PARAMETER;
    if (KbIsKernelVa(address)) {
        /* Whole range must stay in the kernel half; this also catches wrap. */
        if ((UINT64)size - 1 > ~address) return STATUS_ACCESS_VIOLATION;
        status = KbResolveProcess(pid, &process);
        if (!NT_SUCCESS(status)) return status;
        ObDereferenceObject(process);
        return KbKernelRead(address, output, size, bytes_done);
    }
    /* Reject zero, the non-canonical hole, and ranges that leave user space. */
    if (!KbIsUserVa(address) || (UINT64)size > KB_USER_VA_LIMIT - address) {
        return STATUS_ACCESS_VIOLATION;
    }

    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    status = MmCopyVirtualMemory(process, (PVOID)(ULONG_PTR)address,
                                 PsGetCurrentProcess(), output,
                                 (SIZE_T)size, KernelMode, &copied);
    ObDereferenceObject(process);

    if (bytes_done != NULL) *bytes_done = (ULONG)copied;
    if (NT_SUCCESS(status) && copied < (SIZE_T)size) {
        return STATUS_PARTIAL_COPY;
    }
    return status;
}

/* Write -- MmCopyVirtualMemory handles page faults and probes.            */
/* Direct MmCopyMemory would require a valid user VA we must not assume.   */
/* ------------------------------------------------------------------ */
NTSTATUS KbWriteMemory(HANDLE pid, UINT64 address, const void* input,
                       ULONG size, ULONG* bytes_done)
{
    PEPROCESS process = NULL;
    SIZE_T copied = 0;
    NTSTATUS status;

    if (input == NULL || size == 0) return STATUS_INVALID_PARAMETER;
    if (!KbIsUserVa(address)) return STATUS_ACCESS_VIOLATION;

    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    status = MmCopyVirtualMemory(PsGetCurrentProcess(), (PVOID)input,
                                 process, (PVOID)(ULONG_PTR)address,
                                 (SIZE_T)size, KernelMode, &copied);
    ObDereferenceObject(process);

    if (bytes_done != NULL) *bytes_done = (ULONG)copied;
    if (NT_SUCCESS(status) && copied < (SIZE_T)size) {
        return STATUS_PARTIAL_COPY;
    }
    return status;
}

/* ------------------------------------------------------------------ */
/* Query region: ZwQueryVirtualMemory in the target process context.     */
/* KeStackAttachProcess is required -- the query is on the target's VADs. */
/* ------------------------------------------------------------------ */
NTSTATUS KbQueryRegion(HANDLE pid, UINT64 address, KB_REGION_INFO* info)
{
    PEPROCESS process = NULL;
    KAPC_STATE apc;
    MEMORY_BASIC_INFORMATION mbi;
    SIZE_T returned = 0;
    NTSTATUS status;

    if (info == NULL) return STATUS_INVALID_PARAMETER;
    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    KeStackAttachProcess(process, &apc);
    status = ZwQueryVirtualMemory(ZwCurrentProcess(), (PVOID)(ULONG_PTR)address,
                                  MemoryBasicInformation, &mbi, sizeof(mbi),
                                  &returned);
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);

    if (!NT_SUCCESS(status)) return status;

    info->base_address = (UINT64)(ULONG_PTR)mbi.BaseAddress;
    info->allocation_base = (UINT64)(ULONG_PTR)mbi.AllocationBase;
    info->region_size = (UINT64)mbi.RegionSize;
    info->state = (ULONG)mbi.State;
    info->protect = (ULONG)mbi.Protect;
    info->type = (ULONG)mbi.Type;
    info->reserved = 0;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Protect / Alloc / Free run in target context via Nt-prototypes.        */
/* ZwProtectVirtualMemory etc. are imported from ntifs.h                 */
/* ------------------------------------------------------------------ */
NTSTATUS KbProtectMemory(HANDLE pid, UINT64 address, ULONG size,
                         ULONG new_protect, ULONG* old_protect)
{
    PEPROCESS process = NULL;
    KAPC_STATE apc;
    PVOID base = (PVOID)(ULONG_PTR)address;
    SIZE_T region_size = (SIZE_T)size;
    ULONG old = 0;
    NTSTATUS status;

    if (size == 0 || old_protect == NULL) return STATUS_INVALID_PARAMETER;
    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    KeStackAttachProcess(process, &apc);
    status = ZwProtectVirtualMemory(ZwCurrentProcess(), &base, &region_size,
                                    new_protect, &old);
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);

    if (NT_SUCCESS(status)) *old_protect = old;
    return status;
}

NTSTATUS KbAllocMemory(HANDLE pid, ULONG size, ULONG protect, UINT64* base_out)
{
    PEPROCESS process = NULL;
    KAPC_STATE apc;
    PVOID base = NULL;
    SIZE_T region_size = (SIZE_T)size;
    NTSTATUS status;

    if (size == 0 || base_out == NULL) return STATUS_INVALID_PARAMETER;
    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    KeStackAttachProcess(process, &apc);
    status = ZwAllocateVirtualMemory(ZwCurrentProcess(), &base, 0, &region_size,
                                     MEM_COMMIT, protect);
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);

    if (NT_SUCCESS(status)) *base_out = (UINT64)(ULONG_PTR)base;
    return status;
}

NTSTATUS KbFreeMemory(HANDLE pid, UINT64 address, ULONG size)
{
    PEPROCESS process = NULL;
    KAPC_STATE apc;
    PVOID base = (PVOID)(ULONG_PTR)address;
    /* MEM_RELEASE requires Size == 0; a non-zero size is rejected with
       STATUS_INVALID_PARAMETER by ZwFreeVirtualMemory. The caller's size is
       informational only (the whole allocation is released). */
    SIZE_T region_size = 0;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(size);
    if (address == 0) return STATUS_INVALID_PARAMETER;
    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    KeStackAttachProcess(process, &apc);
    status = ZwFreeVirtualMemory(ZwCurrentProcess(), &base, &region_size, MEM_RELEASE);
    KeUnstackDetachProcess(&apc);
    ObDereferenceObject(process);
    return status;
}

/* ------------------------------------------------------------------ */
/* Safe field read. MmCopyMemory with a virtual source probes the address
   and converts an invalid page into an NTSTATUS. A raw dereference of a
   KERNEL address under SEH does NOT do that: on x64 a kernel-mode page
   fault on a non-user VA raises BugCheck 0x50, which no __except can catch.
   Every field read below goes through this helper so the bottom layer owns
   the fault handling instead of relying on the caller to pass valid VAs. */
/* ------------------------------------------------------------------ */
static NTSTATUS KbSafeReadField(const void* source, void* dest, ULONG size)
{
    MM_COPY_ADDRESS src;
    SIZE_T copied = 0;

    src.VirtualAddress = (PVOID)source;
    if (!NT_SUCCESS(MmCopyMemory(dest, src, (SIZE_T)size,
                                 MM_COPY_MEMORY_VIRTUAL, &copied))) {
        return STATUS_ACCESS_VIOLATION;
    }
    return (copied == (SIZE_T)size) ? STATUS_SUCCESS : STATUS_PARTIAL_COPY;
}

/* ------------------------------------------------------------------ */
/* Process info: PEB from EPROCESS, thread/handle counts from offsets.    */
/* Offsets are init-time configurable to survive build drift (see doc).  */
/* ------------------------------------------------------------------ */
typedef struct KB_PROCESS_OFFSETS {
    ULONG peb;
    ULONG image_base;
    ULONG thread_count;
    ULONG handle_count;
} KB_PROCESS_OFFSETS;

/* Defaults are for Windows 11 26100 (24H2). Other builds must override them
   before the first KbProcInfo call; there is no automatic discovery yet. */
static KB_PROCESS_OFFSETS g_offsets = { 0x3c8, 0x3c0, 0x5f8, 0x570 };

/* A wild offset turns "read a field" into a wild kernel read. Accept only
   values that can plausibly be an EPROCESS field. */
static BOOLEAN KbProcOffsetOk(ULONG offset)
{
    return (offset >= sizeof(ULONG)) && (offset < 0x1000) && ((offset & 0x3) == 0);
}

void KbSetProcessOffsets(const KB_PROCESS_OFFSETS* offsets)
{
    if (offsets == NULL) return;
    if (!KbProcOffsetOk(offsets->peb) || !KbProcOffsetOk(offsets->image_base) ||
        !KbProcOffsetOk(offsets->thread_count) || !KbProcOffsetOk(offsets->handle_count)) {
        return;   /* reject the whole set, keep the known-good defaults */
    }
    g_offsets = *offsets;
}

/* Defined in process.c: count threads with the exported ZwGetNextThread walk
   so the number never depends on a per-build EPROCESS offset. */
ULONG KbCountProcessThreads(HANDLE pid);

NTSTATUS KbProcInfo(HANDLE pid, KB_PROC_INFO* info)
{
    PEPROCESS process = NULL;
    KAPC_STATE apc;
    PVOID peb = NULL;
    PVOID image_base = NULL;
    ULONG handles = 0;
    NTSTATUS status;

    if (info == NULL) return STATUS_INVALID_PARAMETER;
    status = KbResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    RtlZeroMemory(info, sizeof(*info));
    info->pid = (ULONG)(ULONG_PTR)pid;
    peb = PsGetProcessPeb(process);
    info->peb = (UINT64)(ULONG_PTR)peb;

    /* ImageBaseAddress lives in the PEB (x64 offset 0x10), not in EPROCESS.
       The PEB is a user-mode address owned by the target, so it can be freed
       or replaced while we run. Read through MmCopyMemory inside the target
       context: a torn-down PEB becomes STATUS_ACCESS_VIOLATION, not a fault.
       SEH alone cannot be trusted on a kernel VA, so no raw deref here. */
    if (peb != NULL) {
        KeStackAttachProcess(process, &apc);
        status = KbSafeReadField((const UCHAR*)peb + 0x10, &image_base,
                                 sizeof(image_base));
        KeUnstackDetachProcess(&apc);
        if (!NT_SUCCESS(status)) image_base = NULL;
    }
    info->image_base = (UINT64)(ULONG_PTR)image_base;

    /* Accurate on every build: the walk uses only exported routines. */
    info->threads = KbCountProcessThreads(pid);

    /* HandleCount still comes from an EPROCESS offset. KbProcOffsetOk bounds
       the offset, but a wrong value for this build can still land on an
       unmapped kernel page: MmCopyMemory turns that into an NTSTATUS instead
       of a 0x50 bugcheck that SEH cannot contain. Sanity-cap the value too. */
    if (!NT_SUCCESS(KbSafeReadField((const UCHAR*)process + g_offsets.handle_count,
                                    &handles, sizeof(handles)))) {
        handles = 0;
    }
    info->handles = (handles < 0x1000000u) ? handles : 0;

    ObDereferenceObject(process);
    return STATUS_SUCCESS;
}
