/*
 * channel.c -- shared-memory transport and worker thread.
 *
 * DriverEntry calls KbCoreInit, which only creates objects and starts the
 * worker; it never waits. This satisfies the kdmapper fast-return contract.
 * The worker owns all processing at PASSIVE_LEVEL.
 */
#include <ntifs.h>
#include <kernbridge/kb_ntdefs.h>
#include <kernbridge/protocol.h>
#include <kernbridge/core.h>

/* Global\ namespace so a session-0 worker and a session-N user process see
   the same objects. Without this prefix a logged-in user opens a different
   object and all calls time out.

   The suffix is generated per driver instance. A fixed name (including a
   hand-bumped "V2") collides with the previous kdmapper load's leftover
   objects, and two live workers sharing one event pair corrupt each other's
   replies. A unique suffix per load removes both the collision and the need
   to manually rename versions. User mode discovers the live session by
   enumerating \BaseNamedObjects\Global. */
#define KB_SECTION_TAG_PREFIX    L"\\BaseNamedObjects\\Global\\KernBridge_Shared_"
#define KB_REQUEST_TAG_PREFIX    L"\\BaseNamedObjects\\Global\\KernBridge_Request_"
#define KB_RESPONSE_TAG_PREFIX   L"\\BaseNamedObjects\\Global\\KernBridge_Response_"
#define KB_STOP_TAG_PREFIX       L"\\BaseNamedObjects\\Global\\KernBridge_Stop_"

static void KbWorkerRoutine(PVOID context);

/* Unique channel suffix: system time mixed with a per-image counter. kdmapper
   maps a fresh image on every load, so the static counter resets; the time
   component keeps two loads in different boots distinct too. Output is 8
   upper-case hex digits, matching the user-mode discovery filter. */
static void KbSessionSuffix(wchar_t* buffer, USHORT buffer_bytes)
{
    static volatile long counter = 0;
    LARGE_INTEGER now;
    ULONG value;
    UNICODE_STRING number;

    KeQuerySystemTime(&now);
    value = (ULONG)(now.LowPart ^ (now.QuadPart >> 32)) ^
            ((ULONG)InterlockedIncrement(&counter) * 0x9E3779B9u);

    number.Buffer = buffer;
    number.Length = 0;
    number.MaximumLength = buffer_bytes;
    RtlIntegerToUnicodeString(value, 16, &number);
}

static UNICODE_STRING KbComposeTag(wchar_t* buffer, USHORT buffer_bytes,
                                   const wchar_t* prefix, const wchar_t* suffix)
{
    UNICODE_STRING result;
    result.Buffer = buffer;
    result.Length = 0;
    result.MaximumLength = buffer_bytes;
    RtlAppendUnicodeToString(&result, prefix);
    RtlAppendUnicodeToString(&result, suffix);
    return result;
}

/* Null DACL grants every caller full access. Kernel-created named objects
   otherwise get a SYSTEM-only default DACL and the elevated administrator
   client gets ACCESS_DENIED on OpenFileMapping/OpenEvent.

   This deliberately avoids SeExports (SeAliasAdminsSid / SeLocalSystemSid).
   SeExports is a DATA symbol exported by ntoskrnl, not a function. Under
   kdmapper's manual mapping the IAT is patched by GetKernelModuleExport(),
   which resolves by export name and assumes every entry is a function RVA.
   A data-symbol RVA patched into the IAT is easy to get wrong across builds;
   dereferencing it in DriverEntry produced KMODE_EXCEPTION_NOT_HANDLED 0x1E
   with faulting address 0xFFFFFFFFFFFFFFFF (dump 121526-6781-01.dmp).

   The production d7map driver uses exactly this null-DACL pattern and loads
   reliably on the same box. The SD is a stack/local copy whose DACL pointer
   is NULL, so there is no lifetime or version dependency. */
static PSECURITY_DESCRIPTOR KbChannelSecurityDescriptor(SECURITY_DESCRIPTOR* sd)
{
    if (sd == NULL) return NULL;
    if (!NT_SUCCESS(RtlCreateSecurityDescriptor(sd, SECURITY_DESCRIPTOR_REVISION)))
        return NULL;
    /* DaclPresent=TRUE with a NULL DACL means unconstrained access. */
    if (!NT_SUCCESS(RtlSetDaclSecurityDescriptor(sd, TRUE, NULL, FALSE)))
        return NULL;
    return sd;
}

static UNICODE_STRING KbTagOr(const wchar_t* chosen, const wchar_t* fallback)
{
    UNICODE_STRING result;
    RtlInitUnicodeString(&result, (chosen != NULL && chosen[0] != L'\0') ? chosen : fallback);
    return result;
}

NTSTATUS KbCoreInit(KB_CORE* core, const KB_CORE_CONFIG* config)
{
    NTSTATUS status;
    HANDLE section = NULL;
    HANDLE thread_handle = NULL;
    PVOID section_object = NULL;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING section_name, request_name, response_name, stop_name;
    LARGE_INTEGER section_size;
    KB_CORE_CONFIG local = {0};
    SIZE_T view_size = 0;
    wchar_t suffix[16];
    /* One SD per object creation. Object headers copy the DACL pointer, which
       is NULL here, so a single local SD is safe to reuse across all calls. */
    SECURITY_DESCRIPTOR sd;
    PSECURITY_DESCRIPTOR security = KbChannelSecurityDescriptor(&sd);

    if (core == NULL) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(core, sizeof(*core));
    KeInitializeEvent(&core->worker_exited, NotificationEvent, FALSE);
    if (config != NULL) local = *config;

    /* No explicit tags -> generate a unique session suffix once and reuse it
       for all four objects so the user-mode discoverer can reconstruct the
       whole set from any single name it finds. Explicit tags remain supported
       for deterministic tests. */
    if (local.section_tag != NULL && local.section_tag[0] != L'\0') {
        section_name = KbTagOr(local.section_tag, L"");
        request_name = KbTagOr(local.request_event_tag, L"");
        response_name = KbTagOr(local.response_event_tag, L"");
        stop_name = KbTagOr(local.stop_event_tag, L"");
    } else {
        KbSessionSuffix(suffix, sizeof(suffix));
        section_name = KbComposeTag(core->section_tag, sizeof(core->section_tag),
                                    KB_SECTION_TAG_PREFIX, suffix);
        request_name = KbComposeTag(core->request_tag, sizeof(core->request_tag),
                                    KB_REQUEST_TAG_PREFIX, suffix);
        response_name = KbComposeTag(core->response_tag, sizeof(core->response_tag),
                                     KB_RESPONSE_TAG_PREFIX, suffix);
        stop_name = KbComposeTag(core->stop_tag, sizeof(core->stop_tag),
                                 KB_STOP_TAG_PREFIX, suffix);
    }

    section_size.QuadPart = (local.shm_size != 0) ? local.shm_size : KB_SHM_SIZE;

    /* Named section: user-mode opens the same object by name. */
    InitializeObjectAttributes(&oa, &section_name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, security);
    status = ZwCreateSection(&section, SECTION_ALL_ACCESS, &oa, &section_size,
                             PAGE_READWRITE, SEC_COMMIT, NULL);
    if (!NT_SUCCESS(status)) goto cleanup;
    if (status == STATUS_OBJECT_NAME_EXISTS) {
        /* A core already owns this channel. Two workers sharing one request /
           response event pair would both clear the request event and answer
           interleaved packets -- silent corruption instead of an error. */
        ZwClose(section);
        status = STATUS_ALREADY_REGISTERED;
        goto cleanup;
    }

    /* Map into system space, not into the calling process. Under kdmapper the
       caller is km.exe and it exits right after DriverEntry returns; a view
       mapped into that address space is torn down with it, leaving the worker
       with a dangling VA and every later request faulting. A system-space view
       is process independent and lives until MmUnmapViewInSystemSpace. */
    /* ObjectType = NULL: the handle came from ZwCreateSection in this same
       function, so its type is already guaranteed. WDK builds disagree on
       whether MmSectionObjectType / ExEventObjectType are POBJECT_TYPE or
       POBJECT_TYPE*, and passing the wrong indirection returns
       STATUS_OBJECT_TYPE_MISMATCH (0xC0000024) in DriverEntry. */
    status = ObReferenceObjectByHandle(section, SECTION_ALL_ACCESS,
                                       NULL, KernelMode,
                                       &section_object, NULL);
    if (!NT_SUCCESS(status)) {
        ZwClose(section);
        goto cleanup;
    }
    /* Keep the creation handle: it is what keeps the named object alive. */
    core->section_handle = (void*)section;
    view_size = (SIZE_T)section_size.QuadPart;
    status = MmMapViewInSystemSpace(section_object, &core->shared_memory_kernel_va,
                                    &view_size);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(section_object);
        goto cleanup;
    }
    /* The retained handle keeps the section alive; drop the temporary ref. */
    ObDereferenceObject(section_object);
    section_object = NULL;
    core->shared_memory_size = (ULONG)view_size;
    RtlZeroMemory(core->shared_memory_kernel_va, view_size);

    /* Request / response / stop events. Keep each OBJ_KERNEL_HANDLE open for
       the core lifetime; that is what preserves the object name after the
       kdmapper loader process exits. The object reference is what the worker
       passes to KeSetEvent / KeWaitForMultipleObjects. */
    InitializeObjectAttributes(&oa, &request_name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, security);
    {
        HANDLE temp = NULL;
        /* SynchronizationEvent (auto-reset) is required by the request/wait
           protocol. A NotificationEvent stays signalled after one SetEvent,
           so KeWaitForMultipleObjects returns immediately on every loop and
           the worker re-processes the same request in a busy loop. The
           production d7map driver relies on the same auto-reset semantics. */
        status = ZwCreateEvent(&temp, EVENT_ALL_ACCESS, &oa, SynchronizationEvent, FALSE);
        /* STATUS_OBJECT_NAME_EXISTS is NT_SUCCESS, but means another core owns
           the event pair. Treat it like section collision, not success. */
        if (!NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_EXISTS) {
            if (NT_SUCCESS(status)) ZwClose(temp);
            status = STATUS_OBJECT_NAME_COLLISION;
            goto cleanup;
        }
        status = ObReferenceObjectByHandle(temp, EVENT_ALL_ACCESS, NULL,
                                           KernelMode, &core->request_event, NULL);
        if (!NT_SUCCESS(status)) { ZwClose(temp); goto cleanup; }
        core->request_event_handle = (void*)temp;
    }

    InitializeObjectAttributes(&oa, &response_name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, security);
    {
        HANDLE temp = NULL;
        status = ZwCreateEvent(&temp, EVENT_ALL_ACCESS, &oa, NotificationEvent, FALSE);
        /* STATUS_OBJECT_NAME_EXISTS is NT_SUCCESS, but means another core owns
           the event pair. Treat it like section collision, not success. */
        if (!NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_EXISTS) {
            if (NT_SUCCESS(status)) ZwClose(temp);
            status = STATUS_OBJECT_NAME_COLLISION;
            goto cleanup;
        }
        status = ObReferenceObjectByHandle(temp, EVENT_ALL_ACCESS, NULL,
                                           KernelMode, &core->response_event, NULL);
        if (!NT_SUCCESS(status)) { ZwClose(temp); goto cleanup; }
        core->response_event_handle = (void*)temp;
    }

    InitializeObjectAttributes(&oa, &stop_name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               NULL, security);
    {
        HANDLE temp = NULL;
        status = ZwCreateEvent(&temp, EVENT_ALL_ACCESS, &oa, NotificationEvent, FALSE);
        /* STATUS_OBJECT_NAME_EXISTS is NT_SUCCESS, but means another core owns
           the event pair. Treat it like section collision, not success. */
        if (!NT_SUCCESS(status) || status == STATUS_OBJECT_NAME_EXISTS) {
            if (NT_SUCCESS(status)) ZwClose(temp);
            status = STATUS_OBJECT_NAME_COLLISION;
            goto cleanup;
        }
        status = ObReferenceObjectByHandle(temp, EVENT_ALL_ACCESS, NULL,
                                           KernelMode, &core->stop_event, NULL);
        if (!NT_SUCCESS(status)) { ZwClose(temp); goto cleanup; }
        core->stop_event_handle = (void*)temp;
    }

    core->ready = TRUE;
    status = PsCreateSystemThread(&thread_handle, THREAD_ALL_ACCESS, NULL, NULL,
                                  NULL, KbWorkerRoutine, core);
    if (!NT_SUCCESS(status)) {
        core->ready = FALSE;
        goto cleanup;
    }
    core->worker_started = TRUE;

    /* Keep an object reference, not the handle (handle belongs to System).
       If this fails the thread is still running, so cleanup must wait for it
       through worker_exited -- worker_started is already set for that. */
    status = ObReferenceObjectByHandle(thread_handle, THREAD_ALL_ACCESS, NULL,
                                       KernelMode, &core->worker_thread, NULL);
    ZwClose(thread_handle);
    if (!NT_SUCCESS(status)) {
        core->ready = FALSE;
        goto cleanup;
    }

    return STATUS_SUCCESS;

cleanup:
    KbCoreStop(core, 0);
    return status;
}

static void KbWorkerRoutine(PVOID context)
{
    KB_CORE* core = (KB_CORE*)context;
    PVOID waits[2];
    KB_HEADER* header;
    PUCHAR data;

    header = (KB_HEADER*)((PUCHAR)core->shared_memory_kernel_va + KB_HEADER_OFFSET);
    data = (PUCHAR)core->shared_memory_kernel_va + KB_DATA_OFFSET;
    waits[0] = core->request_event;
    waits[1] = core->stop_event;

    while (!core->worker_should_stop) {
        NTSTATUS wait_status = KeWaitForMultipleObjects(2, waits, WaitAny,
                                                        Executive, KernelMode,
                                                        FALSE, NULL, NULL);
        if (wait_status == STATUS_WAIT_1 || core->worker_should_stop) break;
        if (wait_status != STATUS_WAIT_0) continue;
        KeClearEvent((PKEVENT)core->request_event);

        if (header->status != KB_STATUS_PENDING) continue; /* not a pending request */

        {
            ULONG written = 0;
            NTSTATUS cmd_status = KbCoreDispatch(core, header, data,
                                                 core->shared_memory_size - KB_DATA_OFFSET,
                                                 &written);
            header->status = cmd_status;
            header->out_size = written;
        }

        /* Stop is special: reply first, then tear down and never come back. */
        if (header->cmd == KbDrvCmdStop) {
            KeSetEvent((PKEVENT)core->response_event, IO_NO_INCREMENT, FALSE);
            /* Self-teardown frees the events, so the exit signal must come
               after it, and the last thing this thread ever does is set an
               event that lives in the core struct (not in freed memory). */
            KbCoreStop(core, 1);
            KeSetEvent(&core->worker_exited, IO_NO_INCREMENT, FALSE);
            return;
        }
        KeSetEvent((PKEVENT)core->response_event, IO_NO_INCREMENT, FALSE);
    }

    KeSetEvent(&core->worker_exited, IO_NO_INCREMENT, FALSE);
}

void KbCoreStop(KB_CORE* core, int call_from_worker)
{
    LONG prior;

    if (core == NULL) return;

    if (core->worker_should_stop == 0) {
        core->worker_should_stop = 1;
        if (core->stop_event != NULL) {
            KeSetEvent((PKEVENT)core->stop_event, IO_NO_INCREMENT, FALSE);
        }
    }

    /* An external caller must not free anything while the worker is still
       inside the channel. Wait on the exit event, not on the thread object:
       the object reference may never have been taken (init failure path). */
    if (call_from_worker == 0 && core->worker_started) {
        KeWaitForSingleObject(&core->worker_exited, Executive, KernelMode, FALSE, NULL);
    }

    /* Exactly one caller releases the resources. A concurrent DriverUnload
       and a KbDrvCmdStop self-teardown would otherwise double-free the events. */
    prior = InterlockedExchange(&core->stop_claimed, 1);
    if (prior != 0) return;

    if (core->worker_thread != NULL) {
        ObDereferenceObject(core->worker_thread);
        core->worker_thread = NULL;
    }

    /* Drop the view before the section reference, then release the name. */
    if (core->shared_memory_kernel_va != NULL && core->shared_memory_size != 0) {
        MmUnmapViewInSystemSpace(core->shared_memory_kernel_va);
        core->shared_memory_kernel_va = NULL;
        core->shared_memory_size = 0;
    }
    if (core->request_event != NULL) {
        ObDereferenceObject(core->request_event);
        core->request_event = NULL;
    }
    if (core->response_event != NULL) {
        ObDereferenceObject(core->response_event);
        core->response_event = NULL;
    }
    if (core->stop_event != NULL) {
        ObDereferenceObject(core->stop_event);
        core->stop_event = NULL;
    }
    /* Closing the handles last releases the object names. */
    if (core->section_handle != NULL) {
        ZwClose((HANDLE)core->section_handle);
        core->section_handle = NULL;
    }
    if (core->request_event_handle != NULL) {
        ZwClose((HANDLE)core->request_event_handle);
        core->request_event_handle = NULL;
    }
    if (core->response_event_handle != NULL) {
        ZwClose((HANDLE)core->response_event_handle);
        core->response_event_handle = NULL;
    }
    if (core->stop_event_handle != NULL) {
        ZwClose((HANDLE)core->stop_event_handle);
        core->stop_event_handle = NULL;
    }
    core->ready = FALSE;
}
