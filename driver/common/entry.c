/*
 * entry.c -- one DriverEntry body shared by service and kdmapper facades.
 *
 * CRITICAL (see docs/KDMAPPER-ENTRY-CONTRACT.md): this function returns in
 * microseconds. KbCoreInit only creates objects and starts the worker thread.
 * All command processing happens in that thread at PASSIVE_LEVEL.
 */
#include "entry.h"
#include <kernbridge/protocol.h>

KB_CORE g_kb_core = {0};

NTSTATUS KbDriverEntryCommon(PDRIVER_OBJECT driver_object,
                             PUNICODE_STRING registry_path,
                             const KB_CORE_CONFIG* config,
                             KB_FACADE_KIND kind)
{
    NTSTATUS status;

    UNREFERENCED_PARAMETER(registry_path);

    if (kind == KB_FACADE_SERVICE) {
        /* The service path always receives a real DRIVER_OBJECT from the
           loader; NULL here means the wrong facade binary was service-loaded. */
        if (driver_object == NULL) return STATUS_INVALID_PARAMETER;
        status = KbFacadeInit(driver_object);
        if (!NT_SUCCESS(status)) return status;
    }
    /* kdmapper path: DriverObject is either NULL or the mapped image base.
       Either way it is not a DRIVER_OBJECT and must never be dereferenced. */

    status = KbCoreInit(&g_kb_core, config);
    if (!NT_SUCCESS(status)) {
        if (kind == KB_FACADE_SERVICE && driver_object != NULL) {
            KbFacadeUnload(driver_object);
        }
        return status;
    }
    return STATUS_SUCCESS;
}

VOID KbDriverUnloadCommon(PDRIVER_OBJECT driver_object)
{
    UNREFERENCED_PARAMETER(driver_object);
    /* External unload: wait for the worker to exit, then free objects.
       Safe even if KbDrvCmdStop already tore the core down (teardown is claimed
       once, see KbCoreStop). */
    KbCoreStop(&g_kb_core, 0);
    if (driver_object != NULL) KbFacadeUnload(driver_object);
}
