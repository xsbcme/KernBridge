/*
 * process.c -- kernel-only process/thread/module primitives.
 *
 * These stay in kernel because under EAC the user-mode PEB->Ldr is empty and
 * OpenThread is stripped. Module enumeration scans MEM_IMAGE VAD regions with
 * ZwQueryVirtualMemory; thread enumeration uses ZwGetNextThread. Neither path
 * dereferences PEB LDR entries or data symbols, so a poisoned UNICODE_STRING
 * left by a manual-mapped/unloading image cannot bugcheck the machine.
 *
 * Every API called here is present in ntoskrnl.lib (verified with dumpbin
 * /linkermember:1 against WDK 10.0.26100). The previous revision resolved
 * PsGetNextProcessThread / PsGetThreadStartAddress / PsSuspendThread /
 * PsResumeThread / NtCreateThreadEx by name at runtime -- none of those five
 * are exported on x64 Windows 10/11, so those calls could never succeed.
 */
#include <ntifs.h>
#include <kernbridge/kb_ntdefs.h>
#include <kernbridge/protocol.h>

/* Defined in primitives.c */
NTSTATUS KbProcInfo(HANDLE pid, KB_PROC_INFO* info);
void KbSetProcessOffsets(const void* offsets);

static NTSTATUS ResolveProcess(HANDLE pid, PEPROCESS* process)
{
    if (pid == 0 || process == NULL) return STATUS_INVALID_PARAMETER;
    return PsLookupProcessByProcessId(pid, process);
}

NTSTATUS KbProcessIdentity(HANDLE pid, KB_PROCESS_IDENTITY* info)
{
    PEPROCESS process = NULL;
    PUCHAR image_name;
    NTSTATUS status;

    if (info == NULL) return STATUS_INVALID_PARAMETER;
    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    RtlZeroMemory(info, sizeof(*info));
    info->pid = (ULONG)(ULONG_PTR)pid;
    info->parent_pid = (ULONG)(ULONG_PTR)PsGetProcessInheritedFromUniqueProcessId(process);
    info->session_id = (ULONG)PsGetProcessSessionId(process);
    image_name = PsGetProcessImageFileName(process);
    if (image_name != NULL) RtlCopyMemory(info->image_name, image_name,
                                          sizeof(info->image_name) - 1);
    info->image_base = (UINT64)(ULONG_PTR)PsGetProcessSectionBaseAddress(process);
    info->peb = (UINT64)(ULONG_PTR)PsGetProcessPeb(process);
    info->create_time = (UINT64)PsGetProcessCreateTimeQuadPart(process);
    ObDereferenceObject(process);
    return STATUS_SUCCESS;
}

/* Obtain a kernel handle to a process object. OBJ_KERNEL_HANDLE survives the
   creating thread exiting, which matters for kdmapper's transient loader. */
static NTSTATUS OpenProcessObject(PEPROCESS process, ACCESS_MASK access, HANDLE* handle)
{
    /* ObjectType=NULL: the pointer comes from PsLookupProcessByProcessId, so
       its type is already known. PsProcessType is a DATA symbol exported by
       ntoskrnl; under kdmapper manual mapping the IAT patch treats every
       import as a function RVA, so dereferencing a data symbol is unreliable
       (the same class of bug as SeExports -> bugcheck 0x1E). Passing NULL
       removes the data-symbol dependency and the type check is redundant. */
    return ObOpenObjectByPointer(process, OBJ_KERNEL_HANDLE, NULL, access,
                                 NULL, KernelMode, handle);
}

/* Resolve (pid, tid) to a thread object and verify membership. Caller
   dereferences both objects. */
static NTSTATUS ResolveThread(HANDLE pid, HANDLE tid,
                              PEPROCESS* process_out, PETHREAD* thread_out)
{
    NTSTATUS status;
    PEPROCESS process = NULL;
    PETHREAD thread = NULL;

    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;
    status = PsLookupThreadByThreadId(tid, &thread);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }
    if (IoThreadToProcess(thread) != process) {
        ObDereferenceObject(thread);
        ObDereferenceObject(process);
        return STATUS_INVALID_PARAMETER;
    }
    if (process_out != NULL) *process_out = process; else ObDereferenceObject(process);
    if (thread_out != NULL) *thread_out = thread; else ObDereferenceObject(thread);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Module enumeration -- MEM_IMAGE VAD scan, the only implementation.     */
/*                                                                       */
/* The kernel is asked for every MEM_IMAGE region via ZwQueryVirtualMemory */
/* and MemorySectionName (class 2) supplies the mapped file path. Both APIs */
/* are exported by ntoskrnl.lib; no PEB/LDR offsets and no data symbols    */
/* are involved. entry_point is 0 because VAD carries no PE header data.  */
/* ------------------------------------------------------------------ */

/* MEM_IMAGE is not exposed by every WDK header set; the value is the
   stable MEMORY_BASIC_INFORMATION.Type discriminator. */
#ifndef MEM_IMAGE
#define MEM_IMAGE 0x1000000
#endif

/* MemorySectionName is MEMORY_INFORMATION_CLASS value 2 across x64
   Windows 10/11. Cast by ordinal so the code compiles even when the WDK
   headers name the enumerator MemoryMappedFilenameInformation instead. */
#define KB_MEMORY_SECTION_NAME ((MEMORY_INFORMATION_CLASS)2)

/* Lowest canonical user address on x64. Page 0 is not a queryable user
   region for ZwQueryVirtualMemory in KernelMode; start at the first user
   page instead of relying on an error from address 0. */
#define KB_VAD_START 0x10000ull

/* Kernel MEMORY_BASIC_INFORMATION is not declared by ntifs.h; mirror the
   user layout (48 bytes on x64 with the 4-byte AllocationProtect pad). */
typedef struct KB_VAD_MBI {
    PVOID  BaseAddress;
    PVOID  AllocationBase;
    ULONG  AllocationProtect;
    ULONG  Padding;
    SIZE_T RegionSize;
    ULONG  State;
    ULONG  Protect;
    ULONG  Type;
    ULONG  Reserved;
} KB_VAD_MBI;

/* Copy one section name into a KB_MODULE_ENTRY. MemorySectionName writes
   the string INTO name_buf, so Buffer is a kernel-stack address. Bound it
   against the exact buffer handed to the kernel; no user-pointer test. */
static void KbCopySectionName(const UCHAR* name_buf, ULONG name_buf_size,
                              KB_MODULE_ENTRY* out)
{
    const UNICODE_STRING* name = (const UNICODE_STRING*)name_buf;
    USHORT chars;
    ULONG_PTR begin, end, buf;

    out->path[0] = L'\0';
    out->path_length = 0;
    if (name->Length == 0 || (name->Length & 1) != 0) return;

    begin = (ULONG_PTR)name_buf;
    end = begin + name_buf_size;
    buf = (ULONG_PTR)name->Buffer;
    /* Buffer + Length must stay inside the exact buffer we supplied. */
    if (buf < begin + sizeof(UNICODE_STRING) || buf > end) return;
    if (name->Length > end - buf) return;

    chars = (USHORT)(name->Length / sizeof(WCHAR));
    if (chars > 259) chars = 259;   /* leave room for the NUL */
    RtlCopyMemory(out->path, (const void*)buf, chars * sizeof(WCHAR));
    out->path[chars] = L'\0';
    out->path_length = chars;
}

NTSTATUS KbModuleEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used)
{
    PEPROCESS process = NULL;
    HANDLE process_handle = NULL;
    NTSTATUS status;
    PUCHAR buf = (PUCHAR)output;
    ULONG count = 0, limit;
    ULONG_PTR address = (ULONG_PTR)KB_VAD_START;
    UINT64 last_base = 0;
    BOOLEAN have_last = FALSE;

    if (output == NULL || used == NULL) return STATUS_INVALID_PARAMETER;
    *used = 0;

    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;
    /* ObjectType=NULL: pointer came from PsLookupProcessByProcessId, so the
       type is known; *PsProcessType is a data symbol and is avoided. */
    status = OpenProcessObject(process, KB_PROCESS_QUERY_INFORMATION, &process_handle);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }

    limit = capacity / (ULONG)sizeof(KB_MODULE_ENTRY);
    if (limit > KB_MAX_MODULE_ENTRIES) limit = KB_MAX_MODULE_ENTRIES;

    for (;;) {
        KB_VAD_MBI mbi;
        SIZE_T returned = 0;
        UINT64 base;
        ULONG_PTR next;

        RtlZeroMemory(&mbi, sizeof(mbi));
        /* ZwQueryVirtualMemory runs in the current (System) context against
           a kernel handle; no KeStackAttachProcess and no user pointer. */
        status = ZwQueryVirtualMemory(process_handle, (PVOID)address,
                                      MemoryBasicInformation, &mbi,
                                      sizeof(mbi), &returned);
        if (!NT_SUCCESS(status)) {
            /* A failed query after at least one accepted region is the
               normal end-of-address-space signal on x64 Windows: ZwQuery-
               VirtualMemory reports 0xC000000D there, not NO_MORE_ENTRIES.
               A failure before any region is a real error. */
            if (count != 0 || status == STATUS_INVALID_ADDRESS ||
                status == STATUS_NO_MORE_ENTRIES ||
                status == STATUS_NOT_FOUND) {
                status = STATUS_SUCCESS;
            }
            break;
        }

        base = (UINT64)(ULONG_PTR)mbi.AllocationBase;
        if (mbi.Type == MEM_IMAGE && mbi.AllocationBase != NULL &&
            (!have_last || base != last_base)) {
            KB_MODULE_ENTRY entry;
            UCHAR name_buf[sizeof(UNICODE_STRING) + 260 * sizeof(WCHAR)];
            SIZE_T name_returned = 0;
            NTSTATUS name_status;
            ULONG_PTR region_end, scan;

            RtlZeroMemory(&entry, sizeof(entry));
            entry.base = base;
            entry.entry_point = 0;   /* VAD has no PE information */

            RtlZeroMemory(name_buf, sizeof(name_buf));
            name_status = ZwQueryVirtualMemory(process_handle,
                                               (PVOID)(ULONG_PTR)base,
                                               KB_MEMORY_SECTION_NAME,
                                               name_buf, sizeof(name_buf),
                                               &name_returned);
            if (NT_SUCCESS(name_status)) KbCopySectionName(name_buf, sizeof(name_buf), &entry);

            /* Size spans every contiguous MEM_IMAGE region that shares this
               AllocationBase. Walk forward from the current region until the
               type or base changes, or the query fails. The walk advances a
               local cursor only; the outer loop still advances address by
               this single region, so every page is examined exactly once. */
            region_end = (ULONG_PTR)mbi.BaseAddress + mbi.RegionSize;
            scan = region_end;
            for (;;) {
                KB_VAD_MBI next_mbi;
                SIZE_T next_returned = 0;
                RtlZeroMemory(&next_mbi, sizeof(next_mbi));
                if (!NT_SUCCESS(ZwQueryVirtualMemory(process_handle, (PVOID)scan,
                                MemoryBasicInformation, &next_mbi,
                                sizeof(next_mbi), &next_returned)) ||
                    next_mbi.Type != MEM_IMAGE ||
                    (UINT64)(ULONG_PTR)next_mbi.AllocationBase != base) {
                    break;
                }
                region_end = (ULONG_PTR)next_mbi.BaseAddress + next_mbi.RegionSize;
                scan = region_end;
            }
            /* Guard against a corrupt region whose end precedes its base:
               an unsigned subtraction would wrap into a huge module size. */
            entry.size = (region_end > (ULONG_PTR)mbi.AllocationBase)
                       ? region_end - (ULONG_PTR)mbi.AllocationBase : 0;

            if (count >= limit) { status = STATUS_BUFFER_TOO_SMALL; break; }
            RtlCopyMemory(buf + count * (ULONG)sizeof(KB_MODULE_ENTRY),
                          &entry, sizeof(entry));
            count++;
            have_last = TRUE;
            last_base = base;
        }

        /* Monotonic advance with overflow guard: a corrupt region size must
           never wrap the cursor back to a page already visited. */
        next = (ULONG_PTR)mbi.BaseAddress + mbi.RegionSize;
        if (next <= address) break;
        address = next;
    }

    ZwClose(process_handle);
    ObDereferenceObject(process);
    *used = count * (ULONG)sizeof(KB_MODULE_ENTRY);   /* keep partial results */
    return status;
}

/* ------------------------------------------------------------------ */
/* Region enumeration -- one query per VAD region, preserving the same   */
/* stable KB_REGION_INFO layout returned by QueryRegion.                 */
/* ------------------------------------------------------------------ */
NTSTATUS KbRegionEnum(HANDLE pid, UINT64 start, void* output, ULONG capacity,
                      ULONG* used, UINT64* next_address)
{
    PEPROCESS process = NULL;
    HANDLE process_handle = NULL;
    NTSTATUS status;
    ULONG count = 0;
    ULONG limit = capacity / (ULONG)sizeof(KB_REGION_INFO);
    UINT64 address = start == 0 ? KB_REGION_ENUM_START : start;

    if (used == NULL || next_address == NULL) return STATUS_INVALID_PARAMETER;
    *used = 0;
    *next_address = 0;
    if (output == NULL || limit == 0 || limit > KB_MAX_REGION_ENTRIES ||
        (capacity % sizeof(KB_REGION_INFO)) != 0 ||
        address < KB_REGION_ENUM_START || address >= KB_REGION_ENUM_LIMIT) {
        return STATUS_INVALID_PARAMETER;
    }
    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;
    status = OpenProcessObject(process, KB_PROCESS_QUERY_INFORMATION, &process_handle);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }

    while (count < limit && address < KB_REGION_ENUM_LIMIT) {
        KB_VAD_MBI mbi;
        KB_REGION_INFO entry;
        SIZE_T returned = 0;
        UINT64 base, end;

        RtlZeroMemory(&mbi, sizeof(mbi));
        status = ZwQueryVirtualMemory(process_handle, (PVOID)(ULONG_PTR)address,
                                      MemoryBasicInformation, &mbi,
                                      sizeof(mbi), &returned);
        if (!NT_SUCCESS(status)) break;
        base = (UINT64)(ULONG_PTR)mbi.BaseAddress;
        end = base + (UINT64)mbi.RegionSize;
        /* A queried region must contain the cursor and make forward progress.
           Never convert a failed query or a malformed region into success. */
        if (returned < sizeof(mbi) || base > address || mbi.RegionSize == 0 ||
            end <= address || end < base || end > KB_REGION_ENUM_LIMIT) {
            status = STATUS_UNSUCCESSFUL;
            break;
        }
        RtlZeroMemory(&entry, sizeof(entry));
        entry.base_address = base;
        entry.allocation_base = (UINT64)(ULONG_PTR)mbi.AllocationBase;
        entry.region_size = (UINT64)mbi.RegionSize;
        entry.state = mbi.State;
        entry.protect = mbi.Protect;
        entry.type = mbi.Type;
        RtlCopyMemory((PUCHAR)output + count * (ULONG)sizeof(entry), &entry, sizeof(entry));
        ++count;
        address = end;
    }

    ZwClose(process_handle);
    ObDereferenceObject(process);
    if (!NT_SUCCESS(status) && count != 0 &&
        (status == STATUS_INVALID_ADDRESS || status == STATUS_NO_MORE_ENTRIES ||
         status == STATUS_NOT_FOUND)) {
        status = STATUS_SUCCESS;
    }
    if (NT_SUCCESS(status)) {
        *used = count * (ULONG)sizeof(KB_REGION_INFO);
        *next_address = address < KB_REGION_ENUM_LIMIT ? address : 0;
    }
    return status;
}

/* ------------------------------------------------------------------ */
/* Thread enumeration: ZwGetNextThread is exported on all x64 Windows.   */
/* It returns handles; thread id comes from ThreadBasicInformation.      */
/* ------------------------------------------------------------------ */
NTSTATUS KbThreadEnum(HANDLE pid, void* output, ULONG capacity, ULONG* used)
{
    PEPROCESS process = NULL;
    HANDLE process_handle = NULL;
    HANDLE current = NULL;
    NTSTATUS status;
    ULONG count = 0, limit;

    if (output == NULL || used == NULL) return STATUS_INVALID_PARAMETER;
    *used = 0;
    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    status = OpenProcessObject(process, KB_PROCESS_QUERY_INFORMATION, &process_handle);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(process);
        return status;
    }

    limit = capacity / (ULONG)sizeof(KB_THREAD_ENTRY);
    if (limit > KB_MAX_THREAD_ENTRIES) limit = KB_MAX_THREAD_ENTRIES;

    for (;;) {
        HANDLE next = NULL;
        KB_THREAD_BASIC_INFORMATION basic;
        ULONG_PTR start = 0;
        KB_THREAD_ENTRY entry;

        if (count >= limit) { status = STATUS_BUFFER_TOO_SMALL; break; }

        status = ZwGetNextThread(process_handle, current,
                                 KB_THREAD_QUERY_INFORMATION,
                                 OBJ_KERNEL_HANDLE, 0, &next);
        if (current != NULL) ZwClose(current);
        current = NULL;
        /* STATUS_NO_MORE_ENTRIES ends the walk normally. */
        if (!NT_SUCCESS(status)) break;
        current = next;

        RtlZeroMemory(&basic, sizeof(basic));
        if (!NT_SUCCESS(ZwQueryInformationThread(current, ThreadBasicInformation,
                                                 &basic, sizeof(basic), NULL)) ||
            basic.ClientId.UniqueThread == NULL) {
            continue;   /* unreadable entry: skip it, keep the walk alive */
        }
        RtlZeroMemory(&start, sizeof(start));
        ZwQueryInformationThread(current, ThreadQuerySetWin32StartAddress,
                                 &start, sizeof(start), NULL);

        RtlZeroMemory(&entry, sizeof(entry));
        entry.tid = (ULONG)(ULONG_PTR)basic.ClientId.UniqueThread;
        entry.pid = (ULONG)(ULONG_PTR)pid;
        entry.start_address = (UINT64)start;
        entry.state = 0;        /* reserved: no stable cross-build source */
        RtlCopyMemory((PUCHAR)output + count * (ULONG)sizeof(KB_THREAD_ENTRY),
                      &entry, sizeof(entry));
        count++;
    }
    /* Restore NR status -> information for the partial case. */
    if (status == STATUS_NO_MORE_ENTRIES) status = STATUS_SUCCESS;

    if (current != NULL) ZwClose(current);
    ZwClose(process_handle);
    ObDereferenceObject(process);

    *used = count * (ULONG)sizeof(KB_THREAD_ENTRY);
    return status;
}

NTSTATUS KbThreadInfo(HANDLE pid, HANDLE tid, KB_THREAD_INFO* info)
{
    PEPROCESS process = NULL;
    PETHREAD thread = NULL;
    HANDLE thread_handle = NULL;
    KB_THREAD_BASIC_INFORMATION basic;
    ULONG_PTR start = 0;
    NTSTATUS status;

    if (info == NULL || tid == 0) return STATUS_INVALID_PARAMETER;
    status = ResolveThread(pid, tid, &process, &thread);
    if (!NT_SUCCESS(status)) return status;
    ObDereferenceObject(process);

    status = ObOpenObjectByPointer(thread, OBJ_KERNEL_HANDLE, NULL,
                                   KB_THREAD_QUERY_INFORMATION,
                                   NULL, KernelMode, &thread_handle);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(thread);
        return status;
    }

    RtlZeroMemory(&basic, sizeof(basic));
    status = ZwQueryInformationThread(thread_handle, ThreadBasicInformation,
                                      &basic, sizeof(basic), NULL);
    if (NT_SUCCESS(status)) {
        status = ZwQueryInformationThread(thread_handle,
                                          ThreadQuerySetWin32StartAddress,
                                          &start, sizeof(start), NULL);
    }
    ZwClose(thread_handle);
    ObDereferenceObject(thread);
    if (!NT_SUCCESS(status)) return status;

    RtlZeroMemory(info, sizeof(*info));
    info->tid = (ULONG)(ULONG_PTR)basic.ClientId.UniqueThread;
    info->pid = (ULONG)(ULONG_PTR)basic.ClientId.UniqueProcess;
    info->exit_status = (LONG)basic.ExitStatus;
    info->teb = (UINT64)(ULONG_PTR)basic.TebBaseAddress;
    info->start_address = (UINT64)start;
    info->affinity_mask = (UINT64)basic.AffinityMask;
    info->priority = basic.Priority;
    info->base_priority = basic.BasePriority;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Thread count for ProcInfo. Uses the same exported walk as ThreadEnum, */
/* so the number does not depend on a per-build EPROCESS offset.         */
/* ------------------------------------------------------------------ */
ULONG KbCountProcessThreads(HANDLE pid)
{
    PEPROCESS process = NULL;
    HANDLE process_handle = NULL;
    HANDLE current = NULL;
    NTSTATUS status;
    ULONG count = 0;

    if (!NT_SUCCESS(ResolveProcess(pid, &process))) return 0;
    status = OpenProcessObject(process, KB_PROCESS_QUERY_INFORMATION, &process_handle);
    ObDereferenceObject(process);
    if (!NT_SUCCESS(status)) return 0;

    for (;;) {
        HANDLE next = NULL;
        status = ZwGetNextThread(process_handle, current,
                                 KB_THREAD_QUERY_INFORMATION,
                                 OBJ_KERNEL_HANDLE, 0, &next);
        if (current != NULL) ZwClose(current);
        current = NULL;
        if (!NT_SUCCESS(status)) break;
        current = next;
        count++;
    }
    if (current != NULL) ZwClose(current);
    ZwClose(process_handle);
    return count;
}

/* ------------------------------------------------------------------ */
/* GetContext: PsGetContextThread returns a real amd64 CONTEXT, not just    */
/* a start address. PCONTEXT is kernel-valid; the PETHREAD is referenced.   */
/* ------------------------------------------------------------------ */
/* THREADINFOCLASS ThreadSuspendCount is build-dependent: WDK 26100 says 35
   (Win11), Win10 19045 uses 29 (0x1D). Try both; a wrong value returns
   STATUS_INVALID_INFO_CLASS and is harmless. */
#define KB_THREAD_SUSPEND_COUNT_W10 29u
#define KB_THREAD_SUSPEND_COUNT_W11 35u

NTSTATUS KbGetContext(HANDLE pid, HANDLE tid, KB_CONTEXT_VIEW* view)
{
    PEPROCESS process = NULL;
    PEPROCESS current = NULL;
    PETHREAD thread = NULL;
    HANDLE process_handle = NULL;
    HANDLE thread_handle = NULL;
    PVOID user_context = NULL;
    SIZE_T alloc_size = sizeof(CONTEXT);
    SIZE_T free_size = 0;
    SIZE_T copied = 0;
    CONTEXT seed;
    CONTEXT context;
    KAPC_STATE apc;
    NTSTATUS status;
    ULONG suspend_class = 0;
    ULONG one = 1u, zero = 0u;
    BOOLEAN suspended = FALSE;

    RtlZeroMemory(&context, sizeof(context));
    RtlZeroMemory(&seed, sizeof(seed));

    if (view == NULL || tid == 0) return STATUS_INVALID_PARAMETER;
    status = ResolveThread(pid, tid, &process, &thread);
    if (!NT_SUCCESS(status)) return status;

    /* Freeze the process as a baseline. PsGetContextThread reads a live
       register set, so an unfrozen target can change while it is captured. */
    PsSuspendProcess(process);
    suspended = TRUE;

    status = OpenProcessObject(process,
                               KB_PROCESS_QUERY_INFORMATION |
                               KB_PROCESS_VM_OPERATION |
                               KB_PROCESS_VM_READ |
                               KB_PROCESS_VM_WRITE,
                               &process_handle);
    if (!NT_SUCCESS(status)) goto done;

    /* PsGetContextThread(UserMode) probes CONTEXT as a user-mode address.
       A kernel stack CONTEXT yields 0xC0000005. Allocate one page in the
       target process, seed ContextFlags there, then attach to that process
       for the capture. */
    status = ZwAllocateVirtualMemory(process_handle, &user_context, 0,
                                     &alloc_size, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(status)) goto close_process;

    current = PsGetCurrentProcess();
    RtlZeroMemory(&seed, sizeof(seed));
    seed.ContextFlags = CONTEXT_FULL;
    status = MmCopyVirtualMemory(current, &seed, process, user_context,
                                 sizeof(seed), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(seed)) { status = STATUS_PARTIAL_COPY; goto free_context; }

    status = ObOpenObjectByPointer(thread, OBJ_KERNEL_HANDLE, NULL,
                                   KB_THREAD_SET_INFORMATION,
                                   NULL, KernelMode, &thread_handle);
    if (NT_SUCCESS(status)) {
        ULONG classes[2] = { KB_THREAD_SUSPEND_COUNT_W10, KB_THREAD_SUSPEND_COUNT_W11 };
        for (ULONG i = 0; i < 2; ++i) {
            if (NT_SUCCESS(ZwSetInformationThread(thread_handle, classes[i],
                                                  &one, sizeof(one)))) {
                suspend_class = classes[i];
                break;
            }
        }
    }

    KeStackAttachProcess(process, &apc);
    status = PsGetContextThread(thread, (PCONTEXT)user_context, UserMode);
    KeUnstackDetachProcess(&apc);
    if (!NT_SUCCESS(status)) goto restore_thread;

    RtlZeroMemory(&context, sizeof(context));
    status = MmCopyVirtualMemory(process, user_context, current, &context,
                                 sizeof(context), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto restore_thread;
    if (copied != sizeof(context)) status = STATUS_PARTIAL_COPY;

restore_thread:
    if (suspend_class != 0 && thread_handle != NULL) {
        ZwSetInformationThread(thread_handle, suspend_class, &zero, sizeof(zero));
    }
    if (thread_handle != NULL) ZwClose(thread_handle);

free_context:
    if (user_context != NULL) {
        free_size = 0;
        ZwFreeVirtualMemory(process_handle, &user_context, &free_size, MEM_RELEASE);
    }

close_process:
    if (process_handle != NULL) ZwClose(process_handle);

done:
    if (suspended) PsResumeProcess(process);
    ObDereferenceObject(thread);
    ObDereferenceObject(process);
    if (!NT_SUCCESS(status)) return status;

    RtlZeroMemory(view, sizeof(*view));
    view->rip = (UINT64)context.Rip;
    view->rsp = (UINT64)context.Rsp;
    view->rbp = (UINT64)context.Rbp;
    view->rax = (UINT64)context.Rax;
    view->rbx = (UINT64)context.Rbx;
    view->rcx = (UINT64)context.Rcx;
    view->rdx = (UINT64)context.Rdx;
    view->rsi = (UINT64)context.Rsi;
    view->rdi = (UINT64)context.Rdi;
    view->r8  = (UINT64)context.R8;
    view->r9  = (UINT64)context.R9;
    view->r10 = (UINT64)context.R10;
    view->r11 = (UINT64)context.R11;
    view->r12 = (UINT64)context.R12;
    view->r13 = (UINT64)context.R13;
    view->r14 = (UINT64)context.R14;
    view->r15 = (UINT64)context.R15;
    view->eflags = (UINT64)context.EFlags;
    view->seg_cs = (UINT32)context.SegCs;
    view->seg_ss = (UINT32)context.SegSs;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* SetContext: mirror of KbGetContext. PsSetContextThread(UserMode) probes
   CONTEXT as a user-mode address, so the buffer must live in the target. We
   first capture the live full CONTEXT there, overlay only the integer/control
   fields the wire view carries, then write it back. XMM/FPU state is preserved
   from the live capture -- the 160-byte KB_CONTEXT_VIEW has no XMM fields, and
   zeroing them would corrupt a thread that uses vector registers.            */
/* ------------------------------------------------------------------ */
NTSTATUS KbSetContext(HANDLE pid, HANDLE tid, const KB_CONTEXT_VIEW* view)
{
    PEPROCESS process = NULL;
    PEPROCESS current = NULL;
    PETHREAD thread = NULL;
    HANDLE process_handle = NULL;
    PVOID user_context = NULL;
    SIZE_T alloc_size = sizeof(CONTEXT);
    SIZE_T free_size = 0;
    SIZE_T copied = 0;
    CONTEXT context;
    KAPC_STATE apc;
    NTSTATUS status;
    BOOLEAN suspended = FALSE;

    if (view == NULL || tid == 0) return STATUS_INVALID_PARAMETER;
    status = ResolveThread(pid, tid, &process, &thread);
    if (!NT_SUCCESS(status)) return status;

    PsSuspendProcess(process);
    suspended = TRUE;

    status = OpenProcessObject(process,
                               KB_PROCESS_QUERY_INFORMATION |
                               KB_PROCESS_VM_OPERATION |
                               KB_PROCESS_VM_READ |
                               KB_PROCESS_VM_WRITE,
                               &process_handle);
    if (!NT_SUCCESS(status)) goto done;

    /* Allocate the user-mode CONTEXT buffer in the target, as GetContext does. */
    status = ZwAllocateVirtualMemory(process_handle, &user_context, 0,
                                     &alloc_size, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(status)) goto close_process;

    current = PsGetCurrentProcess();
    RtlZeroMemory(&context, sizeof(context));
    context.ContextFlags = CONTEXT_FULL;
    status = MmCopyVirtualMemory(current, &context, process, user_context,
                                 sizeof(context), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(context)) { status = STATUS_PARTIAL_COPY; goto free_context; }

    KeStackAttachProcess(process, &apc);
    status = PsGetContextThread(thread, (PCONTEXT)user_context, UserMode);
    KeUnstackDetachProcess(&apc);
    if (!NT_SUCCESS(status)) goto free_context;

    RtlZeroMemory(&context, sizeof(context));
    status = MmCopyVirtualMemory(process, user_context, current, &context,
                                 sizeof(context), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(context)) { status = STATUS_PARTIAL_COPY; goto free_context; }

    /* Overlay only integer/control fields from the wire view. Everything the
       view does not describe (XMM0-15, FPU, debug regs) stays as captured. */
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    context.Rip    = view->rip;
    context.Rsp    = view->rsp;
    context.Rbp    = view->rbp;
    context.Rax    = view->rax;
    context.Rbx    = view->rbx;
    context.Rcx    = view->rcx;
    context.Rdx    = view->rdx;
    context.Rsi    = view->rsi;
    context.Rdi    = view->rdi;
    context.R8     = view->r8;
    context.R9     = view->r9;
    context.R10    = view->r10;
    context.R11    = view->r11;
    context.R12    = view->r12;
    context.R13    = view->r13;
    context.R14    = view->r14;
    context.R15    = view->r15;
    context.EFlags = (ULONG)view->eflags;
    context.SegCs  = (USHORT)view->seg_cs;
    context.SegSs  = (USHORT)view->seg_ss;

    /* Write the overlaid CONTEXT back into the target's user buffer. */
    status = MmCopyVirtualMemory(current, &context, process, user_context,
                                 sizeof(context), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(context)) { status = STATUS_PARTIAL_COPY; goto free_context; }

    KeStackAttachProcess(process, &apc);
    status = PsSetContextThread(thread, (PCONTEXT)user_context, UserMode);
    KeUnstackDetachProcess(&apc);

free_context:
    if (user_context != NULL) {
        free_size = 0;
        ZwFreeVirtualMemory(process_handle, &user_context, &free_size, MEM_RELEASE);
    }
close_process:
    if (process_handle != NULL) ZwClose(process_handle);
done:
    if (suspended) PsResumeProcess(process);
    ObDereferenceObject(thread);
    ObDereferenceObject(process);
    return status;
}

/* ------------------------------------------------------------------ */
/* StashContext: capture the full amd64 CONTEXT and copy it verbatim into a
   caller-supplied user VA of the target. The resume stub calls NtContinue with
   this address, so it must be the real CONTEXT layout (not KB_CONTEXT_VIEW).
   Keeping the copy kernel-side avoids putting a 1232-byte SDK struct on the
   wire, which would drift with SDK versions.                              */
/* ------------------------------------------------------------------ */
NTSTATUS KbStashContext(HANDLE pid, HANDLE tid, UINT64 user_va)
{
    PEPROCESS process = NULL;
    PEPROCESS current = NULL;
    PETHREAD thread = NULL;
    HANDLE process_handle = NULL;
    PVOID user_context = NULL;
    SIZE_T alloc_size = sizeof(CONTEXT);
    SIZE_T free_size = 0;
    SIZE_T copied = 0;
    CONTEXT context;
    KAPC_STATE apc;
    NTSTATUS status;
    BOOLEAN suspended = FALSE;

    if (user_va == 0) return STATUS_INVALID_PARAMETER;
    status = ResolveThread(pid, tid, &process, &thread);
    if (!NT_SUCCESS(status)) return status;

    PsSuspendProcess(process);
    suspended = TRUE;

    status = OpenProcessObject(process,
                               KB_PROCESS_QUERY_INFORMATION |
                               KB_PROCESS_VM_OPERATION |
                               KB_PROCESS_VM_READ |
                               KB_PROCESS_VM_WRITE,
                               &process_handle);
    if (!NT_SUCCESS(status)) goto done;

    status = ZwAllocateVirtualMemory(process_handle, &user_context, 0,
                                     &alloc_size, MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(status)) goto close_process;

    current = PsGetCurrentProcess();
    RtlZeroMemory(&context, sizeof(context));
    context.ContextFlags = CONTEXT_FULL;
    status = MmCopyVirtualMemory(current, &context, process, user_context,
                                 sizeof(context), KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(context)) { status = STATUS_PARTIAL_COPY; goto free_context; }

    KeStackAttachProcess(process, &apc);
    status = PsGetContextThread(thread, (PCONTEXT)user_context, UserMode);
    KeUnstackDetachProcess(&apc);
    if (!NT_SUCCESS(status)) goto free_context;

    /* Copy the complete CONTEXT to the caller's buffer, both in the target. */
    status = MmCopyVirtualMemory(process, user_context, process,
                                 (PVOID)(ULONG_PTR)user_va, sizeof(context),
                                 KernelMode, &copied);
    if (!NT_SUCCESS(status)) goto free_context;
    if (copied != sizeof(context)) status = STATUS_PARTIAL_COPY;

free_context:
    if (user_context != NULL) {
        free_size = 0;
        ZwFreeVirtualMemory(process_handle, &user_context, &free_size, MEM_RELEASE);
    }
close_process:
    if (process_handle != NULL) ZwClose(process_handle);
done:
    if (suspended) PsResumeProcess(process);
    ObDereferenceObject(thread);
    ObDereferenceObject(process);
    return status;
}

/* ------------------------------------------------------------------ */
/* Suspend / Resume via process-wide freeze.                             */
/* Per-thread suspend has no exported primitive on x64 Windows 10/11:      */
/* KeSuspendThread / PsSuspendThread / ZwSuspendThread are absent, and      */
/* ZwSetInformationThread(ThreadSuspendCount=35) returns 0xC0000003         */
/* (STATUS_INVALID_INFO_CLASS). PsSuspendProcess/PsResumeProcess are        */
/* exported and take PEPROCESS directly. The caller asks for (pid,tid);     */
/* resolve the tid to verify it belongs to pid, then freeze the whole       */
/* process. This parks the requested thread and is observable via its       */
/* cycle counter, which is what the primitive contract requires.           */
/* ------------------------------------------------------------------ */
static NTSTATUS ChangeSuspendCount(HANDLE pid, HANDLE tid, LONG delta)
{
    PEPROCESS process = NULL;
    PETHREAD thread = NULL;
    NTSTATUS status;

    /* ResolveThread with process_out returns a referenced process. */
    status = ResolveThread(pid, tid, &process, &thread);
    if (!NT_SUCCESS(status)) return status;
    ObDereferenceObject(thread);   /* membership verified; thread not needed */

    if (delta > 0) PsSuspendProcess(process);
    else           PsResumeProcess(process);
    ObDereferenceObject(process);
    return STATUS_SUCCESS;
}

NTSTATUS KbSuspendThread(HANDLE pid, HANDLE tid)
{
    return ChangeSuspendCount(pid, tid, 1);
}

NTSTATUS KbResumeThread(HANDLE pid, HANDLE tid)
{
    return ChangeSuspendCount(pid, tid, -1);
}

/* ------------------------------------------------------------------ */
/* CreateThread: RtlCreateUserThread is exported and runs a user-mode     */
/* start routine in the target process. NtCreateThreadEx is NOT exported.  */
/* ------------------------------------------------------------------ */
NTSTATUS KbCreateThread(HANDLE pid, UINT64 start, UINT64 arg, ULONG flags, HANDLE* tid_out)
{
    PEPROCESS process = NULL;
    HANDLE process_handle = NULL;
    HANDLE thread_handle = NULL;
    CLIENT_ID client_id;
    NTSTATUS status;
    BOOLEAN suspended = (flags & 1) != 0;   /* bit0 maps to CreateSuspended */

    /* RtlCreateUserThread enters the new thread with the start address in
       user mode. A kernel-range or zero start cannot be a valid entry point;
       reject it here instead of letting the target thread fault later. */
    if (tid_out == NULL || !KbIsUserVa(start)) return STATUS_INVALID_PARAMETER;
    status = ResolveProcess(pid, &process);
    if (!NT_SUCCESS(status)) return status;

    status = OpenProcessObject(process, KB_PROCESS_CREATE_THREAD, &process_handle);
    ObDereferenceObject(process);
    if (!NT_SUCCESS(status)) return status;

    RtlZeroMemory(&client_id, sizeof(client_id));
    status = RtlCreateUserThread(process_handle, NULL, suspended, 0, NULL, NULL,
                                 (PVOID)(ULONG_PTR)start, (PVOID)(ULONG_PTR)arg,
                                 &thread_handle, &client_id);
    ZwClose(process_handle);
    if (!NT_SUCCESS(status)) return status;

    *tid_out = client_id.UniqueThread;
    /* Caller asked for a tid, not a handle; do not leak the handle. */
    ZwClose(thread_handle);
    return STATUS_SUCCESS;
}
