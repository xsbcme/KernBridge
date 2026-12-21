/*
 * KernBridge wire protocol -- shared by kernel core, both load facades,
 * both transports and every user-mode consumer.
 *
 * Layout is fixed and versioned. 72-byte header matches mapkit::wire::Header
 * field-for-field so a consumer only swaps its WireSpec, not its channel code.
 * No pointers, handles, or compiler bitfields in this file.
 */
#pragma once
/*
 * KB_KERNEL_MODE selects WDK's built-in width types. The user-mode <stdint.h>
 * pulls in UCRT and cannot be included in a /kernel compile.
 */
#ifdef KB_KERNEL_MODE
#ifndef KB_WIDTH_TYPES_DEFINED
#define KB_WIDTH_TYPES_DEFINED
typedef unsigned char      uint8_t;
typedef unsigned short     uint16_t;
typedef unsigned int       uint32_t;
typedef unsigned long long uint64_t;
typedef signed int         int32_t;
typedef signed long long   int64_t;
typedef unsigned long      size_t_kb;
#define offsetof(st, m) ((size_t)(&((st*)0)->m))
#endif
#else
#include <stddef.h>
#include <stdint.h>
#endif

#define KERNBRIDGE_PROTOCOL_MAGIC 0x4744524Bu
#define KERNBRIDGE_PROTOCOL_VERSION 1u

/* Section transport constants. Data region starts on a page boundary. */
/* Status sentinel written by the client before signalling the request event.
   Must not collide with STATUS_SUCCESS or any real NTSTATUS value. */
#define KB_STATUS_PENDING ((int32_t)0x80000000)

/* The NTSTATUS values this protocol can produce, spelled out so that the
   validator below compiles both in WDK C mode and in user-mode tests without
   pulling in ntifs.h. Values are the real system constants. */
#define KB_STATUS_SUCCESS                ((int32_t)0x00000000)
#define KB_STATUS_ACCESS_VIOLATION       ((int32_t)0xC0000005)
#define KB_STATUS_INVALID_HANDLE         ((int32_t)0xC0000008)
#define KB_STATUS_INVALID_PARAMETER      ((int32_t)0xC000000D)
#define KB_STATUS_INVALID_DEVICE_REQUEST ((int32_t)0xC0000010)
#define KB_STATUS_BUFFER_TOO_SMALL       ((int32_t)0xC0000023)
#define KB_STATUS_ACCESS_DENIED          ((int32_t)0xC0000022)
#define KB_STATUS_REVISION_MISMATCH      ((int32_t)0xC0000059)
#define KB_STATUS_NOT_SUPPORTED          ((int32_t)0xC00000BB)
#define KB_STATUS_NOT_FOUND              ((int32_t)0xC0000225)
#define KB_STATUS_PARTIAL_COPY           ((int32_t)0x8000000D)
#define KB_STATUS_NO_MORE_ENTRIES        ((int32_t)0x8000001A)

#define KB_SHM_SIZE        (1024u * 1024u)
#define KB_HEADER_OFFSET   0u
#define KB_DATA_OFFSET     0x1000u
#define KB_MAX_DATA_SIZE   (KB_SHM_SIZE - KB_DATA_OFFSET)

/* Driver protocol commands. 1..16 are the original typed command set; 17..19 are the
   unrestricted kernel-access extensions; 20..22 are typed query extensions; 23..24
   are the context-control extensions used by driver-level thread hijack. IDs are fixed:
   an older driver sees a command above KbDrvCmdMax and rejects it as INVALID_DEVICE_REQUEST,
   while an older client never emits these IDs, so mixing builds fails closed. Adding
   an ID does not change the header layout or the version, which stays 1. */
typedef enum KB_DRIVER_COMMAND {
    KbDrvCmdNone        = 0,
    KbDrvCmdPing        = 1,
    KbDrvCmdVersion     = 2,
    KbDrvCmdReadMemory        = 3,   /* p0=pid p1=address p2=size            -> out=data */
    KbDrvCmdWriteMemory       = 4,   /* p0=pid p1=address p2=size            <- in=data  */
    KbDrvCmdQueryRegion       = 5,   /* p0=pid p1=address                    -> out=KB_REGION_INFO */
    KbDrvCmdProtectMemory     = 6,   /* p0=pid p1=address p2=size p3=prot    -> p3=old_prot */
    KbDrvCmdAllocMemory       = 7,   /* p0=pid p1=size p2=prot               -> p1=base */
    KbDrvCmdFreeMemory        = 8,   /* p0=pid p1=address p2=size */
    KbDrvCmdCreateThread      = 9,   /* p0=pid p1=start p2=arg p3=flags      -> p3=tid */
    KbDrvCmdProcInfo     = 10, /* p0=pid                               -> out=KB_PROC_INFO */
    KbDrvCmdModuleEnum   = 11, /* p0=pid                               -> out=KB_MODULE_ENTRY[] */
    KbDrvCmdThreadEnum   = 12, /* p0=pid                               -> out=KB_THREAD_ENTRY[] */
    KbDrvCmdGetContext   = 13, /* p0=pid p1=tid                        -> out=KB_CONTEXT_VIEW */
    KbDrvCmdSuspendThread     = 14,  /* p0=pid p1=tid */
    KbDrvCmdResumeThread      = 15,  /* p0=pid p1=tid */
    KbDrvCmdStop        = 16,  /* worker thread shuts down and releases resources */
    /* Unrestricted extensions: no pid, arbitrary virtual address. */
    KbDrvCmdKernelRead  = 17,  /* p0=address p2=size   -> out=data (current kernel VA) */
    KbDrvCmdKernelWrite = 18,  /* p0=address p2=size   <- in=data  (current kernel VA) */
    KbDrvCmdCallKernel  = 19,  /* in=data=KB_CALL_ARGS -> out=data=KB_CALL_RESULT */
    KbDrvCmdProcessIdentity = 20, /* p0=pid -> out=KB_PROCESS_IDENTITY */
    KbDrvCmdRegionEnum      = 21, /* p0=pid p1=cursor -> out=KB_REGION_INFO[], p1=next/0 */
    KbDrvCmdThreadInfo      = 22, /* p0=pid p1=tid -> out=KB_THREAD_INFO */
    /* Context-control extensions: driver-level hijack (no new thread object).
       SetContext carries a KB_CONTEXT_VIEW in the data region; StashContext writes
       the full kernel-captured CONTEXT straight into a user VA of the target, so the
       resume stub's NtContinue can restore every register without a 1232-byte wire
       structure. */
    KbDrvCmdSetContext      = 23, /* p0=pid p1=tid, in=data=KB_CONTEXT_VIEW */
    KbDrvCmdStashContext    = 24, /* p0=pid p1=tid p2=user_va (full CONTEXT, >= 1232 bytes) */
    KbDrvCmdMax = KbDrvCmdStashContext
} KB_DRIVER_COMMAND;

#pragma pack(push, 8)
typedef struct KB_HEADER {
    uint32_t magic;
    uint32_t version;
    uint32_t cmd;
    int32_t  status;       /* NTSTATUS, negative on failure */
    uint32_t in_size;
    uint32_t out_size;
    uint32_t out_capacity;
    uint32_t reserved0;
    uint64_t p0, p1, p2, p3;
    uint64_t reserved1;
} KB_HEADER;
#pragma pack(pop)

/* Retained v1 diagnostic structures (IOCTL 0x800 / 0x801). */
#pragma pack(push, 8)
typedef struct KERNBRIDGE_VERSION_INFO {
    uint32_t magic;
    uint16_t version;
    uint16_t structure_size;
    uint32_t capabilities;
    uint32_t reserved;
} KERNBRIDGE_VERSION_INFO;

typedef struct KERNBRIDGE_PING {
    uint32_t nonce;
    uint32_t reserved;
} KERNBRIDGE_PING;

/* ProcInfo return: 32 bytes on wire, 28 meaningful (tail padding by pack(8)). */
typedef struct KB_PROC_INFO {
    uint64_t image_base;
    uint64_t peb;
    uint32_t pid;
    uint32_t threads;
    uint32_t handles;
    uint32_t reserved;
} KB_PROC_INFO;

/* MEMORY_BASIC_INFORMATION flattened to a stable C layout (40 bytes). */
typedef struct KB_REGION_INFO {
    uint64_t base_address;
    uint64_t allocation_base;
    uint64_t region_size;
    uint32_t state;
    uint32_t protect;
    uint32_t type;
    uint32_t reserved;
} KB_REGION_INFO;

typedef struct KB_MODULE_ENTRY {
    uint64_t base;
    uint64_t size;
    uint64_t entry_point;
    uint32_t reserved;
    uint16_t path_length;   /* WCHARs in path[], not including NUL. The kernel
                               truncates to 259 and always NUL-terminates. */
    uint16_t reserved2;
    wchar_t  path[260];
} KB_MODULE_ENTRY;

typedef struct KB_THREAD_ENTRY {
    uint32_t tid;
    uint32_t pid;
    uint64_t start_address;
    uint32_t state;
    uint32_t reserved;
} KB_THREAD_ENTRY;

/* Stable process identity returned by KbDrvCmdProcessIdentity. image_name is
   the kernel-provided ANSI image name and is always NUL-terminated. */
typedef struct KB_PROCESS_IDENTITY {
    uint32_t pid;
    uint32_t parent_pid;
    uint32_t session_id;
    uint32_t reserved0;
    uint64_t image_base;
    uint64_t peb;
    uint64_t create_time; /* Windows FILETIME: 100 ns since 1601-01-01 UTC */
    char image_name[16];
} KB_PROCESS_IDENTITY;

/* Detailed thread information. The values come from the exported thread
   query path and remain useful without build-specific ETHREAD offsets. */
typedef struct KB_THREAD_INFO {
    uint32_t tid;
    uint32_t pid;
    int32_t  exit_status;
    uint32_t reserved0;
    uint64_t teb;
    uint64_t start_address;
    uint64_t affinity_mask;
    int32_t  priority;
    int32_t  base_priority;
    uint32_t reserved1;
} KB_THREAD_INFO;

/* Amd64 CONTEXT subset: integer regs + RIP. Deliberately not the full CONTEXT. */
typedef struct KB_CONTEXT_VIEW {
    uint64_t rip;
    uint64_t rsp;
    uint64_t rbp;
    uint64_t rax, rbx, rcx, rdx, rsi, rdi;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t eflags;
    uint32_t seg_cs, seg_ss;
    uint32_t reserved;
} KB_CONTEXT_VIEW;
#pragma pack(pop)

/* Capability bitset returned by KbDrvCmdVersion. */
#define KB_CAP_MEMORY     0x00000001u
#define KB_CAP_PROCESS    0x00000002u
#define KB_CAP_THREAD     0x00000004u
#define KB_CAP_SECTION    0x00000008u
/* Unrestricted kernel VA access and generic function call. A v1 client that
   only knows 0x1..0x8 keeps working; these bits let a new client discover the
   extended command set before sending it. */
#define KB_CAP_KERNEL_RW  0x00000010u
#define KB_CAP_CALL       0x00000020u
#define KB_CAP_PROCESS_DETAIL 0x00000040u
#define KB_CAP_REGION_ENUM    0x00000080u
#define KB_CAP_THREAD_DETAIL  0x00000100u
/* Driver can set a thread's context and stash a full CONTEXT into the target.
   This is what enables driver-level hijack without creating a thread object. */
#define KB_CAP_CONTEXT        0x00000200u

/* Generic kernel call. The call target and every argument are opaque 64-bit
   values; the kernel reinterpret-casts target to a function pointer of the
   chosen arity and invokes it at PASSIVE_LEVEL. The wire carries a fixed array
   so the layout never depends on the compiler's calling convention. */
#define KB_CALL_MAX_ARGS 8u
#pragma pack(push, 8)
typedef struct KB_CALL_ARGS {
    uint64_t target;                    /* absolute kernel-mode VA to call */
    uint32_t argc;                      /* entries used in arg[], 0..KB_CALL_MAX_ARGS */
    uint32_t reserved0;
    uint64_t arg[KB_CALL_MAX_ARGS];
} KB_CALL_ARGS;

typedef struct KB_CALL_RESULT {
    uint64_t return_value;              /* value returned by the target */
    int32_t  exception_code;            /* 0, or the SEH code if the call faulted */
    uint32_t reserved0;
} KB_CALL_RESULT;
#pragma pack(pop)

#if defined(__cplusplus)
static_assert(sizeof(KB_HEADER) == 72, "KB_HEADER must be 72 bytes");
static_assert(offsetof(KB_HEADER, magic) == 0, "magic offset");
static_assert(offsetof(KB_HEADER, cmd) == 8, "cmd offset");
static_assert(offsetof(KB_HEADER, status) == 12, "status offset");
static_assert(offsetof(KB_HEADER, in_size) == 16, "in_size offset");
static_assert(offsetof(KB_HEADER, out_size) == 20, "out_size offset");
static_assert(offsetof(KB_HEADER, out_capacity) == 24, "out_capacity offset");
static_assert(offsetof(KB_HEADER, p0) == 32, "p0 offset");
static_assert(offsetof(KB_HEADER, p1) == 40, "p1 offset");
static_assert(offsetof(KB_HEADER, p2) == 48, "p2 offset");
static_assert(offsetof(KB_HEADER, p3) == 56, "p3 offset");
static_assert(offsetof(KB_HEADER, reserved1) == 64, "reserved1 offset");
static_assert(sizeof(KERNBRIDGE_VERSION_INFO) == 16, "version info layout");
static_assert(sizeof(KERNBRIDGE_PING) == 8, "ping layout");
static_assert(sizeof(KB_PROC_INFO) == 32, "proc info layout");
static_assert(sizeof(KB_REGION_INFO) == 40, "region info layout");
static_assert(sizeof(KB_CONTEXT_VIEW) == 160, "context view layout");
static_assert(sizeof(KB_PROCESS_IDENTITY) == 56, "process identity layout");
static_assert(sizeof(KB_THREAD_INFO) == 56, "thread info layout");
static_assert(sizeof(KB_CALL_ARGS) == 80, "call args layout");
static_assert(sizeof(KB_CALL_RESULT) == 16, "call result layout");
static_assert(KB_CALL_MAX_ARGS == 8, "call arity fixed on the wire");
#else
/* C compile-time asserts via negative-size typedef; works on WDK's C mode. */
typedef char kb_assert_header_72[(sizeof(KB_HEADER) == 72) ? 1 : -1];
typedef char kb_assert_header_cmd[(offsetof(KB_HEADER, cmd) == 8) ? 1 : -1];
typedef char kb_assert_header_data[(offsetof(KB_HEADER, p0) == 32) ? 1 : -1];
typedef char kb_assert_version_16[(sizeof(KERNBRIDGE_VERSION_INFO) == 16) ? 1 : -1];
typedef char kb_assert_ping_8[(sizeof(KERNBRIDGE_PING) == 8) ? 1 : -1];
typedef char kb_assert_call_args_80[(sizeof(KB_CALL_ARGS) == 80) ? 1 : -1];
typedef char kb_assert_call_result_16[(sizeof(KB_CALL_RESULT) == 16) ? 1 : -1];
typedef char kb_assert_process_identity_56[(sizeof(KB_PROCESS_IDENTITY) == 56) ? 1 : -1];
typedef char kb_assert_thread_info_56[(sizeof(KB_THREAD_INFO) == 56) ? 1 : -1];
#endif

/* ------------------------------------------------------------------ *
 * Request validation.
 *
 * Pure function over the wire header with no kernel dependency, so the
 * exact code that guards the kernel command switch is also compiled into
 * the user-mode unit tests (tests/test_dispatch_validation.cpp). Two
 * properties come from that:
 *   1. a new transport cannot skip a check, because dispatch calls this
 *      once before the switch;
 *   2. a test cannot drift away from the kernel, because both compile the
 *      same source. A hand-written test mirror can hide a missing bound.
 *
 * Returns KB_STATUS_SUCCESS or a negative NTSTATUS the kernel can return
 * verbatim. data_capacity is the usable byte count of the data region
 * (section: KB_SHM_SIZE - KB_DATA_OFFSET; IOCTL: buffer - 72).
 * ------------------------------------------------------------------ */
#define KB_REGION_ENUM_START 0x10000ull
#define KB_REGION_ENUM_LIMIT 0x00007FFFFFFF0000ull
#define KB_MAX_REGION_ENTRIES 256u

static __inline int32_t KbValidateRequest(const KB_HEADER* h, uint32_t data_capacity)
{
    /* Local VA limit: the shared KB_USER_VA_LIMIT is declared later in this
       header, so the validator cannot reference it at this point. */
    const uint64_t user_va_limit = 0x00007FFFFFFFFFFFULL;
    if (h == 0) return KB_STATUS_INVALID_PARAMETER;
    if (h->magic != KERNBRIDGE_PROTOCOL_MAGIC) return KB_STATUS_INVALID_DEVICE_REQUEST;
    if (h->version != KERNBRIDGE_PROTOCOL_VERSION) return KB_STATUS_REVISION_MISMATCH;
    /* KbDrvCmdNone is not a command; nothing above KbDrvCmdMax is defined. */
    if (h->cmd == KbDrvCmdNone || h->cmd > KbDrvCmdMax) return KB_STATUS_INVALID_DEVICE_REQUEST;

    /* Sizes are byte counts. A 64-bit field that does not fit in 32 bits can
       never be valid, and anything past the data region would make the
       kernel copy out of the shared view or out of the system buffer. */
    if (h->in_size > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;
    if (h->out_capacity > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;

    switch (h->cmd) {
    case KbDrvCmdReadMemory:
        if (h->p2 == 0 || h->p2 > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;
        if (h->out_capacity < h->p2) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdWriteMemory:
        /* Payload lives in the data region. Bound p2 by the region and by
           what the client declared it copied, or the kernel would read
           past the view into unmapped pool. */
        if (h->p2 == 0 || h->p2 > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;
        if (h->in_size < h->p2) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdVersion:
        if (h->out_capacity < sizeof(KERNBRIDGE_VERSION_INFO)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdQueryRegion:
        if (h->out_capacity < sizeof(KB_REGION_INFO)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdProcInfo:
        if (h->out_capacity < sizeof(KB_PROC_INFO)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdGetContext:
        if (h->out_capacity < sizeof(KB_CONTEXT_VIEW)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdAllocMemory:
        /* p1 is the byte count and reaches the kernel as a ULONG; anything
           wider would be silently truncated into a different allocation. */
        if (h->p1 == 0 || h->p1 > 0xFFFFFFFFull) return KB_STATUS_INVALID_PARAMETER;
        break;

    case KbDrvCmdProtectMemory:
        if (h->p2 == 0 || h->p2 > 0xFFFFFFFFull) return KB_STATUS_INVALID_PARAMETER;
        break;

    case KbDrvCmdFreeMemory:
        if (h->p2 > 0xFFFFFFFFull) return KB_STATUS_INVALID_PARAMETER;
        break;

    /* Unrestricted VA access: no pid, but every byte still lives inside the
       declared data region. Keeping these bounds is what prevents a wild
       in_size/out_capacity from turning the call into a kernel over-read. */
    case KbDrvCmdKernelRead:
        if (h->p0 == 0) return KB_STATUS_INVALID_PARAMETER;
        if (h->p2 == 0 || h->p2 > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;
        if (h->out_capacity < h->p2) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdKernelWrite:
        if (h->p0 == 0) return KB_STATUS_INVALID_PARAMETER;
        if (h->p2 == 0 || h->p2 > data_capacity) return KB_STATUS_BUFFER_TOO_SMALL;
        if (h->in_size < h->p2) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    /* Both KB_CALL_ARGS (in) and KB_CALL_RESULT (out) share the data region.
       Requiring each declared size separately means the kernel never reads
       arguments the caller did not send, nor writes past the caller's view. */
    case KbDrvCmdCallKernel:
        if (h->in_size < sizeof(KB_CALL_ARGS)) return KB_STATUS_BUFFER_TOO_SMALL;
        if (h->out_capacity < sizeof(KB_CALL_RESULT)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdProcessIdentity:
        if (h->p0 == 0 || h->p0 > 0xFFFFFFFFull || h->in_size != 0) return KB_STATUS_INVALID_PARAMETER;
        if (h->out_capacity < sizeof(KB_PROCESS_IDENTITY)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdRegionEnum:
        if (h->p0 == 0 || h->p0 > 0xFFFFFFFFull || h->in_size != 0 ||
            (h->p1 != 0 && (h->p1 < KB_REGION_ENUM_START || h->p1 >= KB_REGION_ENUM_LIMIT))) {
            return KB_STATUS_INVALID_PARAMETER;
        }
        if (h->out_capacity < sizeof(KB_REGION_INFO)) return KB_STATUS_BUFFER_TOO_SMALL;
        if ((h->out_capacity % sizeof(KB_REGION_INFO)) != 0 ||
            h->out_capacity / sizeof(KB_REGION_INFO) > KB_MAX_REGION_ENTRIES) {
            return KB_STATUS_INVALID_PARAMETER;
        }
        break;

    case KbDrvCmdThreadInfo:
        if (h->p0 == 0 || h->p0 > 0xFFFFFFFFull || h->p1 == 0 ||
            h->p1 > 0xFFFFFFFFull || h->in_size != 0) return KB_STATUS_INVALID_PARAMETER;
        if (h->out_capacity < sizeof(KB_THREAD_INFO)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdSetContext:
        /* The view travels in the data region. Requiring the exact size keeps
           the kernel from reading uninitialised bytes into a thread CONTEXT. */
        if (h->p0 == 0 || h->p0 > 0xFFFFFFFFull || h->p1 == 0 ||
            h->p1 > 0xFFFFFFFFull) return KB_STATUS_INVALID_PARAMETER;
        if (h->in_size < sizeof(KB_CONTEXT_VIEW)) return KB_STATUS_BUFFER_TOO_SMALL;
        break;

    case KbDrvCmdStashContext:
        /* p2 is a user VA in the target; the kernel writes sizeof(CONTEXT)
           there. Bound both the VA and the region capacity. CONTEXT is 1232
           bytes on amd64; use a conservative floor so a layout change cannot
           silently truncate. */
        if (h->p0 == 0 || h->p0 > 0xFFFFFFFFull || h->p1 == 0 ||
            h->p1 > 0xFFFFFFFFull || h->p2 == 0 || h->p2 >= user_va_limit ||
            h->in_size != 0) return KB_STATUS_INVALID_PARAMETER;
        if (h->p2 > user_va_limit - 1232ull) return KB_STATUS_INVALID_PARAMETER;
        break;

    default:
        break;
    }
    return KB_STATUS_SUCCESS;
}

/* True when the data region carries request payload, i.e. must not be
   zeroed before dispatch. Write/KernelWrite carry raw bytes; Call carries
   KB_CALL_ARGS. Zeroing any of these would destroy the caller's input. */
static __inline int KbDrvUsesDataRegionAsInput(uint32_t cmd)
{
    return cmd == KbDrvCmdWriteMemory || cmd == KbDrvCmdKernelWrite ||
           cmd == KbDrvCmdCallKernel || cmd == KbDrvCmdSetContext;
}

/* Hard caps on walk-based enumeration. A target process can corrupt its own
   PEB LDR chain or thread list; without a cap the kernel loop never ends. */
#define KB_MAX_MODULE_ENTRIES 1024u
#define KB_MAX_THREAD_ENTRIES 4096u

/* Highest user-mode VA on x64 with 4-level paging. Typed memory and thread
   primitives accept only addresses below this; kernel addresses belong to the
   unrestricted commands. ReadMemory is the exception: it accepts both halves
   so one call can read any readable VA of any target process. One definition
   shared by kernel and tests, so a primitive cannot end up with a looser
   bound than the one its sibling uses. */
#define KB_USER_VA_LIMIT 0x00007FFFFFFFFFFFULL

/* Start of the upper (kernel) address half. On LA57 kernels the whole range
   from here is canonical; on 4-level kernels the part below
   0xFFFF800000000000 is non-canonical and KbValidateVa rejects it. The hole
   between KB_USER_VA_LIMIT and this bound is never a valid address. */
#define KB_KERNEL_VA_START 0xFF00000000000000ULL

static __inline int KbIsUserVa(uint64_t va)
{
    return va != 0 && va < KB_USER_VA_LIMIT;
}

static __inline int KbIsKernelVa(uint64_t va)
{
    return va >= KB_KERNEL_VA_START;
}
