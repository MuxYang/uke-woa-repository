// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include <initguid.h>
#pragma warning(pop)

#include "uke_spmi_hw.h"
#include <uke/spmi_bus_if.h>
#include <uke/spmi_button_irq.h>
#include "uke_spmi_buttons_irq.h"

#define UKE_SPMI_BTN_POOL_TAG               'BtSU'
#define UKE_SPMI_BTN_POLL_INTERVAL_MS       20U
#define UKE_SPMI_BTN_TELEMETRY_POLL_STRIDE  500ULL
#define UKE_SPMI_BTN_MAX_CONSEC_ERRS        5U
#define UKE_SPMI_BTN_REG_PATH_CHARS         256

#define UKE_SPMI_RES_BIT_CORE               (1U << 0)
#define UKE_SPMI_RES_BIT_CNFG               (1U << 1)
#define UKE_SPMI_RES_BIT_OBSRVR             (1U << 2)
#define UKE_SPMI_RES_BIT_CHNLS              (1U << 3)

typedef struct _UKE_SPMI_MMIO_REGION {
    PHYSICAL_ADDRESS PhysAddr;
    PUCHAR           Va;
    ULONG            SpanBytes;
    BOOLEAN          FromAcpi;
} UKE_SPMI_MMIO_REGION;

typedef struct _UKE_SPMI_BTN_DEV_CTX {
    WDFDEVICE            Device;
    WDFWAITLOCK          PollLock;
    WDFTIMER             PollTimer;
    WDFWORKITEM          PollWorkItem;
    VHFHANDLE            VhfHandle;
    BOOLEAN              VhfStarted;
    BOOLEAN              PowerPollDisabled;
    BOOLEAN              VolUpPollDisabled;
    volatile LONG        PollingActive;

    UKE_SPMI_MMIO_REGION Regions[4];
    UKE_SPMI_BUS         Bus;
    BOOLEAN              UseBusInterface;
    UKE_SPMI_BUS_INTERFACE SpmiIf;
    UKE_SPMI_BUTTON_IRQ_INTERFACE IrqIf;
    volatile LONG        IrqMode;
    uke_u8               HeldAtStart;
    volatile LONG        IrqEvents;
    volatile LONG        IrqFallback;
    volatile LONG        IrqNotifyPending;
    UKE_SPMI_BUTTON_DEBOUNCE Debounce;

    ULONG                DiagStep;
    ULONG                ResAcpiMask;
    ULONG                ResMappedMask;
    uke_u32              SpmiCoreId;
    uke_u32              HwApidCount;
    uke_u32              PowerApid;
    uke_u32              VolUpApid;
    uke_u8               PowerOwner;
    uke_u8               VolUpOwner;

    NTSTATUS             VhfCreateStatus;
    NTSTATUS             VhfStartStatus;
    ULONG                LastSpmiStatus;
    ULONG                PowerConsecErrs;
    ULONG                VolUpConsecErrs;
    ULONG                PowerErrCount;
    ULONG                VolUpErrCount;
    ULONG                LastPonRaw;
    ULONG                LastGpio6Raw;
    ULONG                InitialBtnState;
    ULONG                LastBtnState;
    ULONGLONG            PollCount;
    ULONGLONG            PressCount;

    UNICODE_STRING       TelemetryRegPath;
    WCHAR                TelemetryRegBuf[UKE_SPMI_BTN_REG_PATH_CHARS];
} UKE_SPMI_BTN_DEV_CTX, *PUKE_SPMI_BTN_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_SPMI_BTN_DEV_CTX, UkeSpmiBtnGetContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD UkeSpmiBtnEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE UkeSpmiBtnEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE UkeSpmiBtnEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY UkeSpmiBtnEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT UkeSpmiBtnEvtD0Exit;
EVT_WDF_OBJECT_CONTEXT_CLEANUP UkeSpmiBtnEvtDeviceCleanup;
EVT_WDF_TIMER UkeSpmiBtnEvtPollTimer;
EVT_WDF_WORKITEM UkeSpmiBtnEvtPollWorkItem;

static NTSTATUS
UkeSpmiBtnInitTelemetryPath(
    _Inout_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_opt_z_ PCWSTR registryPathStr
    )
{
    static const WCHAR defaultRoot[] =
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\uke_spmi_buttons";
    static const WCHAR suffix[] = L"\\Parameters";
    PCWSTR src = (registryPathStr != NULL && registryPathStr[0] != L'\0') ? registryPathStr : defaultRoot;
    USHORT baseBytes;
    USHORT totalBytes;

    RtlZeroMemory(ctx->TelemetryRegBuf, sizeof(ctx->TelemetryRegBuf));
    RtlInitEmptyUnicodeString(
        &ctx->TelemetryRegPath,
        ctx->TelemetryRegBuf,
        sizeof(ctx->TelemetryRegBuf)
        );

    baseBytes = (USHORT)(wcslen(src) * sizeof(WCHAR));
    totalBytes = (USHORT)(baseBytes + sizeof(suffix) - sizeof(WCHAR));
    if (totalBytes >= sizeof(ctx->TelemetryRegBuf)) {
        src = defaultRoot;
        baseBytes = (USHORT)(wcslen(src) * sizeof(WCHAR));
        totalBytes = (USHORT)(baseBytes + sizeof(suffix) - sizeof(WCHAR));
        if (totalBytes >= sizeof(ctx->TelemetryRegBuf)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
    }

    RtlCopyMemory(ctx->TelemetryRegBuf, src, baseBytes);
    ctx->TelemetryRegPath.Length = baseBytes;
    return RtlAppendUnicodeToString(&ctx->TelemetryRegPath, suffix);
}

typedef struct _UKE_SPMI_PARAM_ENTRY {
    PCWSTR Name;
    ULONG  Value;
} UKE_SPMI_PARAM_ENTRY;

static VOID
UkeSpmiBtnWriteParamList(
    _In_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_reads_(count) const UKE_SPMI_PARAM_ENTRY *entries,
    _In_ ULONG count
    )
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING valStr;
    HANDLE keyHandle = NULL;
    ULONG disp = 0;
    ULONG i;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || ctx->TelemetryRegPath.Length == 0 || count == 0U) {
        return;
    }

    InitializeObjectAttributes(
        &oa,
        &ctx->TelemetryRegPath,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
        NULL,
        NULL
        );

    status = ZwCreateKey(
        &keyHandle,
        KEY_SET_VALUE,
        &oa,
        0,
        NULL,
        REG_OPTION_NON_VOLATILE,
        &disp
        );
    if (!NT_SUCCESS(status)) {
        return;
    }

    for (i = 0U; i < count; ++i) {
        ULONG val = entries[i].Value;
        RtlInitUnicodeString(&valStr, entries[i].Name);
        (VOID)ZwSetValueKey(keyHandle, &valStr, 0, REG_DWORD, &val, sizeof(ULONG));
    }
    (VOID)ZwClose(keyHandle);
}

static VOID
UkeSpmiBtnWriteParamDword(
    _In_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_z_ const WCHAR *valueName,
    _In_ ULONG value
    )
{
    UKE_SPMI_PARAM_ENTRY entry;
    entry.Name = valueName;
    entry.Value = value;
    UkeSpmiBtnWriteParamList(ctx, &entry, 1U);
}

static VOID
UkeSpmiBtnPublishTelemetry(
    _In_ PUKE_SPMI_BTN_DEV_CTX ctx
    )
{
    const UKE_SPMI_PARAM_ENTRY entries[] = {
        { L"DiagStep",        ctx->DiagStep },
        { L"ResAcpiMask",     ctx->ResAcpiMask },
        { L"ResMappedMask",   ctx->ResMappedMask },
        { L"SpmiCoreId",      (ULONG)ctx->SpmiCoreId },
        { L"HwApidCount",     (ULONG)ctx->HwApidCount },
        { L"SpmiPowerApid",   (ULONG)ctx->PowerApid },
        { L"SpmiVolUpApid",   (ULONG)ctx->VolUpApid },
        { L"IrqMode", (ULONG)ctx->IrqMode },
        { L"IrqEvents", (ULONG)ctx->IrqEvents },
        { L"IrqFallback", (ULONG)ctx->IrqFallback },
        { L"PowerOwner",      (ULONG)ctx->PowerOwner },
        { L"VolUpOwner",      (ULONG)ctx->VolUpOwner },
        { L"VhfCreateStatus", (ULONG)ctx->VhfCreateStatus },
        { L"VhfStartStatus",  (ULONG)ctx->VhfStartStatus },
        { L"LastSpmiStatus",  ctx->LastSpmiStatus },
        { L"PowerErrCount",   ctx->PowerErrCount },
        { L"VolUpErrCount",   ctx->VolUpErrCount },
        { L"LastPonRaw",      ctx->LastPonRaw },
        { L"LastGpio6Raw",    ctx->LastGpio6Raw },
        { L"InitialBtnState", ctx->InitialBtnState },
        { L"LastBtnState",    ctx->LastBtnState },
        { L"PollCount",       (ULONG)ctx->PollCount },
        { L"PressCount",      (ULONG)ctx->PressCount },
        { L"UseBusInterface", ctx->UseBusInterface ? 1U : 0U }
    };

    UkeSpmiBtnWriteParamList(ctx, entries, ARRAYSIZE(entries));
}

static uke_u32
UkeSpmiBtnMmioRead32(
    void *rawCtx,
    UKE_SPMI_REGION region,
    uke_u32 offset
    )
{
    PUKE_SPMI_BTN_DEV_CTX ctx = (PUKE_SPMI_BTN_DEV_CTX)rawCtx;
    ULONG idx = (ULONG)region;

    if (ctx == NULL || idx >= ARRAYSIZE(ctx->Regions)) {
        return 0U;
    }
    if (ctx->Regions[idx].Va == NULL ||
        offset > ctx->Regions[idx].SpanBytes ||
        (ctx->Regions[idx].SpanBytes - offset) < sizeof(ULONG)) {
        return 0U;
    }

    return READ_REGISTER_ULONG((volatile ULONG *)(ctx->Regions[idx].Va + offset));
}

static void
UkeSpmiBtnMmioWrite32(
    void *rawCtx,
    UKE_SPMI_REGION region,
    uke_u32 offset,
    uke_u32 value
    )
{
    PUKE_SPMI_BTN_DEV_CTX ctx = (PUKE_SPMI_BTN_DEV_CTX)rawCtx;
    ULONG idx = (ULONG)region;

    /* Hyp/TZ Stage-2 marks core & cnfg read-only and this driver never maps chnls */
    if (region != UkeSpmiRegionObsrvr || ctx == NULL || idx >= ARRAYSIZE(ctx->Regions)) {
        return;
    }
    if (ctx->Regions[idx].Va == NULL ||
        offset > ctx->Regions[idx].SpanBytes ||
        (ctx->Regions[idx].SpanBytes - offset) < sizeof(ULONG)) {
        return;
    }

    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->Regions[idx].Va + offset), value);
}

static void
UkeSpmiBtnMmioDelayUs(
    void *rawCtx,
    uke_u32 microseconds
    )
{
    UNREFERENCED_PARAMETER(rawCtx);
    KeStallExecutionProcessor(microseconds);
}

static const UKE_SPMI_BUS_OPS g_UkeSpmiMmioOps = {
    UkeSpmiBtnMmioRead32,
    UkeSpmiBtnMmioWrite32,
    UkeSpmiBtnMmioDelayUs
};

static VOID
UkeSpmiBtnSubmitHidDelta(
    _In_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_ uke_u8 prevState,
    _In_ uke_u8 curState
    )
{
    uke_u8 delta;
    uke_u8 report[UKE_SPMI_BTN_REPORT_LEN];
    HID_XFER_PACKET pkt;

    if (ctx->VhfHandle == NULL || !ctx->VhfStarted) {
        return;
    }

    delta = (uke_u8)(prevState ^ curState);

    if ((delta & (UKE_BTN_BIT_VOL_UP | UKE_BTN_BIT_VOL_DOWN)) != 0U) {
        UkeSpmiButtonsBuildConsumerReport(curState, report);
        pkt.reportBuffer = report;
        pkt.reportBufferLen = sizeof(report);
        pkt.reportId = UKE_SPMI_BTN_REPORT_ID_CONSUMER;
        (VOID)VhfReadReportSubmit(ctx->VhfHandle, &pkt);
    }

    if ((delta & UKE_BTN_BIT_POWER) != 0U) {
        UkeSpmiButtonsBuildPowerReport(curState, report);
        pkt.reportBuffer = report;
        pkt.reportBufferLen = sizeof(report);
        pkt.reportId = UKE_SPMI_BTN_REPORT_ID_POWER;
        (VOID)VhfReadReportSubmit(ctx->VhfHandle, &pkt);
    }
}

static UKE_SPMI_STATUS
UkeSpmiBtnMapBusNtStatus(
    _In_ NTSTATUS NtStatus
    )
{
    if (NT_SUCCESS(NtStatus)) {
        return UKE_SPMI_OK;
    }
    if (NtStatus == STATUS_IO_TIMEOUT) {
        return UKE_SPMI_ERR_TIMEOUT;
    }
    if (NtStatus == STATUS_ACCESS_DENIED) {
        return UKE_SPMI_ERR_DENIED;
    }
    if (NtStatus == STATUS_OBJECT_NAME_NOT_FOUND) {
        return UKE_SPMI_ERR_NOT_FOUND;
    }
    return UKE_SPMI_ERR_FAILED;
}

static BOOLEAN
UkeSpmiBtnPollChannel(
    _Inout_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_ uke_u8 sid,
    _In_ uke_u8 periphId,
    _In_ uke_u32 apid,
    _In_ uke_u8 regOff,
    _Inout_ BOOLEAN *pollDisabled,
    _Inout_ ULONG *consecErrs,
    _Inout_ ULONG *errCount,
    _Inout_ ULONG *lastRaw,
    _Inout_ UKE_SPMI_STATUS *lastErr
    )
{
    uke_u8 raw = (uke_u8)(*lastRaw & 0xFFU);
    UKE_SPMI_STATUS st;

    if (apid == UKE_SPMI_INVALID_APID || *pollDisabled) {
        return FALSE;
    }

    if (ctx->UseBusInterface && ctx->SpmiIf.ReadBytes != NULL) {
        NTSTATUS nst = ctx->SpmiIf.ReadBytes(
            ctx->SpmiIf.InterfaceHeader.Context,
            sid,
            periphId,
            regOff,
            &raw,
            1U
            );
        st = UkeSpmiBtnMapBusNtStatus(nst);
    } else {
        st = UkeSpmiReadBytesApid(&ctx->Bus, apid, regOff, &raw, 1U);
    }
    if (st == UKE_SPMI_OK) {
        *lastRaw = raw;
        *consecErrs = 0U;
        return TRUE;
    }

    *errCount += 1U;
    *consecErrs += 1U;
    *lastErr = st;
    if (*consecErrs >= UKE_SPMI_BTN_MAX_CONSEC_ERRS) {
        *pollDisabled = TRUE;
    }
    return FALSE;
}

static VOID
UkeSpmiBtnSampleButtonsLocked(
    _Inout_ PUKE_SPMI_BTN_DEV_CTX ctx,
    _In_ BOOLEAN isInitialSample
    )
{
    BOOLEAN ponOk;
    BOOLEAN gpio6Ok;
    uke_u8 ponRaw;
    uke_u8 gpio6Raw;
    UKE_SPMI_STATUS lastSt = UKE_SPMI_OK;
    uke_u8 prevState;
    uke_u8 nextState;
    uke_u8 readable = 0U;
    uke_u32 edges;

    ponOk = UkeSpmiBtnPollChannel(
        ctx,
        UKE_SPMI_PON_SID,
        UKE_SPMI_PON_PERIPH,
        ctx->PowerApid,
        UKE_SPMI_PON_RT_STS_REG,
        &ctx->PowerPollDisabled,
        &ctx->PowerConsecErrs,
        &ctx->PowerErrCount,
        &ctx->LastPonRaw,
        &lastSt
        );

    gpio6Ok = UkeSpmiBtnPollChannel(
        ctx,
        UKE_SPMI_VOL_UP_SID,
        UKE_SPMI_VOL_UP_PERIPH,
        ctx->VolUpApid,
        UKE_SPMI_GPIO_RT_STS_REG,
        &ctx->VolUpPollDisabled,
        &ctx->VolUpConsecErrs,
        &ctx->VolUpErrCount,
        &ctx->LastGpio6Raw,
        &lastSt
        );

    ponRaw = (uke_u8)(ctx->LastPonRaw & 0xFFU);
    gpio6Raw = (uke_u8)(ctx->LastGpio6Raw & 0xFFU);

    if (ponOk || gpio6Ok) {
        ctx->LastSpmiStatus = (ULONG)lastSt;
    } else if (ctx->PowerApid == UKE_SPMI_INVALID_APID && ctx->VolUpApid == UKE_SPMI_INVALID_APID) {
        ctx->LastSpmiStatus = (ULONG)UKE_SPMI_ERR_NOT_FOUND;
    } else {
        ctx->LastSpmiStatus = (ULONG)lastSt;
    }

    if (isInitialSample) {
        nextState = UkeSpmiButtonsDecode(ponRaw, ponOk ? 1 : 0, gpio6Raw, gpio6Ok ? 1 : 0);
        ctx->InitialBtnState = nextState;
        ctx->HeldAtStart |= nextState;
        ctx->LastBtnState = 0U;
        ctx->PollCount += 1ULL;
        return;
    }

    prevState = (uke_u8)(ctx->LastBtnState & UKE_BTN_MASK_ALL);
    nextState = prevState;

    if (ponOk) {
        readable |= UKE_BTN_BIT_POWER | UKE_BTN_BIT_VOL_DOWN;
        nextState &= (uke_u8)(0xFFU & ~(UKE_BTN_BIT_POWER | UKE_BTN_BIT_VOL_DOWN));
        nextState |= UkeSpmiButtonsDecode(ponRaw, 1, 0U, 0);
    }
    if (gpio6Ok) {
        readable |= UKE_BTN_BIT_VOL_UP;
        nextState &= (uke_u8)(0xFFU & ~UKE_BTN_BIT_VOL_UP);
        nextState |= UkeSpmiButtonsDecode(0U, 0, gpio6Raw, 1);
    }

    nextState = UkeSpmiButtonFilterHeld(&ctx->HeldAtStart, nextState, readable);
    ctx->PollCount += 1ULL;
    if (ctx->IrqMode != 0 &&
        !UkeSpmiButtonConfirm(&ctx->Debounce, prevState, nextState, KeQueryInterruptTime())) {
        return;
    }
    edges = UkeSpmiButtonsCountPressEdges(prevState, nextState);
    ctx->PressCount += (ULONGLONG)edges;
    ctx->LastBtnState = nextState;

    UkeSpmiBtnSubmitHidDelta(ctx, prevState, nextState);
}

static BOOLEAN
UkeSpmiBtnClassifyAcpiMemResource(
    _In_ ULONGLONG physStart,
    _In_ ULONG length,
    _Out_ UKE_SPMI_REGION *outRegion
    )
{
    if (physStart == UKE_SPMI_PHYS_CORE) {
        *outRegion = UkeSpmiRegionCore;
        return TRUE;
    }
    if (physStart == UKE_SPMI_PHYS_CNFG) {
        *outRegion = UkeSpmiRegionCnfg;
        return TRUE;
    }
    if (physStart == UKE_SPMI_PHYS_OBSRVR) {
        *outRegion = UkeSpmiRegionObsrvr;
        return TRUE;
    }
    if (physStart == UKE_SPMI_PHYS_CHNLS) {
        *outRegion = UkeSpmiRegionChnls;
        return TRUE;
    }
    if (physStart == UKE_SPMI_PHYS_INTR) {
        return FALSE;
    }

    if (length == UKE_SPMI_SPAN_CORE) {
        *outRegion = UkeSpmiRegionCore;
        return TRUE;
    }
    if (length == UKE_SPMI_SPAN_CNFG) {
        *outRegion = UkeSpmiRegionCnfg;
        return TRUE;
    }
    if (length == UKE_SPMI_SPAN_OBSRVR || length == UKE_SPMI_SPAN_OBSRVR_EE) {
        *outRegion = UkeSpmiRegionObsrvr;
        return TRUE;
    }
    if (length == UKE_SPMI_SPAN_CHNLS) {
        *outRegion = UkeSpmiRegionChnls;
        return TRUE;
    }

    return FALSE;
}

static VOID
UkeSpmiBtnUnmapAllRegions(
    _Inout_ PUKE_SPMI_BTN_DEV_CTX ctx
    )
{
    ULONG i;

    for (i = 0; i < ARRAYSIZE(ctx->Regions); ++i) {
        if (ctx->Regions[i].Va != NULL) {
            MmUnmapIoSpace(ctx->Regions[i].Va, ctx->Regions[i].SpanBytes);
            ctx->Regions[i].Va = NULL;
        }
        ctx->Regions[i].SpanBytes = 0;
        ctx->Regions[i].PhysAddr.QuadPart = 0;
        ctx->Regions[i].FromAcpi = FALSE;
    }
    ctx->ResMappedMask = 0;
}

static BOOLEAN
UkeSpmiBtnHasActiveChannel(
    _In_ const UKE_SPMI_BTN_DEV_CTX *ctx
    )
{
    return ((ctx->PowerApid != UKE_SPMI_INVALID_APID) && !ctx->PowerPollDisabled) ||
           ((ctx->VolUpApid != UKE_SPMI_INVALID_APID) && !ctx->VolUpPollDisabled);
}

static VOID UkeSpmiBtnIrqNotify(PVOID Context, ULONG Events)
{
    PUKE_SPMI_BTN_DEV_CTX ctx = (PUKE_SPMI_BTN_DEV_CTX)Context;
    if (ctx->PollingActive == 0) {
        return;
    }
    if ((Events & UKE_SPMI_BUTTON_IRQ_LOST) != 0U) {
        InterlockedExchange(&ctx->IrqFallback, 1);
        InterlockedExchange(&ctx->IrqMode, 0);
    } else {
        InterlockedIncrement(&ctx->IrqEvents);
    }
    InterlockedExchange(&ctx->IrqNotifyPending, 1);
    WdfWorkItemEnqueue(ctx->PollWorkItem);
}

static VOID UkeSpmiBtnDisconnectIrq(PUKE_SPMI_BTN_DEV_CTX Ctx)
{
    if (Ctx->IrqIf.Unsubscribe != NULL) {
        Ctx->IrqIf.Unsubscribe(Ctx->IrqIf.Header.Context, Ctx);
    }
    if (Ctx->IrqIf.Header.InterfaceDereference != NULL) {
        Ctx->IrqIf.Header.InterfaceDereference(Ctx->IrqIf.Header.Context);
    }
    RtlZeroMemory(&Ctx->IrqIf, sizeof(Ctx->IrqIf));
}

static VOID
UkeSpmiBtnStopPolling(
    _Inout_ PUKE_SPMI_BTN_DEV_CTX ctx
    )
{
    InterlockedExchange(&ctx->PollingActive, 0L);
    if (ctx->IrqIf.Unsubscribe != NULL) {
        ctx->IrqIf.Unsubscribe(ctx->IrqIf.Header.Context, ctx);
    }
    if (ctx->PollLock != NULL) {
        WdfWaitLockAcquire(ctx->PollLock, NULL);
        InterlockedExchange(&ctx->IrqMode, 0);
        WdfWaitLockRelease(ctx->PollLock);
    }
    if (ctx->PollTimer != NULL) {
        (VOID)WdfTimerStop(ctx->PollTimer, TRUE);
    }
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES driverAttrs;
    WDFDRIVER driver;

    WDF_DRIVER_CONFIG_INIT(&config, UkeSpmiBtnEvtDeviceAdd);
    WDF_OBJECT_ATTRIBUTES_INIT(&driverAttrs);

    return WdfDriverCreate(
        DriverObject,
        RegistryPath,
        &driverAttrs,
        &config,
        &driver
        );
}

NTSTATUS
UkeSpmiBtnEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES objAttrs;
    WDF_TIMER_CONFIG timerCfg;
    WDF_WORKITEM_CONFIG wiCfg;
    WDFDEVICE device;
    PUKE_SPMI_BTN_DEV_CTX ctx;
    VHF_CONFIG vhfCfg;
    NTSTATUS status;

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = UkeSpmiBtnEvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = UkeSpmiBtnEvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry = UkeSpmiBtnEvtD0Entry;
    pnpCallbacks.EvtDeviceD0Exit = UkeSpmiBtnEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_SPMI_BTN_DEV_CTX);
    devAttrs.EvtCleanupCallback = UkeSpmiBtnEvtDeviceCleanup;

    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeSpmiBtnGetContext(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->PowerApid = UKE_SPMI_INVALID_APID;
    ctx->VolUpApid = UKE_SPMI_INVALID_APID;
    ctx->VhfCreateStatus = STATUS_UNSUCCESSFUL;
    ctx->VhfStartStatus = STATUS_PENDING;

    (VOID)UkeSpmiBtnInitTelemetryPath(ctx, WdfDriverGetRegistryPath(Driver));

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    status = WdfWaitLockCreate(&objAttrs, &ctx->PollLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, UkeSpmiBtnEvtPollTimer);
    timerCfg.AutomaticSerialization = FALSE;

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    objAttrs.ExecutionLevel = WdfExecutionLevelDispatch;
    status = WdfTimerCreate(&timerCfg, &objAttrs, &ctx->PollTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, UkeSpmiBtnEvtPollWorkItem);
    wiCfg.AutomaticSerialization = FALSE;

    WDF_OBJECT_ATTRIBUTES_INIT(&objAttrs);
    objAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &objAttrs, &ctx->PollWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    VHF_CONFIG_INIT(
        &vhfCfg,
        WdfDeviceWdmGetDeviceObject(device),
        (USHORT)UKE_SPMI_BTN_HID_DESC_LEN,
        (PUCHAR)g_UkeSpmiButtonsHidDescriptor
        );
    vhfCfg.VendorID = 0x2717U;
    vhfCfg.ProductID = 0x504DU;
    vhfCfg.VersionNumber = 0x0100U;
    vhfCfg.VhfClientContext = ctx;

    status = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    ctx->VhfCreateStatus = status;
    if (!NT_SUCCESS(status)) {
        UkeSpmiBtnWriteParamDword(ctx, L"VhfCreateStatus", (ULONG)status);
        return status;
    }

    ctx->DiagStep = 1U;
    return STATUS_SUCCESS;
}

NTSTATUS
UkeSpmiBtnEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    static const ULONGLONG fallbackPhys[4] = {
        UKE_SPMI_PHYS_CORE,
        UKE_SPMI_PHYS_CNFG,
        UKE_SPMI_PHYS_OBSRVR,
        UKE_SPMI_PHYS_CHNLS
    };
    static const ULONG maxMapSpan[4] = {
        UKE_SPMI_SPAN_CORE,
        UKE_SPMI_SPAN_CNFG,
        UKE_SPMI_SPAN_OBSRVR_EE,
        0U
    };

    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(Device);
    ULONG count;
    ULONG i;
    UKE_SPMI_STATUS spmiSt;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    UkeSpmiBtnDisconnectIrq(ctx);
    if (ctx->UseBusInterface) {
        if (ctx->SpmiIf.InterfaceHeader.InterfaceDereference != NULL) {
            ctx->SpmiIf.InterfaceHeader.InterfaceDereference(ctx->SpmiIf.InterfaceHeader.Context);
        }
        RtlZeroMemory(&ctx->SpmiIf, sizeof(ctx->SpmiIf));
        ctx->UseBusInterface = FALSE;
    }
    UkeSpmiBtnUnmapAllRegions(ctx);
    ctx->ResAcpiMask = 0;
    ctx->SpmiCoreId = 0U;
    ctx->HwApidCount = 0U;
    ctx->PowerApid = UKE_SPMI_INVALID_APID;
    ctx->VolUpApid = UKE_SPMI_INVALID_APID;
    ctx->PowerOwner = 0U;
    ctx->VolUpOwner = 0U;
    ctx->PowerPollDisabled = FALSE;
    ctx->VolUpPollDisabled = FALSE;
    ctx->PowerConsecErrs = 0U;
    ctx->VolUpConsecErrs = 0U;
    ctx->LastSpmiStatus = (ULONG)UKE_SPMI_OK;

    if (NT_SUCCESS(WdfFdoQueryForInterface(
            Device,
            &GUID_UKE_SPMI_BUS_INTERFACE,
            (PINTERFACE)&ctx->SpmiIf,
            (USHORT)sizeof(ctx->SpmiIf),
            UKE_SPMI_BUS_INTERFACE_VERSION,
            NULL))) {
        ULONG coreId = 0U;
        ULONG hwApidCount = 0U;
        ULONG apid = UKE_SPMI_INVALID_APID;
        UINT8 owner = 0U;

        ctx->UseBusInterface = TRUE;
        if (ctx->SpmiIf.GetBusInfo != NULL &&
            NT_SUCCESS(ctx->SpmiIf.GetBusInfo(ctx->SpmiIf.InterfaceHeader.Context, &coreId, &hwApidCount))) {
            ctx->SpmiCoreId = coreId;
            ctx->HwApidCount = hwApidCount;
        }
        if (ctx->SpmiIf.FindApid != NULL &&
            NT_SUCCESS(ctx->SpmiIf.FindApid(
                ctx->SpmiIf.InterfaceHeader.Context,
                UKE_SPMI_PON_SID,
                UKE_SPMI_PON_PERIPH,
                &apid,
                &owner))) {
            ctx->PowerApid = apid;
            ctx->PowerOwner = owner;
        }
        apid = UKE_SPMI_INVALID_APID;
        owner = 0U;
        if (ctx->SpmiIf.FindApid != NULL &&
            NT_SUCCESS(ctx->SpmiIf.FindApid(
                ctx->SpmiIf.InterfaceHeader.Context,
                UKE_SPMI_VOL_UP_SID,
                UKE_SPMI_VOL_UP_PERIPH,
                &apid,
                &owner))) {
            ctx->VolUpApid = apid;
            ctx->VolUpOwner = owner;
        }

        if (UkeSpmiButtonIrqUsable(1, ctx->PowerApid, ctx->VolUpApid, ctx->PowerOwner, ctx->VolUpOwner)) {
            (void)WdfFdoQueryForInterface(Device, &GUID_UKE_SPMI_BUTTON_IRQ_INTERFACE,
                (PINTERFACE)&ctx->IrqIf, (USHORT)sizeof(ctx->IrqIf), UKE_SPMI_BUTTON_IRQ_VERSION, NULL);
        }
        ctx->DiagStep = 4U;
        UkeSpmiBtnPublishTelemetry(ctx);
        return STATUS_SUCCESS;
    }

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc =
            WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        UKE_SPMI_REGION region;

        if (desc == NULL || desc->Type != CmResourceTypeMemory) {
            continue;
        }
        if (UkeSpmiBtnClassifyAcpiMemResource(
                (ULONGLONG)desc->u.Memory.Start.QuadPart,
                desc->u.Memory.Length,
                &region)) {
            ULONG idx = (ULONG)region;
            if (!ctx->Regions[idx].FromAcpi) {
                ctx->Regions[idx].PhysAddr = desc->u.Memory.Start;
                ctx->Regions[idx].SpanBytes = desc->u.Memory.Length;
                ctx->Regions[idx].FromAcpi = TRUE;
                ctx->ResAcpiMask |= (1U << idx);
            }
        }
    }

    for (i = 0; i < ARRAYSIZE(ctx->Regions); ++i) {
        /* Read-only button driver must not map XPU-partitioned 4MB CHNLS or other EEs' OBSRVR */
        if (i == (ULONG)UkeSpmiRegionChnls) {
            ctx->Regions[i].Va = NULL;
            ctx->Regions[i].SpanBytes = 0U;
            continue;
        }

        if (!ctx->Regions[i].FromAcpi) {
            ctx->Regions[i].PhysAddr.QuadPart = (LONGLONG)fallbackPhys[i];
            ctx->Regions[i].SpanBytes = maxMapSpan[i];
        } else if (ctx->Regions[i].SpanBytes > maxMapSpan[i]) {
            ctx->Regions[i].SpanBytes = maxMapSpan[i];
        }

        if (ctx->Regions[i].SpanBytes == 0U) {
            continue;
        }

        ctx->Regions[i].Va = (PUCHAR)MmMapIoSpaceEx(
            ctx->Regions[i].PhysAddr,
            ctx->Regions[i].SpanBytes,
            PAGE_READWRITE | PAGE_NOCACHE
            );
        if (ctx->Regions[i].Va != NULL) {
            ctx->ResMappedMask |= (1U << i);
        } else {
            UkeSpmiBtnPublishTelemetry(ctx);
            UkeSpmiBtnUnmapAllRegions(ctx);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    ctx->DiagStep = 2U;
    UkeSpmiBtnPublishTelemetry(ctx);

    if (UkeSpmiBusInit(
            &ctx->Bus,
            UKE_SPMI_DEFAULT_EE,
            UKE_SPMI_UEFI_MAX_APIDS,
            ctx->Regions[UkeSpmiRegionCore].SpanBytes,
            ctx->Regions[UkeSpmiRegionCnfg].SpanBytes,
            ctx->Regions[UkeSpmiRegionObsrvr].SpanBytes,
            0U,
            &g_UkeSpmiMmioOps,
            ctx) != UKE_SPMI_OK) {
        UkeSpmiBtnPublishTelemetry(ctx);
        UkeSpmiBtnUnmapAllRegions(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    ctx->SpmiCoreId = UkeSpmiReadCoreId(&ctx->Bus);
    ctx->DiagStep = 3U;
    if (!UkeSpmiIsV7CoreId(ctx->SpmiCoreId)) {
        ctx->LastSpmiStatus = (ULONG)UKE_SPMI_ERR_FAILED;
        UkeSpmiBtnPublishTelemetry(ctx);
        UkeSpmiBtnUnmapAllRegions(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    spmiSt = UkeSpmiScanApids(&ctx->Bus);
    ctx->HwApidCount = ctx->Bus.HwApidCount;
    if (spmiSt != UKE_SPMI_OK) {
        ctx->LastSpmiStatus = (ULONG)spmiSt;
        UkeSpmiBtnPublishTelemetry(ctx);
        UkeSpmiBtnUnmapAllRegions(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (UkeSpmiFindApid(
            &ctx->Bus,
            UKE_SPMI_PON_SID,
            UKE_SPMI_PON_PERIPH,
            &ctx->PowerApid,
            &ctx->PowerOwner) != UKE_SPMI_OK) {
        ctx->PowerApid = UKE_SPMI_INVALID_APID;
        ctx->PowerOwner = 0U;
    }

    if (UkeSpmiFindApid(
            &ctx->Bus,
            UKE_SPMI_VOL_UP_SID,
            UKE_SPMI_VOL_UP_PERIPH,
            &ctx->VolUpApid,
            &ctx->VolUpOwner) != UKE_SPMI_OK) {
        ctx->VolUpApid = UKE_SPMI_INVALID_APID;
        ctx->VolUpOwner = 0U;
    }

    ctx->DiagStep = 4U;
    UkeSpmiBtnPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS
UkeSpmiBtnEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
    )
{
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    UkeSpmiBtnStopPolling(ctx);
    UkeSpmiBtnDisconnectIrq(ctx);
    UkeSpmiBtnPublishTelemetry(ctx);
    if (ctx->UseBusInterface) {
        if (ctx->SpmiIf.InterfaceHeader.InterfaceDereference != NULL) {
            ctx->SpmiIf.InterfaceHeader.InterfaceDereference(ctx->SpmiIf.InterfaceHeader.Context);
        }
        RtlZeroMemory(&ctx->SpmiIf, sizeof(ctx->SpmiIf));
        ctx->UseBusInterface = FALSE;
    }
    UkeSpmiBtnUnmapAllRegions(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS
UkeSpmiBtnEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(Device);
    BOOLEAN hasActiveChannel;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    ctx->PowerPollDisabled = FALSE;
    ctx->VolUpPollDisabled = FALSE;
    ctx->PowerConsecErrs = 0U;
    ctx->VolUpConsecErrs = 0U;
    ctx->DiagStep = 5U;
    UkeSpmiBtnPublishTelemetry(ctx);

    if (ctx->VhfHandle != NULL && !ctx->VhfStarted) {
        status = VhfStart(ctx->VhfHandle);
        ctx->VhfStartStatus = status;
        if (!NT_SUCCESS(status)) {
            UkeSpmiBtnPublishTelemetry(ctx);
            return status;
        }
        ctx->VhfStarted = TRUE;
    }

    WdfWaitLockAcquire(ctx->PollLock, NULL);
    UkeSpmiBtnSampleButtonsLocked(ctx, TRUE);
    hasActiveChannel = UkeSpmiBtnHasActiveChannel(ctx);
    ctx->DiagStep = 6U;
    ctx->Debounce.Due = 0U;
    InterlockedExchange(&ctx->IrqNotifyPending, 0);
    InterlockedExchange(&ctx->IrqFallback, 0);
    if (hasActiveChannel) {
        InterlockedExchange(&ctx->PollingActive, 1L);
        InterlockedExchange(&ctx->IrqMode, 1);
        if (ctx->IrqIf.Subscribe == NULL ||
            !NT_SUCCESS(ctx->IrqIf.Subscribe(ctx->IrqIf.Header.Context, UkeSpmiBtnIrqNotify, ctx))) {
            InterlockedExchange(&ctx->IrqMode, 0);
            InterlockedExchange(&ctx->IrqFallback, 1);
            (VOID)WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(UKE_SPMI_BTN_POLL_INTERVAL_MS));
        } else {
            /* Close the sample/arm race even if no interrupt followed arming. */
            WdfWorkItemEnqueue(ctx->PollWorkItem);
        }
    }
    WdfWaitLockRelease(ctx->PollLock);

    UkeSpmiBtnPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS
UkeSpmiBtnEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
    )
{
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(Device);
    uke_u8 lastState;

    UNREFERENCED_PARAMETER(TargetState);

    UkeSpmiBtnStopPolling(ctx);

    WdfWaitLockAcquire(ctx->PollLock, NULL);
    lastState = (uke_u8)(ctx->LastBtnState & UKE_BTN_MASK_ALL);
    if (lastState != 0U) {
        ctx->HeldAtStart |= lastState;
        UkeSpmiBtnSubmitHidDelta(ctx, lastState, 0U);
        ctx->LastBtnState = 0U;
    }
    WdfWaitLockRelease(ctx->PollLock);

    UkeSpmiBtnPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

VOID
UkeSpmiBtnEvtPollTimer(
    _In_ WDFTIMER Timer
    )
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(device);

    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        return;
    }
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PollWorkItem);
    }
}

VOID
UkeSpmiBtnEvtPollWorkItem(
    _In_ WDFWORKITEM WorkItem
    )
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(device);
    ULONG prevState;
    ULONG curState;
    ULONGLONG pollCount;
    BOOLEAN hasActiveChannel;
    BOOLEAN shouldFlushTelemetry;
    BOOLEAN irqNotify;

    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        return;
    }

    WdfWaitLockAcquire(ctx->PollLock, NULL);
    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        WdfWaitLockRelease(ctx->PollLock);
        return;
    }

    irqNotify = InterlockedExchange(&ctx->IrqNotifyPending, 0) != 0;
    if (irqNotify && ctx->IrqFallback != 0) {
        ctx->PowerPollDisabled = FALSE;
        ctx->VolUpPollDisabled = FALSE;
        ctx->PowerConsecErrs = 0U;
        ctx->VolUpConsecErrs = 0U;
        ctx->Debounce.Due = 0U;
    }
    prevState = ctx->LastBtnState;
    UkeSpmiBtnSampleButtonsLocked(ctx, FALSE);
    curState = ctx->LastBtnState;
    pollCount = ctx->PollCount;
    hasActiveChannel = UkeSpmiBtnHasActiveChannel(ctx);
    if (ctx->IrqMode != 0 && (ctx->PowerConsecErrs != 0U || ctx->VolUpConsecErrs != 0U)) {
        InterlockedExchange(&ctx->IrqFallback, 1);
        InterlockedExchange(&ctx->IrqMode, 0);
        ctx->IrqIf.Unsubscribe(ctx->IrqIf.Header.Context, ctx);
        ctx->Debounce.Due = 0;
        irqNotify = TRUE;
    }
    if (!hasActiveChannel) {
        InterlockedExchange(&ctx->PollingActive, 0L);
    } else if (ctx->PollingActive != 0) {
        ULONGLONG delay = UkeSpmiButtonNextSampleDelay(
            ctx->IrqMode != 0, ctx->Debounce.Due, KeQueryInterruptTime(),
            UKE_SPMI_BTN_POLL_INTERVAL_MS * 10000ULL);
        if (delay != 0U) {
            (VOID)WdfTimerStart(ctx->PollTimer, -(LONGLONG)delay);
        }
    }
    WdfWaitLockRelease(ctx->PollLock);

    if (ctx->DiagStep < 7U) {
        ctx->DiagStep = 7U;
    }

    shouldFlushTelemetry = irqNotify || !hasActiveChannel ||
                           (curState != prevState) ||
                           (pollCount == 2ULL) ||
                           ((pollCount % UKE_SPMI_BTN_TELEMETRY_POLL_STRIDE) == 0ULL);
    if (shouldFlushTelemetry) {
        UkeSpmiBtnPublishTelemetry(ctx);
    }
}

VOID
UkeSpmiBtnEvtDeviceCleanup(
    _In_ WDFOBJECT Object
    )
{
    WDFDEVICE device = (WDFDEVICE)Object;
    PUKE_SPMI_BTN_DEV_CTX ctx = UkeSpmiBtnGetContext(device);

    InterlockedExchange(&ctx->PollingActive, 0L);
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, TRUE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
}
