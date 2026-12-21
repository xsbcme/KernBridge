/*
 * unrestricted.c -- arbitrary virtual-address access and generic kernel call.
 *
 * These primitives are deliberately separate from primitives.c: the typed,
 * pid-scoped commands stay unchanged, and everything that removes the address
 * or call boundary lives in this one replaceable module. Both transports reach
 * it through the same KbCoreDispatch switch, so IOCTL and Section behave the
 * same way.
 *
 * Boundary retained here: sizes are bounded by the wire validator, every
 * address is checked against the active page tables before use, and every
 * copy/call is wrapped in SEH as a second line of defence. A bad virtual
 * address or a faulting target returns an NTSTATUS/KB_CALL_RESULT exception
 * code instead of bugchecking. What is removed is the old user-VA-only rule
 * and the fixed command set -- callers may now name any kernel VA and invoke
 * any kernel function.
 *
 * All entry points run at PASSIVE_LEVEL on the worker thread.
 */
#include <ntifs.h>
#include <kernbridge/protocol.h>

/* ------------------------------------------------------------------ */
/* x64 page-table validation.
 *
 * SEH cannot reliably contain a page fault on an unmapped KERNEL virtual
 * address: MmAccessFault raises BugCheck 0x50 directly for kernel-mode
 * faults outside a user probe. So before any copy or call we walk the active
 * page tables ourselves and reject addresses that are not fully mapped with
 * the requested permissions. Only after that check passes do we touch the
 * memory, with SEH still in place for a mapping removed between check and use.
 *
 * Cost: O(pages * 4) MmMapIoSpace calls. A 4 KB access is ~4 mappings; fine
 * for the tool's request rate, but this is the hot path if called in a loop.
 * ------------------------------------------------------------------ */
#define KB_PTE_PRESENT      (0x0000000000000001ull)
#define KB_PTE_WRITABLE     (0x0000000000000002ull)
#define KB_PTE_LARGE_PAGE   (0x0000000000000080ull)
#define KB_PTE_NOEXECUTE    (0x8000000000000000ull)
#define KB_PTE_ADDR_MASK    0x000FFFFFFFFFF000ull
#define KB_PAGE_MASK        0x0000000000000FFFull
#define KB_CR4_LA57         (0x0000000000001000ull)

/* A page-table entry holds a PHYSICAL address. Read it through MmCopyMemory
   with MM_COPY_MEMORY_PHYSICAL: unlike MmMapIoSpace this is safe for page
   table frames under VBS/HVCI and never raises for a bad physical address. */
static UINT64 KbReadPte(UINT64 physical, UINT64 index)
{
    MM_COPY_ADDRESS source;
    SIZE_T copied = 0;
    UINT64 value = 0;

    source.PhysicalAddress.QuadPart =
        (LONGLONG)((physical & KB_PTE_ADDR_MASK) + (index & 0x1FFull) * sizeof(UINT64));
    if (!NT_SUCCESS(MmCopyMemory(&value, source, sizeof(value),
                                 MM_COPY_MEMORY_PHYSICAL, &copied))) {
        return 0;
    }
    return copied == sizeof(value) ? value : 0;
}

/* Effective x64 permissions are cumulative down the walk: a write requires RW
   at every level, and NX at any level denies execution. Checking only the
   leaf lets a read-only parent with a permissive child pass, after which a
   raw write or indirect call can bugcheck instead of returning a status. */
static BOOLEAN KbEntryAllows(UINT64 entry, BOOLEAN need_write, BOOLEAN need_exec)
{
    if (!(entry & KB_PTE_PRESENT)) return FALSE;
    if (need_write && !(entry & KB_PTE_WRITABLE)) return FALSE;
    if (need_exec && (entry & KB_PTE_NOEXECUTE)) return FALSE;
    return TRUE;
}

/* The page walk indexes only low address bits; without this check a
   non-canonical VA can alias a present canonical mapping and pass. */
static BOOLEAN KbIsCanonicalVa(UINT64 va, BOOLEAN la57)
{
    if (la57) return (va >> 57) == 0 || (va >> 57) == 0x7Full;
    return (va >> 47) == 0 || (va >> 47) == 0x1FFFFull;
}

/* Return TRUE only when [va, va+size) is fully mapped and, if requested,
   writable and executable. Handles 4 KB / 2 MB / 1 GB pages and 4/5-level
   paging. */
static BOOLEAN KbValidateVa(UINT64 va, ULONG size,
                            BOOLEAN need_write, BOOLEAN need_exec)
{
    UINT64 cr3;
    UINT64 last;
    UINT64 page;
    BOOLEAN la57;

    if (va == 0 || size == 0) return FALSE;
    last = va + (UINT64)size - 1;
    if (last < va) return FALSE;  /* address wrap */
    la57 = (__readcr4() & KB_CR4_LA57) != 0;
    if (!KbIsCanonicalVa(va, la57) || !KbIsCanonicalVa(last, la57)) return FALSE;

    cr3 = __readcr3();

    for (page = va & ~KB_PAGE_MASK; page <= last; page += PAGE_SIZE) {
        UINT64 pml4e, pdpte, pde, pte;

        if (la57) {
            UINT64 pml5e = KbReadPte(cr3, (page >> 48) & 0x1FFull);
            if (!KbEntryAllows(pml5e, need_write, need_exec)) return FALSE;
            pml4e = KbReadPte(pml5e, (page >> 39) & 0x1FFull);
        } else {
            pml4e = KbReadPte(cr3, (page >> 39) & 0x1FFull);
        }
        if (!KbEntryAllows(pml4e, need_write, need_exec)) return FALSE;

        pdpte = KbReadPte(pml4e, (page >> 30) & 0x1FFull);
        if (!KbEntryAllows(pdpte, need_write, need_exec)) return FALSE;

        if (pdpte & KB_PTE_LARGE_PAGE) {  /* 1 GB page */
            continue;
        }

        pde = KbReadPte(pdpte, (page >> 21) & 0x1FFull);
        if (!KbEntryAllows(pde, need_write, need_exec)) return FALSE;

        if (pde & KB_PTE_LARGE_PAGE) {  /* 2 MB page */
            continue;
        }

        pte = KbReadPte(pde, (page >> 12) & 0x1FFull);
        if (!KbEntryAllows(pte, need_write, need_exec)) return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* Arbitrary VA read. MmCopyMemory probes the source and reports faults
   as NTSTATUS; it accepts both user and kernel virtual addresses.       */
/* ------------------------------------------------------------------ */
NTSTATUS KbKernelRead(UINT64 address, void* output, ULONG size, ULONG* bytes_done)
{
    MM_COPY_ADDRESS source;
    SIZE_T copied = 0;
    NTSTATUS status;

    if (output == NULL || size == 0 || address == 0) return STATUS_INVALID_PARAMETER;
    if (!KbValidateVa(address, size, FALSE, FALSE)) return STATUS_ACCESS_VIOLATION;

    source.VirtualAddress = (PVOID)(ULONG_PTR)address;
    status = MmCopyMemory(output, source, (SIZE_T)size, MM_COPY_MEMORY_VIRTUAL, &copied);

    if (bytes_done != NULL) *bytes_done = (ULONG)copied;
    if (NT_SUCCESS(status) && copied < (SIZE_T)size) return STATUS_PARTIAL_COPY;
    return status;
}

/* ------------------------------------------------------------------ */
/* Arbitrary VA write. No MmCopyMemory reverse direction exists, so the
   copy is direct. The page-table check above is what keeps an unmapped
   target from reaching MmAccessFault (which would bugcheck); SEH covers
   a mapping removed between the check and the copy. */
/* ------------------------------------------------------------------ */
NTSTATUS KbKernelWrite(UINT64 address, const void* input, ULONG size, ULONG* bytes_done)
{
    if (input == NULL || size == 0 || address == 0) return STATUS_INVALID_PARAMETER;
    if (!KbValidateVa(address, size, TRUE, FALSE)) return STATUS_ACCESS_VIOLATION;

    __try {
        RtlCopyMemory((PVOID)(ULONG_PTR)address, input, size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return (NTSTATUS)GetExceptionCode();
    }

    if (bytes_done != NULL) *bytes_done = size;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* Generic kernel call.
 *
 * x64 uses one register convention for all integer arguments: RCX, RDX, R8,
 * R9 then stack. Declaring a pointer that takes KB_CALL_MAX_ARGS UINT64s and
 * always passing every slot is therefore valid for a target of any smaller
 * arity -- the extra arguments are simply ignored by the callee. argc only
 * documents how many entries the caller supplied; unused slots are zero.
 *
 * The target is an absolute kernel VA supplied by the caller. The page-table
 * check rejects unmapped or NX targets before the indirect call, so a bogus
 * address cannot bugcheck the machine; SEH covers faults inside the callee.
 * Direction/IRQL requirements remain the caller's responsibility: the worker
 * runs at PASSIVE_LEVEL.
 * ------------------------------------------------------------------ */
typedef UINT64 (*KB_GENERIC_FN)(UINT64, UINT64, UINT64, UINT64,
                                UINT64, UINT64, UINT64, UINT64);

NTSTATUS KbCallKernel(const KB_CALL_ARGS* args, KB_CALL_RESULT* result)
{
    KB_GENERIC_FN fn;
    UINT64 a[KB_CALL_MAX_ARGS];
    ULONG i;

    if (args == NULL || result == NULL) return STATUS_INVALID_PARAMETER;
    if (args->target == 0) return STATUS_INVALID_PARAMETER;
    if (args->argc > KB_CALL_MAX_ARGS) return STATUS_INVALID_PARAMETER;
    if (!KbValidateVa(args->target, 1, FALSE, TRUE)) return STATUS_ACCESS_VIOLATION;

    for (i = 0; i < KB_CALL_MAX_ARGS; ++i) {
        a[i] = (i < args->argc) ? args->arg[i] : 0;
    }

    result->return_value = 0;
    result->exception_code = 0;
    result->reserved0 = 0;

    fn = (KB_GENERIC_FN)(ULONG_PTR)args->target;
    __try {
        result->return_value = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* Carry the fault out-of-band: the command itself still succeeds so
           the caller receives a well-formed KB_CALL_RESULT it can inspect. */
        result->return_value = 0;
        result->exception_code = (int32_t)GetExceptionCode();
    }
    return STATUS_SUCCESS;
}
