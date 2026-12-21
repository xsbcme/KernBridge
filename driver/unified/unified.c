/*
 * unified.c -- ONE driver image for both service and kdmapper load paths.
 *
 * Why one image works: the two facades differ only in what DriverEntry may
 * do with its first argument.
 *   - service/ZwLoadDriver: a real DRIVER_OBJECT; we may create a device,
 *     register MajorFunction handlers and DriverUnload.
 *   - kdmapper: DriverObject is either NULL or (-p) the mapped image base,
 *     which is NOT a DRIVER_OBJECT. Dereferencing it writes handlers into
 *     our own image. No device, no unload callback.
 *
 * Detection is therefore structural, never NULL-based. A real DRIVER_OBJECT
 * has Type == IO_TYPE_DRIVER (3) and Size == sizeof(DRIVER_OBJECT) at fixed
 * offsets 0 and 2. Both reads are wrapped in SEH because (NULL, NULL) is a
 * legitimate kdmapper call. If either check fails we take the kdmapper path.
 *
 * Entry returns fast in BOTH paths: KbCoreInit only creates objects and
 * starts the worker. All command work happens at PASSIVE_LEVEL in that
 * thread. See docs/KDMAPPER-ENTRY-CONTRACT.md.
 */
#include "../common/entry.h"
#include "../ioctl.h"

static PDEVICE_OBJECT g_device = NULL;

/* ------------------------------------------------------------------ */
/* IOCTL dispatch (only installed on the service path).                 */
/* ------------------------------------------------------------------ */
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
            /* Carry the command NTSTATUS in the header, not in the IRP. */
            status = STATUS_SUCCESS;
            information = (ULONG)sizeof(KB_HEADER) + written;
            if (information > total) information = total;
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

static NTSTATUS ServiceDispatchUnsupported(PDEVICE_OBJECT device, PIRP irp)
{
    UNREFERENCED_PARAMETER(device);
    irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
    irp->IoStatus.Information = 0;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return STATUS_INVALID_DEVICE_REQUEST;
}

/* ------------------------------------------------------------------ */
/* Facade hooks required by common/entry.c.                            */
/* ------------------------------------------------------------------ */
NTSTATUS KbFacadeInit(PDRIVER_OBJECT driver_object)
{
    UNICODE_STRING device_name, symbolic_name;
    NTSTATUS status;

    RtlInitUnicodeString(&device_name, KB_DEVICE_NAME);
    RtlInitUnicodeString(&symbolic_name, KB_SYMBOLIC_NAME);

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

/* ------------------------------------------------------------------ */
/* Structural facade detection.                                        */
/* ------------------------------------------------------------------ */
static BOOLEAN IsServiceDriverObject(PDRIVER_OBJECT object)
{
    BOOLEAN result = FALSE;

    if (object == NULL) return FALSE;   /* normal kdmapper call */

    /* The SEH is required: under -p this pointer is our mapped image base.
       Reading offsets 0/2 of that image is legal but yields MZ/PE fields,
       so the checks below reject it without any write to MajorFunction. */
    __try {
        if (object->Type == IO_TYPE_DRIVER &&
            object->Size == sizeof(DRIVER_OBJECT)) {
            result = TRUE;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        result = FALSE;
    }
    return result;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver_object, PUNICODE_STRING registry_path)
{
    KB_FACADE_KIND kind = IsServiceDriverObject(driver_object)
                        ? KB_FACADE_SERVICE : KB_FACADE_KDMAPPER;
    return KbDriverEntryCommon(driver_object, registry_path, NULL, kind);
}
