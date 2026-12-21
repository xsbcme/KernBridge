/*
 * service.c -- service-load facade (sc create / ZwLoadDriver).
 *
 * Creates a named device for the IOCTL transport and registers DriverUnload.
 * The shared-memory channel from KbCoreInit is still available; both
 * transports reach the same KbCoreDispatch switch.
 *
 * IRP contract for this device:
 *   CREATE / CLOSE  -> STATUS_SUCCESS (a device that fails CREATE cannot be
 *                      opened by CreateFileW at all, which silently disabled
 *                      the whole IOCTL transport)
 *   DEVICE_CONTROL  -> STATUS_SUCCESS with the real command status carried in
 *                      KB_HEADER.status, so the client sees the NTSTATUS
 *                      instead of a Win32-mapped error. Only a malformed
 *                      request (shorter than the header) fails the IRP.
 */
#include "../common/entry.h"
#include "../ioctl.h"

static PDEVICE_OBJECT g_device = NULL;

/* WDM dispatch: forward the 72B header + data buffer to the core. */
static NTSTATUS ServiceDispatchDeviceControl(PDEVICE_OBJECT device, PIRP irp)
{
    PIO_STACK_LOCATION stack;
    ULONG code;
    PVOID buffer;
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG information = 0;

    UNREFERENCED_PARAMETER(device);
    stack = IoGetCurrentIrpStackLocation(irp);
    code = stack->Parameters.DeviceIoControl.IoControlCode;
    buffer = irp->AssociatedIrp.SystemBuffer;

    if (code == IOCTL_KERNBRIDGE_CALL && buffer != NULL) {
        KB_HEADER* header = (KB_HEADER*)buffer;
        /* METHOD_BUFFERED: the system buffer is max(input, output) bytes, but
           only min() of the two may be reported back. */
        ULONG in_len = stack->Parameters.DeviceIoControl.InputBufferLength;
        ULONG out_len = stack->Parameters.DeviceIoControl.OutputBufferLength;
        ULONG total = (in_len < out_len) ? in_len : out_len;

        if (total < sizeof(KB_HEADER)) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            ULONG written = 0;
            ULONG data_cap = total - (ULONG)sizeof(KB_HEADER);
            NTSTATUS cmd_status = KbCoreDispatch(&g_kb_core, header,
                                                 (PUCHAR)buffer + sizeof(KB_HEADER),
                                                 data_cap, &written);
            /* Report success and hand the command result back through the
               header. DeviceIoControl would otherwise fail the call and the
               client could never read the NTSTATUS. */
            status = STATUS_SUCCESS;
            information = (ULONG)sizeof(KB_HEADER) + written;
            if (information > total) information = total;
            /* KbDrvCmdStop is terminal for both transports: tear the core down
               after the reply is in the buffer. Runs at PASSIVE_LEVEL. */
            if (NT_SUCCESS(cmd_status) && header->cmd == KbDrvCmdStop) {
                KbCoreStop(&g_kb_core, 0);
            }
        }
    }

    irp->IoStatus.Status = status;
    irp->IoStatus.Information = information;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

static NTSTATUS ServiceDispatchCreateClose(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    irp->IoStatus.Status = STATUS_SUCCESS;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* Unsupported majors must still complete the IRP with a status; never touch
   Irp->IoStatus after IoCompleteRequest. */
static NTSTATUS ServiceDispatchUnsupported(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

NTSTATUS KbFacadeInit(PDRIVER_OBJECT driver_object)
{
    UNICODE_STRING device_name, symbolic_name;
    NTSTATUS status;

    RtlInitUnicodeString(&device_name, KB_DEVICE_NAME);
    RtlInitUnicodeString(&symbolic_name, KB_SYMBOLIC_NAME);

    /* No explicit SD: IoCreateDevice applies the creator's default DACL. The
       service is started by SCM (SYSTEM), so the result is SYSTEM+Administrators
       full access. Non-elevated clients must be granted access deliberately. */
    status = IoCreateDevice(driver_object, 0, &device_name,
                            FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN,
                            FALSE, &g_device);
    if (!NT_SUCCESS(status)) return status;

    status = IoCreateSymbolicLink(&symbolic_name, &device_name);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(g_device);
        g_device = NULL;
        return status;
    }

    driver_object->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ServiceDispatchDeviceControl;
    driver_object->MajorFunction[IRP_MJ_CREATE] = ServiceDispatchCreateClose;
    driver_object->MajorFunction[IRP_MJ_CLOSE] = ServiceDispatchCreateClose;
    driver_object->MajorFunction[IRP_MJ_CLEANUP] = ServiceDispatchCreateClose;
    driver_object->MajorFunction[IRP_MJ_READ] = ServiceDispatchUnsupported;
    driver_object->MajorFunction[IRP_MJ_WRITE] = ServiceDispatchUnsupported;
    driver_object->DriverUnload = KbDriverUnloadCommon;
    return STATUS_SUCCESS;
}

VOID KbFacadeUnload(PDRIVER_OBJECT driver_object)
{
    UNREFERENCED_PARAMETER(driver_object);
    if (g_device != NULL) {
        UNICODE_STRING symbolic_name;
        RtlInitUnicodeString(&symbolic_name, KB_SYMBOLIC_NAME);
        IoDeleteSymbolicLink(&symbolic_name);
        IoDeleteDevice(g_device);
        g_device = NULL;
    }
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver_object, PUNICODE_STRING registry_path)
{
    return KbDriverEntryCommon(driver_object, registry_path, NULL, KB_FACADE_SERVICE);
}
