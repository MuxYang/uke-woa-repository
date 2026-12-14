/* SPDX-License-Identifier: MIT */
/*
 * uke_pen.c - KMDF + VHF integrated pen device for Xiaomi Pad 7 (uke).
 *
 * The BLE pressure stream and the panel contact stream are fused in
 * uke_pen_proto.c.  Panel samples come from one of two sources, selected by
 * the PenPanelSource registry value:
 *   0 (default) - a user-mode bridge submits samples through this driver;
 *   1           - this driver polls uke_touch_hid's pen capture interface
 *                 (GUID_DEVINTERFACE_UKE_TOUCH_PEN) from its 5 ms timer.
 * With PenPanelSource=1, the additional registry switch PenHandParse=1
 * (default 0) enables the EXPERIMENTAL subtype-0x1D barycenter parser in
 * uke_pen_hand.c.  Its orientation/scaling are not hardware proven, so the
 * default behavior (parser off) must stay unchanged until a hand-frame
 * capture settles them.  The driver never touches the touch controller or
 * the Bluetooth stack.
 */
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <vhf.h>
#include "uke_pen_proto.h"
#include "uke_pen_abi.h"
#include "uke_touch_pen_abi.h"
#include "uke_pen_hand.h"

/* The pure parser keeps its own copy of the ground-truth hand-packet layout
 * so it stays host-testable without the touch ABI.  Fail the build if the two
 * descriptions of the same frame ever drift apart. */
C_ASSERT(UKE_PEN_HAND_RAW_FRAME_SIZE == UKE_TOUCH_PEN_RAW_FRAME_SIZE);
C_ASSERT(UKE_PEN_HAND_PACKET_END <= UKE_TOUCH_PEN_RAW_FRAME_SIZE);
#ifdef UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET
C_ASSERT(UKE_PEN_HAND_SUBTYPE_OFFSET == UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET);
#endif
#ifdef UKE_TOUCH_PEN_SUBTYPE_HAND
C_ASSERT(UKE_PEN_HAND_SUBTYPE == UKE_TOUCH_PEN_SUBTYPE_HAND);
#endif
#ifdef UKE_TOUCH_PEN_HAND_OFFSET
C_ASSERT(UKE_PEN_HAND_PACKET_OFFSET == UKE_TOUCH_PEN_HAND_OFFSET);
C_ASSERT(UKE_PEN_HAND_PACKET_SIZE == UKE_TOUCH_PEN_HAND_SIZE);
#endif

/* GUID_DEVINTERFACE_UKE_PEN is instantiated from uke_pen_abi.h under INITGUID. */

/* Lazily retry a failed touch interface open at most once per second. */
#define UKE_PEN_PANEL_OPEN_RETRY (1000ULL * UKE_PEN_MS)

/* Bound every cross-driver IOCTL so a wedged touch driver cannot stall the
 * pen timer forever. */
#define UKE_PEN_PANEL_IOCTL_TIMEOUT_MS 50U

/* Full pen capture buffer: UKE_TOUCH_HAND_CAPTURE holds the 40-byte producer
 * record + 5432-byte raw THP frame + 8-byte interrupt timestamp (5480 B).
 * Works for both IOCTL_UKE_TOUCH_GET_HAND_CAPTURE (uke_touch_hid 1.0.0.11+)
 * and fallback IOCTL_UKE_TOUCH_GET_PEN_FRAME (40 B or 5472 B). */
C_ASSERT(FIELD_OFFSET(UKE_TOUCH_HAND_CAPTURE, Frame) == 0U);
C_ASSERT(FIELD_OFFSET(UKE_TOUCH_HAND_CAPTURE, Raw) == sizeof(UKE_PEN_FRAME));

typedef struct _UKE_PEN_CTX {
    WDFDEVICE Device;
    VHFHANDLE Vhf;
    BOOLEAN VhfStarted;
    BOOLEAN Stopping;
    LONG DeviceReady;
    UKE_PEN_STATE State;
    WDFSPINLOCK Lock;
    WDFTIMER Timer, MapTimer;
    WDFWAITLOCK MapWriter;
    UKE_BUTTON_MAP Map;
    UKE_BUTTON_RUNTIME Buttons;
    WDFWORKITEM PollWorkItem;
    WDFWORKITEM HapticWorkItem;
    WDFQUEUE Queue;
    WDFQUEUE HapticWaitQueue;
    ULONGLONG HapticSeq;
    ULONG SubmitCount;
    ULONG RejectedCount;
    ULONG TimerTicks;
    LONG LastNtStatus;
    LONG AuxReportsEmitted;
    LONG TouchPenModeDesired;
    LONG TouchPenModeSynced;
    LONG TouchActiveDesired;
    LONG TouchPenModeStatus;
    LONG TouchActiveStatus;
    LONG TouchActiveSyncs;
    UKE_PEN_TOUCH_SYNC TouchActiveSync; /* protected by PanelWorkLock */

    /* Kernel panel source (PenPanelSource=1). */
    BOOLEAN PanelSourceEnabled;
    BOOLEAN PanelHasHandCapture;
    ULONG PanelSourceValue;
    WDFIOTARGET PanelTarget;
    PDEVICE_OBJECT PanelDeviceObject;
    PFILE_OBJECT PanelFileObject;
    LONGLONG PanelNextOpenTime;
    ULONG PanelPressureRawMax;
    WDFWAITLOCK PanelWorkLock;
    PCALLBACK_OBJECT PanelCallback;
    PVOID PanelSubscription;
    PVOID PanelPnpRegistration;
    volatile LONG PanelPending;
    volatile LONG PanelNotifyCount;
    volatile LONG TelemetryPending;
    ULONGLONG PanelNotifyNextPublish;
    volatile LONG64 PanelLastNotice;
    UKE_PEN_PANEL_POLL PanelPoll;
    LONG PanelPolls;
    LONG PanelFrames;
    LONG PanelDuplicates;
    LONG PanelInvalidFrames;
    LONG PanelOpenAttempts;
    LONG PanelOpenFailures;
    LONG PanelPollFailures;
    LONG PanelStaleReleases;
    LONG PanelLastStatus;

    /* Android-verified subtype-0x1D hand-packet parser (PenHandParse=1 with
     * PenPanelSource=1). HandWasPresent maintains the 260/200 hysteresis. */
    BOOLEAN HandParseEnabled;
    BOOLEAN HandWasPresent;
    UKE_PEN_HAND_CONFIG HandConfig;
    UKE_TOUCH_HAND_CAPTURE PanelCapture;
    LONG HandFrames;
    LONG HandValidFrames;
    LONG HandInvalidFrames;
    LONG HandSubtypeMisses;
    LONG HandParseErrors;
} UKE_PEN_CTX, *PUKE_PEN_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_PEN_CTX, UkePenGetCtx)

static NTSTATUS EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState);
static NTSTATUS EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState);
static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated);
static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated);

static VOID UkePenWriteTelemetry(PUKE_PEN_CTX ctx)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG value;
    UKE_PEN_STATE state;
    LONG lastNtStatus;
    ULONG submitCount;
    ULONG rejectedCount;
    ULONG timerTicks;
    ULONG panelSource;

    if (ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    WdfSpinLockAcquire(ctx->Lock);
    state = ctx->State;
    lastNtStatus = ctx->LastNtStatus;
    submitCount = ctx->SubmitCount;
    rejectedCount = ctx->RejectedCount;
    timerTicks = ctx->TimerTicks;
    panelSource = ctx->PanelSourceValue;
    WdfSpinLockRelease(ctx->Lock);

    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                             KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return;
    }

    RtlInitUnicodeString(&name, L"PenReportsEmitted");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.ReportsEmitted);
    RtlInitUnicodeString(&name, L"PenReportsDropped");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.ReportsDropped);
    RtlInitUnicodeString(&name, L"PenPanelSamples");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.PanelSamples);
    RtlInitUnicodeString(&name, L"PenBleSamples");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.BleSamples);
    RtlInitUnicodeString(&name, L"PenBleRejectedLength");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.BleRejectedLength);
    RtlInitUnicodeString(&name, L"PenBleRejectedReplay");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.BleRejectedReplay);
    RtlInitUnicodeString(&name, L"PenBleDisconnects");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.BleDisconnects);
    RtlInitUnicodeString(&name, L"PenPanelTimeouts");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.PanelTimeouts);
    RtlInitUnicodeString(&name, L"PenLastPressureRaw");
    value = state.BleLastRaw;
    (void)WdfRegistryAssignULong(key, &name, value);
    RtlInitUnicodeString(&name, L"PenSubmitCount");
    (void)WdfRegistryAssignULong(key, &name, submitCount);
    RtlInitUnicodeString(&name, L"PenRejectedCount");
    (void)WdfRegistryAssignULong(key, &name, rejectedCount);
    RtlInitUnicodeString(&name, L"PenLastNtStatus");
    value = (ULONG)lastNtStatus;
    (void)WdfRegistryAssignULong(key, &name, value);
    RtlInitUnicodeString(&name, L"PenTimerTicks");
    (void)WdfRegistryAssignULong(key, &name, timerTicks);

    RtlInitUnicodeString(&name, L"PenPanelSource");
    (void)WdfRegistryAssignULong(key, &name, panelSource);
    RtlInitUnicodeString(&name, L"PenHandParse");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ctx->HandParseEnabled != FALSE) ? 1U : 0U);
    RtlInitUnicodeString(&name, L"PenHandFrames");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->HandFrames, 0, 0));
    RtlInitUnicodeString(&name, L"PenHandValidFrames");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->HandValidFrames, 0, 0));
    RtlInitUnicodeString(&name, L"PenHandInvalidFrames");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->HandInvalidFrames, 0, 0));
    RtlInitUnicodeString(&name, L"PenHandSubtypeMisses");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->HandSubtypeMisses, 0, 0));
    RtlInitUnicodeString(&name, L"PenHandParseErrors");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->HandParseErrors, 0, 0));
    RtlInitUnicodeString(&name, L"PanelNotifyCount");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)InterlockedCompareExchange(&ctx->PanelNotifyCount, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelPolls");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelPolls, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelFrames");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelFrames, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelDuplicates");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelDuplicates, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelStaleReleases");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelStaleReleases, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelPollsFailed");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelPollFailures, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelInvalidFrames");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelInvalidFrames, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelOpenFailures");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelOpenFailures, 0, 0));
    RtlInitUnicodeString(&name, L"PenPanelLastStatus");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->PanelLastStatus, 0, 0));
    RtlInitUnicodeString(&name, L"PenAuxReportsEmitted");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->AuxReportsEmitted, 0, 0));
    RtlInitUnicodeString(&name, L"PenLastBodyCode");
    (void)WdfRegistryAssignULong(key, &name, state.LastBodyCode);
    RtlInitUnicodeString(&name, L"PenSqueezeModeEffective");
    (void)WdfRegistryAssignULong(key, &name, 0U); /* Barrel Switch */
    RtlInitUnicodeString(&name, L"PenDoubleTapModeEffective");
    (void)WdfRegistryAssignULong(key, &name, state.DoubleTapMode);
    RtlInitUnicodeString(&name, L"PenTouchModeStatus");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->TouchPenModeStatus, 0, 0));
    RtlInitUnicodeString(&name, L"PenTouchActiveStatus");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->TouchActiveStatus, 0, 0));
    RtlInitUnicodeString(&name, L"PenTouchActiveSyncs");
    (void)WdfRegistryAssignULong(key, &name,
                                 (ULONG)InterlockedCompareExchange(&ctx->TouchActiveSyncs, 0, 0));
    RtlInitUnicodeString(&name, L"PenBatteryPct");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.BatteryPct);
    RtlInitUnicodeString(&name, L"PenEraserMode");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)state.EraserMode);
    RtlInitUnicodeString(&name, L"PenPanelType");
    (void)WdfRegistryAssignULong(key, &name, (ULONG)ctx->HandConfig.panel_type);

    WdfRegistryClose(key);
}

static LONGLONG UkePenNow(VOID)
{
    ULONG64 qpc = 0;
    return (LONGLONG)KeQueryInterruptTimePrecise(&qpc);
}

static VOID UkePenEmitAuxLocked(PUKE_PEN_CTX ctx)
{
    UKE_PEN_AUX_REPORT aux;
    HID_XFER_PACKET packet;

    if (ctx == NULL) {
        return;
    }
    while (UkePenAuxPop(&ctx->State, &aux) != 0) {
        if (!ctx->VhfStarted || ctx->Vhf == NULL || ctx->Stopping || aux.Len == 0U) {
            ctx->State.ReportsDropped++;
            continue;
        }
        packet.reportBuffer = aux.Data;
        packet.reportBufferLen = aux.Len;
        packet.reportId = aux.Data[0];
        ctx->LastNtStatus = (LONG)VhfReadReportSubmit(ctx->Vhf, &packet);
        if (NT_SUCCESS((NTSTATUS)ctx->LastNtStatus)) {
            InterlockedIncrement(&ctx->AuxReportsEmitted);
            InterlockedExchange(&ctx->TelemetryPending, 1);
        } else {
            ctx->State.ReportsDropped++;
        }
    }
    if (ctx->State.HapticCount > 0U && ctx->HapticWorkItem != NULL && !ctx->Stopping) {
        WdfWorkItemEnqueue(ctx->HapticWorkItem);
    }
}

#include "uke_pen_map_io.inc"


static VOID UkePenEmitLocked(PUKE_PEN_CTX ctx, UKE_PEN_REPORT *report)
{
    HID_XFER_PACKET packet;
    uke_u8 buffer[UKE_PEN_REPORT_LEN];

    if (report->Changed) {
        InterlockedExchange(&ctx->TouchActiveDesired, (report->InRange != 0U) ? 1 : 0);
        if (!ctx->VhfStarted || ctx->Vhf == NULL || ctx->Stopping) {
            ctx->State.ReportsDropped++;
        } else {
            UkePenPackReport(report, buffer);
            packet.reportBuffer = buffer;
            packet.reportBufferLen = UKE_PEN_REPORT_LEN;
            packet.reportId = UKE_PEN_REPORT_ID;
            ctx->LastNtStatus = (LONG)VhfReadReportSubmit(ctx->Vhf, &packet);
            if (!NT_SUCCESS((NTSTATUS)ctx->LastNtStatus)) {
                ctx->State.ReportsDropped++;
            }
        }
    }
    UkePenEmitAuxLocked(ctx);
}

static ULONG UkePenReadRegistryUlong(PUKE_PEN_CTX ctx, PCWSTR valueName, ULONG defaultValue)
{
    WDFKEY key = NULL;
    UNICODE_STRING name;
    ULONG value = defaultValue;

    if (ctx == NULL || ctx->Device == NULL) {
        return defaultValue;
    }
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE,
                                             KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return defaultValue;
    }
    RtlInitUnicodeString(&name, valueName);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value))) {
        value = defaultValue;
    }
    WdfRegistryClose(key);
    return value;
}

static size_t UkePenWStrLen(PCWSTR text)
{
    size_t length = 0U;

    while (text[length] != L'\0') {
        length++;
    }
    return length;
}

static VOID UkePenClosePanelTarget(PUKE_PEN_CTX ctx)
{
    if (ctx->PanelTarget != NULL) {
        WdfObjectDelete(ctx->PanelTarget);
        ctx->PanelTarget = NULL;
    }
    if (ctx->PanelFileObject != NULL) {
        ObDereferenceObject(ctx->PanelFileObject);
        ctx->PanelFileObject = NULL;
    }
    ctx->PanelDeviceObject = NULL;
}

static NTSTATUS UkePenSendPanelIoctl(
    WDFIOTARGET target,
    ULONG ioControlCode,
    PVOID outputBuffer,
    ULONG outputLength,
    ULONG_PTR *bytesReturned)
{
    WDF_MEMORY_DESCRIPTOR outDescriptor;
    WDF_REQUEST_SEND_OPTIONS options;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDescriptor, outputBuffer, outputLength);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    options.Timeout = WDF_REL_TIMEOUT_IN_MS(UKE_PEN_PANEL_IOCTL_TIMEOUT_MS);
    return WdfIoTargetSendIoctlSynchronously(target, NULL, ioControlCode,
                                             NULL, &outDescriptor, &options,
                                             bytesReturned);
}

static NTSTATUS UkePenSendPanelInputIoctl(
    WDFIOTARGET target,
    ULONG ioControlCode,
    PVOID inputBuffer,
    ULONG inputLength)
{
    WDF_MEMORY_DESCRIPTOR inDescriptor;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR bytesReturned = 0U;

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDescriptor, inputBuffer, inputLength);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    options.Timeout = WDF_REL_TIMEOUT_IN_MS(UKE_PEN_PANEL_IOCTL_TIMEOUT_MS);
    return WdfIoTargetSendIoctlSynchronously(target, NULL, ioControlCode,
                                             &inDescriptor, NULL, &options,
                                             &bytesReturned);
}

static BOOLEAN UkePenTryOpenInterface(PUKE_PEN_CTX ctx, PCWSTR symbolicLink)
{
    UNICODE_STRING name;
    PFILE_OBJECT fileObject = NULL;
    PDEVICE_OBJECT deviceObject = NULL;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    UKE_PEN_INFO info;
    ULONG_PTR bytesReturned = 0U;
    NTSTATUS status;

    if (symbolicLink == NULL || *symbolicLink == L'\0') {
        return FALSE;
    }

    RtlInitUnicodeString(&name, symbolicLink);
    status = IoGetDeviceObjectPointer(&name, FILE_READ_DATA | FILE_WRITE_DATA, &fileObject, &deviceObject);
    if (!NT_SUCCESS(status)) {
        return FALSE;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = ctx->Device;
    status = WdfIoTargetCreate(ctx->Device, &attributes, &target);
    if (!NT_SUCCESS(status)) {
        ObDereferenceObject(fileObject);
        return FALSE;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_EXISTING_DEVICE(&openParams, deviceObject);
    openParams.TargetFileObject = fileObject;
    status = WdfIoTargetOpen(target, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        ObDereferenceObject(fileObject);
        return FALSE;
    }

    RtlZeroMemory(&info, sizeof(info));
    status = UkePenSendPanelIoctl(target, IOCTL_UKE_TOUCH_GET_PEN_INFO,
                                  &info, (ULONG)sizeof(info), &bytesReturned);
    if (!NT_SUCCESS(status) ||
        bytesReturned < (ULONG_PTR)sizeof(info) ||
        info.Size != (UINT32)sizeof(UKE_PEN_INFO) ||
        info.Version != UKE_TOUCH_PEN_ABI_VERSION ||
        info.FrameRecordSize != (UINT32)sizeof(UKE_PEN_FRAME) ||
        info.RawFrameSize != (UINT32)UKE_TOUCH_PEN_RAW_FRAME_SIZE ||
        (ctx->HandParseEnabled &&
         info.CaptureSize < (UINT32)UKE_TOUCH_PEN_CAPTURE_SIZE)) {
        WdfObjectDelete(target);
        ObDereferenceObject(fileObject);
        return FALSE;
    }

    ctx->PanelTarget = target;
    ctx->PanelDeviceObject = deviceObject;
    ctx->PanelFileObject = fileObject;
    ctx->PanelHasHandCapture =
        ((info.Flags & UKE_PEN_INFO_FLAG_HAND_CAPTURE) != 0U) ? TRUE : FALSE;
    ctx->HandConfig.panel_type =
        ((info.Flags & UKE_PEN_INFO_FLAG_PANEL_CSOT) != 0U)
            ? UKE_PEN_PANEL_CALIB_CSOT
            : UKE_PEN_PANEL_CALIB_TIANMA;
    /* PenSwitchState 1 selects M80p (Focus Pen 0x4D80, raw 0..8191);
     * 3 selects P81c (Focus Pen Pro 0x5081, raw 0..16383). */
    ctx->PanelPressureRawMax = (info.PenSwitchState == 1U)
        ? (ULONG)UKE_PEN_PRESSURE_M80P_RAW_MAX
        : (ULONG)UKE_PEN_PRESSURE_P81C_RAW_MAX;
    WdfSpinLockAcquire(ctx->Lock);
    if (ctx->State.BlePressureRawMax == 0U) {
        UkePenSetBlePressureMax(&ctx->State, (uke_u16)ctx->PanelPressureRawMax);
    }
    if (ctx->TouchPenModeDesired == 0) {
        ctx->TouchPenModeDesired = (ctx->State.BlePressureRawMax == UKE_PEN_PRESSURE_M80P_RAW_MAX)
            ? 1 : 3;
    }
    if ((info.Flags & (UKE_PEN_INFO_FLAG_PEN_ENABLE | UKE_PEN_INFO_FLAG_PEN_SWITCH_OK)) ==
        (UKE_PEN_INFO_FLAG_PEN_ENABLE | UKE_PEN_INFO_FLAG_PEN_SWITCH_OK)) {
        InterlockedExchange(&ctx->TouchPenModeSynced, (LONG)info.PenSwitchState);
        InterlockedExchange(&ctx->TouchPenModeStatus, STATUS_SUCCESS);
    } else {
        InterlockedExchange(&ctx->TouchPenModeSynced, 0);
        InterlockedExchange(&ctx->TouchPenModeStatus, STATUS_DEVICE_NOT_READY);
    }
    RtlZeroMemory(&ctx->TouchActiveSync, sizeof(ctx->TouchActiveSync));
    WdfSpinLockRelease(ctx->Lock);
    return TRUE;
}

static BOOLEAN UkePenOpenPanelTarget(PUKE_PEN_CTX ctx)
{
    PWSTR list = NULL;
    PWSTR entry;
    NTSTATUS status;
    BOOLEAN opened = FALSE;

    InterlockedIncrement(&ctx->PanelOpenAttempts);
    status = IoGetDeviceInterfaces(&GUID_DEVINTERFACE_UKE_TOUCH_PEN, NULL, 0, &list);
    if (!NT_SUCCESS(status) || list == NULL) {
        InterlockedIncrement(&ctx->PanelOpenFailures);
        return FALSE;
    }

    for (entry = list; *entry != L'\0'; entry += UkePenWStrLen(entry) + 1U) {
        if (UkePenTryOpenInterface(ctx, entry)) {
            opened = TRUE;
            break;
        }
    }
    ExFreePool(list);

    if (!opened) {
        InterlockedIncrement(&ctx->PanelOpenFailures);
    }
    return opened;
}

static NTSTATUS UkePenPollPanelCapture(
    PUKE_PEN_CTX ctx,
    UKE_PEN_FRAME **frame,
    uke_u8 **raw,
    uke_u32 *rawLength)
{
    ULONG_PTR bytesReturned = 0U;
    ULONG ioctlCode;
    ULONG requestLength;
    NTSTATUS status;

    *frame = NULL;
    *raw = NULL;
    *rawLength = 0U;

    /* Prefer the dedicated 0x1D hand-capture cache (uke_touch_hid 1.0.0.11+)
     * when advertised so interleaved 0x03 touch frames never lose hand frames. */
    if (ctx->HandParseEnabled != FALSE && ctx->PanelHasHandCapture != FALSE) {
        ioctlCode = IOCTL_UKE_TOUCH_GET_HAND_CAPTURE;
        requestLength = (ULONG)sizeof(UKE_TOUCH_HAND_CAPTURE);
    } else if (ctx->HandParseEnabled != FALSE) {
        ioctlCode = IOCTL_UKE_TOUCH_GET_PEN_FRAME;
        requestLength = (ULONG)UKE_TOUCH_PEN_CAPTURE_SIZE;
    } else {
        ioctlCode = IOCTL_UKE_TOUCH_GET_PEN_FRAME;
        requestLength = (ULONG)sizeof(UKE_PEN_FRAME);
    }

    status = UkePenSendPanelIoctl(ctx->PanelTarget, ioctlCode,
                                  &ctx->PanelCapture, requestLength, &bytesReturned);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (bytesReturned < (ULONG_PTR)requestLength) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    *frame = &ctx->PanelCapture.Frame;
    if (ctx->HandParseEnabled != FALSE) {
        *raw = ctx->PanelCapture.Raw;
        *rawLength = (uke_u32)UKE_TOUCH_PEN_RAW_FRAME_SIZE;
    }
    return STATUS_SUCCESS;
}

static VOID UkePenPanelPollBody(PUKE_PEN_CTX ctx)
{
    UKE_PEN_FRAME *frame = NULL;
    uke_u8 *handRaw = NULL;
    uke_u32 handRawLength = 0U;
    UKE_PEN_PEN_SAMPLE sample;
    UKE_PEN_HAND_RESULT hand = {0};
    UKE_PEN_REPORT report;
    WDF_IO_TARGET_STATE targetState;
    NTSTATUS status;
    LONGLONG now;
    uke_u64 timestamp;
    uke_u32 staleBefore;

    now = UkePenNow();
    if (ctx->PanelTarget == NULL) {
        if (now < ctx->PanelNextOpenTime) {
            return;
        }
        if (!UkePenOpenPanelTarget(ctx)) {
            ctx->PanelNextOpenTime = (LONGLONG)((uke_u64)now + UKE_PEN_PANEL_OPEN_RETRY);
            return;
        }
        WdfSpinLockAcquire(ctx->Lock);
        ctx->PanelPoll.SequenceValid = 0U;
        WdfSpinLockRelease(ctx->Lock);
        ctx->PanelNextOpenTime = 0;
    }

    status = UkePenPollPanelCapture(ctx, &frame, &handRaw, &handRawLength);
    if (!NT_SUCCESS(status)) {
        InterlockedIncrement(&ctx->PanelPollFailures);
        InterlockedExchange(&ctx->PanelLastStatus, (LONG)status);
        targetState = WdfIoTargetGetState(ctx->PanelTarget);
        if (status != STATUS_DEVICE_NOT_READY ||
            targetState != WdfIoTargetStarted) {
            UkePenClosePanelTarget(ctx);
            ctx->PanelHasHandCapture = FALSE;
            ctx->HandWasPresent = FALSE;
            ctx->PanelNextOpenTime = (LONGLONG)((uke_u64)UkePenNow() +
                                                UKE_PEN_PANEL_OPEN_RETRY);
        } else {
            /* STATUS_DEVICE_NOT_READY (e.g. no fresh 0x1D hand frame in cache):
             * age out any prior hover/contact cleanly without reopening target. */
            timestamp = (uke_u64)UkePenNow();
            WdfSpinLockAcquire(ctx->Lock);
            if (!ctx->Stopping) {
                staleBefore = ctx->PanelPoll.StaleReleases;
                RtlZeroMemory(&report, sizeof(report));
                (void)UkePenPanelPollAge(&ctx->State, &ctx->PanelPoll, timestamp, &report);
                UkePenEmitLocked(ctx, &report);
                if (ctx->PanelPoll.StaleReleases != staleBefore) {
                    ctx->HandWasPresent = FALSE;
                    InterlockedIncrement(&ctx->PanelStaleReleases);
                }
            }
            WdfSpinLockRelease(ctx->Lock);
        }
        return;
    }

    InterlockedIncrement(&ctx->PanelPolls);
    InterlockedExchange(&ctx->PanelLastStatus, (LONG)status);

    if (frame == NULL ||
        frame->Size != (UINT32)sizeof(UKE_PEN_FRAME) ||
        frame->Version != UKE_TOUCH_PEN_ABI_VERSION ||
        (frame->Flags & UKE_PEN_FRAME_FLAG_VALID) == 0U) {
        InterlockedIncrement(&ctx->PanelInvalidFrames);
        return;
    }

    RtlZeroMemory(&sample, sizeof(sample));

    if (ctx->HandParseEnabled != FALSE) {
        UKE_PEN_HAND_CONFIG handConfig;
        WdfSpinLockAcquire(ctx->Lock);
        handConfig = ctx->HandConfig;
        WdfSpinLockRelease(ctx->Lock);
        /* Android-verified 0x1D hand-frame path. Only subtype 0x1D reaches
         * UkePenHandFuse; touch (0x03) and posture (0x11) are skipped. */
        RtlZeroMemory(&hand, sizeof(hand));
        if (handRaw == NULL ||
            handRawLength < (uke_u32)UKE_PEN_HAND_RAW_FRAME_SIZE) {
            InterlockedIncrement(&ctx->HandParseErrors);
            return;
        }
        if ((frame->Flags & (UKE_PEN_FRAME_FLAG_MODE_M80P | UKE_PEN_FRAME_FLAG_MODE_P81C)) ==
            UKE_PEN_FRAME_FLAG_MODE_P81C) {
            handConfig.model = UKE_PEN_MODEL_P81C;
        }
        if (UkePenHandParseEx(handRaw, handRawLength,
                              &handConfig,
                              ctx->HandWasPresent ? 1U : 0U,
                              &hand) == 0) {
            InterlockedIncrement(&ctx->HandSubtypeMisses);
            return;
        }
        InterlockedIncrement(&ctx->HandFrames);
        if (hand.valid != 0U) {
            InterlockedIncrement(&ctx->HandValidFrames);
        } else {
            InterlockedIncrement(&ctx->HandInvalidFrames);
        }
    } else {
        sample.X = frame->X;
        sample.Y = frame->Y;
        sample.Pressure = UkePenScalePressureRange(frame->Pressure,
                                                   (uke_u16)ctx->PanelPressureRawMax);
        sample.TiltX = (uke_i32)frame->TiltX;
        sample.TiltY = (uke_i32)frame->TiltY;
        sample.Tip = (uke_u8)((frame->Pressure != 0U) ? 1U : 0U);
        sample.InRange = (uke_u8)((frame->Pressure != 0U || frame->X != 0U ||
                                   frame->Y != 0U || frame->TiltX != 0 ||
                                   frame->TiltY != 0) ? 1U : 0U);
    }

    timestamp = (uke_u64)UkePenNow();
    WdfSpinLockAcquire(ctx->Lock);
    if (!ctx->Stopping) {
        staleBefore = ctx->PanelPoll.StaleReleases;
        RtlZeroMemory(&report, sizeof(report));
        if (UkePenPanelPollAccept(&ctx->PanelPoll, frame->Sequence, timestamp) != 0) {
            if (ctx->HandParseEnabled != FALSE) {
                ctx->HandWasPresent = (hand.valid != 0U) ? TRUE : FALSE;
                (void)UkePenHandFuseEx(&ctx->State, hand.valid, hand.hover,
                                       hand.x, hand.y, hand.tilt_x, hand.tilt_y,
                                       hand.tilt_x_centi, hand.tilt_y_centi,
                                       0U, timestamp, &report);
            } else {
                (void)UkePenPanelPenSample(&ctx->State, &sample, timestamp, &report);
            }
            UkePenEmitLocked(ctx, &report);
            InterlockedIncrement(&ctx->PanelFrames);
        } else {
            InterlockedIncrement(&ctx->PanelDuplicates);
        }
        RtlZeroMemory(&report, sizeof(report));
        (void)UkePenPanelPollAge(&ctx->State, &ctx->PanelPoll, timestamp, &report);
        UkePenEmitLocked(ctx, &report);
        if (ctx->PanelPoll.StaleReleases != staleBefore) {
            ctx->HandWasPresent = FALSE;
            InterlockedIncrement(&ctx->PanelStaleReleases);
        }
    }
    WdfSpinLockRelease(ctx->Lock);
}

static VOID UkePenPanelCaptureNotify(PVOID Context, PVOID Sequence, PVOID Kind)
{
    PUKE_PEN_CTX ctx = (PUKE_PEN_CTX)Context;
    LONG64 notice = 1 + ((LONG64)(ULONG_PTR)Kind << 32) + (ULONG)(ULONG_PTR)Sequence;
    if (ctx->DeviceReady == 0 ||
        (ctx->HandParseEnabled && (ULONG_PTR)Kind == UKE_TOUCH_PEN_NOTIFY_OTHER)) {
        return;
    }
    if (InterlockedExchange64(&ctx->PanelLastNotice, notice) == notice) {
        return;
    }
    InterlockedIncrement(&ctx->PanelNotifyCount);
    InterlockedExchange(&ctx->PanelPending, 1);
    WdfWorkItemEnqueue(ctx->PollWorkItem);
}

static NTSTATUS UkePenPanelInterfaceChange(PVOID Notification, PVOID Context)
{
    PUKE_PEN_CTX ctx = (PUKE_PEN_CTX)Context;
    UNREFERENCED_PARAMETER(Notification);
    if (ctx->DeviceReady != 0) {
        InterlockedExchange(&ctx->PanelPending, 1);
        WdfWorkItemEnqueue(ctx->PollWorkItem);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkePenSubscribePanel(PUKE_PEN_CTX Ctx)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attrs;
    NTSTATUS status;

    RtlInitUnicodeString(&name, UKE_TOUCH_PEN_CAPTURE_CALLBACK);
    InitializeObjectAttributes(&attrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    status = ExCreateCallback(&Ctx->PanelCallback, &attrs, TRUE, TRUE);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    Ctx->PanelSubscription = ExRegisterCallback(Ctx->PanelCallback, UkePenPanelCaptureNotify, Ctx);
    if (Ctx->PanelSubscription == NULL) {
        ObDereferenceObject(Ctx->PanelCallback);
        Ctx->PanelCallback = NULL;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    (void)IoRegisterPlugPlayNotification(
        EventCategoryDeviceInterfaceChange, PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
        (PVOID)&GUID_DEVINTERFACE_UKE_TOUCH_PEN, WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(Ctx->Device)),
        UkePenPanelInterfaceChange, Ctx, &Ctx->PanelPnpRegistration);
    return STATUS_SUCCESS;
}

static VOID UkePenUnsubscribePanel(PUKE_PEN_CTX Ctx)
{
    if (Ctx->PanelPnpRegistration != NULL) {
        (void)IoUnregisterPlugPlayNotificationEx(Ctx->PanelPnpRegistration);
        Ctx->PanelPnpRegistration = NULL;
    }
    if (Ctx->PanelSubscription != NULL) {
        ExUnregisterCallback(Ctx->PanelSubscription);
        Ctx->PanelSubscription = NULL;
    }
    if (Ctx->PanelCallback != NULL) {
        ObDereferenceObject(Ctx->PanelCallback);
        Ctx->PanelCallback = NULL;
    }
}

static VOID UkePenSyncTouchStatePassive(PUKE_PEN_CTX ctx)
{
    LONG desiredMode;
    uke_u8 desiredActive;
    NTSTATUS status;
    uke_u64 now;

    if (ctx == NULL || ctx->PanelTarget == NULL || ctx->Stopping) {
        if (ctx != NULL) {
            RtlZeroMemory(&ctx->TouchActiveSync, sizeof(ctx->TouchActiveSync));
        }
        return;
    }

    desiredMode = InterlockedCompareExchange(&ctx->TouchPenModeDesired, 0, 0);
    if (desiredMode != 0 &&
        desiredMode != InterlockedCompareExchange(&ctx->TouchPenModeSynced, 0, 0)) {
        UKE_TOUCH_PEN_MODE_REQ req;
        RtlZeroMemory(&req, sizeof(req));
        req.Size = (UINT32)sizeof(req);
        req.Version = UKE_TOUCH_PEN_ABI_VERSION;
        req.Enable = 1U;
        req.SwitchState = (UINT32)desiredMode;
        status = UkePenSendPanelInputIoctl(ctx->PanelTarget, IOCTL_UKE_TOUCH_SET_PEN_MODE,
                                          &req, (ULONG)sizeof(req));
        InterlockedExchange(&ctx->TouchPenModeStatus, status);
        if (NT_SUCCESS(status)) {
            InterlockedExchange(&ctx->TouchPenModeSynced, desiredMode);
        }
    }

    desiredActive = (InterlockedCompareExchange(&ctx->TouchActiveDesired, 0, 0) != 0) ? 1U : 0U;
    now = (uke_u64)UkePenNow();
    if (UkePenTouchSyncDue(&ctx->TouchActiveSync, desiredActive, now)) {
        UKE_TOUCH_PEN_ACTIVE_REQ activeReq;
        RtlZeroMemory(&activeReq, sizeof(activeReq));
        activeReq.Size = (UINT32)sizeof(activeReq);
        activeReq.Version = UKE_TOUCH_PEN_ABI_VERSION;
        activeReq.PenInRange = desiredActive;
        activeReq.HoldMs = desiredActive ? UKE_TOUCH_PEN_ACTIVE_HOLD_MS : UKE_TOUCH_PEN_RELEASE_GRACE_MS;
        status = UkePenSendPanelInputIoctl(ctx->PanelTarget, IOCTL_UKE_TOUCH_SET_PEN_ACTIVE,
                                          &activeReq, (ULONG)sizeof(activeReq));
        if (InterlockedExchange(&ctx->TouchActiveStatus, status) != status ||
            desiredActive != ctx->TouchActiveSync.LastAttemptInRange) {
            InterlockedExchange(&ctx->TelemetryPending, 1);
        }
        if (NT_SUCCESS(status)) {
            InterlockedIncrement(&ctx->TouchActiveSyncs);
        }
        UkePenTouchSyncComplete(&ctx->TouchActiveSync, desiredActive, NT_SUCCESS(status), now);
    }
}

static VOID UkePenFillHapticEvent(
    const UKE_PEN_HAPTIC_ITEM *item,
    ULONGLONG seq,
    UKE_PEN_HAPTIC_EVENT *ev)
{
    RtlZeroMemory(ev, sizeof(*ev));
    ev->Size = (ULONG)sizeof(*ev);
    ev->Version = UKE_PEN_ABI_VERSION;
    ev->Waveform = item->Waveform;
    ev->Intensity = item->Intensity;
    ev->RepeatCount = item->RepeatCount;
    ev->RetriggerMs = item->RetriggerMs;
    ev->Fe11Texture = item->Fe11Texture;
    ev->QueuedTime100ns = (LONGLONG)item->QueuedTime;
    ev->Sequence = seq;
}

static VOID UkePenHapticWorkItemCb(WDFWORKITEM WorkItem)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(WdfWorkItemGetParentObject(WorkItem));

    if (ctx == NULL || ctx->HapticWaitQueue == NULL ||
        InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    for (;;) {
        WDFREQUEST waitReq = NULL;
        UKE_PEN_HAPTIC_ITEM item;
        ULONGLONG seq = 0ULL;
        int dequeued = 0;
        PUKE_PEN_HAPTIC_EVENT outBuf = NULL;
        size_t outLen = 0;
        NTSTATUS status;

        WdfSpinLockAcquire(ctx->Lock);
        if (ctx->Stopping || ctx->State.HapticCount == 0U) {
            WdfSpinLockRelease(ctx->Lock);
            break;
        }
        WdfSpinLockRelease(ctx->Lock);

        status = WdfIoQueueRetrieveNextRequest(ctx->HapticWaitQueue, &waitReq);
        if (!NT_SUCCESS(status) || waitReq == NULL) {
            break;
        }

        WdfSpinLockAcquire(ctx->Lock);
        if (!ctx->Stopping) {
            dequeued = UkePenHapticsDequeue(&ctx->State, (uke_u64)UkePenNow(), &item);
            if (dequeued != 0) {
                seq = ++ctx->HapticSeq;
            }
        }
        WdfSpinLockRelease(ctx->Lock);

        if (dequeued == 0) {
            if (!NT_SUCCESS(WdfRequestRequeue(waitReq))) {
                WdfRequestComplete(waitReq, STATUS_CANCELLED);
            }
            break;
        }

        status = WdfRequestRetrieveOutputBuffer(waitReq, sizeof(UKE_PEN_HAPTIC_EVENT),
                                                (PVOID *)&outBuf, &outLen);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(waitReq, status);
            continue;
        }
        UkePenFillHapticEvent(&item, seq, outBuf);
        WdfRequestCompleteWithInformation(waitReq, STATUS_SUCCESS,
                                          sizeof(UKE_PEN_HAPTIC_EVENT));
    }
}

static VOID UkePenPollWorkItemCb(WDFWORKITEM WorkItem)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(WdfWorkItemGetParentObject(WorkItem));
    UKE_PEN_REPORT report;
    LONGLONG now;
    uke_u64 deadline = 0U;

    if (ctx == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->PanelWorkLock, NULL);
    if (ctx->DeviceReady != 0 && ctx->PanelSourceEnabled &&
        InterlockedExchange(&ctx->PanelPending, 0) != 0) {
        /* Subscribe before the initial read; a concurrent sequence update queues another read. */
        ctx->PanelNextOpenTime = 0;
        UkePenPanelPollBody(ctx);
    }

    now = UkePenNow();
    WdfSpinLockAcquire(ctx->Lock);
    if (!ctx->Stopping) {
        uke_u32 stale = ctx->PanelPoll.StaleReleases;
        RtlZeroMemory(&report, sizeof(report));
        (void)UkePenPanelPollAge(&ctx->State, &ctx->PanelPoll, (uke_u64)now, &report);
        UkePenEmitLocked(ctx, &report);
        if (stale != ctx->PanelPoll.StaleReleases) {
            ctx->HandWasPresent = FALSE;
            InterlockedIncrement(&ctx->PanelStaleReleases);
        }
        (void)UkePenTick(&ctx->State, (uke_u64)now, &report);
        UkePenEmitLocked(ctx, &report);
        deadline = UkePenNextDeadline(&ctx->State);
        ctx->TimerTicks++;
    }
    WdfSpinLockRelease(ctx->Lock);

    if (ctx->PanelSourceEnabled) {
        UkePenSyncTouchStatePassive(ctx);
        if (ctx->TouchActiveSync.NextAttempt != 0U &&
            (deadline == 0U || ctx->TouchActiveSync.NextAttempt < deadline)) {
            deadline = ctx->TouchActiveSync.NextAttempt;
        }
    }
    if (InterlockedExchange(&ctx->TelemetryPending, 0) != 0 ||
        KeQueryInterruptTime() >= ctx->PanelNotifyNextPublish) {
        ctx->PanelNotifyNextPublish = KeQueryInterruptTime() + 10000000ULL;
        UkePenWriteTelemetry(ctx);
    }

    now = UkePenNow();
    WdfSpinLockAcquire(ctx->Lock);
    if (!ctx->Stopping) {
        if (deadline != 0U) {
            (void)WdfTimerStart(ctx->Timer, deadline > (uke_u64)now ?
                                -(LONGLONG)(deadline - (uke_u64)now) : -1LL);
        } else {
            (void)WdfTimerStop(ctx->Timer, FALSE);
        }
    }
    WdfSpinLockRelease(ctx->Lock);
    WdfWaitLockRelease(ctx->PanelWorkLock);
}

static VOID UkePenTimerCb(WDFTIMER Timer)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(WdfTimerGetParentObject(Timer));

    if (ctx == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    WdfWorkItemEnqueue(ctx->PollWorkItem);
}

static VOID EvtIoSubmit(PUKE_PEN_CTX ctx, WDFREQUEST Request, size_t InputBufferLength)
{
    PUKE_PEN_SUBMIT submit = NULL;
    UKE_PEN_PEN_SAMPLE sample;
    size_t size = 0;
    size_t retrieveLength;
    NTSTATUS status;
    LONGLONG now;
    UKE_PEN_REPORT report;
    ULONG version;
    ULONG expectedSize;
    LONG tiltX = 0;
    LONG tiltY = 0;

    if (InputBufferLength < UKE_PEN_SUBMIT_V1_SIZE) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    retrieveLength = (InputBufferLength >= sizeof(UKE_PEN_SUBMIT))
        ? sizeof(UKE_PEN_SUBMIT) : (size_t)UKE_PEN_SUBMIT_V1_SIZE;
    status = WdfRequestRetrieveInputBuffer(Request, retrieveLength,
                                           (PVOID *)&submit, &size);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    version = submit->Version;
    if (version == 1U) {
        expectedSize = UKE_PEN_SUBMIT_V1_SIZE;
    } else if (version == UKE_PEN_ABI_VERSION && size >= sizeof(UKE_PEN_SUBMIT)) {
        expectedSize = (ULONG)sizeof(UKE_PEN_SUBMIT);
    } else {
        InterlockedIncrement((LONG *)&ctx->RejectedCount);
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }
    if (submit->Size != expectedSize) {
        InterlockedIncrement((LONG *)&ctx->RejectedCount);
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }
    if (version >= 2U) {
        tiltX = submit->TiltX;
        tiltY = submit->TiltY;
    }

    now = UkePenNow();
    if ((submit->Flags & UKE_PEN_SUBMIT_F_USE_TIMESTAMP) != 0) {
        if (submit->Time100ns <= 0 || submit->Time100ns > now ||
            (ULONGLONG)(now - submit->Time100ns) > UKE_PEN_PRESSURE_MAX_AGE) {
            InterlockedIncrement((LONG *)&ctx->RejectedCount);
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        now = (LONGLONG)submit->Time100ns;
    }

    RtlZeroMemory(&report, sizeof(report));
    status = STATUS_SUCCESS;

    WdfSpinLockAcquire(ctx->Lock);
    if (ctx->Stopping || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        WdfSpinLockRelease(ctx->Lock);
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }

    switch (submit->Kind) {
    case UKE_PEN_SUBMIT_PANEL:
        sample.X = (uke_u16)((submit->X > UKE_PEN_X_MAX) ? UKE_PEN_X_MAX : submit->X);
        sample.Y = (uke_u16)((submit->Y > UKE_PEN_Y_MAX) ? UKE_PEN_Y_MAX : submit->Y);
        sample.Pressure = 0U;
        sample.TiltX = (uke_i32)tiltX;
        sample.TiltY = (uke_i32)tiltY;
        sample.Tip = (uke_u8)((submit->Tip != 0U) ? 1U : 0U);
        sample.InRange = (uke_u8)((submit->Tip != 0U || submit->Hover != 0U) ? 1U : 0U);
        (void)UkePenPanelPenSample(&ctx->State, &sample, (uke_u64)now, &report);
        break;
    case UKE_PEN_SUBMIT_BLE:
        if (submit->BleReportId > 0xFFU || submit->BleBodyLen == 0 ||
            submit->BleBodyLen > sizeof(submit->BleBody) ||
            !UkePenBleAccept(&ctx->State, (uke_u8)submit->BleReportId,
                             submit->BleBody, submit->BleBodyLen, (uke_u64)now)) {
            InterlockedIncrement((LONG *)&ctx->RejectedCount);
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (submit->BleReportId == UKE_PEN_BLE_ID_BODY) {
            MapInputLocked(ctx, submit->BleBody[0]);
            InterlockedExchange(&ctx->TelemetryPending, 1);
        }
        UkePenBuildReport(&ctx->State, (uke_u64)now, &report);
        break;
    case UKE_PEN_SUBMIT_DISCONNECT:
        RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
        (void)UkePenBleDisconnect(&ctx->State, (uke_u64)now, &report);
        break;
    case UKE_PEN_SUBMIT_CONNECTED:
        if (submit->Reserved == UKE_PEN_MODEL_M80P) {
            ctx->State.BleModel = UKE_PEN_MODEL_M80P;
            UkePenSetBlePressureMax(&ctx->State, (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX);
            ctx->HandConfig.model = UKE_PEN_MODEL_M80P;
            InterlockedExchange(&ctx->TouchPenModeDesired, 1);
        } else if (submit->Reserved == UKE_PEN_MODEL_P81C) {
            ctx->State.BleModel = UKE_PEN_MODEL_P81C;
            UkePenSetBlePressureMax(&ctx->State, (uke_u16)UKE_PEN_PRESSURE_P81C_RAW_MAX);
            ctx->HandConfig.model = UKE_PEN_MODEL_P81C;
            InterlockedExchange(&ctx->TouchPenModeDesired, 3);
        }
        if (!submit->BleConnected || ctx->State.BleModel != UKE_PEN_MODEL_M80P)
            RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
        UkePenSetBleConnected(&ctx->State, submit->BleConnected, (uke_u64)now);
        UkePenBuildReport(&ctx->State, (uke_u64)now, &report);
        break;
    case UKE_PEN_SUBMIT_TICK:
        (void)UkePenTick(&ctx->State, (uke_u64)now, &report);
        break;
    default:
        InterlockedIncrement((LONG *)&ctx->RejectedCount);
        status = STATUS_INVALID_PARAMETER;
        break;
    }

    if (NT_SUCCESS(status)) {
        UkePenEmitLocked(ctx, &report);
        ctx->SubmitCount++;
    }
    WdfSpinLockRelease(ctx->Lock);
    if (NT_SUCCESS(status)) {
        WdfWorkItemEnqueue(ctx->PollWorkItem);
    }
    WdfRequestComplete(Request, status);
}

static VOID EvtIoGetStatus(PUKE_PEN_CTX ctx, WDFREQUEST Request, size_t OutputBufferLength)
{
    PUKE_PEN_STATUS out = NULL;
    UKE_PEN_STATUS local;
    size_t size = 0;
    size_t copySize;
    NTSTATUS status;

    if (OutputBufferLength < UKE_PEN_STATUS_V1_SIZE) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    copySize = (OutputBufferLength >= sizeof(UKE_PEN_STATUS))
                   ? sizeof(UKE_PEN_STATUS)
                   : UKE_PEN_STATUS_V1_SIZE;
    status = WdfRequestRetrieveOutputBuffer(Request, copySize,
                                            (PVOID *)&out, &size);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    RtlZeroMemory(&local, sizeof(local));
    WdfSpinLockAcquire(ctx->Lock);
    local.Size = (ULONG)copySize;
    local.Version = UKE_PEN_ABI_VERSION;
    local.State = ctx->State;
    local.LastNtStatus = (ULONG)ctx->LastNtStatus;
    local.SubmitCount = ctx->SubmitCount;
    local.RejectedCount = ctx->RejectedCount;
    local.TimerTicks = ctx->TimerTicks;
    WdfSpinLockRelease(ctx->Lock);

    local.PanelSource = ctx->PanelSourceValue;
    local.PanelPolls = (ULONG)InterlockedCompareExchange(&ctx->PanelPolls, 0, 0);
    local.PanelFrames = (ULONG)InterlockedCompareExchange(&ctx->PanelFrames, 0, 0);
    local.PanelDuplicates = (ULONG)InterlockedCompareExchange(&ctx->PanelDuplicates, 0, 0);
    local.PanelStaleReleases = (ULONG)InterlockedCompareExchange(&ctx->PanelStaleReleases, 0, 0);
    RtlCopyMemory(out, &local, copySize);

    UkePenWriteTelemetry(ctx);
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, copySize);
}

static VOID EvtIoReset(PUKE_PEN_CTX ctx, WDFREQUEST Request)
{
    uke_u8 doubleTap, slide, haptics, twist, model;
    WdfSpinLockAcquire(ctx->Lock);
    doubleTap = ctx->State.DoubleTapMode;
    slide = ctx->State.SlideMode;
    haptics = ctx->State.HapticsEnabled;
    twist = ctx->State.TwistMode;
    model = ctx->State.BleModel;
    UkePenReset(&ctx->State);
    RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
    UkePenSetConfig(&ctx->State, doubleTap, slide, haptics, twist);
    ctx->State.BleModel = model;
    InterlockedExchange(&ctx->TouchActiveDesired, 0);
    WdfSpinLockRelease(ctx->Lock);
    WdfWorkItemEnqueue(ctx->PollWorkItem);
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID EvtIoWaitHaptic(PUKE_PEN_CTX ctx, WDFREQUEST Request, size_t OutputBufferLength)
{
    PUKE_PEN_HAPTIC_EVENT out = NULL;
    size_t outLen = 0;
    UKE_PEN_HAPTIC_ITEM item;
    ULONGLONG seq = 0ULL;
    int dequeued = 0;
    NTSTATUS status;

    if (OutputBufferLength < sizeof(UKE_PEN_HAPTIC_EVENT)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }

    WdfSpinLockAcquire(ctx->Lock);
    if (ctx->Stopping || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        WdfSpinLockRelease(ctx->Lock);
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    dequeued = UkePenHapticsDequeue(&ctx->State, (uke_u64)UkePenNow(), &item);
    if (dequeued != 0) {
        seq = ++ctx->HapticSeq;
    }
    WdfSpinLockRelease(ctx->Lock);

    if (dequeued != 0) {
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_PEN_HAPTIC_EVENT),
                                                (PVOID *)&out, &outLen);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
            return;
        }
        UkePenFillHapticEvent(&item, seq, out);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS,
                                          sizeof(UKE_PEN_HAPTIC_EVENT));
        return;
    }

    status = WdfRequestForwardToIoQueue(Request, ctx->HapticWaitQueue);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
    } else if (ctx->HapticWorkItem != NULL) {
        BOOLEAN hasPending = FALSE;
        WdfSpinLockAcquire(ctx->Lock);
        hasPending = (!ctx->Stopping && ctx->State.HapticCount != 0U) ? TRUE : FALSE;
        WdfSpinLockRelease(ctx->Lock);
        if (hasPending) {
            WdfWorkItemEnqueue(ctx->HapticWorkItem);
        }
    }
}

static VOID EvtIoSetBattery(PUKE_PEN_CTX ctx, WDFREQUEST Request, size_t InputBufferLength)
{
    PUKE_PEN_BATTERY_INFO info = NULL;
    size_t size = 0;
    NTSTATUS status;
    UKE_PEN_REPORT report;
    LONGLONG now;

    if (InputBufferLength < sizeof(UKE_PEN_BATTERY_INFO)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    status = WdfRequestRetrieveInputBuffer(Request, sizeof(UKE_PEN_BATTERY_INFO),
                                           (PVOID *)&info, &size);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (info->Size != (ULONG)sizeof(UKE_PEN_BATTERY_INFO) ||
        info->Version != UKE_PEN_ABI_VERSION) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    now = UkePenNow();
    RtlZeroMemory(&report, sizeof(report));
    WdfSpinLockAcquire(ctx->Lock);
    UkePenSetBattery(&ctx->State, info->BatteryPct, info->Charging, info->Docked,
                     (uke_u32)info->Serial, (uke_u16)info->VendorId);
    if (info->Model == UKE_PEN_MODEL_M80P) {
        UkePenSetBlePressureMax(&ctx->State, (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX);
        ctx->HandConfig.model = UKE_PEN_MODEL_M80P;
        InterlockedExchange(&ctx->TouchPenModeDesired, 1);
    } else if (info->Model == UKE_PEN_MODEL_P81C) {
        UkePenSetBlePressureMax(&ctx->State, (uke_u16)UKE_PEN_PRESSURE_P81C_RAW_MAX);
        ctx->HandConfig.model = UKE_PEN_MODEL_P81C;
        InterlockedExchange(&ctx->TouchPenModeDesired, 3);
    }
    UkePenBuildReport(&ctx->State, (uke_u64)now, &report);
    UkePenEmitLocked(ctx, &report);
    WdfSpinLockRelease(ctx->Lock);

    WdfWorkItemEnqueue(ctx->PollWorkItem);
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID EvtIoSetConfig(PUKE_PEN_CTX ctx, WDFREQUEST Request, size_t InputBufferLength)
{
    PUKE_PEN_CONFIG_INFO cfg = NULL;
    size_t size = 0;
    NTSTATUS status;
    UKE_PEN_REPORT report;
    LONGLONG now;

    if (InputBufferLength < sizeof(UKE_PEN_CONFIG_INFO)) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    status = WdfRequestRetrieveInputBuffer(Request, sizeof(UKE_PEN_CONFIG_INFO),
                                           (PVOID *)&cfg, &size);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }
    if (cfg->Size != (ULONG)sizeof(UKE_PEN_CONFIG_INFO) ||
        cfg->Version != UKE_PEN_ABI_VERSION) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    now = UkePenNow();
    RtlZeroMemory(&report, sizeof(report));
    WdfSpinLockAcquire(ctx->Lock);
    UkePenSetConfig(&ctx->State,
                    (cfg->ConfigFlags & UKE_PEN_CONFIG_KEEP_DOUBLE_TAP) != 0U
                    ? ctx->State.DoubleTapMode : cfg->DoubleTapMode, cfg->SlideMode,
                    cfg->HapticsEnabled, cfg->TwistMode);
    UkePenBuildReport(&ctx->State, (uke_u64)now, &report);
    UkePenEmitLocked(ctx, &report);
    WdfSpinLockRelease(ctx->Lock);

    WdfWorkItemEnqueue(ctx->PollWorkItem);
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID EvtIoDeviceControl(WDFQUEUE Queue, WDFREQUEST Request,
                               size_t OutputBufferLength, size_t InputBufferLength,
                               ULONG IoControlCode)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_PEN_CTX ctx = UkePenGetCtx(device);

    switch (IoControlCode) {
    case IOCTL_UKE_PEN_SET_BUTTON_MAP:
    case IOCTL_UKE_PEN_GET_BUTTON_MAP:
    case IOCTL_UKE_PEN_POP_BUTTON_EVENT:
        MapIo(ctx, Request, IoControlCode, InputBufferLength);
        break;
    case IOCTL_UKE_PEN_SUBMIT:
        EvtIoSubmit(ctx, Request, InputBufferLength);
        break;
    case IOCTL_UKE_PEN_GET_STATUS:
        EvtIoGetStatus(ctx, Request, OutputBufferLength);
        break;
    case IOCTL_UKE_PEN_RESET:
        EvtIoReset(ctx, Request);
        break;
    case IOCTL_UKE_PEN_WAIT_HAPTIC:
        EvtIoWaitHaptic(ctx, Request, OutputBufferLength);
        break;
    case IOCTL_UKE_PEN_SET_BATTERY:
        EvtIoSetBattery(ctx, Request, InputBufferLength);
        break;
    case IOCTL_UKE_PEN_SET_CONFIG:
        EvtIoSetConfig(ctx, Request, InputBufferLength);
        break;
    default:
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        break;
    }
}

static VOID EvtVhfGetFeature(PVOID VhfClientContext, VHFOPERATIONHANDLE VhfOperationHandle,
                             PVOID VhfOperationContext, PHID_XFER_PACKET HidTransferPacket)
{
    NTSTATUS status = STATUS_SUCCESS;

    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (HidTransferPacket != NULL &&
        HidTransferPacket->reportId == UKE_PEN_HAPTICS_CAPS_REPORT_ID) {
        if (HidTransferPacket->reportBuffer == NULL ||
            HidTransferPacket->reportBufferLen < UKE_PEN_HAPTICS_CAPS_LEN) {
            status = STATUS_BUFFER_TOO_SMALL;
        } else {
            UkePenPackHapticsCaps(HidTransferPacket->reportBuffer);
        }
    }
    (void)VhfAsyncOperationComplete(VhfOperationHandle, status);
}

static VOID EvtVhfWriteReport(PVOID VhfClientContext, VHFOPERATIONHANDLE VhfOperationHandle,
                              PVOID VhfOperationContext, PHID_XFER_PACKET HidTransferPacket)
{
    PUKE_PEN_CTX ctx = (PUKE_PEN_CTX)VhfClientContext;

    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (ctx != NULL &&
        HidTransferPacket != NULL &&
        HidTransferPacket->reportId == UKE_PEN_HAPTICS_OUT_REPORT_ID &&
        HidTransferPacket->reportBuffer != NULL) {
        int queued = 0;
        LONGLONG now = UkePenNow();

        WdfSpinLockAcquire(ctx->Lock);
        if (!ctx->Stopping) {
            queued = UkePenHapticsHandleOutput(&ctx->State,
                                               HidTransferPacket->reportBuffer,
                                               HidTransferPacket->reportBufferLen,
                                               (uke_u64)now);
        }
        WdfSpinLockRelease(ctx->Lock);

        if (queued != 0 && ctx->HapticWorkItem != NULL && !ctx->Stopping) {
            WdfWorkItemEnqueue(ctx->HapticWorkItem);
        }
    }
    (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static VOID EvtVhfNoOpSuccess(PVOID VhfClientContext, VHFOPERATIONHANDLE VhfOperationHandle,
                              PVOID VhfOperationContext, PHID_XFER_PACKET HidTransferPacket)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);
    UNREFERENCED_PARAMETER(HidTransferPacket);
    (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static NTSTATUS UkePenCreateVhf(PUKE_PEN_CTX ctx, WDFDEVICE device)
{
    VHF_CONFIG cfg;
    NTSTATUS status;

    VHF_CONFIG_INIT(&cfg, WdfDeviceWdmGetDeviceObject(device),
                    UKE_PEN_DESC_LEN, (PUCHAR)g_UkePenHidDescriptor);
    cfg.VhfClientContext = ctx;
    cfg.VendorID = 0x2717U;
    cfg.ProductID = 0x5081U;
    cfg.VersionNumber = 0x0100U;
    cfg.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    cfg.EvtVhfAsyncOperationSetFeature = EvtVhfNoOpSuccess;
    cfg.EvtVhfAsyncOperationWriteReport = EvtVhfWriteReport;

    status = VhfCreate(&cfg, &ctx->Vhf);
    if (!NT_SUCCESS(status)) {
        ctx->LastNtStatus = (LONG)status;
        return status;
    }
    status = VhfStart(ctx->Vhf);
    if (!NT_SUCCESS(status)) {
        ctx->LastNtStatus = (LONG)status;
        VhfDelete(ctx->Vhf, TRUE);
        ctx->Vhf = NULL;
        return status;
    }
    ctx->VhfStarted = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS UkePenStartupResult(WDFDRIVER Driver, ULONG Step, NTSTATUS Status)
{
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(stepName, L"PenStartupStep");
    DECLARE_CONST_UNICODE_STRING(statusName, L"PenStartupStatus");
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(Driver, KEY_SET_VALUE,
                                                      WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignULong(key, &stepName, Step);
        (void)WdfRegistryAssignULong(key, &statusName, (ULONG)Status);
        WdfRegistryClose(key);
    }
    return Status;
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_TIMER_CONFIG timerConfig;
    WDF_OBJECT_ATTRIBUTES timerAttributes;
    WDF_OBJECT_ATTRIBUTES lockAttributes;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPower;
    PUKE_PEN_CTX ctx;
    UNICODE_STRING linkName;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPower);
    pnpPower.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpPower.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpPower.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpPower.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPower);

    WdfDeviceInitSetExclusive(DeviceInit, FALSE);
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, UKE_PEN_CTX);
    attributes.SynchronizationScope = WdfSynchronizationScopeNone;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 1, status);
    }
    ctx = UkePenGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    UkePenReset(&ctx->State);
    RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttributes);
    lockAttributes.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttributes, &ctx->Lock);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 2, status);
    }

    status = WdfWaitLockCreate(&lockAttributes, &ctx->MapWriter);
    if (!NT_SUCCESS(status)) return status;
    MapLoad(ctx);

    /* 0 (default) keeps the user-mode bridge as the panel source; only an
     * explicit 1 enables polling of uke_touch_hid from the timer. */
    ctx->PanelSourceValue = UkePenReadRegistryUlong(ctx, L"PenPanelSource",
                                                    UKE_PEN_PANEL_SOURCE_BRIDGE);
    ctx->PanelSourceEnabled =
        (UkePenPanelSourceFromRegistry(ctx->PanelSourceValue) == UKE_PEN_PANEL_SOURCE_TOUCH)
            ? TRUE : FALSE;

    /* EXPERIMENTAL: the subtype-0x1D barycenter parser is off unless BOTH
     * PenPanelSource=1 and PenHandParse=1 are set explicitly.  The default
     * configuration is an unverified orientation/scaling guess; see
     * uke_pen_hand.h.  Parser off means the historical path is untouched. */
    ctx->HandParseEnabled =
        (UkePenHandParseEnabled(ctx->PanelSourceValue,
                                UkePenReadRegistryUlong(ctx, L"PenHandParse",
                                                        UKE_PEN_HAND_PARSE_DEFAULT)) != 0U)
            ? TRUE : FALSE;
    ctx->HandConfig = UkePenHandDefaultConfig();
    UkePenSetOnsetWait(&ctx->State,
                       (UkePenReadRegistryUlong(ctx, L"PenOnsetWait", 1U) != 0U) ? 1U : 0U);
    UkePenSetConfig(&ctx->State,
                    (uke_u8)UkePenReadRegistryUlong(ctx, L"PenDoubleTapMode",
                                                    UKE_PEN_DOUBLE_TAP_SECONDARY),
                    (uke_u8)UkePenReadRegistryUlong(ctx, L"PenSlideMode",
                                                    UKE_PEN_SLIDE_RADIAL),
                    (uke_u8)UkePenReadRegistryUlong(ctx, L"PenHapticsEnabled", 1U),
                    (uke_u8)UkePenReadRegistryUlong(ctx, L"PenTwistMode",
                                                    UKE_PEN_TWIST_DEFAULT));
    ctx->TouchPenModeStatus = STATUS_DEVICE_NOT_READY;
    ctx->TouchActiveStatus = STATUS_DEVICE_NOT_READY;

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_PEN, NULL);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 3, status);
    }
    RtlInitUnicodeString(&linkName, L"\\DosDevices\\UkePen");
    (void)WdfDeviceCreateSymbolicLink(device, &linkName);

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.PowerManaged = WdfTrue;
    queueConfig.EvtIoDeviceControl = EvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Queue);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 4, status);
    }

    {
        WDF_IO_QUEUE_CONFIG hapticQueueConfig;
        WDF_IO_QUEUE_CONFIG_INIT(&hapticQueueConfig, WdfIoQueueDispatchManual);
        hapticQueueConfig.PowerManaged = WdfFalse;
        hapticQueueConfig.AllowZeroLengthRequests = WdfFalse;
        status = WdfIoQueueCreate(device, &hapticQueueConfig, WDF_NO_OBJECT_ATTRIBUTES,
                                  &ctx->HapticWaitQueue);
        if (!NT_SUCCESS(status)) {
            return UkePenStartupResult(Driver, 4, status);
        }
    }

    {
        WDF_WORKITEM_CONFIG workItemConfig;
        WDF_OBJECT_ATTRIBUTES workItemAttributes;

        WDF_WORKITEM_CONFIG_INIT(&workItemConfig, UkePenPollWorkItemCb);
        workItemConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&workItemAttributes);
        workItemAttributes.ParentObject = device;
        status = WdfWorkItemCreate(&workItemConfig, &workItemAttributes, &ctx->PollWorkItem);
        if (!NT_SUCCESS(status)) {
            return UkePenStartupResult(Driver, 5, status);
        }

        WDF_WORKITEM_CONFIG_INIT(&workItemConfig, UkePenHapticWorkItemCb);
        workItemConfig.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&workItemAttributes);
        workItemAttributes.ParentObject = device;
        status = WdfWorkItemCreate(&workItemConfig, &workItemAttributes, &ctx->HapticWorkItem);
        if (!NT_SUCCESS(status)) {
            return UkePenStartupResult(Driver, 5, status);
        }
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttributes);
    timerAttributes.ParentObject = device;
    status = WdfWaitLockCreate(&timerAttributes, &ctx->PanelWorkLock);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 5, status);
    }

    // Use a high-resolution DISPATCH_LEVEL one-shot timer to avoid Windows's
    // default 15.625 ms tick (~64 Hz cap), dispatching the PASSIVE_LEVEL panel
    // IOCTL poll through PollWorkItem.
    WDF_TIMER_CONFIG_INIT(&timerConfig, UkePenTimerCb);
    timerConfig.AutomaticSerialization = FALSE;
    timerConfig.UseHighResolutionTimer = TRUE;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttributes);
    timerAttributes.ParentObject = device;
    status = WdfTimerCreate(&timerConfig, &timerAttributes, &ctx->Timer);
    if (!NT_SUCCESS(status)) {
        return UkePenStartupResult(Driver, 5, status);
    }
    WDF_TIMER_CONFIG_INIT(&timerConfig, MapTick);
    timerConfig.AutomaticSerialization = FALSE;
    status = WdfTimerCreate(&timerConfig, &timerAttributes, &ctx->MapTimer);
    if (!NT_SUCCESS(status)) return status;
    return UkePenStartupResult(Driver, 6, STATUS_SUCCESS);
}

static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
    UNREFERENCED_PARAMETER(Raw);
    UNREFERENCED_PARAMETER(Translated);
    return UkePenStartupResult(WdfDeviceGetDriver(Device), 7,
                               UkePenCreateVhf(UkePenGetCtx(Device), Device));
}

static NTSTATUS EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(Device);

    UNREFERENCED_PARAMETER(TargetState);
    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stopping = TRUE;
    RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
    ctx->HandWasPresent = FALSE;
    UkePenReleaseSideButtons(&ctx->State);
    ctx->State.LastBodyCode = 0U;
    InterlockedExchange(&ctx->TouchActiveDesired, 0);
    InterlockedExchange(&ctx->DeviceReady, 0);
    UkePenPanelPollReset(&ctx->PanelPoll);
    WdfSpinLockRelease(ctx->Lock);
    UkePenUnsubscribePanel(ctx);
    if (ctx->MapTimer) WdfTimerStop(ctx->MapTimer, TRUE);
    WdfTimerStop(ctx->Timer, TRUE);
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
    if (ctx->HapticWorkItem != NULL) {
        WdfWorkItemFlush(ctx->HapticWorkItem);
    }
    if (ctx->HapticWaitQueue != NULL) {
        WdfIoQueuePurgeSynchronously(ctx->HapticWaitQueue);
    }
    /* Both timer and work item are drained, so no poll can use the target now. */
    UkePenClosePanelTarget(ctx);
    ctx->PanelHasHandCapture = FALSE;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(Device);

    UNREFERENCED_PARAMETER(PreviousState);
    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stopping = FALSE;
    ctx->HandWasPresent = FALSE;
    InterlockedExchange(&ctx->DeviceReady, 1);
    UkePenPanelPollReset(&ctx->PanelPoll);
    WdfSpinLockRelease(ctx->Lock);
    InterlockedExchange(&ctx->PanelPending, 0);
    InterlockedExchange64(&ctx->PanelLastNotice, 0);
    ctx->PanelNextOpenTime = 0;
    RtlZeroMemory(&ctx->TouchActiveSync, sizeof(ctx->TouchActiveSync));
    if (ctx->HapticWaitQueue != NULL) {
        WdfIoQueueStart(ctx->HapticWaitQueue);
    }
    if (ctx->PanelSourceEnabled) {
        NTSTATUS status = UkePenSubscribePanel(ctx);
        if (!NT_SUCCESS(status)) {
            InterlockedExchange(&ctx->DeviceReady, 0);
            return status;
        }
        InterlockedExchange(&ctx->PanelPending, 1);
    }
    WdfWorkItemEnqueue(ctx->PollWorkItem);
    UkePenWriteTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated)
{
    PUKE_PEN_CTX ctx = UkePenGetCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    WdfSpinLockAcquire(ctx->Lock);
    ctx->Stopping = TRUE;
    RtlZeroMemory(&ctx->Buttons, sizeof(ctx->Buttons));
    InterlockedExchange(&ctx->DeviceReady, 0);
    UkePenPanelPollReset(&ctx->PanelPoll);
    WdfSpinLockRelease(ctx->Lock);
    UkePenUnsubscribePanel(ctx);
    if (ctx->MapTimer) WdfTimerStop(ctx->MapTimer, TRUE);
    WdfTimerStop(ctx->Timer, TRUE);
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
    if (ctx->HapticWorkItem != NULL) {
        WdfWorkItemFlush(ctx->HapticWorkItem);
    }
    if (ctx->HapticWaitQueue != NULL) {
        WdfIoQueuePurgeSynchronously(ctx->HapticWaitQueue);
    }
    UkePenClosePanelTarget(ctx);
    if (ctx->Vhf != NULL) {
        VhfDelete(ctx->Vhf, (KeGetCurrentIrql() == PASSIVE_LEVEL) ? TRUE : FALSE);
        ctx->Vhf = NULL;
        ctx->VhfStarted = FALSE;
    }
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                             &config, WDF_NO_HANDLE);
    return status;
}



