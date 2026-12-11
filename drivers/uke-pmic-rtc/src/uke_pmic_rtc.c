// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#pragma warning(pop)

#include <uke/spmi_bus_if.h>
#include "uke_pmic_rtc_hw.h"

#define UKE_RTC_REG_MAX_CHARS 191U

typedef struct _UKE_RTC_CTX {
    WDFDEVICE              Device;
    WDFWAITLOCK            DataLock;
    UKE_SPMI_BUS_INTERFACE SpmiIf;
    BOOLEAN                HasSpmiIf;

    ULONG                  DiagStep;
    UKE_PMIC_RTC_STATUS    Status;
} UKE_RTC_CTX, *PUKE_RTC_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_RTC_CTX, UkeRtcGetCtx);

static WCHAR g_UkeRtcSvcPathBuf[UKE_RTC_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeRtcSvcPath = { 0, 0, NULL };

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD UkeRtcEvtDeviceAdd;
static EVT_WDF_DEVICE_PREPARE_HARDWARE UkeRtcEvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE UkeRtcEvtReleaseHardware;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL UkeRtcEvtIoDeviceControl;

static VOID UkeRtcInitSvcPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_RTC_REG_MAX_CHARS) {
        return;
    }
    for (i = 0U; i < charCount; ++i) {
        g_UkeRtcSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeRtcSvcPathBuf[charCount] = L'\0';
    g_UkeRtcSvcPath.Buffer = g_UkeRtcSvcPathBuf;
    g_UkeRtcSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeRtcSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

typedef struct _UKE_RTC_PARAM_ENTRY {
    PCWSTR Name;
    ULONG  Value;
} UKE_RTC_PARAM_ENTRY;

static VOID UkeRtcPublishTelemetry(_In_ const UKE_RTC_CTX *Ctx)
{
    const UKE_RTC_PARAM_ENTRY entries[] = {
        { L"DiagStep",        Ctx->DiagStep },
        { L"RtcApid",         Ctx->Status.RtcApid },
        { L"RtcOwner",        Ctx->Status.RtcOwner },
        { L"RtcCtrlReg",      Ctx->Status.CtrlReg },
        { L"RtcEnabled",      Ctx->Status.Enabled },
        { L"InitialSeconds",  Ctx->Status.InitialSeconds },
        { L"LastSeconds",     Ctx->Status.RawSeconds },
        { L"ReadCount",       Ctx->Status.ReadCount },
        { L"RolloverRetries", Ctx->Status.RolloverRetries },
        { L"ReadErrors",      Ctx->Status.ReadErrors }
    };
    OBJECT_ATTRIBUTES oaSvc, oaParams;
    HANDLE svcKey = NULL, paramsKey = NULL;
    UNICODE_STRING paramsSubkey, uVal;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeRtcSvcPath.Length == 0) {
        return;
    }
    InitializeObjectAttributes(&oaSvc, &g_UkeRtcSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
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
            for (i = 0U; i < ARRAYSIZE(entries); ++i) {
                ULONG val = entries[i].Value;
                RtlInitUnicodeString(&uVal, entries[i].Name);
                (void)ZwSetValueKey(diagKey, &uVal, 0, REG_DWORD, &val, (ULONG)sizeof(val));
            }
            ZwClose(diagKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

typedef struct _UKE_RTC_SPMI_READ_WRAP {
    const UKE_RTC_CTX *Ctx;
    NTSTATUS           LastStatus;
} UKE_RTC_SPMI_READ_WRAP;

static int UkeRtcSpmiReadCallback(void *rawCtx, uke_u8 regOff, uke_u8 *outBuf, uke_u32 len)
{
    UKE_RTC_SPMI_READ_WRAP *wrap = (UKE_RTC_SPMI_READ_WRAP *)rawCtx;
    NTSTATUS st;

    if (wrap == NULL || wrap->Ctx == NULL || !wrap->Ctx->HasSpmiIf || wrap->Ctx->SpmiIf.ReadBytes == NULL) {
        return -1;
    }

    st = wrap->Ctx->SpmiIf.ReadBytes(
        wrap->Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_RTC_SID,
        UKE_RTC_PERIPH,
        regOff,
        outBuf,
        len
    );
    wrap->LastStatus = st;
    return NT_SUCCESS(st) ? 0 : -1;
}

static NTSTATUS UkeRtcRefreshLocked(_Inout_ UKE_RTC_CTX *Ctx, _In_ BOOLEAN IsInitial)
{
    UKE_RTC_SPMI_READ_WRAP wrap;
    uke_u8 ctrlByte = 0U;
    uke_u32 secs = 0U;
    int retried = 0;
    NTSTATUS st;
    int rc;

    if (!Ctx->HasSpmiIf || Ctx->SpmiIf.ReadBytes == NULL) {
        Ctx->Status.ReadErrors++;
        return STATUS_DEVICE_NOT_READY;
    }

    st = Ctx->SpmiIf.ReadBytes(
        Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_RTC_SID,
        UKE_RTC_PERIPH,
        UKE_RTC_REG_CTRL,
        &ctrlByte,
        1U
    );
    if (!NT_SUCCESS(st)) {
        Ctx->Status.ReadErrors++;
        return st;
    }

    Ctx->Status.CtrlReg = (uke_u32)ctrlByte;
    Ctx->Status.Enabled = (uke_u32)UkePmicRtcIsEnabled(ctrlByte);

    wrap.Ctx = Ctx;
    wrap.LastStatus = STATUS_SUCCESS;
    rc = UkePmicRtcReadSeconds(UkeRtcSpmiReadCallback, &wrap, &secs, &retried);
    if (rc != 0) {
        Ctx->Status.ReadErrors++;
        return NT_SUCCESS(wrap.LastStatus) ? STATUS_IO_DEVICE_ERROR : wrap.LastStatus;
    }

    Ctx->Status.RawSeconds = secs;
    if (IsInitial) {
        Ctx->Status.InitialSeconds = secs;
    }
    if (retried != 0) {
        Ctx->Status.RolloverRetries++;
    }
    Ctx->Status.ReadCount++;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeRtcReadAlarmStatusLocked(
    _In_ const UKE_RTC_CTX *Ctx,
    _Out_ UKE_PMIC_RTC_ALARM_STATUS *Alarm)
{
    ULONG apid;
    UINT8 owner;
    UINT8 irqStatus;
    UINT8 irqEnable;
    NTSTATUS status;

    if (!Ctx->HasSpmiIf || Ctx->SpmiIf.ReadBytes == NULL || Ctx->SpmiIf.FindApid == NULL) {
        return STATUS_DEVICE_NOT_READY;
    }

    status = Ctx->SpmiIf.FindApid(Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_RTC_SID, UKE_RTC_ALARM_PERIPH, &apid, &owner);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = Ctx->SpmiIf.ReadBytes(Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_RTC_SID, UKE_RTC_ALARM_PERIPH, UKE_RTC_ALARM_IRQ_RT_STS, &irqStatus, 1U);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = Ctx->SpmiIf.ReadBytes(Ctx->SpmiIf.InterfaceHeader.Context,
        UKE_RTC_SID, UKE_RTC_ALARM_PERIPH, UKE_RTC_ALARM_IRQ_EN_SET, &irqEnable, 1U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    Alarm->Version = UKE_PMIC_RTC_ALARM_STATUS_VERSION;
    Alarm->AlarmApid = apid;
    Alarm->AlarmOwner = owner;
    Alarm->IrqAsserted = (irqStatus & UKE_RTC_ALARM_IRQ_BIT) != 0U;
    Alarm->IrqEnabled = (irqEnable & UKE_RTC_ALARM_IRQ_BIT) != 0U;
    return STATUS_SUCCESS;
}

static VOID UkeRtcEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_RTC_CTX ctx = UkeRtcGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    if (IoControlCode == IOCTL_UKE_RTC_GET_STATUS) {
        UKE_PMIC_RTC_STATUS *outStatus = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_PMIC_RTC_STATUS), (PVOID *)&outStatus, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->DataLock, NULL);
            status = UkeRtcRefreshLocked(ctx, FALSE);
            *outStatus = ctx->Status;
            WdfWaitLockRelease(ctx->DataLock);

            UkeRtcPublishTelemetry(ctx);
            if (NT_SUCCESS(status)) {
                info = sizeof(UKE_PMIC_RTC_STATUS);
            }
        }
    } else if (IoControlCode == IOCTL_UKE_RTC_GET_ALARM_STATUS) {
        UKE_PMIC_RTC_ALARM_STATUS *alarm;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*alarm), (PVOID *)&alarm, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->DataLock, NULL);
            status = UkeRtcReadAlarmStatusLocked(ctx, alarm);
            WdfWaitLockRelease(ctx->DataLock);
            if (NT_SUCCESS(status)) {
                info = sizeof(*alarm);
            }
        }
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

static NTSTATUS UkeRtcEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_RTC_CTX ctx = UkeRtcGetCtx(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    RtlZeroMemory(&ctx->Status, sizeof(ctx->Status));
    ctx->Status.Version = UKE_PMIC_RTC_STATUS_VERSION;
    ctx->Status.RtcApid = 0xFFFFFFFFU;
    ctx->Status.RtcOwner = 0xFFU;

    status = WdfFdoQueryForInterface(
        Device,
        &GUID_UKE_SPMI_BUS_INTERFACE,
        (PINTERFACE)&ctx->SpmiIf,
        (USHORT)sizeof(ctx->SpmiIf),
        UKE_SPMI_BUS_INTERFACE_VERSION,
        NULL
    );
    if (!NT_SUCCESS(status)) {
        UkeRtcPublishTelemetry(ctx);
        return status;
    }
    ctx->HasSpmiIf = TRUE;

    if (ctx->SpmiIf.FindApid != NULL) {
        ULONG apid = 0xFFFFFFFFU;
        UINT8 owner = 0xFFU;
        if (NT_SUCCESS(ctx->SpmiIf.FindApid(
                ctx->SpmiIf.InterfaceHeader.Context,
                UKE_RTC_SID,
                UKE_RTC_PERIPH,
                &apid,
                &owner))) {
            ctx->Status.RtcApid = apid;
            ctx->Status.RtcOwner = (uke_u32)owner;
        }
    }

    WdfWaitLockAcquire(ctx->DataLock, NULL);
    status = UkeRtcRefreshLocked(ctx, TRUE);
    ctx->DiagStep = NT_SUCCESS(status) ? 2U : 99U;
    WdfWaitLockRelease(ctx->DataLock);

    UkeRtcPublishTelemetry(ctx);
    return status;
}

static NTSTATUS UkeRtcEvtReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_RTC_CTX ctx = UkeRtcGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->HasSpmiIf) {
        if (ctx->SpmiIf.InterfaceHeader.InterfaceDereference != NULL) {
            ctx->SpmiIf.InterfaceHeader.InterfaceDereference(ctx->SpmiIf.InterfaceHeader.Context);
        }
        RtlZeroMemory(&ctx->SpmiIf, sizeof(ctx->SpmiIf));
        ctx->HasSpmiIf = FALSE;
    }
    UkeRtcPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeRtcEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDFDEVICE device;
    PUKE_RTC_CTX ctx;
    UNICODE_STRING symLink;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = UkeRtcEvtPrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = UkeRtcEvtReleaseHardware;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_RTC_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeRtcGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->DiagStep = 1U;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->DataLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    qCfg.EvtIoDeviceControl = UkeRtcEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &qCfg, &attrs, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlInitUnicodeString(&symLink, L"\\DosDevices\\UkePmicRtc");
    (VOID)WdfDeviceCreateSymbolicLink(device, &symLink);

    UkeRtcPublishTelemetry(ctx);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;

    UkeRtcInitSvcPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&config, UkeRtcEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
