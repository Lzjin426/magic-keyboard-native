#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <bthdef.h>
#include <bthioctl.h>
#include <bthddi.h>
#include <usb.h>
#include <usbioctl.h>
#include <usbdlib.h>
#include "engine.h"

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD MknDeviceAdd;
EVT_WDF_DEVICE_CONTEXT_CLEANUP MknDeviceCleanup;
EVT_WDF_DEVICE_D0_EXIT MknD0Exit;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL MknInternalControl;
EVT_WDF_REQUEST_COMPLETION_ROUTINE MknTransferComplete;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL MknControl;
EVT_WDF_FILE_CLEANUP MknClientCleanup;

typedef struct MKN_DEVICE {
    MKN_ENGINE Engine;
    unsigned int Id;
    unsigned char LockMask;
    BOOLEAN Counted;
} MKN_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MKN_DEVICE, MknGetDevice)

typedef struct MKN_REQUEST {
    ULONG Code;
    PVOID Transfer;
    BOOLEAN Inspect;
} MKN_REQUEST;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MKN_REQUEST, MknGetRequest)

typedef struct MKN_CONTROL_DEVICE {
    WDFQUEUE Events;
} MKN_CONTROL_DEVICE;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MKN_CONTROL_DEVICE, MknGetControl)

#define MKN_RING_SIZE 64
static WDFSPINLOCK g_Lock;
static WDFWAITLOCK g_Lifecycle;
static WDFDEVICE g_ControlDevice;
static WDFQUEUE g_Events;
static MKN_CONFIG g_Config;
static MKN_STATUS g_Status;
static ULONG g_Generation = 1;
static ULONG g_NextId = 1;
static MKN_EVENT g_Ring[MKN_RING_SIZE];
static ULONG g_Head, g_Count;

/* Caller holds g_Lock. Complete outside the lock to avoid re-entrancy. */
static WDFREQUEST MknPublish(MKN_EVENT* event) {
    WDFREQUEST request = NULL;
    MKN_EVENT* output;
    if (!g_ControlDevice) return NULL;
    event->Generation = g_Generation;
    event->Dropped = g_Status.Dropped;
    if (NT_SUCCESS(WdfIoQueueRetrieveNextRequest(g_Events, &request))) {
        if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(request, sizeof(*output), (PVOID*)&output, NULL))) *output = *event;
        return request;
    }
    if (g_Count == MKN_RING_SIZE) {
        g_Head = (g_Head + 1) % MKN_RING_SIZE;
        --g_Count;
        ++g_Status.Dropped;
    }
    g_Ring[(g_Head + g_Count) % MKN_RING_SIZE] = *event;
    ++g_Count;
    return NULL;
}

VOID MknClientCleanup(WDFFILEOBJECT file) {
    WDFDEVICE device = WdfFileObjectGetDevice(file);
    WDFQUEUE events;
    /* A deleted control device may finish an old file callback after a new
       keyboard instance has arrived. Recheck identity under the lifecycle lock. */
    WdfSpinLockAcquire(g_Lock);
    if (device != g_ControlDevice) {
        WdfSpinLockRelease(g_Lock);
        return;
    }
    WdfSpinLockRelease(g_Lock);
    WdfWaitLockAcquire(g_Lifecycle, NULL);
    WdfSpinLockAcquire(g_Lock);
    if (device != g_ControlDevice) {
        WdfSpinLockRelease(g_Lock);
        WdfWaitLockRelease(g_Lifecycle);
        return;
    }
    events = MknGetControl(device)->Events;
    g_Config.Enabled = 0;
    g_Status.Enabled = 0;
    ++g_Generation;
    g_Head = g_Count = 0;
    WdfSpinLockRelease(g_Lock);
    WdfIoQueuePurgeSynchronously(events);
    WdfIoQueueStart(events);
    WdfWaitLockRelease(g_Lifecycle);
}

VOID MknControl(WDFQUEUE queue, WDFREQUEST request, size_t outputLength, size_t inputLength, ULONG code) {
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t transferred = 0;
    PVOID buffer = NULL;
    UNREFERENCED_PARAMETER(queue);
    if (code == MKN_IOCTL_CONFIG) {
        status = WdfRequestRetrieveInputBuffer(request, sizeof(MKN_CONFIG), &buffer, NULL);
        if (NT_SUCCESS(status)) {
            if (inputLength != sizeof(MKN_CONFIG) || !MknValidConfig((MKN_CONFIG*)buffer)) status = STATUS_INVALID_PARAMETER;
            else {
                MKN_CONFIG configuration = *(MKN_CONFIG*)buffer;
                status = WdfRequestRetrieveOutputBuffer(request, sizeof(ULONG), &buffer, NULL);
                if (NT_SUCCESS(status)) {
                    WdfSpinLockAcquire(g_Lock);
                    g_Config = configuration;
                    g_Status.Enabled = g_Config.Enabled;
                    *(ULONG*)buffer = ++g_Generation;
                    g_Head = g_Count = 0;
                    WdfSpinLockRelease(g_Lock);
                    transferred = sizeof(ULONG);
                }
            }
        }
    } else if (code == MKN_IOCTL_STATUS) {
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(MKN_STATUS), &buffer, NULL);
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(g_Lock);
            *(MKN_STATUS*)buffer = g_Status;
            WdfSpinLockRelease(g_Lock);
            transferred = sizeof(MKN_STATUS);
        }
    } else if (code == MKN_IOCTL_EVENT) {
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(MKN_EVENT), &buffer, NULL);
        if (NT_SUCCESS(status) && outputLength == sizeof(MKN_EVENT)) {
            WdfSpinLockAcquire(g_Lock);
            if (g_Count) {
                *(MKN_EVENT*)buffer = g_Ring[g_Head];
                g_Head = (g_Head + 1) % MKN_RING_SIZE;
                --g_Count;
                transferred = sizeof(MKN_EVENT);
            } else {
                status = WdfRequestForwardToIoQueue(request, g_Events);
                WdfSpinLockRelease(g_Lock);
                if (NT_SUCCESS(status)) return;
                WdfRequestComplete(request, status);
                return;
            }
            WdfSpinLockRelease(g_Lock);
        } else if (NT_SUCCESS(status)) status = STATUS_INVALID_PARAMETER;
    }
    WdfRequestCompleteWithInformation(request, status, transferred);
}

static NTSTATUS MknCreateControl(WDFDRIVER driver) {
    WDFDEVICE controlDevice;
    PWDFDEVICE_INIT init;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_FILEOBJECT_CONFIG fileConfig;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\MagicKeyboardNative");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\MagicKeyboardNative");
    DECLARE_CONST_UNICODE_STRING(sddl, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)");
    init = WdfControlDeviceInitAllocate(driver, &sddl);
    if (init == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    WdfDeviceInitSetDeviceType(init, MKN_DEVICE_TYPE);
    WdfDeviceInitSetExclusive(init, TRUE);
    WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
    WDF_FILEOBJECT_CONFIG_INIT(&fileConfig, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, MknClientCleanup);
    WdfDeviceInitSetFileObjectConfig(init, &fileConfig, WDF_NO_OBJECT_ATTRIBUTES);
    status = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(status)) { WdfDeviceInitFree(init); return status; }
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MKN_CONTROL_DEVICE);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &controlDevice);
    if (!NT_SUCCESS(status)) { if (init) WdfDeviceInitFree(init); return status; }
    status = WdfDeviceCreateSymbolicLink(controlDevice, &link);
    if (!NT_SUCCESS(status)) { WdfObjectDelete(controlDevice); return status; }
    WDF_IO_QUEUE_CONFIG_INIT(&queueConfig, WdfIoQueueDispatchManual);
    queueConfig.PowerManaged = WdfFalse;
    status = WdfIoQueueCreate(controlDevice, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &MknGetControl(controlDevice)->Events);
    if (!NT_SUCCESS(status)) { WdfObjectDelete(controlDevice); return status; }
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = MknControl;
    status = WdfIoQueueCreate(controlDevice, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) { WdfObjectDelete(controlDevice); return status; }
    WdfSpinLockAcquire(g_Lock);
    g_Events = MknGetControl(controlDevice)->Events;
    g_ControlDevice = controlDevice;
    WdfSpinLockRelease(g_Lock);
    WdfControlFinishInitializing(controlDevice);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT object, PUNICODE_STRING registryPath) {
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS status;
    MknDefaultConfig(&g_Config);
    g_Status.Version = MKN_VERSION;
    WDF_DRIVER_CONFIG_INIT(&config, MknDeviceAdd);
    status = WdfDriverCreate(object, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status)) return status;
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = driver;
    status = WdfSpinLockCreate(&attributes, &g_Lock);
    if (!NT_SUCCESS(status)) return status;
    return WdfWaitLockCreate(&attributes, &g_Lifecycle);
}

NTSTATUS MknDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init) {
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    NTSTATUS status;
    MKN_DEVICE* context;
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Exit = MknD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MKN_REQUEST);
    WdfDeviceInitSetRequestAttributes(init, &attributes);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MKN_DEVICE);
    attributes.EvtCleanupCallback = MknDeviceCleanup;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    context = MknGetDevice(device);
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoInternalDeviceControl = MknInternalControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;
    WdfWaitLockAcquire(g_Lifecycle, NULL);
    if (!g_ControlDevice) {
        status = MknCreateControl(driver);
        if (!NT_SUCCESS(status)) { WdfWaitLockRelease(g_Lifecycle); return status; }
    }
    WdfSpinLockAcquire(g_Lock);
    context->Id = g_NextId++;
    context->Counted = TRUE;
    ++g_Status.Devices;
    WdfSpinLockRelease(g_Lock);
    WdfWaitLockRelease(g_Lifecycle);
    return STATUS_SUCCESS;
}

NTSTATUS MknD0Exit(WDFDEVICE device, WDF_POWER_DEVICE_STATE targetState) {
    MKN_DEVICE* context = MknGetDevice(device);
    MKN_EVENT event = {0};
    WDFREQUEST waiting = NULL;
    UNREFERENCED_PARAMETER(targetState);
    event.DeviceId = context->Id;
    WdfSpinLockAcquire(g_Lock);
    event.MediaDefault = context->Engine.ConfigGeneration ? context->Engine.MediaDefault : g_Config.MediaDefault;
    if (context->Engine.Held || context->Engine.FnDown) waiting = MknPublish(&event);
    RtlZeroMemory(&context->Engine, sizeof(context->Engine));
    WdfSpinLockRelease(g_Lock);
    if (waiting) WdfRequestCompleteWithInformation(waiting, STATUS_SUCCESS, sizeof(event));
    return STATUS_SUCCESS;
}

VOID MknDeviceCleanup(WDFOBJECT object) {
    MKN_DEVICE* context = MknGetDevice(object);
    WDFREQUEST request = NULL;
    WDFDEVICE controlToDelete = NULL;
    MKN_EVENT event = {0};
    event.DeviceId = context->Id;
    WdfWaitLockAcquire(g_Lifecycle, NULL);
    WdfSpinLockAcquire(g_Lock);
    if (context->Counted) {
        --g_Status.Devices;
        event.MediaDefault = context->Engine.ConfigGeneration ? context->Engine.MediaDefault : g_Config.MediaDefault;
        if (context->Engine.Held || context->Engine.FnDown) request = MknPublish(&event);
        if (!g_Status.Devices) {
            controlToDelete = g_ControlDevice;
            g_ControlDevice = NULL;
            g_Config.Enabled = g_Status.Enabled = 0;
            g_Head = g_Count = 0;
            ++g_Generation;
        }
    }
    WdfSpinLockRelease(g_Lock);
    if (request) WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(event));
    if (controlToDelete) WdfObjectDelete(controlToDelete);
    WdfWaitLockRelease(g_Lifecycle);
}

VOID MknTransferComplete(WDFREQUEST request, WDFIOTARGET target,
    PWDF_REQUEST_COMPLETION_PARAMS params, WDFCONTEXT ignored) {
    MKN_REQUEST* transfer = MknGetRequest(request);
    MKN_DEVICE* context = MknGetDevice(WdfIoTargetGetDevice(target));
    unsigned char* buffer = NULL;
    ULONG length = 0, prefix = 0;
    WDFREQUEST waiting = NULL;
    MKN_EVENT event = {0};
    UNREFERENCED_PARAMETER(ignored);
    if (NT_SUCCESS(params->IoStatus.Status) && transfer->Inspect) {
        if (transfer->Code == IOCTL_INTERNAL_BTH_SUBMIT_BRB) {
            PBRB brb = (PBRB)transfer->Transfer;
            buffer = (unsigned char*)brb->BrbL2caAclTransfer.Buffer;
            if (!buffer && brb->BrbL2caAclTransfer.BufferMDL)
                buffer = (unsigned char*)MmGetSystemAddressForMdlSafe(brb->BrbL2caAclTransfer.BufferMDL, NormalPagePriority | MdlMappingNoExecute);
            length = brb->BrbL2caAclTransfer.BufferSize;
            /* Bluetooth HID DATA / INPUT, report 1, followed by 9-byte body. */
            if (buffer && length == 11 && buffer[0] == 0xa1 && buffer[1] == 1) {
                prefix = 2;
                context->LockMask = 8;
            }
        } else {
            PURB urb = (PURB)transfer->Transfer;
            buffer = (unsigned char*)urb->UrbBulkOrInterruptTransfer.TransferBuffer;
            if (!buffer && urb->UrbBulkOrInterruptTransfer.TransferBufferMDL)
                buffer = (unsigned char*)MmGetSystemAddressForMdlSafe(urb->UrbBulkOrInterruptTransfer.TransferBufferMDL, NormalPagePriority | MdlMappingNoExecute);
            length = urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
            if (buffer && length == 10 && buffer[0] == 1) {
                prefix = 1;
                context->LockMask = 4;
            }
        }
        if (prefix) {
            event.DeviceId = context->Id;
            WdfSpinLockAcquire(g_Lock);
            ++g_Status.Reports;
            if (buffer[prefix + 8] & 2) ++g_Status.FnReports;
            if (MknTransform(&context->Engine, &g_Config, g_Generation,
                buffer + prefix, length - prefix, context->LockMask, &event)) {
                g_Config.MediaDefault = context->Engine.MediaDefault;
                waiting = MknPublish(&event);
            }
            WdfSpinLockRelease(g_Lock);
        }
    }
    if (waiting) WdfRequestCompleteWithInformation(waiting, STATUS_SUCCESS, sizeof(event));
    WdfRequestCompleteWithInformation(request, params->IoStatus.Status, params->IoStatus.Information);
}

VOID MknInternalControl(WDFQUEUE queue, WDFREQUEST request, size_t outputLength, size_t inputLength, ULONG code) {
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    PIO_STACK_LOCATION stack;
    MKN_REQUEST* transfer = MknGetRequest(request);
    UNREFERENCED_PARAMETER(inputLength);
    UNREFERENCED_PARAMETER(outputLength);
    stack = IoGetCurrentIrpStackLocation(WdfRequestWdmGetIrp(request));
    transfer->Code = code;
    transfer->Transfer = stack->Parameters.Others.Argument1;
    transfer->Inspect = FALSE;
    if (code == IOCTL_INTERNAL_BTH_SUBMIT_BRB && transfer->Transfer) {
        PBRB brb = (PBRB)transfer->Transfer;
        transfer->Inspect = brb->BrbHeader.Type == BRB_L2CA_ACL_TRANSFER &&
            (brb->BrbL2caAclTransfer.TransferFlags & ACL_TRANSFER_DIRECTION_IN) != 0;
    } else if (code == IOCTL_INTERNAL_USB_SUBMIT_URB && transfer->Transfer) {
        PURB urb = (PURB)transfer->Transfer;
        transfer->Inspect = urb->UrbHeader.Function == URB_FUNCTION_BULK_OR_INTERRUPT_TRANSFER &&
            (urb->UrbBulkOrInterruptTransfer.TransferFlags & USBD_TRANSFER_DIRECTION_IN) != 0;
    }
    WdfRequestFormatRequestUsingCurrentType(request);
    WdfRequestSetCompletionRoutine(request, MknTransferComplete, NULL);
    if (!WdfRequestSend(request, WdfDeviceGetIoTarget(device), WDF_NO_SEND_OPTIONS))
        WdfRequestComplete(request, WdfRequestGetStatus(request));
}
