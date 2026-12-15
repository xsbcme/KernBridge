/*
 * entry.h -- shared DriverEntry template for both load facades.
 *
 * The facade kind is decided at compile time by the binary being built, not
 * by inspecting DriverObject. kdmapper passes NULL for param1 unless it is
 * run with -p/PassAllocationAddressAsFirstParam, in which case DriverObject
 * is the mapped image base -- dereferencing it would write function pointers
 * into the driver's own image.
 *
 * Both paths call KbCoreInit (which returns fast) and never wait in entry.
 */
#pragma once
#include <ntifs.h>
#include <kernbridge/core.h>

#define KB_DEVICE_NAME   L"\\Device\\KernBridge"
#define KB_SYMBOLIC_NAME L"\\DosDevices\\KernBridge"

typedef enum KB_FACADE_KIND {
    KB_FACADE_SERVICE = 0,   /* sc create / ZwLoadDriver: valid DRIVER_OBJECT */
    KB_FACADE_KDMAPPER = 1   /* mapped image: no device, no unload callback  */
} KB_FACADE_KIND;

extern KB_CORE g_kb_core;

/* Implemented per-facade: service creates device, kdmapper is a no-op. */
NTSTATUS KbFacadeInit(PDRIVER_OBJECT driver_object);
VOID KbFacadeUnload(PDRIVER_OBJECT driver_object);

/* Implemented in common/entry.c, called by both facades' DriverEntry. */
NTSTATUS KbDriverEntryCommon(PDRIVER_OBJECT driver_object,
                             PUNICODE_STRING registry_path,
                             const KB_CORE_CONFIG* config,
                             KB_FACADE_KIND kind);
VOID KbDriverUnloadCommon(PDRIVER_OBJECT driver_object);
