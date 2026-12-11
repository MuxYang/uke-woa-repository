// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <poclass.h>
#pragma warning(pop)

#include "uke_tsens_hw.h"

/* {8A14F6B2-6C3D-48E9-9B21-554B4554534E} */
DEFINE_GUID(
    GUID_DEVINTERFACE_UKE_TSENS,
    0x8A14F6B2U, 0x6C3DU, 0x48E9U, 0x9BU, 0x21U, 0x55U, 0x4BU, 0x45U, 0x54U, 0x53U, 0x4EU
);

#define IOCTL_UKE_TSENS_GET_SNAPSHOT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801U, METHOD_BUFFERED, FILE_READ_DATA)

#define UKE_TSENS_POLL_INTERVAL_MS  1000U
#define UKE_TSENS_POLL_DISPLAY_OFF_MS 10000U
#define UKE_TSENS_REG_MAX_CHARS     191U

static const GUID kConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u}
};

typedef struct _UKE_TSENS_CTRL_MAP {
    PUCHAR  TmVa;
    ULONG   TmSpan;
    PUCHAR  SrotVa;
    ULONG   SrotSpan;
    uke_u32 HwVer;
    uke_u32 CtrlReg;
} UKE_TSENS_CTRL_MAP;

typedef struct _UKE_TSENS_CTX {
    WDFDEVICE           Device;
    WDFWAITLOCK         DataLock;
    WDFTIMER            PollTimer;
    WDFWORKITEM         PollWorkItem;
    PVOID               DisplayRegistration;
    BOOLEAN             DisplayOff;
    volatile LONG       PollingActive;

    UKE_TSENS_CTRL_MAP  Ctrls[UKE_TSENS_CTRL_COUNT];
    ULONG               DiagStep;
    ULONG               ResMask;
    ULONG               EnabledMask;
    ULONGLONG           PollCount;
    UKE_TSENS_SNAPSHOT  Snapshot;
} UKE_TSENS_CTX, *PUKE_TSENS_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_TSENS_CTX, UkeTsensGetCtx);

static WCHAR g_UkeTsensSvcPathBuf[UKE_TSENS_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeTsensSvcPath = { 0, 0, NULL };

static VOID UkeTsensInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_TSENS_REG_MAX_CHARS) {
        return;
    }
    for (i = 0U; i < charCount; ++i) {
        g_UkeTsensSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeTsensSvcPathBuf[charCount] = L'\0';
    g_UkeTsensSvcPath.Buffer = g_UkeTsensSvcPathBuf;
    g_UkeTsensSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeTsensSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

typedef struct _UKE_TSENS_PARAM_ENTRY {
    PCWSTR Name;
    ULONG  Value;
} UKE_TSENS_PARAM_ENTRY;

static VOID UkeTsensWriteParamList(
    _In_reads_(Count) const UKE_TSENS_PARAM_ENTRY *Entries,
    _In_ ULONG Count
)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeTsensSvcPath.Length == 0 || Count == 0U) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeTsensSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc))) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwCreateKey(&paramsKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        HANDLE diagKey = NULL;
        UNICODE_STRING diagSubkey;
        OBJECT_ATTRIBUTES oaDiag;
        RtlInitUnicodeString(&diagSubkey, L"Diag");
        InitializeObjectAttributes(&oaDiag, &diagSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
        if (NT_SUCCESS(ZwCreateKey(&diagKey, KEY_SET_VALUE, &oaDiag, 0, NULL, REG_OPTION_VOLATILE, NULL))) {
            for (i = 0U; i < Count; ++i) {
                ULONG val = Entries[i].Value;
                RtlInitUnicodeString(&uValName, Entries[i].Name);
                (void)ZwSetValueKey(diagKey, &uValName, 0, REG_DWORD, &val, (ULONG)sizeof(val));
            }
            ZwClose(diagKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeTsensPublishTelemetry(_In_ const UKE_TSENS_CTX *Ctx)
{
    const UKE_TSENS_PARAM_ENTRY entries[] = {
        { L"DiagStep",         Ctx->DiagStep },
        { L"ResMask",          Ctx->ResMask },
        { L"EnabledMask",      Ctx->EnabledMask },
        { L"HwVer0",           Ctx->Ctrls[0].HwVer },
        { L"HwVer1",           Ctx->Ctrls[1].HwVer },
        { L"HwVer2",           Ctx->Ctrls[2].HwVer },
        { L"ValidSensorCount", Ctx->Snapshot.ValidCount },
        { L"MaxTempMilliC",    (ULONG)Ctx->Snapshot.MaxTempMilliC },
        { L"CpuMaxMilliC",     (ULONG)Ctx->Snapshot.CpuMaxMilliC },
        { L"GpuMaxMilliC",     (ULONG)Ctx->Snapshot.GpuMaxMilliC },
        { L"DdrTempMilliC",    (ULONG)Ctx->Snapshot.DdrTempMilliC },
        { L"PollCount",        (ULONG)Ctx->PollCount }
    };
    UkeTsensWriteParamList(entries, ARRAYSIZE(entries));
}

static VOID UkeTsensUnmapAll(_Inout_ PUKE_TSENS_CTX Ctx)
{
    ULONG i;
    for (i = 0U; i < UKE_TSENS_CTRL_COUNT; ++i) {
        if (Ctx->Ctrls[i].TmVa != NULL) {
            MmUnmapIoSpace(Ctx->Ctrls[i].TmVa, Ctx->Ctrls[i].TmSpan);
            Ctx->Ctrls[i].TmVa = NULL;
        }
        if (Ctx->Ctrls[i].SrotVa != NULL) {
            MmUnmapIoSpace(Ctx->Ctrls[i].SrotVa, Ctx->Ctrls[i].SrotSpan);
            Ctx->Ctrls[i].SrotVa = NULL;
        }
        Ctx->Ctrls[i].TmSpan = 0U;
        Ctx->Ctrls[i].SrotSpan = 0U;
    }
    Ctx->ResMask = 0U;
    Ctx->EnabledMask = 0U;
}

static VOID UkeTsensSampleAllLocked(_Inout_ PUKE_TSENS_CTX Ctx)
{
    UKE_TSENS_SNAPSHOT nextSnap;
    UKE_TSENS_SUMMARY summary;
    uke_u64 validMask = 0ULL;
    ULONG c;

    RtlZeroMemory(&nextSnap, sizeof(nextSnap));

    for (c = 0U; c < UKE_TSENS_CTRL_COUNT; ++c) {
        const UKE_TSENS_CTRL_SPEC *spec = &g_UkeTsensSpecs[c];
        PUCHAR tmVa = Ctx->Ctrls[c].TmVa;
        uke_u32 s;

        if (tmVa == NULL || Ctx->Ctrls[c].TmSpan < (UKE_TSENS_TM_SN_STATUS_BASE + spec->SensorCount * 4U)) {
            continue;
        }
        if ((Ctx->EnabledMask & (1U << c)) == 0U) {
            continue;
        }

        for (s = 0U; s < spec->SensorCount; ++s) {
            uke_u32 off = UKE_TSENS_TM_SN_STATUS_BASE + (s * UKE_TSENS_TM_SN_STATUS_STRIDE);
            uke_u32 raw = READ_REGISTER_ULONG((volatile ULONG *)(tmVa + off));
            uke_i32 mC = 0;
            uke_u32 gIdx = spec->GlobalOffset + s;

            if (gIdx < UKE_TSENS_TOTAL_SENSORS && UkeTsensDecodeSensor(raw, &mC) != 0) {
                nextSnap.TempsMilliC[gIdx] = mC;
                validMask |= (1ULL << gIdx);
            }
        }
    }

    UkeTsensSummarize(nextSnap.TempsMilliC, validMask, &summary);
    nextSnap.ValidCount = summary.ValidCount;
    nextSnap.ValidMaskLo = (uke_u32)(validMask & 0xFFFFFFFFULL);
    nextSnap.ValidMaskHi = (uke_u32)(validMask >> 32);
    nextSnap.MaxTempMilliC = summary.MaxTempMilliC;
    nextSnap.CpuMaxMilliC = summary.CpuMaxMilliC;
    nextSnap.GpuMaxMilliC = summary.GpuMaxMilliC;
    nextSnap.DdrTempMilliC = summary.DdrTempMilliC;

    Ctx->Snapshot = nextSnap;
    Ctx->PollCount += 1ULL;
}

static VOID EvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    switch (IoControlCode) {
    case IOCTL_THERMAL_READ_TEMPERATURE:
    {
        PULONG outTemp = NULL;
        uke_i32 maxMilliC;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outTemp, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }

        WdfWaitLockAcquire(ctx->DataLock, NULL);
        UkeTsensSampleAllLocked(ctx);
        if (ctx->Snapshot.ValidCount == 0U) {
            WdfWaitLockRelease(ctx->DataLock);
            status = STATUS_DEVICE_DATA_ERROR;
            break;
        }
        maxMilliC = ctx->Snapshot.MaxTempMilliC;
        WdfWaitLockRelease(ctx->DataLock);

        *outTemp = UkeTsensMilliCToDeciKelvin(maxMilliC);
        info = sizeof(ULONG);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_UKE_TSENS_GET_SNAPSHOT:
    {
        UKE_TSENS_SNAPSHOT *outSnap = NULL;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_TSENS_SNAPSHOT), (PVOID *)&outSnap, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }

        WdfWaitLockAcquire(ctx->DataLock, NULL);
        UkeTsensSampleAllLocked(ctx);
        *outSnap = ctx->Snapshot;
        WdfWaitLockRelease(ctx->DataLock);

        info = sizeof(UKE_TSENS_SNAPSHOT);
        status = STATUS_SUCCESS;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

static VOID UkeTsensArmPoll(PUKE_TSENS_CTX Ctx)
{
    ULONG delay = Ctx->DisplayOff ? UKE_TSENS_POLL_DISPLAY_OFF_MS : UKE_TSENS_POLL_INTERVAL_MS;
    (void)WdfTimerStart(Ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(delay));
}

static NTSTATUS UkeTsensDisplayChanged(LPCGUID Guid, PVOID Value, ULONG Length, PVOID Context)
{
    PUKE_TSENS_CTX ctx = Context;
    BOOLEAN off;

    UNREFERENCED_PARAMETER(Guid);
    if (Value == NULL || Length < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    off = (*(const ULONG *)Value == 0U);
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    if (ctx->DisplayOff != off) {
        ctx->DisplayOff = off;
        if (ctx->PollingActive) {
            UkeTsensArmPoll(ctx);
        }
    }
    WdfWaitLockRelease(ctx->DataLock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;
    ULONG c;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    UkeTsensUnmapAll(ctx);

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        ULONGLONG phys;
        ULONG span;

        if (desc == NULL || desc->Type != CmResourceTypeMemory) {
            continue;
        }
        phys = (ULONGLONG)desc->u.Memory.Start.QuadPart;
        span = desc->u.Memory.Length;
        if (span > UKE_TSENS_MMIO_SPAN) {
            span = UKE_TSENS_MMIO_SPAN;
        }
        if (span < 0x100U) {
            continue;
        }

        for (c = 0U; c < UKE_TSENS_CTRL_COUNT; ++c) {
            if (phys == g_UkeTsensSpecs[c].TmPhysBase && ctx->Ctrls[c].TmVa == NULL) {
                ctx->Ctrls[c].TmVa = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, span, PAGE_READWRITE | PAGE_NOCACHE);
                if (ctx->Ctrls[c].TmVa != NULL) {
                    ctx->Ctrls[c].TmSpan = span;
                    ctx->ResMask |= (1U << (c * 2U));
                }
            } else if (phys == g_UkeTsensSpecs[c].SrotPhysBase && ctx->Ctrls[c].SrotVa == NULL) {
                /* SROT is hyp Stage-2 read-only (0x4): read-only access only */
                ctx->Ctrls[c].SrotVa = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, span, PAGE_READWRITE | PAGE_NOCACHE);
                if (ctx->Ctrls[c].SrotVa != NULL) {
                    ctx->Ctrls[c].SrotSpan = span;
                    ctx->ResMask |= (1U << (c * 2U + 1U));
                }
            }
        }
    }

    for (c = 0U; c < UKE_TSENS_CTRL_COUNT; ++c) {
        if (ctx->Ctrls[c].SrotVa != NULL && ctx->Ctrls[c].SrotSpan >= 8U) {
            ctx->Ctrls[c].HwVer = READ_REGISTER_ULONG((volatile ULONG *)(ctx->Ctrls[c].SrotVa + UKE_TSENS_SROT_HW_VER_REG));
            ctx->Ctrls[c].CtrlReg = READ_REGISTER_ULONG((volatile ULONG *)(ctx->Ctrls[c].SrotVa + UKE_TSENS_SROT_CTRL_REG));
            if (ctx->Ctrls[c].CtrlReg != 0xFFFFFFFFU &&
                (ctx->Ctrls[c].CtrlReg & UKE_TSENS_CTRL_TSENS_EN_BIT) != 0U) {
                ctx->EnabledMask |= (1U << c);
            }
        }
    }

    ctx->DiagStep = 2U;
    WdfWaitLockRelease(ctx->DataLock);

    if (ctx->ResMask == 0U) {
        UkeTsensPublishTelemetry(ctx);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    UkeTsensPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayRegistration);
        ctx->DisplayRegistration = NULL;
    }
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    InterlockedExchange(&ctx->PollingActive, 0L);
    WdfWaitLockRelease(ctx->DataLock);
    if (ctx->PollTimer != NULL) {
        (VOID)WdfTimerStop(ctx->PollTimer, TRUE);
    }
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    UkeTsensUnmapAll(ctx);
    WdfWaitLockRelease(ctx->DataLock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(Device);
    UNREFERENCED_PARAMETER(PreviousState);

    if (ctx->DisplayRegistration == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
            &kConsoleDisplayState, UkeTsensDisplayChanged, ctx, &ctx->DisplayRegistration);
    }
    WdfWaitLockAcquire(ctx->DataLock, NULL);
    UkeTsensSampleAllLocked(ctx);
    ctx->DiagStep = 3U;
    InterlockedExchange(&ctx->PollingActive, 1L);
    UkeTsensArmPoll(ctx);
    WdfWaitLockRelease(ctx->DataLock);

    UkeTsensPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    InterlockedExchange(&ctx->PollingActive, 0L);
    WdfWaitLockRelease(ctx->DataLock);
    if (ctx->PollTimer != NULL) {
        (VOID)WdfTimerStop(ctx->PollTimer, TRUE);
    }
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
    UkeTsensPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static VOID EvtPollTimer(_In_ WDFTIMER Timer)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(WdfTimerGetParentObject(Timer));
    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        return;
    }
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PollWorkItem);
    }
}

static VOID EvtPollWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_TSENS_CTX ctx = UkeTsensGetCtx(WdfWorkItemGetParentObject(WorkItem));
    ULONGLONG pc;

    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        return;
    }

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    if (InterlockedCompareExchange(&ctx->PollingActive, 1L, 1L) != 1L) {
        WdfWaitLockRelease(ctx->DataLock);
        return;
    }
    UkeTsensSampleAllLocked(ctx);
    pc = ctx->PollCount;
    UkeTsensArmPoll(ctx);
    WdfWaitLockRelease(ctx->DataLock);

    if (pc == 2ULL || (pc % 10ULL) == 0ULL) {
        UkeTsensPublishTelemetry(ctx);
    }
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_TIMER_CONFIG timerCfg;
    WDF_WORKITEM_CONFIG wiCfg;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDFDEVICE device;
    PUKE_TSENS_CTX ctx;
    NTSTATUS status;
    UNICODE_STRING symLink;

    UNREFERENCED_PARAMETER(Driver);
    RtlInitUnicodeString(&symLink, L"\\DosDevices\\UkeTsens");

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_TSENS_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeTsensGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->DiagStep = 1U;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->DataLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, EvtPollTimer);
    timerCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    attrs.ExecutionLevel = WdfExecutionLevelDispatch;
    status = WdfTimerCreate(&timerCfg, &attrs, &ctx->PollTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtPollWorkItem);
    wiCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&wiCfg, &attrs, &ctx->PollWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &qCfg, &attrs, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_TSENS, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    (VOID)WdfDeviceCreateSymbolicLink(device, &symLink);

    UkeTsensPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    UkeTsensInitTelemetryPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
