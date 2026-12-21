/*
 * KernBridge kernel core -- reusable static library for WDM drivers.
 *
 * A facade links this library and calls only three entry points. The library
 * owns the shared-memory channel, the worker thread, and all primitives, so
 * service and kdmapper facades share one implementation with no duplication.
 *
 * Kernel-only header: it embeds a KEVENT by value and therefore needs ntifs.h.
 * User-mode consumers include kernbridge/client.hpp instead.
 *
 * C ABI, WDM-only (no WDF). All wire structures are in the public protocol.h.
 */
#pragma once
#include <ntifs.h>
#include <kernbridge/protocol.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct KB_CORE {
    void* shared_memory_kernel_va;   /* system-space view of the section */
    /* Named objects are kept alive by their OBJ_KERNEL_HANDLE handles, which
       are closed only at teardown. Under a mapped (kdmapper) image the raw
       object references alone were not enough: closing the creation handle
       made the names vanish and user-mode opens failed. */
    void* section_handle;
    void* request_event_handle;
    void* response_event_handle;
    void* stop_event_handle;
    unsigned long shared_memory_size;
    void* request_event;             /* PKEVENT, referenced */
    void* response_event;            /* PKEVENT, referenced */
    void* stop_event;                /* PKEVENT, referenced */
    void* worker_thread;             /* PKTHREAD, referenced (NULL after stop) */
    volatile long worker_should_stop;
    volatile long worker_started;    /* PsCreateSystemThread succeeded */
    volatile long stop_claimed;      /* one-shot teardown ownership */
    volatile long ready;
    /* Generated object names live in the core so UNICODE_STRING pointers stay
       valid for the whole channel lifetime. Filled only when the facade did
       not supply explicit tags. */
    wchar_t section_tag[96];
    wchar_t request_tag[96];
    wchar_t response_tag[96];
    wchar_t stop_tag[96];
    /* Set by the worker as its final action. Lives in the core struct (which
       lives in the driver image) so it is valid even after the worker freed
       the object-manager resources, and so no allocation can fail here. */
    KEVENT worker_exited;
} KB_CORE;

/* Object-name override. NULL/empty fields fall back to defaults. */
typedef struct KB_CORE_CONFIG {
    const wchar_t* section_tag;      /* default: KernBridge_Shared */
    const wchar_t* request_event_tag;
    const wchar_t* response_event_tag;
    const wchar_t* stop_event_tag;
    unsigned long shm_size;          /* 0 = KB_SHM_SIZE */
} KB_CORE_CONFIG;

/* Create objects + start worker thread. Returns quickly (see KDMAPPER-ENTRY-CONTRACT). */
NTSTATUS KbCoreInit(KB_CORE* core, const KB_CORE_CONFIG* config);

/* Dispatch one wire command. Validation happens here, once, through
   KbValidateRequest() so no transport can skip a bound check. */
NTSTATUS KbCoreDispatch(KB_CORE* core, KB_HEADER* header,
                        void* data, unsigned long data_capacity,
                        unsigned long* bytes_written);

/* Signal the worker to stop and release all owned objects.
   call_from_worker=TRUE skips waiting on itself (CMD_STOP path).
   Safe to call twice: teardown is claimed once. */
void KbCoreStop(KB_CORE* core, int call_from_worker);

/* Capabilities bitmap for KbDrvCmdVersion. */
unsigned long KbCoreCapabilities(void);

/* Fill a version reply from wire constants. */
void KbCoreBuildVersion(KERNBRIDGE_VERSION_INFO* info);

#ifdef __cplusplus
}
#endif
