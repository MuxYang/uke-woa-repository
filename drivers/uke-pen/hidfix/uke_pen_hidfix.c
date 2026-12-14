/* SPDX-License-Identifier: MIT
 *
 * uke_pen_hidfix.c - KMDF lower filter between mshidumdf and WUDFRd
 * (HidOverGatt) for Xiaomi Focus Pen Pro (VID 0x0022 / PID 0x5081) and
 * Xiaomi Focus Pen (VID 0x0022 / PID 0x4D80).
 *
 * 1. Fixes P81c's malformed 137-byte BLE HID Report Map in-place on
 *    IOCTL_HID_GET_REPORT_DESCRIPTOR before hidparse.sys validates it.
 * 2. Intercepts IOCTL_HID_READ_REPORT completions in-kernel to forward
 *    Report 5 (pressure), Report 2 (body gestures), and Report 6 (motion)
 *    directly to uke_pen.sys (\\.\UkePen / GUID_DEVINTERFACE_UKE_PEN) with
 *    zero user-mode hop, and suppresses raw Report 2/5 keyboard pollution
 *    while uke_pen is attached.
 */
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <hidport.h>
#pragma warning(pop)

#include "uke_pen_abi.h"
#include "uke_pen_hidfix_proto.h"

#define UKE_HIDFIX_OPEN_RETRY_100NS (1000ULL * UKE_PEN_MS)
#define UKE_HIDFIX_IOCTL_TIMEOUT_MS 50U

typedef struct _UKE_HIDFIX_CTX {
    WDFDEVICE Device;
    WDFSPINLOCK Lock;
    WDFWORKITEM ForwardWorkItem;
    WDFIOTARGET PenTarget;
    PFILE_OBJECT PenFileObject;
    UKE_HIDFIX_RING Ring;
    LONGLONG NextOpenRetry100ns;
    LONG64 MouseCheck;
    LONG64 MouseUntil;
    LONG DeviceReady;
    LONG PenTargetReady;
    UCHAR PenModel;
    BOOLEAN SuppressRawKeys;
    BOOLEAN PenConnectedSent;
    BOOLEAN Stopping;
    LONG ReportsForwarded;
    LONG ReportsSuppressed;
    LONG ForwardFailures;
} UKE_HIDFIX_CTX, *PUKE_HIDFIX_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_HIDFIX_CTX, UkeHidFixGetCtx)

static LONGLONG UkeHidFixNow(VOID)
{
    ULONG64 qpc = 0;
    return (LONGLONG)KeQueryInterruptTimePrecise(&qpc);
}

static size_t UkeHidFixWStrLen(PCWSTR text)
{
    size_t len = 0U;
    while (text[len] != L'\0') {
        len++;
    }
    return len;
}

static PUCHAR UkeHidFixExtractOutputBuffer(
    _In_ WDFREQUEST Request,
    _In_ ULONG_PTR Info,
    _Out_ SIZE_T *OutLen)
{
    PIRP irp = WdfRequestWdmGetIrp(Request);
    PUCHAR buf = NULL;
    SIZE_T bufLen = 0;
    WDFMEMORY outMem = NULL;

    *OutLen = 0;
    if (NT_SUCCESS(WdfRequestRetrieveOutputMemory(Request, &outMem)) && outMem != NULL) {
        buf = (PUCHAR)WdfMemoryGetBuffer(outMem, &bufLen);
    } else if (irp != NULL) {
        if (irp->AssociatedIrp.SystemBuffer != NULL) {
            buf = (PUCHAR)irp->AssociatedIrp.SystemBuffer;
            bufLen = Info;
        } else if (irp->MdlAddress != NULL) {
            buf = (PUCHAR)MmGetSystemAddressForMdlSafe(
                irp->MdlAddress, NormalPagePriority | MdlMappingNoExecute);
            bufLen = Info;
        } else if (irp->UserBuffer != NULL && irp->RequestorMode == KernelMode) {
            buf = (PUCHAR)irp->UserBuffer;
            bufLen = Info;
        }
    }

    if (buf != NULL) {
        *OutLen = bufLen;
    }
    return buf;
}

static ULONG UkeHidFixReadRegistryUlong(WDFDEVICE Device, PCWSTR ValueName, ULONG DefaultValue)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG value = DefaultValue;

    if (Device == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return DefaultValue;
    }
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE,
                                             KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return DefaultValue;
    }
    RtlInitUnicodeString(&name, ValueName);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value))) {
        value = DefaultValue;
    }
    WdfRegistryClose(key);
    return value;
}

static NTSTATUS UkeHidFixSendSubmit(
    WDFIOTARGET Target,
    const UKE_PEN_SUBMIT *Submit)
{
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    ULONG_PTR bytesReturned = 0;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, (PVOID)Submit, (ULONG)sizeof(*Submit));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    opts.Timeout = WDF_REL_TIMEOUT_IN_MS(UKE_HIDFIX_IOCTL_TIMEOUT_MS);
    return WdfIoTargetSendIoctlSynchronously(
        Target, NULL, IOCTL_UKE_PEN_SUBMIT, &inDesc, NULL, &opts, &bytesReturned);
}

static VOID UkeHidFixClosePenTarget(PUKE_HIDFIX_CTX ctx, BOOLEAN sendDisconnect)
{
    InterlockedExchange(&ctx->PenTargetReady, 0);
    if (ctx->PenTarget != NULL) {
        if (sendDisconnect && ctx->PenConnectedSent) {
            UKE_PEN_SUBMIT sub;
            RtlZeroMemory(&sub, sizeof(sub));
            sub.Size = sizeof(sub);
            sub.Version = UKE_PEN_ABI_VERSION;
            sub.Kind = UKE_PEN_SUBMIT_DISCONNECT;
            (void)UkeHidFixSendSubmit(ctx->PenTarget, &sub);
        }
        WdfObjectDelete(ctx->PenTarget);
        ctx->PenTarget = NULL;
    }
    if (ctx->PenFileObject != NULL) {
        ObDereferenceObject(ctx->PenFileObject);
        ctx->PenFileObject = NULL;
    }
    ctx->PenConnectedSent = FALSE;
}

static BOOLEAN UkeHidFixTryOpenTarget(PUKE_HIDFIX_CTX ctx, PCWSTR symbolicLink)
{
    UNICODE_STRING name;
    PFILE_OBJECT fileObject = NULL;
    PDEVICE_OBJECT deviceObject = NULL;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    UKE_PEN_SUBMIT sub;
    NTSTATUS status;

    if (symbolicLink == NULL || *symbolicLink == L'\0') {
        return FALSE;
    }
    RtlInitUnicodeString(&name, symbolicLink);
    status = IoGetDeviceObjectPointer(&name, FILE_READ_DATA | FILE_WRITE_DATA,
                                      &fileObject, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return FALSE;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = ctx->Device;
    status = WdfIoTargetCreate(ctx->Device, &attrs, &target);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(fileObject);
        return FALSE;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_EXISTING_DEVICE(&openParams, deviceObject);
    status = WdfIoTargetOpen(target, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        ObDereferenceObject(fileObject);
        return FALSE;
    }

    ctx->PenTarget = target;
    ctx->PenFileObject = fileObject;
    InterlockedExchange(&ctx->PenTargetReady, 1);

    RtlZeroMemory(&sub, sizeof(sub));
    sub.Size = sizeof(sub);
    sub.Version = UKE_PEN_ABI_VERSION;
    sub.Kind = UKE_PEN_SUBMIT_CONNECTED;
    sub.BleConnected = 1U;
    sub.Reserved = ctx->PenModel;
    if (NT_SUCCESS(UkeHidFixSendSubmit(target, &sub))) {
        ctx->PenConnectedSent = TRUE;
    }
    return TRUE;
}

static BOOLEAN UkeHidFixOpenPenTarget(PUKE_HIDFIX_CTX ctx)
{
    PWSTR list = NULL;
    PWSTR entry;
    NTSTATUS status;
    BOOLEAN opened = FALSE;

    status = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_UKE_PEN, NULL, 0, &list);
    if (!NT_SUCCESS(status) || list == NULL) {
        return FALSE;
    }
    for (entry = list; *entry != L'\0'; entry += UkeHidFixWStrLen(entry) + 1U) {
        if (UkeHidFixTryOpenTarget(ctx, entry)) {
            opened = TRUE;
            break;
        }
    }
    ExFreePool(list);
    return opened;
}

/* The radio helper owns a manual-reset event for the lifetime of its FE11 stream.
 * Open only at PASSIVE_LEVEL. Never retain a user object after the helper exits. */
static VOID RefreshMouseGate(PUKE_HIDFIX_CTX ctx, LONGLONG now)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\BaseNamedObjects\\UkeM80pAirStreamV1");
    OBJECT_ATTRIBUTES oa;
    HANDLE gate;

    LONGLONG until = 0;
    if (ctx->PenModel != UKE_PEN_MODEL_M80P ||
        now < InterlockedCompareExchange64(&ctx->MouseCheck, 0, 0)) return;
    InterlockedExchange64(&ctx->MouseCheck, now + 50 * (LONGLONG)UKE_PEN_MS);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenEvent(&gate, SYNCHRONIZE, &oa))) {

        until = now + 150 * (LONGLONG)UKE_PEN_MS;
        ZwClose(gate);
    }
    InterlockedExchange64(&ctx->MouseUntil, until);
}

static VOID EvtForwardWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(WdfWorkItemGetParentObject(WorkItem));
    LONGLONG now;

    if (ctx == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    now = UkeHidFixNow();
    RefreshMouseGate(ctx, now);
    if (ctx->PenTarget == NULL) {
        if (now < ctx->NextOpenRetry100ns) {
            return;
        }
        if (!UkeHidFixOpenPenTarget(ctx)) {
            ctx->NextOpenRetry100ns = (LONGLONG)((uke_u64)now + UKE_HIDFIX_OPEN_RETRY_100NS);
            return;
        }
        ctx->NextOpenRetry100ns = 0;
    }

    for (;;) {
        UKE_HIDFIX_RING_ITEM item = {0};
        UKE_PEN_SUBMIT sub;
        NTSTATUS status;
        int hasItem;

        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
            break;
        }

        WdfSpinLockAcquire(ctx->Lock);
        hasItem = (ctx->Stopping == FALSE) ? UkeHidFixRingPop(&ctx->Ring, &item) : 0;
        WdfSpinLockRelease(ctx->Lock);
        if (hasItem == 0) {
            break;
        }

        RtlZeroMemory(&sub, sizeof(sub));
        sub.Size = sizeof(sub);
        sub.Version = UKE_PEN_ABI_VERSION;
        sub.Kind = UKE_PEN_SUBMIT_BLE;
        sub.Flags = UKE_PEN_SUBMIT_F_USE_TIMESTAMP;
        sub.Time100ns = (LONGLONG)item.Time100ns;
        sub.BleReportId = item.ReportId;
        sub.BleBodyLen = item.BodyLen;
        RtlCopyMemory(sub.BleBody, item.Body, item.BodyLen);

        status = UkeHidFixSendSubmit(ctx->PenTarget, &sub);
        if (NT_SUCCESS(status)) {
            InterlockedIncrement(&ctx->ReportsForwarded);
        } else {
            InterlockedIncrement(&ctx->ForwardFailures);
            if (status != STATUS_DEVICE_NOT_READY && status != STATUS_INVALID_PARAMETER) {
                UkeHidFixClosePenTarget(ctx, FALSE);
                ctx->NextOpenRetry100ns = (LONGLONG)((uke_u64)UkeHidFixNow() +
                                                     UKE_HIDFIX_OPEN_RETRY_100NS);
                break;
            }
        }
    }
}

static VOID EvtReportDescCompletion(
    _In_ WDFREQUEST Request,
    _In_ WDFIOTARGET Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS Params,
    _In_ WDFCONTEXT Context)
{
    NTSTATUS status = Params->IoStatus.Status;
    ULONG_PTR info = Params->IoStatus.Information;

    UNREFERENCED_PARAMETER(Target);
    UNREFERENCED_PARAMETER(Context);

    if (NT_SUCCESS(status) && info >= UKE_P81C_RDESC_LEN && info <= 1024U) {
        SIZE_T bufLen = 0;
        PUCHAR buf = UkeHidFixExtractOutputBuffer(Request, info, &bufLen);
        if (buf != NULL && bufLen >= info) {
            (void)UkeHidFixPatchReportMap(buf, (uke_u32)info);
        }
    }

    WdfRequestComplete(Request, status);
}

static VOID EvtReadReportCompletion(
    _In_ WDFREQUEST Request,
    _In_ WDFIOTARGET Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS Params,
    _In_ WDFCONTEXT Context)
{
    PUKE_HIDFIX_CTX ctx = (PUKE_HIDFIX_CTX)Context;
    NTSTATUS status = Params->IoStatus.Status;
    ULONG_PTR info = Params->IoStatus.Information;

    UNREFERENCED_PARAMETER(Target);

    if (ctx != NULL && NT_SUCCESS(status) && info >= 2U && info <= 1024U &&
        InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
        SIZE_T bufLen = 0;
        PUCHAR buf = UkeHidFixExtractOutputBuffer(Request, info, &bufLen);
        if (buf != NULL && bufLen >= info) {
            UKE_HIDFIX_REPORT_ACTION action;
            uke_u8 targetReady = (InterlockedCompareExchange(&ctx->PenTargetReady, 0, 0) != 0) ? 1U : 0U;
            uke_u8 suppress = (ctx->SuppressRawKeys != FALSE && targetReady != 0U) ? 1U : 0U;

            if (ctx->PenModel == UKE_PEN_MODEL_M80P && buf[0] == 1U) {
                LONGLONG stamp = UkeHidFixNow();
                int active = stamp < InterlockedCompareExchange64(&ctx->MouseUntil, 0, 0);
                (void)UkeHidFixGateMouse(ctx->PenModel, buf, (uke_u32)info, active);
                if (stamp >= InterlockedCompareExchange64(&ctx->MouseCheck, 0, 0))
                    WdfWorkItemEnqueue(ctx->ForwardWorkItem);
            }
            UkeHidFixClassifyReadReport(ctx->PenModel, buf, (uke_u32)info, suppress, &action);
            if (action.Disposition == UKE_HIDFIX_FORWARD_BLE) {
                BOOLEAN enqueue = FALSE;
                LONGLONG now = UkeHidFixNow();

                WdfSpinLockAcquire(ctx->Lock);
                if (!ctx->Stopping) {
                    UkeHidFixRingPush(&ctx->Ring, action.ReportId,
                                      buf + 1, action.BodyLen, (uke_u64)now);
                    enqueue = TRUE;
                }
                WdfSpinLockRelease(ctx->Lock);

                if (enqueue && ctx->ForwardWorkItem != NULL) {
                    WdfWorkItemEnqueue(ctx->ForwardWorkItem);
                }
                if (action.ZeroUpstreamBody != 0U) {
                    RtlZeroMemory(buf + 1, info - 1U);
                    InterlockedIncrement(&ctx->ReportsSuppressed);
                }
            }
        }
    }

    WdfRequestComplete(Request, status);
}

static VOID EvtIoControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(device);
    WDFIOTARGET target = WdfDeviceGetIoTarget(device);

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode == IOCTL_HID_GET_REPORT_DESCRIPTOR) {
        WdfRequestFormatRequestUsingCurrentType(Request);
        WdfRequestSetCompletionRoutine(Request, EvtReportDescCompletion, ctx);
        if (!WdfRequestSend(Request, target, WDF_NO_SEND_OPTIONS)) {
            WdfRequestComplete(Request, WdfRequestGetStatus(Request));
        }
        return;
    }

    if (IoControlCode == IOCTL_HID_READ_REPORT) {
        WdfRequestFormatRequestUsingCurrentType(Request);
        WdfRequestSetCompletionRoutine(Request, EvtReadReportCompletion, ctx);
        if (!WdfRequestSend(Request, target, WDF_NO_SEND_OPTIONS)) {
            WdfRequestComplete(Request, WdfRequestGetStatus(Request));
        }
        return;
    }

    {
        WDF_REQUEST_SEND_OPTIONS opts;
        WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_SEND_AND_FORGET);
        if (!WdfRequestSend(Request, target, &opts)) {
            WdfRequestComplete(Request, WdfRequestGetStatus(Request));
        }
    }
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(Device);
    WDFMEMORY hwidMem = NULL;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ctx->PenModel = UKE_PEN_MODEL_DEFAULT;
    status = WdfDeviceAllocAndQueryProperty(
        Device, DevicePropertyHardwareID, NonPagedPoolNx, WDF_NO_OBJECT_ATTRIBUTES, &hwidMem);
    if (NT_SUCCESS(status) && hwidMem != NULL) {
        size_t bytes = 0;
        const uke_u16 *hwid = (const uke_u16 *)WdfMemoryGetBuffer(hwidMem, &bytes);
        if (hwid != NULL && bytes >= sizeof(uke_u16)) {
            ctx->PenModel = UkeHidFixDetectModelFromHwId(hwid, (uke_u32)(bytes / sizeof(uke_u16)));
        }
        WdfObjectDelete(hwidMem);
    }

    ctx->SuppressRawKeys =
        (UkeHidFixReadRegistryUlong(Device, L"PenSuppressRawKeys", 1U) != 0U) ? TRUE : FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(Device);

    UNREFERENCED_PARAMETER(PreviousState);

    WdfSpinLockAcquire(ctx->Lock);
    InterlockedExchange64(&ctx->MouseUntil, 0);
    InterlockedExchange64(&ctx->MouseCheck, 0);
    ctx->Stopping = FALSE;
    UkeHidFixRingInit(&ctx->Ring);
    WdfSpinLockRelease(ctx->Lock);

    ctx->NextOpenRetry100ns = 0;
    InterlockedExchange(&ctx->DeviceReady, 1);
    if (ctx->ForwardWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ForwardWorkItem);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(Device);

    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->PenTargetReady, 0);
    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stopping = TRUE;
    UkeHidFixRingInit(&ctx->Ring);
    WdfSpinLockRelease(ctx->Lock);

    if (ctx->ForwardWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ForwardWorkItem);
    }
    UkeHidFixClosePenTarget(ctx, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_HIDFIX_CTX ctx = UkeHidFixGetCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->PenTargetReady, 0);
    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stopping = TRUE;
    UkeHidFixRingInit(&ctx->Ring);
    WdfSpinLockRelease(ctx->Lock);

    if (ctx->ForwardWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ForwardWorkItem);
    }
    UkeHidFixClosePenTarget(ctx, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDFDEVICE device;
    PUKE_HIDFIX_CTX ctx;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPower;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDF_WORKITEM_CONFIG wiCfg;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WdfFdoInitSetFilter(DeviceInit);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPower);
    pnpPower.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpPower.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpPower.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpPower.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPower);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_HIDFIX_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeHidFixGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->SuppressRawKeys = TRUE;
    UkeHidFixRingInit(&ctx->Ring);

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfSpinLockCreate(&attrs, &ctx->Lock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtForwardWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->ForwardWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoInternalDeviceControl = EvtIoControl;
    qCfg.EvtIoDeviceControl = EvtIoControl;
    return WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
