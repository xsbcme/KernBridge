/*
 * kdmapper.c -- kdmapper-load facade.
 *
 * kdmapper calls DriverEntry(param1, param2) from its kernel shellcode, with
 * param1 = 0 unless -p/PassAllocationAddressAsFirstParam is used (then it is
 * the mapped image base). We never treat it as a DRIVER_OBJECT.
 *
 * We must return immediately: KbCoreInit only creates named objects and
 * starts the worker, all of which live in our own mapped image.
 *
 * NO device object, NO WDF, NO waiting in entry. See
 * docs/KDMAPPER-ENTRY-CONTRACT.md
 */
#include "../common/entry.h"

NTSTATUS KbFacadeInit(PDRIVER_OBJECT driver_object)
{
    /* Never reached on the kdmapper path (entry.c does not call it for this
       facade). Kept as a trap in case a binary is service-loaded by mistake. */
    UNREFERENCED_PARAMETER(driver_object);
    return STATUS_INVALID_DEVICE_REQUEST;
}

VOID KbFacadeUnload(PDRIVER_OBJECT driver_object)
{
    UNREFERENCED_PARAMETER(driver_object);
    /* kdmapper has no DriverUnload callback. Teardown goes through KbDrvCmdStop. */
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver_object, PUNICODE_STRING registry_path)
{
    return KbDriverEntryCommon(driver_object, registry_path, NULL, KB_FACADE_KDMAPPER);
}
