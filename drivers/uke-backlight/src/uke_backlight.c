// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <ntddvdeo.h>
#include <initguid.h>
#include <wmidata.h>
#pragma warning(pop)
#include "ktz8866_proto.h"

/* {9C7B2A10-4D3E-4B9A-8E11-55724B545A88} */
DEFINE_GUID(
    GUID_DEVINTERFACE_UKE_BACKLIGHT,
    0x9C7B2A10U, 0x4D3EU, 0x4B9AU, 0x8EU, 0x11U, 0x55U, 0x72U, 0x4BU, 0x54U, 0x5AU, 0x88U
);

/* Standard Windows GUID_DEVINTERFACE_BRIGHTNESS (dispmprt.h) */
DEFINE_GUID(
    GUID_UKE_DEVINTERFACE_BRIGHTNESS,
    0xFDE5BBA4U, 0xB3F9U, 0x46FBU, 0xBDU, 0xAAU, 0x07U, 0x28U, 0xCEU, 0x31U, 0x00U, 0xB4U
);

/* Standard Windows GUID_CONSOLE_DISPLAY_STATE (wdm.h: 0=Off, 1=On, 2=Dimmed) */
DEFINE_GUID(
    GUID_UKE_CONSOLE_DISPLAY_STATE,
    0x6FE69556U, 0x704AU, 0x47A0U, 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U
);

#define UKE_BKLT_POOL_TAG       'lbKU'
#define UKE_BKLT_REG_MAX_CHARS  191U
#define UKE_BKLT_SPB_TIMEOUT_MS 1500U

enum {
    UKE_BKLT_STEP_DRIVER_ENTRY    = 1,
    UKE_BKLT_STEP_DEVICE_ADD      = 2,
    UKE_BKLT_STEP_DEVICE_ADD_OK   = 3,
    UKE_BKLT_STEP_PREPARE_HW      = 4,
    UKE_BKLT_STEP_OPEN_SPB        = 5,
    UKE_BKLT_STEP_PREPARE_HW_OK   = 6,
    UKE_BKLT_STEP_D0_ENTRY        = 7,
    UKE_BKLT_STEP_D0_ENTRY_OK     = 8,
    UKE_BKLT_STEP_SELF_MANAGED_OK = 9
};

typedef struct _UKE_BKLT_CTX {
    WDFDEVICE      Device;
    WDFWAITLOCK    IoLock;
    WDFWORKITEM    ProbeWorkItem;
    WDFWORKITEM    PowerWorkItem;
    WDFWMIINSTANCE WmiEventInstance;
    PVOID          DisplayStateRegHandle;
    volatile LONG  DeviceReady;
    volatile LONG  PendingDisplayState;

    uke_u32       BusCount;
    LARGE_INTEGER ConnIds[KTZ8866_MAX_BUSES];
    WDFIOTARGET   SpbTargets[KTZ8866_MAX_BUSES];
    NTSTATUS      ConnOpenSt[KTZ8866_MAX_BUSES];

    BOOLEAN       ProbedOnce;
    BOOLEAN       EnablePowerSave;
    ULONG         BiasDisabledMask;
    BOOLEAN       BlEnabled;

    ULONG         DisplayState;
    ULONG         DisplayOffCount;
    ULONG         DisplayDimCount;
    ULONG         DisplayOnCount;

    uke_u16       UserRawLevel;
    uke_u8        UserPercent;
    uke_u16       CurrentRawLevel;
    uke_u8        CurrentPercent;
    uke_u8        SavedReg08[KTZ8866_MAX_BUSES];
    uke_u8        SavedReg09[KTZ8866_MAX_BUSES];
} UKE_BKLT_CTX, *PUKE_BKLT_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_BKLT_CTX, UkeBkltGetCtx);

static WCHAR g_UkeBkltSvcPathBuf[UKE_BKLT_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeBkltSvcPath = { 0, 0, NULL };

static VOID UkeBkltInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_BKLT_REG_MAX_CHARS) {
        return;
    }
    for (i = 0U; i < charCount; ++i) {
        g_UkeBkltSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeBkltSvcPathBuf[charCount] = L'\0';
    g_UkeBkltSvcPath.Buffer = g_UkeBkltSvcPathBuf;
    g_UkeBkltSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeBkltSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static VOID UkeBkltWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeBkltSvcPath.Length == 0 ||
        g_UkeBkltSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeBkltSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&uValName, ValueName);
        (void)ZwSetValueKey(paramsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static ULONG UkeBkltReadParamDword(_In_ PCWSTR ValueName, _In_ ULONG DefaultValue)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    UCHAR infoBuf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)infoBuf;
    ULONG resultLen = 0U;
    ULONG outVal = DefaultValue;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeBkltSvcPath.Length == 0 ||
        g_UkeBkltSvcPath.Buffer == NULL) {
        return DefaultValue;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeBkltSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&svcKey, KEY_READ, &oaSvc))) {
        return DefaultValue;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    if (NT_SUCCESS(ZwOpenKey(&paramsKey, KEY_READ, &oaParams))) {
        RtlInitUnicodeString(&uValName, ValueName);
        status = ZwQueryValueKey(paramsKey, &uValName, KeyValuePartialInformation, infoBuf, sizeof(infoBuf), &resultLen);
        if (NT_SUCCESS(status) && info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
            RtlCopyMemory(&outVal, info->Data, sizeof(ULONG));
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
    return outVal;
}

static VOID UkeBkltRecordStep(_In_ ULONG Step)
{
    UkeBkltWriteParamDword(L"DiagStep", Step);
}

static VOID UkeBkltRecordFailure(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    UkeBkltWriteParamDword(L"FailStep", Step);
    UkeBkltWriteParamDword(L"LastError", (ULONG)Status);
}

static VOID UkeBkltFormatResHubPath(_In_ LARGE_INTEGER ConnId, _Out_writes_(48) WCHAR *OutChars, _Out_ UNICODE_STRING *OutStr)
{
    static const WCHAR prefix[] = L"\\Device\\RESOURCE_HUB\\";
    static const WCHAR hexDigits[] = L"0123456789abcdef";
    UINT64 val = (UINT64)ConnId.QuadPart;
    ULONG prefixChars = (ULONG)(sizeof(prefix) / sizeof(WCHAR) - 1U);
    ULONG i;

    RtlCopyMemory(OutChars, prefix, prefixChars * sizeof(WCHAR));
    for (i = 0U; i < 16U; ++i) {
        ULONG shift = (15U - i) * 4U;
        OutChars[prefixChars + i] = hexDigits[(val >> shift) & 0xFULL];
    }
    OutChars[prefixChars + 16U] = L'\0';
    OutStr->Buffer = OutChars;
    OutStr->Length = (USHORT)((prefixChars + 16U) * sizeof(WCHAR));
    OutStr->MaximumLength = (USHORT)((prefixChars + 17U) * sizeof(WCHAR));
}

static NTSTATUS UkeBkltOpenResHubTarget(_In_ WDFDEVICE Device, _In_ LARGE_INTEGER ConnId, _Outptr_ WDFIOTARGET *OutTarget)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    *OutTarget = NULL;
    UkeBkltFormatResHubPath(ConnId, pathBuf, &pathStr);

    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, GENERIC_READ | GENERIC_WRITE);
    openParams.ShareAccess = 0;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    status = WdfIoTargetOpen(target, &openParams);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        return status;
    }

    *OutTarget = target;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeBkltEnsureTargetsOpen(_In_ WDFDEVICE Device, _Inout_ PUKE_BKLT_CTX Ctx)
{
    uke_u32 i;
    NTSTATUS firstOk = STATUS_DEVICE_CONFIGURATION_ERROR;

    for (i = 0U; i < Ctx->BusCount; ++i) {
        if (Ctx->SpbTargets[i] == NULL) {
            NTSTATUS st = UkeBkltOpenResHubTarget(Device, Ctx->ConnIds[i], &Ctx->SpbTargets[i]);
            Ctx->ConnOpenSt[i] = st;
            if (NT_SUCCESS(st)) {
                firstOk = STATUS_SUCCESS;
            }
        } else {
            firstOk = STATUS_SUCCESS;
        }
    }
    return firstOk;
}

static VOID UkeBkltCloseTargets(_Inout_ PUKE_BKLT_CTX Ctx)
{
    uke_u32 i;
    for (i = 0U; i < KTZ8866_MAX_BUSES; ++i) {
        if (Ctx->SpbTargets[i] != NULL) {
            WdfIoTargetClose(Ctx->SpbTargets[i]);
            WdfObjectDelete(Ctx->SpbTargets[i]);
            Ctx->SpbTargets[i] = NULL;
        }
    }
}

static VOID UkeBkltInitTimeoutOpts(_Out_ PWDF_REQUEST_SEND_OPTIONS Opts)
{
    WDF_REQUEST_SEND_OPTIONS_INIT(Opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(Opts, WDF_REL_TIMEOUT_IN_MS(UKE_BKLT_SPB_TIMEOUT_MS));
}

static BOOLEAN UkeBkltIsFatalBusStatus(_In_ NTSTATUS Status)
{
    return (Status == STATUS_IO_TIMEOUT ||
            Status == STATUS_CANCELLED ||
            Status == STATUS_DEVICE_NOT_CONNECTED ||
            Status == STATUS_NO_SUCH_DEVICE ||
            Status == STATUS_INVALID_DEVICE_STATE ||
            Status == STATUS_IO_DEVICE_ERROR);
}

/* Read one 8-bit KTZ8866 register using combined SPB sequence [W 1B reg, R 1B val]. */
static NTSTATUS UkeBkltReadReg(_In_ WDFIOTARGET Target, _In_ uke_u8 Reg, _Out_ uke_u8 *OutVal)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR regAddr = Reg;
    UCHAR rxVal = 0U;
    ULONG_PTR bytesDone = 0;
    NTSTATUS status;

    *OutVal = 0U;
    if (Target == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &regAddr, sizeof(regAddr));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, &rxVal, sizeof(rxVal));

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &seq, sizeof(seq));
    UkeBkltInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Target, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inDesc, NULL, &reqOpts, &bytesDone);
    if (NT_SUCCESS(status)) {
        *OutVal = rxVal;
    }
    return status;
}

/* Write one 8-bit KTZ8866 register via 2-byte I2C payload [reg, val]. */
static NTSTATUS UkeBkltWriteReg(_In_ WDFIOTARGET Target, _In_ uke_u8 Reg, _In_ uke_u8 Val)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR buf[2];
    ULONG_PTR written = 0;

    if (Target == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    buf[0] = Reg;
    buf[1] = Val;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, buf, sizeof(buf));
    UkeBkltInitTimeoutOpts(&reqOpts);
    return WdfIoTargetSendWriteSynchronously(Target, NULL, &writeDesc, NULL, &reqOpts, &written);
}

static NTSTATUS UkeBkltProbeBus(
    _In_ WDFIOTARGET Target,
    _Out_writes_(KTZ8866_PROBE_REG_LAST + 1U) uke_u8 *OutRegs,
    _Out_ ULONG *OutOkMask
)
{
    NTSTATUS firstErr = STATUS_SUCCESS;
    ULONG okMask = 0U;
    uke_u32 r;

    RtlZeroMemory(OutRegs, KTZ8866_PROBE_REG_LAST + 1U);
    for (r = KTZ8866_PROBE_REG_FIRST; r <= KTZ8866_PROBE_REG_LAST; ++r) {
        NTSTATUS st = UkeBkltReadReg(Target, (uke_u8)r, &OutRegs[r]);
        if (NT_SUCCESS(st)) {
            okMask |= (1UL << (r - KTZ8866_PROBE_REG_FIRST));
        } else {
            if (NT_SUCCESS(firstErr)) {
                firstErr = st;
            }
            if (UkeBkltIsFatalBusStatus(st)) {
                break;
            }
        }
    }
    *OutOkMask = okMask;
    return firstErr;
}

/* Non-destructively sample registers 0x02..0x15 on I2C0 and I2CA at startup without altering UEFI state. */
static VOID UkeBkltProbeAllBuses(_Inout_ PUKE_BKLT_CTX Ctx)
{
    uke_u8 regs0[KTZ8866_PROBE_REG_LAST + 1U];
    uke_u8 regs1[KTZ8866_PROBE_REG_LAST + 1U];
    ULONG mask0 = 0U;
    ULONG mask1 = 0U;
    NTSTATUS st0 = STATUS_NOT_FOUND;
    NTSTATUS st1 = STATUS_NOT_FOUND;

    if (Ctx->BusCount >= 1U && Ctx->SpbTargets[0] != NULL) {
        st0 = UkeBkltProbeBus(Ctx->SpbTargets[0], regs0, &mask0);
        if ((mask0 & (1UL << (KTZ8866_REG_BL_LSB - KTZ8866_PROBE_REG_FIRST))) != 0U &&
            (mask0 & (1UL << (KTZ8866_REG_BL_MSB - KTZ8866_PROBE_REG_FIRST))) != 0U) {
            Ctx->CurrentRawLevel = Ktz8866DecodeBrightness(regs0[KTZ8866_REG_BL_LSB], regs0[KTZ8866_REG_BL_MSB]);
            Ctx->CurrentPercent = Ktz8866RawToPercent(Ctx->CurrentRawLevel);
            Ctx->UserRawLevel = Ctx->CurrentRawLevel;
            Ctx->UserPercent = Ctx->CurrentPercent;
        }
        Ctx->SavedReg08[0] = regs0[KTZ8866_REG_BL_EN];
        Ctx->SavedReg09[0] = regs0[KTZ8866_REG_BL_PWR];
        Ctx->BlEnabled = ((regs0[KTZ8866_REG_BL_EN] & KTZ8866_BL_EN_MASK) != 0U) || (Ctx->CurrentRawLevel > 0U);

        UkeBkltWriteParamDword(L"BkltI2c0RegOkMask", mask0);
        UkeBkltWriteParamDword(L"BkltInitialRawLevel", (ULONG)Ctx->CurrentRawLevel);
        UkeBkltWriteParamDword(L"BkltInitialPercent", (ULONG)Ctx->CurrentPercent);
        UkeBkltWriteParamDword(L"BkltI2c0Reg02", regs0[KTZ8866_REG_CFG0]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg03", regs0[KTZ8866_REG_CFG1]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg04", regs0[KTZ8866_REG_BL_LSB]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg05", regs0[KTZ8866_REG_BL_MSB]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg08", regs0[KTZ8866_REG_BL_EN]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg09", regs0[KTZ8866_REG_BL_PWR]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg0C", regs0[KTZ8866_REG_PWM_CFG]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg0D", regs0[KTZ8866_REG_CFG2]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg0E", regs0[KTZ8866_REG_CFG3]);
        UkeBkltWriteParamDword(L"BkltI2c0Reg15", regs0[KTZ8866_REG_OPTION2]);
    }

    if (Ctx->BusCount >= 2U && Ctx->SpbTargets[1] != NULL) {
        st1 = UkeBkltProbeBus(Ctx->SpbTargets[1], regs1, &mask1);
        Ctx->SavedReg08[1] = regs1[KTZ8866_REG_BL_EN];
        Ctx->SavedReg09[1] = regs1[KTZ8866_REG_BL_PWR];

        UkeBkltWriteParamDword(L"BkltI2cARegOkMask", mask1);
        UkeBkltWriteParamDword(L"BkltI2cAReg04", regs1[KTZ8866_REG_BL_LSB]);
        UkeBkltWriteParamDword(L"BkltI2cAReg05", regs1[KTZ8866_REG_BL_MSB]);
        UkeBkltWriteParamDword(L"BkltI2cAReg08", regs1[KTZ8866_REG_BL_EN]);
        UkeBkltWriteParamDword(L"BkltI2cAReg09", regs1[KTZ8866_REG_BL_PWR]);
    }

    UkeBkltWriteParamDword(L"BkltI2c0ProbeStatus", (ULONG)st0);
    UkeBkltWriteParamDword(L"BkltI2cAProbeStatus", (ULONG)st1);
}

/* Apply raw 11-bit brightness and reg 0x08 enable state across all active KTZ8866 buses. */
static NTSTATUS UkeBkltApplyLevelLocked(_Inout_ PUKE_BKLT_CTX Ctx, _In_ uke_u16 RawLevel)
{
    uke_u16 clamped = (RawLevel > KTZ8866_MAX_RAW_LEVEL) ? KTZ8866_MAX_RAW_LEVEL : RawLevel;
    uke_u8 reg04 = 0U;
    uke_u8 reg05 = 0U;
    BOOLEAN wantOn = (clamped > 0U);
    NTSTATUS firstErr = STATUS_SUCCESS;
    BOOLEAN anyTarget = FALSE;
    BOOLEAN anyOk = FALSE;
    uke_u32 i;

    Ktz8866EncodeBrightness(clamped, &reg04, &reg05);

    for (i = 0U; i < Ctx->BusCount; ++i) {
        WDFIOTARGET target = Ctx->SpbTargets[i];
        NTSTATUS st;

        if (target == NULL) {
            continue;
        }
        anyTarget = TRUE;

        st = UkeBkltWriteReg(target, KTZ8866_REG_BL_LSB, reg04);
        if (!NT_SUCCESS(st)) {
            if (NT_SUCCESS(firstErr)) {
                firstErr = st;
            }
            continue;
        }
        st = UkeBkltWriteReg(target, KTZ8866_REG_BL_MSB, reg05);
        if (!NT_SUCCESS(st)) {
            if (NT_SUCCESS(firstErr)) {
                firstErr = st;
            }
            continue;
        }

        if (wantOn && (!Ctx->BlEnabled || (Ctx->SavedReg08[i] & KTZ8866_BL_EN_MASK) == 0U)) {
            uke_u8 enVal = 0U;
            Ktz8866ComputeEnableReg08(Ctx->SavedReg08[i], 1, &enVal);
            st = UkeBkltWriteReg(target, KTZ8866_REG_BL_EN, enVal);
            if (!NT_SUCCESS(st)) {
                if (NT_SUCCESS(firstErr)) {
                    firstErr = st;
                }
                continue;
            }
            Ctx->SavedReg08[i] = enVal;
        } else if (!wantOn) {
            uke_u8 offVal = 0U;
            Ktz8866ComputeEnableReg08(Ctx->SavedReg08[i], 0, &offVal);
            st = UkeBkltWriteReg(target, KTZ8866_REG_BL_EN, offVal);
            if (!NT_SUCCESS(st)) {
                if (NT_SUCCESS(firstErr)) {
                    firstErr = st;
                }
                continue;
            }
            Ctx->SavedReg08[i] = offVal;
        }
        anyOk = TRUE;
    }

    if (!anyTarget) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (anyOk) {
        Ctx->CurrentRawLevel = clamped;
        Ctx->CurrentPercent = Ktz8866RawToPercent(clamped);
        Ctx->BlEnabled = wantOn;
        return STATUS_SUCCESS;
    }
    return firstErr;
}

static NTSTATUS UkeBkltTogglePowerReg09Locked(_Inout_ PUKE_BKLT_CTX Ctx, _In_ BOOLEAN Enable)
{
    NTSTATUS status = STATUS_SUCCESS;
    for (ULONG i = 0U; i < Ctx->BusCount; ++i) {
        WDFIOTARGET target = Ctx->SpbTargets[i];
        ULONG bit = 1UL << i;
        uke_u8 value;
        NTSTATUS st;

        if (Enable) {
            if ((Ctx->BiasDisabledMask & bit) == 0U) {
                continue;
            }
            value = Ctx->SavedReg09[i];
        } else {
            if (target == NULL || (Ctx->SavedReg08[i] & KTZ8866_BL_EN_MASK) != 0U ||
                (Ctx->SavedReg09[i] & KTZ8866_BL_PWR_MASK) == 0U) {
                continue;
            }
            Ktz8866ComputePowerReg09(Ctx->SavedReg09[i], 0, &value);
            /* Restore also after a timed-out write, which might have reached the chip. */
            Ctx->BiasDisabledMask |= bit;
        }
        st = target != NULL ? UkeBkltWriteReg(target, KTZ8866_REG_BL_PWR, value) : STATUS_DEVICE_NOT_CONNECTED;
        if (!NT_SUCCESS(st)) {
            status = st;
        } else if (Enable) {
            Ctx->BiasDisabledMask &= ~bit;
        }
    }
    return status;
}

static VOID UkeBkltFireBrightnessEvent(_In_ PUKE_BKLT_CTX Ctx, _In_ uke_u8 Percent)
{
    if (Ctx->WmiEventInstance != NULL) {
        WmiMonitorBrightnessEvent ev;
        ev.Brightness = Percent;
        (void)WdfWmiInstanceFireEvent(Ctx->WmiEventInstance, sizeof(ev), &ev);
    }
}

static NTSTATUS UkeBkltSetPercentSync(_Inout_ PUKE_BKLT_CTX Ctx, _In_ uke_u8 Percent)
{
    uke_u8 clampedPct = (Percent > 100U) ? 100U : Percent;
    uke_u16 targetRaw = Ktz8866PercentToRaw(clampedPct);
    uke_u16 effectiveRaw;
    uke_u8 appliedPct;
    NTSTATUS status;

    WdfWaitLockAcquire(Ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        WdfWaitLockRelease(Ctx->IoLock);
        return STATUS_DEVICE_POWERED_OFF;
    }
    if (!Ctx->ProbedOnce) {
        UkeBkltProbeAllBuses(Ctx);
        Ctx->ProbedOnce = TRUE;
    }
    Ctx->UserRawLevel = targetRaw;
    Ctx->UserPercent = clampedPct;
    effectiveRaw = Ktz8866ComputeDisplayTargetLevel(Ctx->UserRawLevel, Ctx->DisplayState);
    if (Ctx->DisplayState == KTZ8866_DISPLAY_OFF) {
        /* Keep LEDs off while display is blanked; UserRawLevel will be restored on wake. */
        status = STATUS_SUCCESS;
    } else {
        status = UkeBkltApplyLevelLocked(Ctx, effectiveRaw);
    }
    appliedPct = Ctx->UserPercent;
    WdfWaitLockRelease(Ctx->IoLock);

    UkeBkltWriteParamDword(L"BkltLastSetPercent", (ULONG)clampedPct);
    UkeBkltWriteParamDword(L"BkltLastSetRawLevel", (ULONG)targetRaw);
    UkeBkltWriteParamDword(L"BkltLastSetStatus", (ULONG)status);
    if (NT_SUCCESS(status)) {
        UkeBkltFireBrightnessEvent(Ctx, appliedPct);
    }
    return status;
}

static NTSTATUS EvtWmiQueryBrightness(
    _In_ WDFWMIINSTANCE WmiInstance,
    _In_ ULONG OutBufferSize,
    _Out_writes_bytes_to_(OutBufferSize, *BufferUsed) PVOID OutBuffer,
    _Out_ PULONG BufferUsed
)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(WdfWmiInstanceGetDevice(WmiInstance));
    ULONG needed = (ULONG)(FIELD_OFFSET(WmiMonitorBrightness, Level) + KTZ8866_SUPPORTED_LEVEL_COUNT);
    PWmiMonitorBrightness out;
    uke_u8 reg04 = 0U;
    uke_u8 reg05 = 0U;
    uke_u8 pct;
    uke_u32 levelCount = 0U;

    *BufferUsed = 0U;
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return STATUS_DEVICE_POWERED_OFF;
    }
    if (OutBufferSize < needed) {
        *BufferUsed = needed;
        return STATUS_BUFFER_TOO_SMALL;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        WdfWaitLockRelease(ctx->IoLock);
        return STATUS_DEVICE_POWERED_OFF;
    }
    if (!ctx->ProbedOnce) {
        UkeBkltProbeAllBuses(ctx);
        ctx->ProbedOnce = TRUE;
    }
    if (ctx->DisplayState == KTZ8866_DISPLAY_ON &&
        ctx->BusCount >= 1U && ctx->SpbTargets[0] != NULL &&
        NT_SUCCESS(UkeBkltReadReg(ctx->SpbTargets[0], KTZ8866_REG_BL_LSB, &reg04)) &&
        NT_SUCCESS(UkeBkltReadReg(ctx->SpbTargets[0], KTZ8866_REG_BL_MSB, &reg05))) {
        ctx->CurrentRawLevel = Ktz8866DecodeBrightness(reg04, reg05);
        ctx->CurrentPercent = Ktz8866RawToPercent(ctx->CurrentRawLevel);
        ctx->UserRawLevel = ctx->CurrentRawLevel;
        ctx->UserPercent = ctx->CurrentPercent;
    }
    pct = ctx->UserPercent;
    WdfWaitLockRelease(ctx->IoLock);

    RtlZeroMemory(OutBuffer, needed);
    out = (PWmiMonitorBrightness)OutBuffer;
    out->CurrentBrightness = pct;
    out->Levels = KTZ8866_SUPPORTED_LEVEL_COUNT;
    (void)Ktz8866BuildSupportedLevels(out->Level, KTZ8866_SUPPORTED_LEVEL_COUNT, &levelCount);
    *BufferUsed = needed;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtWmiQueryBrightnessMethods(
    _In_ WDFWMIINSTANCE WmiInstance,
    _In_ ULONG OutBufferSize,
    _Out_writes_bytes_to_(OutBufferSize, *BufferUsed) PVOID OutBuffer,
    _Out_ PULONG BufferUsed
)
{
    UNREFERENCED_PARAMETER(WmiInstance);
    UNREFERENCED_PARAMETER(OutBufferSize);
    UNREFERENCED_PARAMETER(OutBuffer);
    *BufferUsed = 0U;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtWmiExecuteBrightnessMethod(
    _In_ WDFWMIINSTANCE WmiInstance,
    _In_ ULONG MethodId,
    _In_ ULONG InBufferSize,
    _In_ ULONG OutBufferSize,
    _Inout_updates_bytes_to_(InBufferSize, *BufferUsed) PVOID Buffer,
    _Out_ PULONG BufferUsed
)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(WdfWmiInstanceGetDevice(WmiInstance));

    UNREFERENCED_PARAMETER(OutBufferSize);
    *BufferUsed = 0U;
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return STATUS_DEVICE_POWERED_OFF;
    }

    switch (MethodId) {
    case WmiSetBrightness:
        if (Buffer == NULL || InBufferSize < WmiSetBrightness_IN_SIZE) {
            return STATUS_INVALID_PARAMETER;
        }
        return UkeBkltSetPercentSync(ctx, ((PWmiSetBrightness_IN)Buffer)->Brightness);

    case WmiRevertToPolicyBrightness:
    case WmiSetALSBrightnessState:
        return STATUS_SUCCESS;

    case WmiSetALSBrightness:
        if (Buffer == NULL || InBufferSize < WmiSetALSBrightness_IN_SIZE) {
            return STATUS_INVALID_PARAMETER;
        }
        return UkeBkltSetPercentSync(ctx, ((PWmiSetALSBrightness_IN)Buffer)->Brightness);

    default:
        return STATUS_WMI_ITEMID_NOT_FOUND;
    }
}

static NTSTATUS UkeBkltRegisterWmi(_In_ WDFDEVICE Device, _Inout_ PUKE_BKLT_CTX Ctx)
{
    WDF_WMI_PROVIDER_CONFIG provCfg;
    WDF_WMI_INSTANCE_CONFIG instCfg;
    NTSTATUS status;

    /* 1. WmiMonitorBrightness */
    WDF_WMI_PROVIDER_CONFIG_INIT(&provCfg, &WmiMonitorBrightness_GUID);
    provCfg.MinInstanceBufferSize = (ULONG)(FIELD_OFFSET(WmiMonitorBrightness, Level) + KTZ8866_SUPPORTED_LEVEL_COUNT);
    WDF_WMI_INSTANCE_CONFIG_INIT_PROVIDER_CONFIG(&instCfg, &provCfg);
    instCfg.Register = TRUE;
    instCfg.EvtWmiInstanceQueryInstance = EvtWmiQueryBrightness;
    status = WdfWmiInstanceCreate(Device, &instCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    UkeBkltWriteParamDword(L"BkltWmiBrightRegSt", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 2. WmiMonitorBrightnessMethods */
    WDF_WMI_PROVIDER_CONFIG_INIT(&provCfg, &WmiMonitorBrightnessMethods_GUID);
    provCfg.MinInstanceBufferSize = 0U;
    WDF_WMI_INSTANCE_CONFIG_INIT_PROVIDER_CONFIG(&instCfg, &provCfg);
    instCfg.Register = TRUE;
    instCfg.EvtWmiInstanceQueryInstance = EvtWmiQueryBrightnessMethods;
    instCfg.EvtWmiInstanceExecuteMethod = EvtWmiExecuteBrightnessMethod;
    status = WdfWmiInstanceCreate(Device, &instCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    UkeBkltWriteParamDword(L"BkltWmiMethodsRegSt", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* 3. WmiMonitorBrightnessEvent */
    WDF_WMI_PROVIDER_CONFIG_INIT(&provCfg, &WmiMonitorBrightnessEvent_GUID);
    provCfg.Flags = WdfWmiProviderEventOnly;
    provCfg.MinInstanceBufferSize = sizeof(WmiMonitorBrightnessEvent);
    WDF_WMI_INSTANCE_CONFIG_INIT_PROVIDER_CONFIG(&instCfg, &provCfg);
    instCfg.Register = TRUE;
    status = WdfWmiInstanceCreate(Device, &instCfg, WDF_NO_OBJECT_ATTRIBUTES, &Ctx->WmiEventInstance);
    UkeBkltWriteParamDword(L"BkltWmiEventRegSt", (ULONG)status);
    return status;
}

static VOID EvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR info = 0;

    UNREFERENCED_PARAMETER(InputBufferLength);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_DEVICE_POWERED_OFF, 0);
        return;
    }

    switch (IoControlCode) {
    case IOCTL_VIDEO_QUERY_SUPPORTED_BRIGHTNESS:
    {
        PUCHAR outBuf = NULL;
        size_t outLen = 0;
        uke_u32 needed = 0U;

        if (OutputBufferLength < KTZ8866_SUPPORTED_LEVEL_COUNT) {
            status = STATUS_BUFFER_TOO_SMALL;
            info = KTZ8866_SUPPORTED_LEVEL_COUNT;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, KTZ8866_SUPPORTED_LEVEL_COUNT, (PVOID *)&outBuf, &outLen);
        if (NT_SUCCESS(status)) {
            (void)Ktz8866BuildSupportedLevels(outBuf, (uke_u32)outLen, &needed);
            info = needed;
        }
        break;
    }

    case IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS:
    {
        PDISPLAY_BRIGHTNESS outDb = NULL;
        uke_u8 reg04 = 0U;
        uke_u8 reg05 = 0U;
        uke_u8 pct;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(DISPLAY_BRIGHTNESS), (PVOID *)&outDb, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }

        WdfWaitLockAcquire(ctx->IoLock, NULL);
        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
            WdfWaitLockRelease(ctx->IoLock);
            status = STATUS_DEVICE_POWERED_OFF;
            break;
        }
        if (!ctx->ProbedOnce) {
            UkeBkltProbeAllBuses(ctx);
            ctx->ProbedOnce = TRUE;
        }
        if (ctx->DisplayState == KTZ8866_DISPLAY_ON &&
            ctx->BusCount >= 1U && ctx->SpbTargets[0] != NULL &&
            NT_SUCCESS(UkeBkltReadReg(ctx->SpbTargets[0], KTZ8866_REG_BL_LSB, &reg04)) &&
            NT_SUCCESS(UkeBkltReadReg(ctx->SpbTargets[0], KTZ8866_REG_BL_MSB, &reg05))) {
            ctx->CurrentRawLevel = Ktz8866DecodeBrightness(reg04, reg05);
            ctx->CurrentPercent = Ktz8866RawToPercent(ctx->CurrentRawLevel);
            ctx->UserRawLevel = ctx->CurrentRawLevel;
            ctx->UserPercent = ctx->CurrentPercent;
        }
        pct = ctx->UserPercent;
        WdfWaitLockRelease(ctx->IoLock);

        outDb->ucDisplayPolicy = DISPLAYPOLICY_BOTH;
        outDb->ucACBrightness = pct;
        outDb->ucDCBrightness = pct;
        info = sizeof(DISPLAY_BRIGHTNESS);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS:
    {
        PDISPLAY_BRIGHTNESS inDb = NULL;
        uke_u8 targetPct;

        status = WdfRequestRetrieveInputBuffer(Request, sizeof(DISPLAY_BRIGHTNESS), (PVOID *)&inDb, NULL);
        if (!NT_SUCCESS(status)) {
            break;
        }
        if ((inDb->ucDisplayPolicy & DISPLAYPOLICY_AC) != 0U) {
            targetPct = inDb->ucACBrightness;
        } else if ((inDb->ucDisplayPolicy & DISPLAYPOLICY_DC) != 0U) {
            targetPct = inDb->ucDCBrightness;
        } else {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (targetPct > 100U) {
            targetPct = 100U;
        }
        status = UkeBkltSetPercentSync(ctx, targetPct);
        info = 0;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, info);
}

static VOID EvtProbeWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(WdfWorkItemGetParentObject(WorkItem));

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 && !ctx->ProbedOnce) {
        UkeBkltProbeAllBuses(ctx);
        ctx->ProbedOnce = TRUE;
    }
    WdfWaitLockRelease(ctx->IoLock);
}

/*
 * Apply GUID_CONSOLE_DISPLAY_STATE transitions (0=Off, 1=On, 2=Dimmed) at PASSIVE_LEVEL.
 * Only modulates KTZ8866 LED brightness + BL_EN (reg 0x04/0x05/0x08); never disables
 * reg 0x09 VPOS/VNEG LCD bias rails so BasicDisplay resumes cleanly without DSI re-init.
 */
static VOID EvtPowerWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(WdfWorkItemGetParentObject(WorkItem));
    ULONG appliedState = KTZ8866_DISPLAY_ON;
    uke_u16 appliedRaw = 0U;
    NTSTATUS status = STATUS_SUCCESS;
    BOOLEAN didApply = FALSE;
    ULONG offCnt = 0U;
    ULONG dimCnt = 0U;
    ULONG onCnt = 0U;
    ULONG iter;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    for (iter = 0U; iter < 4U; ++iter) {
        ULONG targetState;
        uke_u16 targetRaw;

        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
            break;
        }
        if (!ctx->ProbedOnce) {
            UkeBkltProbeAllBuses(ctx);
            ctx->ProbedOnce = TRUE;
        }

        targetState = (ULONG)InterlockedCompareExchange(&ctx->PendingDisplayState, 0, 0);
        if (targetState == ctx->DisplayState) {
            break;
        }

        ctx->DisplayState = targetState;
        if (targetState == KTZ8866_DISPLAY_OFF) {
            ctx->DisplayOffCount++;
        } else if (targetState == KTZ8866_DISPLAY_DIM) {
            ctx->DisplayDimCount++;
        } else {
            ctx->DisplayOnCount++;
        }

        targetRaw = Ktz8866ComputeDisplayTargetLevel(ctx->UserRawLevel, targetState);
        status = UkeBkltApplyLevelLocked(ctx, targetRaw);
        appliedState = targetState;
        appliedRaw = targetRaw;
        offCnt = ctx->DisplayOffCount;
        dimCnt = ctx->DisplayDimCount;
        onCnt = ctx->DisplayOnCount;
        didApply = TRUE;
    }
    BOOLEAN stillDirty = (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
                          (ULONG)InterlockedCompareExchange(&ctx->PendingDisplayState, 0, 0) != ctx->DisplayState);
    WdfWaitLockRelease(ctx->IoLock);

    if (stillDirty && ctx->PowerWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PowerWorkItem);
    }

    if (didApply) {
        UkeBkltWriteParamDword(L"BkltDisplayState", appliedState);
        UkeBkltWriteParamDword(L"BkltDisplayOffCount", offCnt);
        UkeBkltWriteParamDword(L"BkltDisplayDimCount", dimCnt);
        UkeBkltWriteParamDword(L"BkltDisplayOnCount", onCnt);
        UkeBkltWriteParamDword(L"BkltAppliedRawLevel", (ULONG)appliedRaw);
        UkeBkltWriteParamDword(L"BkltDisplayApplyStatus", (ULONG)status);
    }
}

static NTSTATUS EvtDisplayStateCallback(
    _In_ LPCGUID SettingGuid,
    _In_reads_bytes_(ValueLength) PVOID Value,
    _In_ ULONG ValueLength,
    _Inout_opt_ PVOID Context
)
{
    PUKE_BKLT_CTX ctx = (PUKE_BKLT_CTX)Context;
    ULONG newState;

    if (ctx == NULL || SettingGuid == NULL || Value == NULL || ValueLength < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!IsEqualGUID(SettingGuid, &GUID_UKE_CONSOLE_DISPLAY_STATE)) {
        return STATUS_SUCCESS;
    }

    newState = *(const ULONG *)Value;
    if (newState > KTZ8866_DISPLAY_DIM) {
        newState = KTZ8866_DISPLAY_ON;
    }

    InterlockedExchange(&ctx->PendingDisplayState, (LONG)newState);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 && ctx->PowerWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PowerWorkItem);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(Device);
    ULONG i;
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UkeBkltRecordStep(UKE_BKLT_STEP_PREPARE_HW);

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    UkeBkltCloseTargets(ctx);
    ctx->BusCount = 0U;
    ctx->ConnOpenSt[0] = STATUS_NOT_FOUND;
    ctx->ConnOpenSt[1] = STATUS_NOT_FOUND;
    WdfWaitLockRelease(ctx->IoLock);

    ctx->EnablePowerSave = (UkeBkltReadParamDword(L"EnablePowerSave", 0U) != 0U);
    UkeBkltWriteParamDword(L"BkltEnablePowerSave", ctx->EnablePowerSave ? 1UL : 0UL);

    for (i = 0U; i < count && ctx->BusCount < KTZ8866_MAX_BUSES; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            ctx->ConnIds[ctx->BusCount].LowPart = desc->u.Connection.IdLowPart;
            ctx->ConnIds[ctx->BusCount].HighPart = desc->u.Connection.IdHighPart;
            ctx->BusCount++;
        }
    }

    UkeBkltWriteParamDword(L"BkltBusCount", ctx->BusCount);
    if (ctx->BusCount == 0U) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_PREPARE_HW, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    UkeBkltRecordStep(UKE_BKLT_STEP_OPEN_SPB);
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    status = UkeBkltEnsureTargetsOpen(Device, ctx);
    WdfWaitLockRelease(ctx->IoLock);
    UkeBkltWriteParamDword(L"BkltConnOpenSt0", (ULONG)ctx->ConnOpenSt[0]);
    if (ctx->BusCount >= 2U) {
        UkeBkltWriteParamDword(L"BkltConnOpenSt1", (ULONG)ctx->ConnOpenSt[1]);
    }
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_OPEN_SPB, status);
        return status;
    }

    if (ctx->DisplayStateRegHandle == NULL) {
        NTSTATUS regSt = PoRegisterPowerSettingCallback(
            WdfDeviceWdmGetDeviceObject(Device),
            &GUID_UKE_CONSOLE_DISPLAY_STATE,
            EvtDisplayStateCallback,
            ctx,
            &ctx->DisplayStateRegHandle
        );
        UkeBkltWriteParamDword(L"BkltDisplayRegStatus", (ULONG)regSt);
    }

    UkeBkltRecordStep(UKE_BKLT_STEP_PREPARE_HW_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayStateRegHandle != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayStateRegHandle);
        ctx->DisplayStateRegHandle = NULL;
    }

    InterlockedExchange(&ctx->DeviceReady, 0);
    if (ctx->PowerWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PowerWorkItem);
    }
    if (ctx->ProbeWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ProbeWorkItem);
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    (void)UkeBkltTogglePowerReg09Locked(ctx, TRUE);
    UkeBkltCloseTargets(ctx);
    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(Device);
    NTSTATUS status;
    BOOLEAN needProbe = FALSE;
    BOOLEAN needPowerSync = FALSE;

    UkeBkltRecordStep(UKE_BKLT_STEP_D0_ENTRY);

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    status = UkeBkltEnsureTargetsOpen(Device, ctx);
    if (NT_SUCCESS(status)) {
        needProbe = (!ctx->ProbedOnce);
        if (ctx->BiasDisabledMask != 0U) {
            status = UkeBkltTogglePowerReg09Locked(ctx, TRUE);
        }
        if (NT_SUCCESS(status) && ctx->ProbedOnce && PreviousState != WdfPowerDeviceD0) {
            ULONG pendingState = (ULONG)InterlockedCompareExchange(&ctx->PendingDisplayState, 0, 0);
            ctx->BlEnabled = FALSE;
            (void)UkeBkltApplyLevelLocked(ctx,
                Ktz8866ComputeDisplayTargetLevel(ctx->UserRawLevel, pendingState));
        }
        needPowerSync = ((ULONG)InterlockedCompareExchange(&ctx->PendingDisplayState, 0, 0) != ctx->DisplayState);
    }
    WdfWaitLockRelease(ctx->IoLock);

    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_D0_ENTRY, status);
        return status;
    }

    InterlockedExchange(&ctx->DeviceReady, 1);
    if (needProbe && ctx->ProbeWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ProbeWorkItem);
    }
    if (needPowerSync && ctx->PowerWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->PowerWorkItem);
    }

    UkeBkltRecordStep(UKE_BKLT_STEP_D0_ENTRY_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_BKLT_CTX ctx = UkeBkltGetCtx(Device);

    InterlockedExchange(&ctx->DeviceReady, 0);
    if (ctx->PowerWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PowerWorkItem);
    }
    if (ctx->ProbeWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ProbeWorkItem);
    }

    /* Drain the SPB section of any request admitted before DeviceReady cleared. */
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    /* Bias gating remains a device-D3 experiment. Console Off alone uses LED gating. */
    if (ctx->EnablePowerSave && TargetState == WdfPowerDeviceD3 && ctx->ProbedOnce &&
        InterlockedCompareExchange(&ctx->PendingDisplayState, 0, 0) == KTZ8866_DISPLAY_OFF) {
        (void)UkeBkltApplyLevelLocked(ctx, 0U);
        (void)UkeBkltTogglePowerReg09Locked(ctx, FALSE);
    }
    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceSelfManagedIoInit(_In_ WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);

    UkeBkltWriteParamDword(L"FailStep", 0U);
    UkeBkltWriteParamDword(L"LastError", 0U);
    UkeBkltRecordStep(UKE_BKLT_STEP_SELF_MANAGED_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    WDFDEVICE device;
    PUKE_BKLT_CTX ctx;
    DECLARE_CONST_UNICODE_STRING(symLink, L"\\DosDevices\\UkeBacklight");

    UNREFERENCED_PARAMETER(Driver);
    UkeBkltRecordStep(UKE_BKLT_STEP_DEVICE_ADD);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpCfg.EvtDeviceSelfManagedIoInit = EvtDeviceSelfManagedIoInit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_BKLT_CTX);
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
        return status;
    }

    ctx = UkeBkltGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->DisplayState = KTZ8866_DISPLAY_ON;
    ctx->PendingDisplayState = (LONG)KTZ8866_DISPLAY_ON;
    ctx->ConnOpenSt[0] = STATUS_NOT_FOUND;
    ctx->ConnOpenSt[1] = STATUS_NOT_FOUND;

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfWaitLockCreate(&lockAttrs, &ctx->IoLock);
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
        return status;
    }

    {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtProbeWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->ProbeWorkItem);
        if (!NT_SUCCESS(status)) {
            UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    {
        WDF_WORKITEM_CONFIG pwrWiCfg;
        WDF_OBJECT_ATTRIBUTES pwrWiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&pwrWiCfg, EvtPowerWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&pwrWiAttrs);
        pwrWiAttrs.ParentObject = device;
        status = WdfWorkItemCreate(&pwrWiCfg, &pwrWiAttrs, &ctx->PowerWorkItem);
        if (!NT_SUCCESS(status)) {
            UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchSequential);
    /* A display power-down request must complete even if this device is in D3. */
    qCfg.PowerManaged = WdfFalse;
    qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    {
        WDF_OBJECT_ATTRIBUTES qAttrs;
        WDF_OBJECT_ATTRIBUTES_INIT(&qAttrs);
        qAttrs.ExecutionLevel = WdfExecutionLevelPassive;
        status = WdfIoQueueCreate(device, &qCfg, &qAttrs, NULL);
    }
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
        return status;
    }

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_BACKLIGHT, NULL);
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_DEVICE_ADD, status);
        return status;
    }

    (void)WdfDeviceCreateDeviceInterface(device, &GUID_UKE_DEVINTERFACE_BRIGHTNESS, NULL);
    (void)UkeBkltRegisterWmi(device, ctx);

    (void)WdfDeviceCreateSymbolicLink(device, &symLink);
    UkeBkltRecordStep(UKE_BKLT_STEP_DEVICE_ADD_OK);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UkeBkltInitTelemetryPath(RegistryPath);
    UkeBkltWriteParamDword(L"FailStep", 0U);
    UkeBkltWriteParamDword(L"LastError", 0U);
    UkeBkltRecordStep(UKE_BKLT_STEP_DRIVER_ENTRY);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UkeBkltRecordFailure(UKE_BKLT_STEP_DRIVER_ENTRY, status);
    }
    return status;
}
