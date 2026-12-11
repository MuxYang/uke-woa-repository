// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
#include <initguid.h>
#include <wdmguid.h>
#pragma warning(pop)

#include "uke_usb_phy_hw.h"
#include "uke_usb_phy_ioctl.h"
#include "../../uke-adsp/src/uke_adsp_idle.h"
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier3_km/uke_km_spmi_client.h"

/* {554B4502-5553-4250-0000-000000000006} */
static const GUID GUID_UKE_ARB_CLIENT_USB = {
    0x554B4502U, 0x5553U, 0x4250U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x06U }
};

/* {3ABF6F2D-71C4-462A-8A92-1E6861E6AF27} = GUID_DEVINTERFACE_USB_HOST_CONTROLLER */
static const GUID GUID_UKE_USB_HOST_CONTROLLER = {
    0x3ABF6F2DU, 0x71C4U, 0x462AU, { 0x8AU, 0x92U, 0x1EU, 0x68U, 0x61U, 0xE6U, 0xAFU, 0x27U }
};

static const GUID kConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u}
};

#define UKE_USB_PHY_POOL_TAG        'puKU'
#define UKE_USB_PHY_REG_MAX_CHARS   191U
#define UKE_USB_PHY_SPB_TIMEOUT_MS  1500U
#define UKE_USB_PHY_GPIO_TIMEOUT_MS 1000U
#define UKE_USB_DWC3_GUARD_PERIOD_MS 2000U
#define UKE_USB_TYPEC_POLL_MS       1000U


#define UKE_USB_TYPEC_DISPLAY_OFF_MS 5000U

enum {
    UKE_USB_STEP_DRIVER_ENTRY    = 1,
    UKE_USB_STEP_DEVICE_ADD      = 2,
    UKE_USB_STEP_DEVICE_ADD_OK   = 3,
    UKE_USB_STEP_PREPARE_HW      = 4,
    UKE_USB_STEP_PREPARE_HW_OK   = 5,
    UKE_USB_STEP_D0_ENTRY_OK     = 6,
    UKE_USB_STEP_SELF_MANAGED_OK = 7,
    UKE_USB_STEP_BRINGUP_DONE    = 8
};

typedef struct _UKE_USB_PHY_CTX {
    WDFDEVICE          Device;
    WDFWAITLOCK        IoLock;
    WDFWORKITEM        BringupWorkItem;
    WDFWORKITEM        GuardWorkItem;
    WDFWORKITEM        TypecWorkItem;
    WDFTIMER           GuardTimer;
    WDFTIMER           TypecTimer;
    PVOID              DisplayRegistration;
    PCALLBACK_OBJECT   PmicNotification;
    PVOID              PmicNotificationRegistration;
    BOOLEAN            DisplayOff;
    PVOID              UsbHostNotifyHandle;
    volatile LONG      DeviceReady;
    volatile LONG      PendingPnpReapply;
    volatile LONG      UsbHostPnpEvents;

    volatile ULONG    *GccPrimPage;
    volatile ULONG    *Dwc3CorePage;
    volatile ULONG    *QscratchPage;
    volatile ULONG    *QmpPhyPage;
    volatile ULONG    *TcsrClkRefPage;
    volatile ULONG    *TlmmGpio122Page;
    volatile ULONG    *HsphyPage;
    volatile ULONG    *EudEnablePage;
    volatile ULONG    *EudDetectPage;
    volatile ULONG    *XhciCapPage;
    volatile ULONG    *GicdPage;
    UKE_SPMI_CLIENT_SESSION TypecSpmi;
    BOOLEAN            InitialGrxLogged;
    ULONG              Dwc3GrxThrCfgInitial;
    ULONG              Dwc3GrxThrCfgCurrent;
    ULONG              Dwc3LastBeforeGrxThrCfg;
    ULONG              Dwc3LastBeforeGctl;
    ULONG              Dwc3LastBeforeGusb2PhyCfg;
    ULONG              Dwc3LastBeforeGusb3PipeCtl;
    ULONG              Dwc3DriftFixCount;
    ULONG              Dwc3LastDriftMask;
    ULONG              Dwc3ClockOffSkipCount;
    ULONG              GccUsb39004Last;
    ULONG              GccUsb3900CLast;
    ULONG              TypecOrientSwitchCount;
    ULONG              TypecLastMiscSts;
    ULONG              TypecPollSkipCount;
    ULONG              XhciIrqHealCount;
    ULONG              XhciIrqHealClearedCount;
    ULONG              XhciIrqLastBeforeSts;
    ULONG              XhciIrqLastAfterSts;
    ULONG              XhciIrqLastRouterLo;

    BOOLEAN            HasI2cConn;
    LARGE_INTEGER      I2cConnId;
    WDFIOTARGET        I2cTarget;
    NTSTATUS           I2cOpenStatus;

    BOOLEAN            HasResetGpio;
    LARGE_INTEGER      ResetGpioConnId;
    WDFIOTARGET        ResetGpioTarget;
    NTSTATUS           ResetGpioOpenStatus;

    uke_u8             WcdCurrentPage;
    BOOLEAN            WcdPageValid;
    BOOLEAN            DpAltModeActive;
    ULONG              DpAuxSetCount;
    ULONG              DpAuxLastLane;
    ULONG              DpAuxLast407;

    UKE_ARB_CLIENT_SESSION Arb;
    UKE_ARB_SMMU_HANDLE    SmmuHandle;

    UKE_USB_PHY_STATUS Status;
} UKE_USB_PHY_CTX, *PUKE_USB_PHY_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_USB_PHY_CTX, UkeUsbPhyGetCtx);

static WCHAR g_UkeUsbSvcPathBuf[UKE_USB_PHY_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeUsbSvcPath = { 0, 0, NULL };

static VOID UkeUsbBarrier(VOID)
{
#if defined(_M_ARM64)
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
}

static VOID UkeUsbSleepMs(_In_ ULONG Millis)
{
    LARGE_INTEGER interval;
    if (Millis == 0U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        KeStallExecutionProcessor(Millis * 1000U);
        return;
    }
    interval.QuadPart = -((LONGLONG)Millis * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID UkeUsbInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_USB_PHY_REG_MAX_CHARS) {
        return;
    }
    for (i = 0U; i < charCount; ++i) {
        g_UkeUsbSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeUsbSvcPathBuf[charCount] = L'\0';
    g_UkeUsbSvcPath.Buffer = g_UkeUsbSvcPathBuf;
    g_UkeUsbSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeUsbSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static VOID UkeUsbWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeUsbSvcPath.Length == 0 ||
        g_UkeUsbSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeUsbSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        HANDLE diagKey = NULL;
        UNICODE_STRING diagSubkey;
        OBJECT_ATTRIBUTES oaDiag;
        RtlInitUnicodeString(&diagSubkey, L"Diag");
        InitializeObjectAttributes(&oaDiag, &diagSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
        status = ZwCreateKey(&diagKey, KEY_SET_VALUE, &oaDiag, 0, NULL, REG_OPTION_VOLATILE, NULL);
        if (NT_SUCCESS(status)) {
            RtlInitUnicodeString(&uValName, ValueName);
            (void)ZwSetValueKey(diagKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
            ZwClose(diagKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeUsbWriteParamAsciiAsSz(_In_ PCWSTR ValueName, _In_reads_(Len) const CHAR *Ascii, _In_ ULONG Len)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    WCHAR wbuf[1025];
    ULONG i, n = (Len > 1024U) ? 1024U : Len;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeUsbSvcPath.Length == 0 ||
        g_UkeUsbSvcPath.Buffer == NULL) {
        return;
    }
    for (i = 0U; i < n; ++i) {
        UCHAR c = (UCHAR)Ascii[i];
        wbuf[i] = (c >= 0x20U && c < 0x7FU) ? (WCHAR)c : ((c == '\n' || c == '\r') ? L'|' : L' ');
    }
    wbuf[n] = L'\0';

    InitializeObjectAttributes(&oaSvc, &g_UkeUsbSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }
    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        HANDLE diagKey = NULL;
        UNICODE_STRING diagSubkey;
        OBJECT_ATTRIBUTES oaDiag;
        RtlInitUnicodeString(&diagSubkey, L"Diag");
        InitializeObjectAttributes(&oaDiag, &diagSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, paramsKey, NULL);
        status = ZwCreateKey(&diagKey, KEY_SET_VALUE, &oaDiag, 0, NULL, REG_OPTION_VOLATILE, NULL);
        if (NT_SUCCESS(status)) {
            RtlInitUnicodeString(&uValName, ValueName);
            (void)ZwSetValueKey(diagKey, &uValName, 0, REG_SZ, wbuf, (n + 1U) * (ULONG)sizeof(WCHAR));
            ZwClose(diagKey);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeUsbFormatResHubPath(
    _In_ LARGE_INTEGER ConnId,
    _Out_writes_(48) WCHAR *OutChars,
    _Out_ UNICODE_STRING *OutStr
)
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

static NTSTATUS UkeUsbOpenResHubTarget(
    _In_ WDFDEVICE Device,
    _In_ LARGE_INTEGER ConnId,
    _In_ ACCESS_MASK AccessMask,
    _Outptr_ WDFIOTARGET *OutTarget
)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    *OutTarget = NULL;
    UkeUsbFormatResHubPath(ConnId, pathBuf, &pathStr);

    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, AccessMask);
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

static VOID UkeUsbCloseTargets(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    if (Ctx->I2cTarget != NULL) {
        WdfIoTargetClose(Ctx->I2cTarget);
        WdfObjectDelete(Ctx->I2cTarget);
        Ctx->I2cTarget = NULL;
    }
    if (Ctx->ResetGpioTarget != NULL) {
        WdfIoTargetClose(Ctx->ResetGpioTarget);
        WdfObjectDelete(Ctx->ResetGpioTarget);
        Ctx->ResetGpioTarget = NULL;
    }
    if (Ctx->TypecSpmi.Connected) {
        UkeSpmiClientDisconnect(&Ctx->TypecSpmi);
    }
    Ctx->WcdPageValid = FALSE;
}

/* --- Step 1: Verify / Enforce APPS SMMU SID 0x40 Stage-1-off bypass via uke-soc-arb --- */
static NTSTATUS UkeUsbEnsureSmmuBypass(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    UKE_ARB_SMMU_REQ req;
    UKE_ARB_SMMU_GRANT grant;
    NTSTATUS status;

    if (!Ctx->Arb.Connected) {
        status = UkeArbClientConnectWithRetry(&Ctx->Arb, &GUID_UKE_ARB_CLIENT_USB, "uke-usb-phy", 5000U);
        if (!NT_SUCCESS(status)) {
            Ctx->Status.SmmuStatus = (unsigned int)status;
            return status;
        }
    }

    if (Ctx->SmmuHandle != UKE_ARB_INVALID_SMMU) {
        Ctx->Status.SmmuStatus = (unsigned int)STATUS_SUCCESS;
        return STATUS_SUCCESS;
    }

    RtlZeroMemory(&req, sizeof(req));
    req.Sid = UKE_USB_SMMU_SID;
    req.SidMask = 0U;
    req.TransMode = UKE_SMMU_MODE_BYPASS_S1_OFF;
    req.CbarAttr = UKE_USB_SMMU_CBAR_TYPE_S1_BYPASS_S2;
    req.AllowShare = 0U;
    req.PreferCbHint = 0xFFU;
    req.AllowReuseExisting = 1U;

    status = UkeArbSmmuAcquire(&Ctx->Arb, &req, &grant);
    if (NT_SUCCESS(status)) {
        Ctx->SmmuHandle      = grant.Handle;
        Ctx->Status.SmmuSlot = grant.SmrIdx;
        Ctx->Status.SmmuBank = grant.CbIdx;
        Ctx->Status.SmmuSmr  = UkeUsbSmmuBuildSmr(UKE_USB_SMMU_SID);
        Ctx->Status.SmmuS2cr = UkeUsbSmmuBuildS2crTranslate(grant.CbIdx);
        UkeUsbWriteParamDword(L"SmmuAlreadyConfigured", grant.Shared ? 1U : 0U);
    }

    Ctx->Status.SmmuStatus = (unsigned int)status;
    return status;
}

/* --- Step 2: PM7550BA eUSB2 Repeater + SCPQ DCDC/Type-C via uke-spmi bus (H7) --- */
static NTSTATUS UkeUsbConfigureEusb2Repeater(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ BOOLEAN ApplyHost)
{
    UKE_SPMI_CLIENT_SESSION spmi;
    ULONG apid = 0xFFFFFFFFU;
    UINT8 owner = 0xFFU;
    uke_u32 i;
    uke_u8 reg08 = 0U, reg46 = 0U, regE8 = 0U, regED = 0U;
    NTSTATUS status = STATUS_NOT_FOUND;
    const UINT8 repSid = (UINT8)((UKE_USB_EUSB2_PPID >> 8U) & 0x0FU);
    const UINT8 repPer = (UINT8)(UKE_USB_EUSB2_PPID & 0xFFU);
    const UINT8 dcdcSid = (UINT8)((UKE_USB_SCPQ_DCDC_PPID >> 8U) & 0x0FU);
    const UINT8 dcdcPer = (UINT8)(UKE_USB_SCPQ_DCDC_PPID & 0xFFU);
    const UINT8 typecSid = (UINT8)((UKE_USB_SCPQ_TYPEC_PPID >> 8U) & 0x0FU);
    const UINT8 typecPer = (UINT8)(UKE_USB_SCPQ_TYPEC_PPID & 0xFFU);

    RtlZeroMemory(&spmi, sizeof(spmi));
    status = UkeSpmiClientConnect(&spmi, 5000U);
    if (!NT_SUCCESS(status)) {
        goto done;
    }

    status = spmi.If.FindApid(spmi.If.InterfaceHeader.Context, repSid, repPer, &apid, &owner);
    Ctx->Status.RepeaterApid = apid;
    Ctx->Status.RepeaterOwner = owner;
    if (!NT_SUCCESS(status) || apid == 0xFFFFFFFFU) {
        status = STATUS_NOT_FOUND;
        goto done;
    }

    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_STATUS, &reg08);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_EN_CTL1, &reg46);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_HOST_CTL1, &regE8);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_HOST_CTL2, &regED);

    if (ApplyHost && owner == UKE_USB_SPMI_EE_HLOS &&
        ((reg08 & UKE_USB_EUSB2_STATUS_READY_BIT) != 0U) &&
        ((reg46 & UKE_USB_EUSB2_EN_CTL1_ENABLE_BIT) != 0U) &&
        ((regE8 & UKE_USB_EUSB2_HOST_MODE_BIT) != 0U) &&
        ((regED & UKE_USB_EUSB2_HOST_MODE_BIT) != 0U)) {
        UkeUsbWriteParamDword(L"RepeaterAlreadyHost", 1U);
        status = STATUS_SUCCESS;
    } else if (ApplyHost && owner == UKE_USB_SPMI_EE_HLOS) {
        const UKE_USB_REG_PAIR8 *tuneTbl;
        uke_u32 tuneCount = 0U;

        UkeUsbWriteParamDword(L"RepeaterAlreadyHost", 0U);

        status = UkeSpmiClientUpdateBits8(
            &spmi, repSid, repPer,
            UKE_USB_EUSB2_REG_EN_CTL1,
            UKE_USB_EUSB2_EN_CTL1_ENABLE_BIT,
            0x00U
        );
        if (!NT_SUCCESS(status)) {
            goto readback;
        }
        KeStallExecutionProcessor(200U);

        status = UkeSpmiClientUpdateBits8(
            &spmi, repSid, repPer,
            UKE_USB_EUSB2_REG_EN_CTL1,
            UKE_USB_EUSB2_EN_CTL1_ENABLE_BIT,
            UKE_USB_EUSB2_EN_CTL1_ENABLE_BIT
        );
        if (!NT_SUCCESS(status)) {
            goto readback;
        }
        KeStallExecutionProcessor(100U);

        tuneTbl = UkeUsbGetEusb2TuneTable(1, &tuneCount);
        for (i = 0U; i < tuneCount; ++i) {
            status = UkeSpmiClientWrite8(&spmi, repSid, repPer, tuneTbl[i].Offset, tuneTbl[i].Value);
            if (!NT_SUCCESS(status)) {
                goto readback;
            }
        }

        status = UkeSpmiClientUpdateBits8(
            &spmi, repSid, repPer,
            UKE_USB_EUSB2_REG_HOST_CTL1,
            UKE_USB_EUSB2_HOST_MODE_BIT,
            UKE_USB_EUSB2_HOST_MODE_BIT
        );
        if (NT_SUCCESS(status)) {
            status = UkeSpmiClientUpdateBits8(
                &spmi, repSid, repPer,
                UKE_USB_EUSB2_REG_HOST_CTL2,
                UKE_USB_EUSB2_HOST_MODE_BIT,
                UKE_USB_EUSB2_HOST_MODE_BIT
            );
        }

        for (i = 0U; i < 40U; ++i) {
            if (NT_SUCCESS(UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_STATUS, &reg08)) &&
                ((reg08 & UKE_USB_EUSB2_STATUS_READY_BIT) != 0U)) {
                break;
            }
            KeStallExecutionProcessor(20U);
        }
    } else {
        status = STATUS_SUCCESS;
    }

readback:
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_STATUS, &reg08);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_EN_CTL1, &reg46);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_HOST_CTL1, &regE8);
    (void)UkeSpmiClientRead8(&spmi, repSid, repPer, UKE_USB_EUSB2_REG_HOST_CTL2, &regED);
    Ctx->Status.RepeaterReg08 = reg08;
    Ctx->Status.RepeaterReg46 = reg46;
    Ctx->Status.RepeaterRegE8 = regE8;
    Ctx->Status.RepeaterRegED = regED;

    /* PM7550BA (SID 7) SCPQ DCDC (0x727) & TYPE_C (0x72B) via uke-spmi (serialized with uke-battery!). */
    {
        ULONG dcdcApid = 0xFFFFFFFFU, typecApid = 0xFFFFFFFFU;
        UINT8 dcdcOwner = 0xFFU, typecOwner = 0xFFU;

        (void)spmi.If.FindApid(spmi.If.InterfaceHeader.Context, dcdcSid, dcdcPer, &dcdcApid, &dcdcOwner);
        (void)spmi.If.FindApid(spmi.If.InterfaceHeader.Context, typecSid, typecPer, &typecApid, &typecOwner);
        UkeUsbWriteParamDword(L"PmDcdcApid", dcdcApid);
        UkeUsbWriteParamDword(L"PmDcdcOwner", dcdcOwner);
        UkeUsbWriteParamDword(L"PmTypecApid", typecApid);
        UkeUsbWriteParamDword(L"PmTypecOwner", typecOwner);

        if (dcdcApid != 0xFFFFFFFFU) {
            uke_u8 r04 = 0U, r05 = 0U, r0B = 0U, r10 = 0U, r40 = 0U, r52 = 0U, r53 = 0U;
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_TYPE, &r04);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_SUBTYPE, &r05);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_STATUS, &r0B);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_INT_RT_STS, &r10);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_CMD_OTG, &r40);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_OTG_ILIM, &r52);
            (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_OTG_CFG, &r53);
            UkeUsbWriteParamDword(L"PmDcdcTypeSub", ((ULONG)r04 << 8) | r05);
            UkeUsbWriteParamDword(L"PmDcdcStsRt", ((ULONG)r0B << 8) | r10);
            UkeUsbWriteParamDword(L"PmDcdcOtgBefore", ((ULONG)r40 << 16) | ((ULONG)r52 << 8) | r53);

            if (ApplyHost && dcdcOwner == UKE_USB_SPMI_EE_HLOS) {
                NTSTATUS wrSt = UkeSpmiClientUpdateBits8(
                    &spmi, dcdcSid, dcdcPer,
                    UKE_USB_SCPQ_DCDC_REG_OTG_CFG,
                    UKE_USB_SCPQ_DCDC_OTG_EN_SRC_TYPEC,
                    UKE_USB_SCPQ_DCDC_OTG_EN_SRC_TYPEC
                );
                UkeUsbWriteParamDword(L"PmDcdcWriteSt", (ULONG)wrSt);
                (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_CMD_OTG, &r40);
                (void)UkeSpmiClientRead8(&spmi, dcdcSid, dcdcPer, UKE_USB_SCPQ_DCDC_REG_OTG_CFG, &r53);
                UkeUsbWriteParamDword(L"PmDcdcOtgAfter", ((ULONG)r40 << 8) | r53);
            }
        }

        if (typecApid != 0xFFFFFFFFU) {
            uke_u8 r06 = 0U, r08 = 0U, r0B = 0U, r44 = 0U, r46 = 0U;
            (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_SNK_STS, &r06);
            (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_SRC_STS, &r08);
            (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_MISC_STS, &r0B);
            (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_MODE_CFG, &r44);
            (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_VCONN_CTL, &r46);
            UkeUsbWriteParamDword(L"PmTypecSts", ((ULONG)r06 << 16) | ((ULONG)r08 << 8) | r0B);
            UkeUsbWriteParamDword(L"PmTypecCfgBefore", ((ULONG)r44 << 8) | r46);

            if (ApplyHost && typecOwner == UKE_USB_SPMI_EE_HLOS) {
                NTSTATUS wrSt = UkeSpmiClientUpdateBits8(
                    &spmi, typecSid, typecPer,
                    UKE_USB_SCPQ_TYPEC_REG_MODE_CFG,
                    (uke_u8)(UKE_USB_SCPQ_TYPEC_EN_SNK_ONLY | UKE_USB_SCPQ_TYPEC_EN_SRC_ONLY),
                    0x00U
                );
                UkeUsbWriteParamDword(L"PmTypecWriteSt", (ULONG)wrSt);
                (void)UkeSpmiClientRead8(&spmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_MODE_CFG, &r44);
                UkeUsbWriteParamDword(L"PmTypecCfgAfter", ((ULONG)r44 << 8) | r46);
            }
        }
    }

done:
    UkeSpmiClientDisconnect(&spmi);
    Ctx->Status.RepeaterStatus = (unsigned int)status;
    return status;
}

/* --- Step 3: WCD939x USB-C D+/D- Switch over SpbCx I2C0 (0x0E) + GPIO 119 --- */
static NTSTATUS UkeUsbWriteResetGpio(_In_ WDFIOTARGET GpioTarget, _In_ uke_u8 Level)
{
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR val = (Level != 0U) ? 1U : 0U;
    ULONG_PTR done = 0;

    if (GpioTarget == NULL) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &val, sizeof(val));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(UKE_USB_PHY_GPIO_TIMEOUT_MS));
    return WdfIoTargetSendIoctlSynchronously(
        GpioTarget, NULL, IOCTL_GPIO_WRITE_PINS, &inDesc, NULL, &opts, &done
    );
}

static NTSTATUS UkeUsbI2cWriteByte(_In_ WDFIOTARGET Target, _In_ uke_u8 Reg, _In_ uke_u8 Val)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR buf[2];
    ULONG_PTR written = 0;

    buf[0] = Reg;
    buf[1] = Val;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, buf, sizeof(buf));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(UKE_USB_PHY_SPB_TIMEOUT_MS));
    return WdfIoTargetSendWriteSynchronously(Target, NULL, &writeDesc, NULL, &opts, &written);
}

static NTSTATUS UkeUsbI2cReadByte(_In_ WDFIOTARGET Target, _In_ uke_u8 Reg, _Out_ uke_u8 *OutVal)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS opts;
    UCHAR regAddr = Reg;
    UCHAR rxVal = 0U;
    ULONG_PTR done = 0;
    NTSTATUS status;

    *OutVal = 0U;
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &regAddr, sizeof(regAddr));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, &rxVal, sizeof(rxVal));

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &seq, sizeof(seq));
    WDF_REQUEST_SEND_OPTIONS_INIT(&opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&opts, WDF_REL_TIMEOUT_IN_MS(UKE_USB_PHY_SPB_TIMEOUT_MS));
    status = WdfIoTargetSendIoctlSynchronously(Target, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inDesc, NULL, &opts, &done);
    if (NT_SUCCESS(status)) {
        *OutVal = rxVal;
    }
    return status;
}

static NTSTATUS UkeUsbWcdSelectPage(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ uke_u8 Page)
{
    NTSTATUS status;
    if (Ctx->WcdPageValid && Ctx->WcdCurrentPage == Page) {
        return STATUS_SUCCESS;
    }
    status = UkeUsbI2cWriteByte(Ctx->I2cTarget, UKE_USB_WCD939X_REG_PAGE_SEL, Page);
    if (NT_SUCCESS(status)) {
        Ctx->WcdCurrentPage = Page;
        Ctx->WcdPageValid = TRUE;
    }
    return status;
}

static NTSTATUS UkeUsbWcdReadReg(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ uke_u16 Reg, _Out_ uke_u8 *OutVal)
{
    NTSTATUS status = UkeUsbWcdSelectPage(Ctx, UkeUsbWcdPageOf(Reg));
    if (!NT_SUCCESS(status)) {
        *OutVal = 0U;
        return status;
    }
    return UkeUsbI2cReadByte(Ctx->I2cTarget, UkeUsbWcdOffsetOf(Reg), OutVal);
}

static NTSTATUS UkeUsbWcdUpdateBits(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ uke_u16 Reg, _In_ uke_u8 Mask, _In_ uke_u8 Val)
{
    uke_u8 cur = 0U;
    uke_u8 next;
    NTSTATUS status;

    status = UkeUsbWcdReadReg(Ctx, Reg, &cur);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    next = (uke_u8)((cur & (uke_u8)(~Mask)) | (Val & Mask));
    return UkeUsbI2cWriteByte(Ctx->I2cTarget, UkeUsbWcdOffsetOf(Reg), next);
}

static NTSTATUS UkeUsbConfigureWcd939x(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ BOOLEAN ApplySwitch)
{
    NTSTATUS status;
    uke_u8 chipId = 0U;
    uke_u8 r403 = 0U, r404 = 0U, r415 = 0U, r419 = 0U;
    const UKE_USB_WCD_RMW_OP *seq;
    uke_u32 seqCount = 0U;
    uke_u32 i;

    if (!Ctx->HasI2cConn) {
        Ctx->Status.WcdStatus = (unsigned int)STATUS_DEVICE_NOT_CONNECTED;
        return STATUS_DEVICE_NOT_CONNECTED;
    }

    if (Ctx->I2cTarget == NULL) {
        status = UkeUsbOpenResHubTarget(Ctx->Device, Ctx->I2cConnId, GENERIC_READ | GENERIC_WRITE, &Ctx->I2cTarget);
        Ctx->I2cOpenStatus = status;
        if (!NT_SUCCESS(status)) {
            Ctx->Status.WcdStatus = (unsigned int)status;
            return status;
        }
    }

    if (Ctx->HasResetGpio && Ctx->ResetGpioTarget == NULL) {
        Ctx->ResetGpioOpenStatus = UkeUsbOpenResHubTarget(
            Ctx->Device, Ctx->ResetGpioConnId, GENERIC_WRITE, &Ctx->ResetGpioTarget
        );
    }

    Ctx->WcdPageValid = FALSE;
    status = UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_CHIP_ID1, &chipId);
    if (!NT_SUCCESS(status) && Ctx->ResetGpioTarget != NULL) {
        /* Pulse active-low reset pin (GPIO 119): low 20ms -> high 20ms */
        (void)UkeUsbWriteResetGpio(Ctx->ResetGpioTarget, 0U);
        UkeUsbSleepMs(20U);
        (void)UkeUsbWriteResetGpio(Ctx->ResetGpioTarget, 1U);
        UkeUsbSleepMs(20U);
        Ctx->WcdPageValid = FALSE;
        status = UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_CHIP_ID1, &chipId);
    }

    Ctx->Status.WcdChipId1 = chipId;
    if (!NT_SUCCESS(status)) {
        Ctx->Status.WcdStatus = (unsigned int)status;
        return status;
    }

    if (ApplySwitch) {
        seq = UkeUsbGetWcdHostSwitchSeq(&seqCount);
        for (i = 0U; i < seqCount; ++i) {
            status = UkeUsbWcdUpdateBits(Ctx, seq[i].Reg, seq[i].Mask, seq[i].Value);
            if (!NT_SUCCESS(status)) {
                break;
            }
        }
    }

    (void)UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_SW_EN, &r403);
    (void)UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_SW_SEL0, &r404);
    (void)UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_EQ1, &r415);
    (void)UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_FUNC_EN, &r419);
    Ctx->Status.WcdReg403 = r403;
    Ctx->Status.WcdReg404 = r404;
    Ctx->Status.WcdReg415 = r415;
    Ctx->Status.WcdReg419 = r419;
    Ctx->Status.WcdStatus = (unsigned int)status;
    return status;
}

static NTSTATUS UkeUsbRouteWcdDpAuxLocked(
    _Inout_ PUKE_USB_PHY_CTX Ctx,
    _In_ LONG Lane,
    _Out_opt_ ULONG *OutReg407
)
{
    NTSTATUS status;
    uke_u8 selVal;
    uke_u8 obs407 = 0U;

    if (OutReg407 != NULL) {
        *OutReg407 = 0U;
    }
    if (Lane >= 0 && Lane != 0 && Lane != 1) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!Ctx->HasI2cConn) {
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    if (Ctx->I2cTarget == NULL) {
        status = UkeUsbOpenResHubTarget(Ctx->Device, Ctx->I2cConnId, GENERIC_READ | GENERIC_WRITE, &Ctx->I2cTarget);
        Ctx->I2cOpenStatus = status;
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    Ctx->WcdPageValid = FALSE;
    status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SW_EN, 0x60U, 0x00U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    selVal = (Lane < 0) ? 0x00U : ((Lane == 0) ? 0x40U : 0x80U);
    status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SW_SEL0, 0xC0U, selVal);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (Lane < 0) {
        Ctx->DpAltModeActive = FALSE;
        Ctx->DpAuxSetCount++;
        Ctx->DpAuxLastLane = 0xFFFFFFFFU;
        Ctx->DpAuxLast407 = 0U;
        UkeUsbWriteParamDword(L"DpAuxSetCount", Ctx->DpAuxSetCount);
        UkeUsbWriteParamDword(L"DpAuxLastLane", Ctx->DpAuxLastLane);
        UkeUsbWriteParamDword(L"DpAuxLast407", Ctx->DpAuxLast407);
        UkeUsbWriteParamDword(L"DpAltModeActive", 0U);
        return STATUS_SUCCESS;
    }

    if (Lane != 0 && Lane != 1) {
        return STATUS_INVALID_PARAMETER;
    }

    status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SBU_081, 0x07U, 0x01U);
    if (NT_SUCCESS(status)) {
        status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SBU_080, 0xE0U, 0xE0U);
    }
    if (NT_SUCCESS(status)) {
        status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SBU_082, 0xE0U, 0xE0U);
    }
    if (NT_SUCCESS(status)) {
        KeStallExecutionProcessor(35U);
        status = UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SW_EN, 0x60U, 0x60U);
    }
    if (NT_SUCCESS(status)) {
        KeStallExecutionProcessor(15U);
        status = UkeUsbWcdReadReg(Ctx, UKE_USB_WCD939X_REG_SW_STS0, &obs407);
    }

    if (!NT_SUCCESS(status) || UkeUsbWcdVerifyDpAuxStatus((int)Lane, obs407) == 0) {
        (void)UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SW_EN, 0x60U, 0x00U);
        (void)UkeUsbWcdUpdateBits(Ctx, UKE_USB_WCD939X_REG_SW_SEL0, 0xC0U, 0x00U);
        Ctx->DpAltModeActive = FALSE;
        Ctx->DpAuxSetCount++;
        Ctx->DpAuxLastLane = (ULONG)Lane;
        Ctx->DpAuxLast407 = obs407;
        UkeUsbWriteParamDword(L"DpAuxSetCount", Ctx->DpAuxSetCount);
        UkeUsbWriteParamDword(L"DpAuxLastLane", Ctx->DpAuxLastLane);
        UkeUsbWriteParamDword(L"DpAuxLast407", Ctx->DpAuxLast407);
        UkeUsbWriteParamDword(L"DpAltModeActive", 0U);
        return NT_SUCCESS(status) ? STATUS_IO_DEVICE_ERROR : status;
    }

    Ctx->DpAltModeActive = TRUE;
    Ctx->DpAuxSetCount++;
    Ctx->DpAuxLastLane = (ULONG)Lane;
    Ctx->DpAuxLast407 = obs407;
    if (OutReg407 != NULL) {
        *OutReg407 = obs407;
    }
    UkeUsbWriteParamDword(L"DpAuxSetCount", Ctx->DpAuxSetCount);
    UkeUsbWriteParamDword(L"DpAuxLastLane", Ctx->DpAuxLastLane);
    UkeUsbWriteParamDword(L"DpAuxLast407", Ctx->DpAuxLast407);
    UkeUsbWriteParamDword(L"DpAltModeActive", 1U);
    return STATUS_SUCCESS;
}

static VOID UkeUsbEnsureDwc3PagesMapped(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    PHYSICAL_ADDRESS pa;

    if (Ctx->GccPrimPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_GCC_PRIM_BASE;
        Ctx->GccPrimPage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->Dwc3CorePage == NULL) {
        pa.QuadPart = (LONGLONG)(UKE_USB_DWC3_BASE + 0xC000ULL);
        Ctx->Dwc3CorePage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->QscratchPage == NULL) {
        pa.QuadPart = (LONGLONG)(UKE_USB_DWC3_BASE + 0xF8000ULL);
        Ctx->QscratchPage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->QmpPhyPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_QMP_PHY_BASE;
        Ctx->QmpPhyPage = (volatile ULONG *)MmMapIoSpaceEx(pa, UKE_USB_QMP_PHY_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->TcsrClkRefPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_TCSR_CLKREF_PAGE;
        Ctx->TcsrClkRefPage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (Ctx->TlmmGpio122Page == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_TLMM_GPIO122_PAGE;
        Ctx->TlmmGpio122Page = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->HsphyPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_HSPHY_BASE;
        Ctx->HsphyPage = (volatile ULONG *)MmMapIoSpaceEx(pa, UKE_USB_HSPHY_SPAN, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->EudEnablePage == NULL) {
        pa.QuadPart = (LONGLONG)0x088E2000ULL;
        Ctx->EudEnablePage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->EudDetectPage == NULL) {
        pa.QuadPart = (LONGLONG)0x0C278000ULL;
        Ctx->EudDetectPage = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->XhciCapPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_DWC3_BASE;
        Ctx->XhciCapPage = (volatile ULONG *)MmMapIoSpaceEx(pa, UKE_USB_XHCI_MMIO_SPAN, PAGE_READONLY | PAGE_NOCACHE);
    }
    if (Ctx->GicdPage == NULL) {
        pa.QuadPart = (LONGLONG)UKE_USB_GICD_BASE;
        Ctx->GicdPage = (volatile ULONG *)MmMapIoSpaceEx(pa, UKE_USB_GICD_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    }
}

static VOID UkeUsbUnmapDwc3Pages(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    if (Ctx->GicdPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->GicdPage, UKE_USB_GICD_SPAN);
        Ctx->GicdPage = NULL;
    }
    if (Ctx->XhciCapPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->XhciCapPage, UKE_USB_XHCI_MMIO_SPAN);
        Ctx->XhciCapPage = NULL;
    }
    if (Ctx->EudDetectPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->EudDetectPage, 0x1000U);
        Ctx->EudDetectPage = NULL;
    }
    if (Ctx->EudEnablePage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->EudEnablePage, 0x1000U);
        Ctx->EudEnablePage = NULL;
    }
    if (Ctx->HsphyPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->HsphyPage, UKE_USB_HSPHY_SPAN);
        Ctx->HsphyPage = NULL;
    }
    if (Ctx->TlmmGpio122Page != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->TlmmGpio122Page, 0x1000U);
        Ctx->TlmmGpio122Page = NULL;
    }
    if (Ctx->TcsrClkRefPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->TcsrClkRefPage, 0x1000U);
        Ctx->TcsrClkRefPage = NULL;
    }
    if (Ctx->QmpPhyPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->QmpPhyPage, UKE_USB_QMP_PHY_SPAN);
        Ctx->QmpPhyPage = NULL;
    }
    if (Ctx->Dwc3CorePage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->Dwc3CorePage, 0x1000U);
        Ctx->Dwc3CorePage = NULL;
    }
    if (Ctx->QscratchPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->QscratchPage, 0x1000U);
        Ctx->QscratchPage = NULL;
    }
    if (Ctx->GccPrimPage != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->GccPrimPage, 0x1000U);
        Ctx->GccPrimPage = NULL;
    }
}

static BOOLEAN UkeUsbIsControllerPoweredAndClocked(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    ULONG gdsc;
    ULONG cbcr;

    UkeUsbEnsureDwc3PagesMapped(Ctx);
    if (Ctx->GccPrimPage == NULL) {
        return FALSE;
    }

    gdsc = READ_REGISTER_ULONG(&Ctx->GccPrimPage[UKE_USB_GCC_USB30_PRIM_GDSCR_OFF / 4U]);
    cbcr = READ_REGISTER_ULONG(&Ctx->GccPrimPage[UKE_USB_GCC_USB30_PRIM_MASTER_OFF / 4U]);
    Ctx->GccUsb39004Last = gdsc;
    Ctx->GccUsb3900CLast = cbcr;

    if (UkeUsbIsDwc3Clocked(gdsc, cbcr) == 0) {
        Ctx->Dwc3ClockOffSkipCount++;
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN UkeUsbEnforceDwc3QuirksLocked(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ BOOLEAN EnforceNow)
{
    UKE_USB_DWC3_QUIRK_EVAL eval;
    volatile ULONG *core;
    volatile ULONG *qscr;
    ULONG grx;
    ULONG gctl;
    ULONG gu2p;
    ULONG gu3p;
    ULONG qimk = 0xFFFFFFFFU;

    if (!UkeUsbIsControllerPoweredAndClocked(Ctx)) {
        return FALSE;
    }
    core = Ctx->Dwc3CorePage;
    qscr = Ctx->QscratchPage;
    if (core == NULL) {
        return FALSE;
    }

    grx  = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GRXTHRCFG_OFF - 0xC000U) / 4U]);
    gctl = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GCTL_OFF - 0xC000U) / 4U]);
    gu2p = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB2PHYCFG_OFF - 0xC000U) / 4U]);
    gu3p = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB3PIPECTL_OFF - 0xC000U) / 4U]);
    if (qscr != NULL) {
        qimk = READ_REGISTER_ULONG(&qscr[(UKE_USB_QSCRATCH_PWR_MASK_OFF - 0xF8000U) / 4U]);
    }

    if (!Ctx->InitialGrxLogged) {
        Ctx->InitialGrxLogged = TRUE;
        Ctx->Dwc3GrxThrCfgInitial = grx;
    }

    UkeUsbEvalDwc3HostQuirks(grx, gctl, gu2p, gu3p, qimk, &eval);
    if (EnforceNow && eval.NeedsUpdateMask != 0U) {
        Ctx->Dwc3LastBeforeGrxThrCfg = grx;
        Ctx->Dwc3LastBeforeGctl = gctl;
        Ctx->Dwc3LastBeforeGusb2PhyCfg = gu2p;
        Ctx->Dwc3LastBeforeGusb3PipeCtl = gu3p;
        Ctx->Dwc3LastDriftMask = eval.NeedsUpdateMask;
        Ctx->Dwc3DriftFixCount++;

        if ((eval.NeedsUpdateMask & UKE_USB_QUIRK_DRIFT_GRXTHRCFG) != 0U) {
            WRITE_REGISTER_ULONG(&core[(UKE_USB_DWC3_GRXTHRCFG_OFF - 0xC000U) / 4U], eval.TargetGrxThrCfg);
        }
        if ((eval.NeedsUpdateMask & UKE_USB_QUIRK_DRIFT_GCTL) != 0U) {
            WRITE_REGISTER_ULONG(&core[(UKE_USB_DWC3_GCTL_OFF - 0xC000U) / 4U], eval.TargetGctl);
        }
        if ((eval.NeedsUpdateMask & UKE_USB_QUIRK_DRIFT_GUSB2PHYCFG) != 0U) {
            WRITE_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB2PHYCFG_OFF - 0xC000U) / 4U], eval.TargetGusb2PhyCfg);
        }
        if ((eval.NeedsUpdateMask & UKE_USB_QUIRK_DRIFT_GUSB3PIPECTL) != 0U) {
            WRITE_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB3PIPECTL_OFF - 0xC000U) / 4U], eval.TargetGusb3PipeCtl);
        }
        if ((eval.NeedsUpdateMask & UKE_USB_QUIRK_DRIFT_QSCRATCH_MASK) != 0U && qscr != NULL) {
            ULONG qist;
            WRITE_REGISTER_ULONG(&qscr[(UKE_USB_QSCRATCH_PWR_MASK_OFF - 0xF8000U) / 4U], eval.TargetQscratchPwrMask);
            qist = READ_REGISTER_ULONG(&qscr[(UKE_USB_QSCRATCH_PWR_STAT_OFF - 0xF8000U) / 4U]);
            if (qist != 0U) {
                WRITE_REGISTER_ULONG(&qscr[(UKE_USB_QSCRATCH_PWR_STAT_OFF - 0xF8000U) / 4U], qist);
            }
        }
        UkeUsbBarrier();

        grx  = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GRXTHRCFG_OFF - 0xC000U) / 4U]);
        gctl = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GCTL_OFF - 0xC000U) / 4U]);
        gu2p = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB2PHYCFG_OFF - 0xC000U) / 4U]);
        gu3p = READ_REGISTER_ULONG(&core[(UKE_USB_DWC3_GUSB3PIPECTL_OFF - 0xC000U) / 4U]);
    }

    Ctx->Dwc3GrxThrCfgCurrent = grx;
    Ctx->Status.Dwc3Gctl = gctl;
    Ctx->Status.Dwc3Gusb2PhyCfg = gu2p;
    Ctx->Status.Dwc3Gusb3PipeCtl = gu3p;
    if (qscr != NULL) {
        Ctx->Status.QscratchGenCfg = READ_REGISTER_ULONG(&qscr[(UKE_USB_QSCRATCH_GENERAL_CFG_OFF - 0xF8000U) / 4U]);
    }
    return (EnforceNow && eval.NeedsUpdateMask != 0U) ? TRUE : FALSE;
}

/* --- Step 4: Verify TCSR Clock Refs, TLMM GPIO 122, QMP PHY & Read-Only DWC3/xHCI Snapshot --- */
static VOID UkeUsbRefreshPhyAndControllerTelemetry(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ BOOLEAN EnforceClkRef)
{
    volatile ULONG *page;

    UkeUsbEnsureDwc3PagesMapped(Ctx);

    /* TCSR USB2 / USB3 clock ref enables */
    page = Ctx->TcsrClkRefPage;
    if (page != NULL) {
        ULONG usb2 = READ_REGISTER_ULONG(&page[UKE_USB_TCSR_USB2_CLKREF_OFF / 4U]);
        ULONG usb3 = READ_REGISTER_ULONG(&page[UKE_USB_TCSR_USB3_CLKREF_OFF / 4U]);
        if (EnforceClkRef) {
            if ((usb2 & UKE_USB_TCSR_CLKREF_EN_BIT) == 0U) {
                WRITE_REGISTER_ULONG(&page[UKE_USB_TCSR_USB2_CLKREF_OFF / 4U], usb2 | UKE_USB_TCSR_CLKREF_EN_BIT);
                UkeUsbBarrier();
                usb2 = READ_REGISTER_ULONG(&page[UKE_USB_TCSR_USB2_CLKREF_OFF / 4U]);
            }
            if ((usb3 & UKE_USB_TCSR_CLKREF_EN_BIT) == 0U) {
                WRITE_REGISTER_ULONG(&page[UKE_USB_TCSR_USB3_CLKREF_OFF / 4U], usb3 | UKE_USB_TCSR_CLKREF_EN_BIT);
                UkeUsbBarrier();
                usb3 = READ_REGISTER_ULONG(&page[UKE_USB_TCSR_USB3_CLKREF_OFF / 4U]);
            }
        }
        Ctx->Status.TcsrUsb2ClkRef = usb2;
        Ctx->Status.TcsrUsb3ClkRef = usb3;
    }

    /* TLMM GPIO 122 (usb0_phy_ps) readback */
    if (Ctx->TlmmGpio122Page != NULL) {
        Ctx->Status.Gpio122Cfg = READ_REGISTER_ULONG(&Ctx->TlmmGpio122Page[0]);
    }

    /* QMP USB3 Combo PHY read-only status */
    if (Ctx->QmpPhyPage != NULL) {
        Ctx->Status.QmpTypecStatus = READ_REGISTER_ULONG(&Ctx->QmpPhyPage[UKE_USB_QMP_COM_TYPEC_STATUS / 4U]);
        Ctx->Status.QmpPcsStatus   = READ_REGISTER_ULONG(&Ctx->QmpPhyPage[UKE_USB_QMP_PCS_STATUS / 4U]);
    }

    /* eUSB2 HSPHY (hsphy@0x088E3000) read-only state snapshot */
    page = Ctx->HsphyPage;
    if (page != NULL) {
        UkeUsbWriteParamDword(L"HsphyReg50", READ_REGISTER_ULONG(&page[0x50U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg54", READ_REGISTER_ULONG(&page[0x54U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg58", READ_REGISTER_ULONG(&page[0x58U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg5C", READ_REGISTER_ULONG(&page[0x5CU / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg60", READ_REGISTER_ULONG(&page[0x60U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg64", READ_REGISTER_ULONG(&page[0x64U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg68", READ_REGISTER_ULONG(&page[0x68U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg6C", READ_REGISTER_ULONG(&page[0x6CU / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg78", READ_REGISTER_ULONG(&page[0x78U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg7C", READ_REGISTER_ULONG(&page[0x7CU / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg94", READ_REGISTER_ULONG(&page[0x94U / 4U]));
        UkeUsbWriteParamDword(L"HsphyReg9C", READ_REGISTER_ULONG(&page[0x9CU / 4U]));
        UkeUsbWriteParamDword(L"HsphyRegA8", READ_REGISTER_ULONG(&page[0xA8U / 4U]));
    }

    /* EUD detect/enable read-only snapshot (hsphy@88e3000 DTS reg: 0x088E2000 & 0x0C278000) */
    if (Ctx->EudEnablePage != NULL) {
        UkeUsbWriteParamDword(L"EudEnableReg", READ_REGISTER_ULONG(&Ctx->EudEnablePage[0]));
    }
    if (Ctx->EudDetectPage != NULL) {
        UkeUsbWriteParamDword(L"EudDetectReg", READ_REGISTER_ULONG(&Ctx->EudDetectPage[0]));
    }

    if (!UkeUsbIsControllerPoweredAndClocked(Ctx)) {
        return;
    }

    /* xHCI live port/command telemetry (read-only) */
    page = Ctx->XhciCapPage;
    if (page != NULL) {
        Ctx->Status.XhciUsbCmd  = READ_REGISTER_ULONG(&page[UKE_USB_XHCI_USBCMD_OFF / 4U]);
        Ctx->Status.XhciUsbSts  = READ_REGISTER_ULONG(&page[UKE_USB_XHCI_USBSTS_OFF / 4U]);
        Ctx->Status.XhciPortSc1 = READ_REGISTER_ULONG(&page[UKE_USB_XHCI_PORTSC1_OFF / 4U]);
        Ctx->Status.XhciPortSc2 = READ_REGISTER_ULONG(&page[UKE_USB_XHCI_PORTSC2_OFF / 4U]);
    }

    (void)UkeUsbEnforceDwc3QuirksLocked(Ctx, EnforceClkRef);
}

static VOID UkeUsbPublishRegistryTelemetry(_In_ const UKE_USB_PHY_STATUS *St)
{
    UkeUsbWriteParamDword(L"ApplyCount",        St->ApplyCount);
    UkeUsbWriteParamDword(L"SmmuStatus",        St->SmmuStatus);
    UkeUsbWriteParamDword(L"SmmuSlot",          St->SmmuSlot);
    UkeUsbWriteParamDword(L"SmmuBank",          St->SmmuBank);
    UkeUsbWriteParamDword(L"SmmuSmr",           St->SmmuSmr);
    UkeUsbWriteParamDword(L"SmmuS2cr",          St->SmmuS2cr);
    UkeUsbWriteParamDword(L"RepeaterStatus",    St->RepeaterStatus);
    UkeUsbWriteParamDword(L"RepeaterApid",      St->RepeaterApid);
    UkeUsbWriteParamDword(L"RepeaterOwner",     St->RepeaterOwner);
    UkeUsbWriteParamDword(L"RepeaterReg08",     St->RepeaterReg08);
    UkeUsbWriteParamDword(L"RepeaterReg46",     St->RepeaterReg46);
    UkeUsbWriteParamDword(L"RepeaterRegE8",     St->RepeaterRegE8);
    UkeUsbWriteParamDword(L"RepeaterRegED",     St->RepeaterRegED);
    UkeUsbWriteParamDword(L"WcdStatus",         St->WcdStatus);
    UkeUsbWriteParamDword(L"WcdChipId1",        St->WcdChipId1);
    UkeUsbWriteParamDword(L"WcdReg403",         St->WcdReg403);
    UkeUsbWriteParamDword(L"WcdReg404",         St->WcdReg404);
    UkeUsbWriteParamDword(L"WcdReg415",         St->WcdReg415);
    UkeUsbWriteParamDword(L"WcdReg419",         St->WcdReg419);
    UkeUsbWriteParamDword(L"TcsrUsb2ClkRef",    St->TcsrUsb2ClkRef);
    UkeUsbWriteParamDword(L"TcsrUsb3ClkRef",    St->TcsrUsb3ClkRef);
    UkeUsbWriteParamDword(L"Gpio122Cfg",        St->Gpio122Cfg);
    UkeUsbWriteParamDword(L"QmpPcsStatus",      St->QmpPcsStatus);
    UkeUsbWriteParamDword(L"QmpTypecStatus",    St->QmpTypecStatus);
    UkeUsbWriteParamDword(L"Dwc3Gctl",          St->Dwc3Gctl);
    UkeUsbWriteParamDword(L"Dwc3Gusb2PhyCfg",   St->Dwc3Gusb2PhyCfg);
    UkeUsbWriteParamDword(L"Dwc3Gusb3PipeCtl",  St->Dwc3Gusb3PipeCtl);
    UkeUsbWriteParamDword(L"QscratchGenCfg",    St->QscratchGenCfg);
    UkeUsbWriteParamDword(L"XhciUsbCmd",        St->XhciUsbCmd);
    UkeUsbWriteParamDword(L"XhciUsbSts",        St->XhciUsbSts);
    UkeUsbWriteParamDword(L"XhciPortSc1",       St->XhciPortSc1);
    UkeUsbWriteParamDword(L"XhciPortSc2",       St->XhciPortSc2);
}

static VOID UkeUsbPublishQuirkTelemetry(_In_ const UKE_USB_PHY_CTX *Ctx)
{
    UkeUsbWriteParamDword(L"Dwc3GrxThrCfgBefore",    Ctx->Dwc3GrxThrCfgInitial);
    UkeUsbWriteParamDword(L"Dwc3GrxThrCfg",          Ctx->Dwc3GrxThrCfgCurrent);
    UkeUsbWriteParamDword(L"Dwc3DriftFixCount",      Ctx->Dwc3DriftFixCount);
    UkeUsbWriteParamDword(L"Dwc3LastDriftMask",      Ctx->Dwc3LastDriftMask);
    UkeUsbWriteParamDword(L"Dwc3LastBeforeGrx",      Ctx->Dwc3LastBeforeGrxThrCfg);
    UkeUsbWriteParamDword(L"Dwc3LastBeforeGctl",     Ctx->Dwc3LastBeforeGctl);
    UkeUsbWriteParamDword(L"Dwc3LastBeforeGusb2",    Ctx->Dwc3LastBeforeGusb2PhyCfg);
    UkeUsbWriteParamDword(L"Dwc3LastBeforeGusb3",    Ctx->Dwc3LastBeforeGusb3PipeCtl);
    UkeUsbWriteParamDword(L"UsbHostPnpEvents",       (ULONG)Ctx->UsbHostPnpEvents);
    UkeUsbWriteParamDword(L"Dwc3ClockOffSkipCount",  Ctx->Dwc3ClockOffSkipCount);
    UkeUsbWriteParamDword(L"GccUsb39004",            Ctx->GccUsb39004Last);
    UkeUsbWriteParamDword(L"GccUsb3900C",            Ctx->GccUsb3900CLast);
    UkeUsbWriteParamDword(L"TypecOrientSwitchCount", Ctx->TypecOrientSwitchCount);
    UkeUsbWriteParamDword(L"TypecLastMiscSts",       Ctx->TypecLastMiscSts);
    UkeUsbWriteParamDword(L"TypecPollSkipCount",     Ctx->TypecPollSkipCount);
    UkeUsbWriteParamDword(L"XhciIrqHealCount",       Ctx->XhciIrqHealCount);
    UkeUsbWriteParamDword(L"XhciIrqHealClearedCount", Ctx->XhciIrqHealClearedCount);
    UkeUsbWriteParamDword(L"XhciIrqLastBeforeSts",   Ctx->XhciIrqLastBeforeSts);
    UkeUsbWriteParamDword(L"XhciIrqLastAfterSts",    Ctx->XhciIrqLastAfterSts);
    UkeUsbWriteParamDword(L"XhciIrqLastRouterLo",    Ctx->XhciIrqLastRouterLo);
    UkeUsbWriteParamDword(L"DpAuxSetCount",          Ctx->DpAuxSetCount);
    UkeUsbWriteParamDword(L"DpAuxLastLane",          Ctx->DpAuxLastLane);
    UkeUsbWriteParamDword(L"DpAuxLast407",           Ctx->DpAuxLast407);
    UkeUsbWriteParamDword(L"DpAltModeActive",        Ctx->DpAltModeActive ? 1U : 0U);
}

static BOOLEAN UkeUsbSyncTypecOrientationLocked(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    const UINT8 typecSid = (UINT8)((UKE_USB_SCPQ_TYPEC_PPID >> 8U) & 0x0FU);
    const UINT8 typecPer = (UINT8)(UKE_USB_SCPQ_TYPEC_PPID & 0xFFU);
    uke_u8 miscSts = 0U;
    ULONG auxCbcr;
    ULONG curCtrl;
    uke_u32 targetCtrl = 0U;
    volatile ULONG *qmp;
    ULONG i;
    NTSTATUS st;

    if (!Ctx->TypecSpmi.Connected) {
        st = UkeSpmiClientConnect(&Ctx->TypecSpmi, 200U);
        if (!NT_SUCCESS(st)) {
            return FALSE;
        }
    }

    st = UkeSpmiClientRead8(&Ctx->TypecSpmi, typecSid, typecPer, UKE_USB_SCPQ_TYPEC_REG_MISC_STS, &miscSts);
    if (!NT_SUCCESS(st)) {
        UkeSpmiClientDisconnect(&Ctx->TypecSpmi);
        return FALSE;
    }

    Ctx->TypecLastMiscSts = miscSts;
    if ((miscSts & UKE_USB_SCPQ_TYPEC_CC_ATTACHED_BIT) == 0U) {
        return FALSE;
    }

    if (Ctx->DpAltModeActive) {
        return FALSE;
    }

    if (!UkeUsbIsControllerPoweredAndClocked(Ctx) || Ctx->QmpPhyPage == NULL) {
        Ctx->TypecPollSkipCount++;
        return FALSE;
    }

    auxCbcr = READ_REGISTER_ULONG(&Ctx->GccPrimPage[UKE_USB_GCC_USB3_PHY_AUX_CBCR_OFF / 4U]);
    if (auxCbcr == 0xFFFFFFFFU || (auxCbcr & UKE_USB_GCC_CBCR_CLK_OFF) != 0U) {
        Ctx->TypecPollSkipCount++;
        return FALSE;
    }

    qmp = Ctx->QmpPhyPage;
    curCtrl = READ_REGISTER_ULONG(&qmp[UKE_USB_QMP_COM_TYPEC_CTRL / 4U]);
    if (UkeUsbEvalTypecOrientation(miscSts, curCtrl, &targetCtrl) == 0) {
        Ctx->Status.QmpTypecStatus = curCtrl;
        return FALSE;
    }

    /* Switch Type-C SerDes orientation and restart USB3 PCS so RxDetect re-trains on the active CC lane. */
    WRITE_REGISTER_ULONG(&qmp[UKE_USB_QMP_PCS_SW_RESET / 4U], 0x01U);
    UkeUsbBarrier();
    WRITE_REGISTER_ULONG(&qmp[UKE_USB_QMP_COM_TYPEC_CTRL / 4U], targetCtrl);
    WRITE_REGISTER_ULONG(&qmp[UKE_USB_QMP_COM_PHY_MODE_CTRL / 4U], 0x01U);
    UkeUsbBarrier();
    KeStallExecutionProcessor(20U);

    WRITE_REGISTER_ULONG(&qmp[UKE_USB_QMP_PCS_SW_RESET / 4U], 0x00U);
    WRITE_REGISTER_ULONG(&qmp[UKE_USB_QMP_PCS_START_CTRL / 4U], 0x03U);
    UkeUsbBarrier();

    for (i = 0U; i < 100U; ++i) {
        ULONG pcs = READ_REGISTER_ULONG(&qmp[UKE_USB_QMP_PCS_STATUS / 4U]);
        if ((pcs & UKE_USB_QMP_PCS_STATUS_PHYSTATUS) == 0U) {
            break;
        }
        if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
            LARGE_INTEGER delay;
            delay.QuadPart = -1000LL; /* 100 us */
            (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        } else {
            KeStallExecutionProcessor(100U);
        }
    }

    Ctx->Status.QmpTypecStatus = READ_REGISTER_ULONG(&qmp[UKE_USB_QMP_COM_TYPEC_CTRL / 4U]);
    Ctx->Status.QmpPcsStatus   = READ_REGISTER_ULONG(&qmp[UKE_USB_QMP_PCS_STATUS / 4U]);
    Ctx->TypecOrientSwitchCount++;
    return TRUE;
}

static VOID UkeUsbPublishUefiTelemetry(VOID)
{
    /* {A9E3C8B2-4F1D-4A6B-9E20-7C5D3B1A8E42} matches UkeUsbHostDxe mUkePogoVarGuid */
    static GUID ukeVarGuid = {
        0xA9E3C8B2U, 0x4F1DU, 0x4A6BU, { 0x9EU, 0x20U, 0x7CU, 0x5DU, 0x3BU, 0x1AU, 0x8EU, 0x42U }
    };
    UNICODE_STRING varName;
    ULONG buf[32];
    ULONG bufLen = (ULONG)sizeof(buf);
    ULONG attrs = 0U;
    NTSTATUS status;

    RtlZeroMemory(buf, sizeof(buf));
    RtlInitUnicodeString(&varName, L"UkeUsbTelemetry");
    status = ExGetFirmwareEnvironmentVariable(&varName, &ukeVarGuid, buf, &bufLen, &attrs);
    UkeUsbWriteParamDword(L"UefiTelReadStatus", (ULONG)status);
    UkeUsbWriteParamDword(L"UefiTelReadBytes", bufLen);
    if (NT_SUCCESS(status) && bufLen >= (28U * sizeof(ULONG))) {
        UkeUsbWriteParamDword(L"UefiTelVersion",      buf[0]);
        UkeUsbWriteParamDword(L"UefiRailsMask",       buf[1]);
        UkeUsbWriteParamDword(L"UefiSmmuConfigured",  buf[2]);
        UkeUsbWriteParamDword(L"UefiRepConfigured",   buf[7]);
        UkeUsbWriteParamDword(L"UefiRepReg08",        buf[9]);
        UkeUsbWriteParamDword(L"UefiQmpPcsBefore",    buf[16]);
        UkeUsbWriteParamDword(L"UefiQmpPcsAfter",     buf[17]);
        UkeUsbWriteParamDword(L"UefiQmpInitRan",      buf[18]);
        UkeUsbWriteParamDword(L"UefiUtmiFallback",    buf[19]);
        UkeUsbWriteParamDword(L"UefiVbusLocateSt",    buf[24]);
        UkeUsbWriteParamDword(L"UefiVbusEnSt",        buf[25]);
        UkeUsbWriteParamDword(L"UefiVconnEnSt",       buf[26]);
        UkeUsbWriteParamDword(L"UefiVbusSourceOk",    buf[27]);
        if (bufLen >= (32U * sizeof(ULONG))) {
            UkeUsbWriteParamDword(L"UefiAdspPilLocateSt", buf[28]);
            UkeUsbWriteParamDword(L"UefiAdspPilStatus",   buf[29]);
            UkeUsbWriteParamDword(L"UefiAdspPilCalled",   buf[30]);
            UkeUsbWriteParamDword(L"UefiAdspPilExtra",    buf[31]);
        }
    }

    {
        CHAR pilLog[1024];
        ULONG pilLogLen = (ULONG)sizeof(pilLog);
        UNICODE_STRING pilVarName;
        ULONG pilAttrs = 0U;
        NTSTATUS pilSt;

        RtlZeroMemory(pilLog, sizeof(pilLog));
        RtlInitUnicodeString(&pilVarName, L"UkePilLog");
        pilSt = ExGetFirmwareEnvironmentVariable(&pilVarName, &ukeVarGuid, pilLog, &pilLogLen, &pilAttrs);
        UkeUsbWriteParamDword(L"UefiPilLogStatus", (ULONG)pilSt);
        UkeUsbWriteParamDword(L"UefiPilLogBytes", pilLogLen);
        if (NT_SUCCESS(pilSt) && pilLogLen > 0U) {
            UkeUsbWriteParamAsciiAsSz(L"UefiPilLog", pilLog, pilLogLen);
        }
    }
}

static VOID UkeUsbGicWaitRwp(_In_ volatile ULONG *Gicd)
{
    ULONG spin;
    for (spin = 0U; spin < 10000U; ++spin) {
        if ((READ_REGISTER_ULONG(&Gicd[UKE_USB_GICD_CTLR_OFF / 4U]) & UKE_USB_GICD_CTLR_RWP) == 0U) {
            break;
        }
    }
}

static VOID UkeUsbGicHealSpi(_In_ volatile ULONG *Gicd, _In_ ULONG IntId, _In_ ULONGLONG TargetRouter)
{
    ULONG reg  = (IntId >> 5U) * 4U;
    ULONG mask = 1U << (IntId & 31U);
    ULONG grp;
    ULONG creg;
    ULONG csh;
    ULONG icfg;
    ULONG preg;
    ULONG psh;
    ULONG prw;
    ULONG roff;

    /* 1. Disable SPI and wait for GICD_CTLR.RWP to settle */
    WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ICENABLER_BASE + reg) / 4U], mask);
    UkeUsbGicWaitRwp(Gicd);

    /* 2. Ensure Group 1 Non-Secure */
    grp = READ_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_IGROUPR_BASE + reg) / 4U]);
    if ((grp & mask) == 0U) {
        WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_IGROUPR_BASE + reg) / 4U], grp | mask);
    }

    /* 3. Ensure Level-sensitive (0b00) in GICD_ICFGR */
    creg = (IntId >> 4U) * 4U;
    csh  = (IntId & 15U) * 2U;
    icfg = READ_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ICFGR_BASE + creg) / 4U]);
    if (((icfg >> csh) & 3U) != 0U) {
        WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ICFGR_BASE + creg) / 4U], icfg & ~(3U << csh));
    }

    /* 4. Unmask priority if raised to >= 0xF0 */
    preg = (IntId & ~3U);
    psh  = (IntId & 3U) * 8U;
    prw  = READ_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_IPRIORITYR_BASE + preg) / 4U]);
    if (((prw >> psh) & 0xFFU) >= 0xF0U) {
        prw = (prw & ~(0xFFU << psh)) | (0x50U << psh);
        WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_IPRIORITYR_BASE + preg) / 4U], prw);
    }

    /* 5. Clear stale Distributor pending latch (and stuck active bit if any) */
    WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ICPENDR_BASE + reg) / 4U], mask);
    if ((READ_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ISACTIVER_BASE + reg) / 4U]) & mask) != 0U) {
        WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ICACTIVER_BASE + reg) / 4U], mask);
    }
    UkeUsbGicWaitRwp(Gicd);

    /* 6. Refresh GICD_IROUTER[IntId] to force GIC-600 Distributor->Redistributor re-sync */
    roff = UKE_USB_GICD_IROUTER_BASE + IntId * 8U;
    WRITE_REGISTER_ULONG(&Gicd[roff / 4U],       (ULONG)(TargetRouter & 0xFFFFFFFFULL));
    WRITE_REGISTER_ULONG(&Gicd[(roff + 4U) / 4U], (ULONG)(TargetRouter >> 32U));
    UkeUsbGicWaitRwp(Gicd);

    /* 7. Re-enable SPI */
    WRITE_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ISENABLER_BASE + reg) / 4U], mask);
    (void)READ_REGISTER_ULONG(&Gicd[(UKE_USB_GICD_ISENABLER_BASE + reg) / 4U]);
    UkeUsbBarrier();
}

/*
 * Detect and self-heal SM7675 GIC-600 stuck-SPI 1/1/0 (EN=1, PEND=1, ACT=0) on
 * USB xHCI GSIV 165. Requires two observations separated by 20 ms with static
 * ERDP0 so normal in-flight ISR latency never triggers a false heal.
 */
static BOOLEAN UkeUsbCheckAndHealXhciIrqLocked(_Inout_ PUKE_USB_PHY_CTX Ctx)
{
    volatile ULONG *xhci;
    volatile ULONG *gicd;
    ULONG reg;
    ULONG usbcmd1, usbsts1, en1, pend1, act1;
    ULONG usbcmd2, usbsts2, en2, pend2, act2;
    ULONG rtsoff;
    ULONG erdp1 = 0U, erdp2 = 0U;
    BOOLEAN hasErdp = FALSE;
    ULONGLONG targetRt = 0ULL;
    ULONG postSts;

    UkeUsbEnsureDwc3PagesMapped(Ctx);
    if (!UkeUsbIsControllerPoweredAndClocked(Ctx)) {
        return FALSE;
    }
    xhci = Ctx->XhciCapPage;
    gicd = Ctx->GicdPage;
    if (xhci == NULL || gicd == NULL) {
        return FALSE;
    }

    reg     = (UKE_USB_XHCI_GSIV >> 5U) * 4U;
    usbcmd1 = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBCMD_OFF / 4U]);
    usbsts1 = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBSTS_OFF / 4U]);
    en1     = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISENABLER_BASE + reg) / 4U]);
    pend1   = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISPENDR_BASE + reg) / 4U]);
    act1    = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISACTIVER_BASE + reg) / 4U]);

    if (!UkeUsbIsXhciIrqWedged(usbcmd1, usbsts1, en1, pend1, act1, UKE_USB_XHCI_GSIV)) {
        return FALSE;
    }

    rtsoff = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_RTSOFF_OFF / 4U]) & 0xFFFFFFE0U;
    if (rtsoff + UKE_USB_XHCI_ERDP0_REL_OFF + 8U <= UKE_USB_XHCI_MMIO_SPAN) {
        erdp1 = READ_REGISTER_ULONG(&xhci[(rtsoff + UKE_USB_XHCI_ERDP0_REL_OFF) / 4U]);
        hasErdp = TRUE;
    }

    UkeUsbSleepMs(20U);
    if (InterlockedCompareExchange(&Ctx->DeviceReady, 1, 1) == 0 ||
        !UkeUsbIsControllerPoweredAndClocked(Ctx)) {
        return FALSE;
    }

    usbcmd2 = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBCMD_OFF / 4U]);
    usbsts2 = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBSTS_OFF / 4U]);
    en2     = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISENABLER_BASE + reg) / 4U]);
    pend2   = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISPENDR_BASE + reg) / 4U]);
    act2    = READ_REGISTER_ULONG(&gicd[(UKE_USB_GICD_ISACTIVER_BASE + reg) / 4U]);
    if (hasErdp) {
        erdp2 = READ_REGISTER_ULONG(&xhci[(rtsoff + UKE_USB_XHCI_ERDP0_REL_OFF) / 4U]);
    }

    if (!UkeUsbIsXhciIrqWedged(usbcmd2, usbsts2, en2, pend2, act2, UKE_USB_XHCI_GSIV) ||
        (hasErdp && erdp2 != erdp1)) {
        return FALSE;
    }

    /* Pass 1: Heal GIC-600 SPI 165 anchored to boot CPU 0 (MPIDR=0, IRM=0). */
    UkeUsbGicHealSpi(gicd, UKE_USB_XHCI_GSIV, targetRt);
    UkeUsbSleepMs(5U);
    postSts = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBSTS_OFF / 4U]);

    /* Pass 2: If still wedged on CPU 0, bounce router to current live PE (or CPU 1) to kick GIC-600. */
    if ((postSts & UKE_USB_XHCI_USBSTS_EINT) != 0U) {
        ULONGLONG bounceRt = 0x100ULL;
#if defined(_M_ARM64)
        ULONGLONG mpidr = (ULONGLONG)_ReadStatusReg(ARM64_SYSREG(3, 0, 0, 0, 5));
        ULONGLONG curAff = mpidr & 0x000000FF00FFFFFFULL;
        if (curAff != 0ULL) {
            bounceRt = curAff;
        }
#endif
        targetRt = bounceRt;
        UkeUsbGicHealSpi(gicd, UKE_USB_XHCI_GSIV, targetRt);
        UkeUsbSleepMs(5U);
        postSts = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBSTS_OFF / 4U]);
    }

    Ctx->XhciIrqHealCount++;
    if ((postSts & UKE_USB_XHCI_USBSTS_EINT) == 0U) {
        Ctx->XhciIrqHealClearedCount++;
    }
    Ctx->XhciIrqLastBeforeSts = usbsts2;
    Ctx->XhciIrqLastAfterSts  = postSts;
    Ctx->XhciIrqLastRouterLo  = (ULONG)(targetRt & 0xFFFFFFFFULL);
    Ctx->Status.XhciUsbCmd    = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_USBCMD_OFF / 4U]);
    Ctx->Status.XhciUsbSts    = postSts;
    Ctx->Status.XhciPortSc1   = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_PORTSC1_OFF / 4U]);
    Ctx->Status.XhciPortSc2   = READ_REGISTER_ULONG(&xhci[UKE_USB_XHCI_PORTSC2_OFF / 4U]);
    return TRUE;
}

static VOID UkeUsbExecuteBringupLocked(_Inout_ PUKE_USB_PHY_CTX Ctx, _In_ BOOLEAN ApplyHost)
{
    Ctx->Status.StructSize = (unsigned int)sizeof(UKE_USB_PHY_STATUS);
    Ctx->Status.AbiVersion = UKE_USB_PHY_ABI_VERSION;

    if (ApplyHost) {
        UkeUsbPublishUefiTelemetry();
        (void)UkeUsbEnsureSmmuBypass(Ctx);
        (void)UkeUsbConfigureEusb2Repeater(Ctx, TRUE);
        (void)UkeUsbConfigureWcd939x(Ctx, TRUE);
        UkeUsbRefreshPhyAndControllerTelemetry(Ctx, TRUE);
        (void)UkeUsbCheckAndHealXhciIrqLocked(Ctx);
        (void)UkeUsbSyncTypecOrientationLocked(Ctx);
        Ctx->Status.ApplyCount++;
    } else {
        (void)UkeUsbConfigureEusb2Repeater(Ctx, FALSE);
        (void)UkeUsbConfigureWcd939x(Ctx, FALSE);
        UkeUsbRefreshPhyAndControllerTelemetry(Ctx, FALSE);
    }

    UkeUsbPublishRegistryTelemetry(&Ctx->Status);
    UkeUsbPublishQuirkTelemetry(Ctx);
}

static EVT_WDF_WORKITEM UkeUsbBringupWorkItemCb;
static VOID UkeUsbBringupWorkItemCb(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) != 0) {
        UkeUsbExecuteBringupLocked(ctx, TRUE);
        UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_BRINGUP_DONE);
    }
    WdfWaitLockRelease(ctx->IoLock);
}

static EVT_WDF_WORKITEM UkeUsbGuardWorkItemCb;
static VOID UkeUsbGuardWorkItemCb(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);
    BOOLEAN pnpReapply;
    BOOLEAN fixed;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
        return;
    }

    pnpReapply = (InterlockedExchange(&ctx->PendingPnpReapply, 0) != 0) ? TRUE : FALSE;

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) != 0) {
        BOOLEAN healed;
        if (pnpReapply) {
            (void)UkeUsbEnsureSmmuBypass(ctx);
        }
        fixed = UkeUsbEnforceDwc3QuirksLocked(ctx, TRUE);
        healed = UkeUsbCheckAndHealXhciIrqLocked(ctx);
        if (fixed || healed || pnpReapply) {
            UkeUsbPublishRegistryTelemetry(&ctx->Status);
            UkeUsbPublishQuirkTelemetry(ctx);
        }
    }
    WdfWaitLockRelease(ctx->IoLock);
}

static EVT_WDF_TIMER UkeUsbGuardTimerCb;
static VOID UkeUsbGuardTimerCb(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) != 0 &&
        ctx->GuardWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->GuardWorkItem);
    }
}

static VOID UkeUsbArmTypecPoll(PUKE_USB_PHY_CTX Ctx)
{
    ULONG delay = Ctx->DisplayOff ? UKE_USB_TYPEC_DISPLAY_OFF_MS : UKE_USB_TYPEC_POLL_MS;
    (void)WdfTimerStart(Ctx->TypecTimer, WDF_REL_TIMEOUT_IN_MS(delay));
}

static NTSTATUS UkeUsbDisplayChanged(LPCGUID Guid, PVOID Value, ULONG Length, PVOID Context)
{
    PUKE_USB_PHY_CTX ctx = Context;
    BOOLEAN off;

    UNREFERENCED_PARAMETER(Guid);
    if (Value == NULL || Length < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    off = (*(const ULONG *)Value == 0U);
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (ctx->DisplayOff != off) {
        ctx->DisplayOff = off;
        if (ctx->DeviceReady) {
            if (off) {
                UkeUsbArmTypecPoll(ctx);
            } else {
                WdfWorkItemEnqueue(ctx->TypecWorkItem);
            }
        }
    }
    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static VOID UkeUsbPmicNotification(PVOID Context, PVOID Owner, PVOID Cci)
{
    PUKE_USB_PHY_CTX ctx = Context;
    if ((ULONG_PTR)Owner == UKE_ADSP_PMIC_UCSI_OWNER &&
        UkeAdspUcsiConnectorChanged((ULONG)(ULONG_PTR)Cci) && ctx->DeviceReady) {
        WdfWorkItemEnqueue(ctx->TypecWorkItem);
    }
}

static EVT_WDF_WORKITEM UkeUsbTypecWorkItemCb;
static VOID UkeUsbTypecWorkItemCb(_In_ WDFWORKITEM WorkItem)
{
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);
    BOOLEAN switched;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) != 0) {
        ULONG prevMisc = ctx->TypecLastMiscSts;
        BOOLEAN healed;
        switched = UkeUsbSyncTypecOrientationLocked(ctx);
        healed = UkeUsbCheckAndHealXhciIrqLocked(ctx);
        UkeUsbArmTypecPoll(ctx);
        if (switched || healed || ctx->TypecLastMiscSts != prevMisc) {
            UkeUsbPublishRegistryTelemetry(&ctx->Status);
            UkeUsbPublishQuirkTelemetry(ctx);
        }
    }
    WdfWaitLockRelease(ctx->IoLock);
}

static EVT_WDF_TIMER UkeUsbTypecTimerCb;
static VOID UkeUsbTypecTimerCb(_In_ WDFTIMER Timer)
{
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) != 0 &&
        ctx->TypecWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->TypecWorkItem);
    }
}

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE UkeUsbHostControllerNotifyCb;
static NTSTATUS UkeUsbHostControllerNotifyCb(_In_ PVOID NotificationStructure, _Inout_opt_ PVOID Context)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION ev = (PDEVICE_INTERFACE_CHANGE_NOTIFICATION)NotificationStructure;
    PUKE_USB_PHY_CTX ctx = (PUKE_USB_PHY_CTX)Context;

    if (ctx == NULL || ev == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
        return STATUS_SUCCESS;
    }

    InterlockedIncrement(&ctx->UsbHostPnpEvents);
    if (RtlCompareMemory(&ev->Event, &GUID_DEVICE_INTERFACE_ARRIVAL, sizeof(GUID)) == sizeof(GUID)) {
        InterlockedExchange(&ctx->PendingPnpReapply, 1);
        if (ctx->GuardWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->GuardWorkItem);
        }
        /* Also run a single deferred pass once USBXHCI finishes StartDevice/HCRST. */
        if (ctx->GuardTimer != NULL) {
            (void)WdfTimerStart(ctx->GuardTimer, WDF_REL_TIMEOUT_IN_MS(UKE_USB_DWC3_GUARD_PERIOD_MS));
        }
    } else if (RtlCompareMemory(&ev->Event, &GUID_DEVICE_INTERFACE_REMOVAL, sizeof(GUID)) == sizeof(GUID)) {
        if (ctx->GuardTimer != NULL) {
            (void)WdfTimerStop(ctx->GuardTimer, FALSE);
        }
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL UkeUsbEvtIoDeviceControl;
static VOID UkeUsbEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t infoBytes = 0;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
        WdfRequestComplete(Request, STATUS_DEVICE_POWERED_OFF);
        return;
    }

    /* Enforce SYSTEM / elevated Administrator access on mutating USB PHY control IOCTLs (S2).
     * Read-only IOCTL_UKE_USB_PHY_GET_STATUS is allowed for diagnostics without SE_LOAD_DRIVER_PRIVILEGE. */
    if (IoControlCode != IOCTL_UKE_USB_PHY_GET_STATUS &&
        WdfRequestGetRequestorMode(Request) != KernelMode &&
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_LOAD_DRIVER_PRIVILEGE), UserMode)) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }

    if (IoControlCode == IOCTL_UKE_USB_PHY_GET_STATUS ||
        IoControlCode == IOCTL_UKE_USB_PHY_REAPPLY_HOST) {
        UKE_USB_PHY_STATUS *outBuf = NULL;
        size_t outLen = 0;

        if (OutputBufferLength < sizeof(UKE_USB_PHY_STATUS)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, 0);
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_USB_PHY_STATUS), (PVOID *)&outBuf, &outLen);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->IoLock, NULL);
            if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
                status = STATUS_DEVICE_POWERED_OFF;
            } else {
                UkeUsbExecuteBringupLocked(ctx, (IoControlCode == IOCTL_UKE_USB_PHY_REAPPLY_HOST) ? TRUE : FALSE);
                RtlCopyMemory(outBuf, &ctx->Status, sizeof(UKE_USB_PHY_STATUS));
                infoBytes = sizeof(UKE_USB_PHY_STATUS);
            }
            WdfWaitLockRelease(ctx->IoLock);
        }
    } else if (IoControlCode == IOCTL_UKE_USB_PHY_SET_DP_AUX) {
        PLONG inLane = NULL;
        ULONG obs407 = 0U;

        if (InputBufferLength < sizeof(LONG)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, 0);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(LONG), (PVOID *)&inLane, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->IoLock, NULL);
            if (InterlockedCompareExchange(&ctx->DeviceReady, 1, 1) == 0) {
                status = STATUS_DEVICE_POWERED_OFF;
            } else {
                status = UkeUsbRouteWcdDpAuxLocked(ctx, *inLane, &obs407);
            }
            WdfWaitLockRelease(ctx->IoLock);

            if (NT_SUCCESS(status) && OutputBufferLength >= sizeof(ULONG)) {
                PULONG outReg = NULL;
                if (NT_SUCCESS(WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outReg, NULL))) {
                    *outReg = obs407;
                    infoBytes = sizeof(ULONG);
                }
            }
        }
    }

    WdfRequestCompleteWithInformation(Request, status, infoBytes);
}

static EVT_WDF_DEVICE_PREPARE_HARDWARE UkeUsbEvtPrepareHardware;
static NTSTATUS UkeUsbEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;

    UNREFERENCED_PARAMETER(ResourcesRaw);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_PREPARE_HW);

    ctx->HasI2cConn = FALSE;
    ctx->HasResetGpio = FALSE;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL || desc->Type != CmResourceTypeConnection) {
            continue;
        }
        if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C) {
            if (!ctx->HasI2cConn) {
                ctx->I2cConnId.LowPart = desc->u.Connection.IdLowPart;
                ctx->I2cConnId.HighPart = (LONG)desc->u.Connection.IdHighPart;
                ctx->HasI2cConn = TRUE;
            }
        } else if (desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                   desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            if (!ctx->HasResetGpio) {
                ctx->ResetGpioConnId.LowPart = desc->u.Connection.IdLowPart;
                ctx->ResetGpioConnId.HighPart = (LONG)desc->u.Connection.IdHighPart;
                ctx->HasResetGpio = TRUE;
            }
        }
    }

    UkeUsbWriteParamDword(L"HasI2cConn", ctx->HasI2cConn ? 1U : 0U);
    UkeUsbWriteParamDword(L"HasResetGpio", ctx->HasResetGpio ? 1U : 0U);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_PREPARE_HW_OK);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_RELEASE_HARDWARE UkeUsbEvtReleaseHardware;
static NTSTATUS UkeUsbEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayRegistration);
        ctx->DisplayRegistration = NULL;
    }
    if (ctx->PmicNotificationRegistration != NULL) {
        ExUnregisterCallback(ctx->PmicNotificationRegistration);
        ctx->PmicNotificationRegistration = NULL;
    }
    if (ctx->PmicNotification != NULL) {
        ObDereferenceObject(ctx->PmicNotification);
        ctx->PmicNotification = NULL;
    }
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    InterlockedExchange(&ctx->DeviceReady, 0);
    WdfWaitLockRelease(ctx->IoLock);
    if (ctx->UsbHostNotifyHandle != NULL) {
        (void)IoUnregisterPlugPlayNotificationEx(ctx->UsbHostNotifyHandle);
        ctx->UsbHostNotifyHandle = NULL;
    }
    if (ctx->GuardTimer != NULL) {
        (void)WdfTimerStop(ctx->GuardTimer, TRUE);
    }
    if (ctx->TypecTimer != NULL) {
        (void)WdfTimerStop(ctx->TypecTimer, TRUE);
    }
    if (ctx->BringupWorkItem != NULL) {
        WdfWorkItemFlush(ctx->BringupWorkItem);
    }
    if (ctx->GuardWorkItem != NULL) {
        WdfWorkItemFlush(ctx->GuardWorkItem);
    }
    if (ctx->TypecWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TypecWorkItem);
    }

    WdfWaitLockAcquire(ctx->IoLock, NULL);
    UkeUsbUnmapDwc3Pages(ctx);
    UkeUsbCloseTargets(ctx);
    ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    WdfWaitLockRelease(ctx->IoLock);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_ENTRY UkeUsbEvtD0Entry;
static NTSTATUS UkeUsbEvtD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(Device);

    if (ctx->PmicNotification == NULL) {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES attrs;

        RtlInitUnicodeString(&name, UKE_ADSP_PMIC_NOTIFICATION_CALLBACK);
        InitializeObjectAttributes(&attrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        if (NT_SUCCESS(ExCreateCallback(&ctx->PmicNotification, &attrs, TRUE, TRUE))) {
            ctx->PmicNotificationRegistration = ExRegisterCallback(ctx->PmicNotification,
                UkeUsbPmicNotification, ctx);
        }
    }
    if (ctx->DisplayRegistration == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
            &kConsoleDisplayState, UkeUsbDisplayChanged, ctx, &ctx->DisplayRegistration);
    }
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    ctx->WcdPageValid = FALSE;
    InterlockedExchange(&ctx->DeviceReady, 1);
    WdfWaitLockRelease(ctx->IoLock);
    if (ctx->BringupWorkItem != NULL && PreviousState != WdfPowerDeviceD3Final) {
        WdfWorkItemEnqueue(ctx->BringupWorkItem);
    }
    if (ctx->GuardTimer != NULL) {
        (void)WdfTimerStart(ctx->GuardTimer, WDF_REL_TIMEOUT_IN_MS(UKE_USB_DWC3_GUARD_PERIOD_MS));
    }
    WdfWorkItemEnqueue(ctx->TypecWorkItem);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_D0_ENTRY_OK);
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_D0_EXIT UkeUsbEvtD0Exit;
static NTSTATUS UkeUsbEvtD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(Device);

    UNREFERENCED_PARAMETER(TargetState);
    WdfWaitLockAcquire(ctx->IoLock, NULL);
    InterlockedExchange(&ctx->DeviceReady, 0);
    WdfWaitLockRelease(ctx->IoLock);
    if (ctx->GuardTimer != NULL) {
        (void)WdfTimerStop(ctx->GuardTimer, TRUE);
    }
    if (ctx->TypecTimer != NULL) {
        (void)WdfTimerStop(ctx->TypecTimer, TRUE);
    }
    WdfWorkItemFlush(ctx->BringupWorkItem);
    WdfWorkItemFlush(ctx->TypecWorkItem);
    WdfWorkItemFlush(ctx->GuardWorkItem);
    /* Stop timers again in case a racing workitem re-armed one right before DeviceReady cleared. */
    if (ctx->GuardTimer != NULL) {
        (void)WdfTimerStop(ctx->GuardTimer, TRUE);
    }
    if (ctx->TypecTimer != NULL) {
        (void)WdfTimerStop(ctx->TypecTimer, TRUE);
    }
    return STATUS_SUCCESS;
}

static EVT_WDF_DEVICE_SELF_MANAGED_IO_INIT UkeUsbEvtSelfManagedIoInit;
static NTSTATUS UkeUsbEvtSelfManagedIoInit(_In_ WDFDEVICE Device)
{
    PUKE_USB_PHY_CTX ctx = UkeUsbPhyGetCtx(Device);

    if (ctx->UsbHostNotifyHandle == NULL) {
        (void)IoRegisterPlugPlayNotification(
            EventCategoryDeviceInterfaceChange,
            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
            (PVOID)&GUID_UKE_USB_HOST_CONTROLLER,
            WdfDriverWdmGetDriverObject(WdfGetDriver()),
            UkeUsbHostControllerNotifyCb,
            ctx,
            &ctx->UsbHostNotifyHandle
        );
    }
    if (ctx->BringupWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->BringupWorkItem);
    }
    if (ctx->GuardTimer != NULL) {
        (void)WdfTimerStart(ctx->GuardTimer, WDF_REL_TIMEOUT_IN_MS(UKE_USB_DWC3_GUARD_PERIOD_MS));
    }
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_SELF_MANAGED_OK);
    return STATUS_SUCCESS;
}

static EVT_WDF_DRIVER_DEVICE_ADD UkeUsbEvtDeviceAdd;
static NTSTATUS UkeUsbEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queueCfg;
    WDF_WORKITEM_CONFIG workCfg;
    WDF_TIMER_CONFIG timerCfg;
    WDFDEVICE device = NULL;
    WDFQUEUE queue = NULL;
    PUKE_USB_PHY_CTX ctx;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_DEVICE_ADD);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = UkeUsbEvtPrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = UkeUsbEvtReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry = UkeUsbEvtD0Entry;
    pnpCallbacks.EvtDeviceD0Exit = UkeUsbEvtD0Exit;
    pnpCallbacks.EvtDeviceSelfManagedIoInit = UkeUsbEvtSelfManagedIoInit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_USB_PHY_CTX);
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeUsbPhyGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->IoLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&workCfg, UkeUsbBringupWorkItemCb);
    workCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&workCfg, &attrs, &ctx->BringupWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&workCfg, UkeUsbGuardWorkItemCb);
    workCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&workCfg, &attrs, &ctx->GuardWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, UkeUsbGuardTimerCb);
    timerCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfTimerCreate(&timerCfg, &attrs, &ctx->GuardTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG_INIT(&workCfg, UkeUsbTypecWorkItemCb);
    workCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWorkItemCreate(&workCfg, &attrs, &ctx->TypecWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, UkeUsbTypecTimerCb);
    timerCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfTimerCreate(&timerCfg, &attrs, &ctx->TypecTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchSequential);
    queueCfg.PowerManaged = WdfFalse; /* Complete cross-driver AUX IOCTLs even after D0 exit. */
    queueCfg.EvtIoDeviceControl = UkeUsbEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &queueCfg, &attrs, &queue);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    (void)WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_USB_PHY, NULL);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_DEVICE_ADD_OK);
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS status;

    UkeUsbInitTelemetryPath(RegistryPath);
    UkeUsbWriteParamDword(L"DiagStep", UKE_USB_STEP_DRIVER_ENTRY);

    WDF_DRIVER_CONFIG_INIT(&cfg, UkeUsbEvtDeviceAdd);
    cfg.DriverPoolTag = UKE_USB_PHY_POOL_TAG;

    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    return status;
}
