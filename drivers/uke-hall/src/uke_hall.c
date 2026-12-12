// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <gpio.h>
#include <vhf.h>
#include <initguid.h>
#include <poclass.h>
#pragma warning(pop)
#include "uke_hall_proto.h"

/* Standard Windows GUID_DEVICE_SYS_BUTTON & GUID_DEVICE_LID (poclass.h) */
DEFINE_GUID(
    GUID_UKE_DEVICE_SYS_BUTTON,
    0x4AFA3D53U, 0x74A7U, 0x11D0U, 0xBEU, 0x5EU, 0x00U, 0xA0U, 0xC9U, 0x06U, 0x28U, 0x57U
);
DEFINE_GUID(
    GUID_UKE_DEVICE_LID,
    0x4AFA3D52U, 0x74A7U, 0x11D0U, 0xBEU, 0x5EU, 0x00U, 0xA0U, 0xC9U, 0x06U, 0x28U, 0x57U
);

/* GUID_CONSOLE_DISPLAY_STATE */
DEFINE_GUID(
    GUID_UKE_HALL_DISPLAY_STATE,
    0x6FE69556U, 0x704AU, 0x47A0U, 0x8FU, 0x24U, 0xC2U, 0x8DU, 0x93U, 0x6FU, 0xDAU, 0x47U
);

#define UKE_HALL_MAX_GPIO_IO        2U
#define UKE_HALL_MAX_GPIO_INT       2U
#define UKE_HALL_REG_MAX_CHARS      191U
#define UKE_HALL_GPIO_IO_TIMEOUT_MS 1500U
#define UKE_HALL_INIT_DELAY_MS      200U

enum {
    UKE_HALL_STEP_DRIVER_ENTRY    = 1,
    UKE_HALL_STEP_DEVICE_ADD      = 2,
    UKE_HALL_STEP_VHF_CREATE      = 3,
    UKE_HALL_STEP_DEVICE_ADD_OK   = 4,
    UKE_HALL_STEP_PREPARE_HW      = 5,
    UKE_HALL_STEP_OPEN_GPIO       = 6,
    UKE_HALL_STEP_PREPARE_HW_OK   = 7,
    UKE_HALL_STEP_D0_ENTRY        = 8,
    UKE_HALL_STEP_VHF_START       = 9,
    UKE_HALL_STEP_D0_ENTRY_OK     = 10,
    UKE_HALL_STEP_SELF_MANAGED_OK = 11,
    UKE_HALL_STEP_WORK_ENTER      = 0x21,
    UKE_HALL_STEP_GPIO_READ_PRE   = 0x22,
    UKE_HALL_STEP_GPIO_READ_POST  = 0x23,
    UKE_HALL_STEP_SLATE_PRE       = 0x24,
    UKE_HALL_STEP_SLATE_POST      = 0x25,
    UKE_HALL_STEP_GPIO_OPEN_PRE   = 0x61,
    UKE_HALL_STEP_GPIO_OPEN_POST  = 0x62,
    UKE_HALL_STEP_VHF_START_POST  = 0x91
};

#define UKE_HALL_DIAG_SKIP_GPIO_OPEN  0x01U
#define UKE_HALL_DIAG_SKIP_GPIO_READ  0x02U
#define UKE_HALL_DIAG_SKIP_VHF        0x04U
#define UKE_HALL_DIAG_SKIP_TIMER      0x08U
#define UKE_HALL_DIAG_SKIP_INIT_WI    0x10U
#define UKE_HALL_DIAG_SKIP_SLATE      0x20U
#define UKE_HALL_DIAG_SKIP_TELEM      0x40U
#define UKE_HALL_DIAG_TRACE_FILE      0x80U

typedef struct _UKE_HALL_CTX {
    WDFDEVICE       Device;
    WDFWAITLOCK     StateLock;
    WDFSPINLOCK     SnapLock;
    WDFSPINLOCK     LidLock;
    WDFQUEUE        LidEventQueue;
    WDFTIMER        DebounceTimer;
    PVOID           DisplayStateRegistration;
    volatile LONG   DisplayOff;
    BOOLEAN         PollInitialized;
    WDFWORKITEM     SampleWorkItem;
    VHFHANDLE       VhfHandle;
    BOOLEAN         VhfStarted;
    volatile LONG   DeviceReady;
    volatile LONG   InitialForceEmitPending;
    volatile LONG   SampleInFlight;

    ULONG           GpioIoCount;
    LARGE_INTEGER   GpioIoConnId[UKE_HALL_MAX_GPIO_IO];
    WDFIOTARGET     GpioIoTarget[UKE_HALL_MAX_GPIO_IO];

    ULONG           GpioIntCount;
    WDFINTERRUPT    Interrupts[UKE_HALL_MAX_GPIO_INT];

    ULONG           DebounceMs;
    ULONG           DiagMask;
    uke_u8          ActiveLowMask;
    uke_u8          EnableSleepOnLidClose;
    uke_u8          EnableNativeLidSwitch;
    uke_u8          SyncSlateModeReg;
    BOOLEAN         InitialSampled;
    ULONG           LivePublished; /* 0 = none, otherwise last successful value + 1 */
    ULONG           LiveFailures;
    uke_u8          InitialRaw;

    BOOLEAN         HasPendingLidEvent;
    ULONG           PendingLidEventMask;
    UKE_HALL_DEBOUNCE DebounceFilter;

    volatile LONG   IrqCount;
    volatile LONG   SlotIrqCount[UKE_HALL_MAX_GPIO_INT];
    volatile LONG   SysBtnCapsCount;
    volatile LONG   SysBtnEventReqCount;
    volatile LONG   SysBtnEventCompCount;
    ULONG           LastFlushedIrqCount;
    ULONG           LastFlushedCapsCount;
    ULONG           LastFlushedEventCompCount;
    ULONG           LastLidEventMask;
    ULONG           LidCloseCount;
    ULONG           LidOpenCount;
    ULONG           TableEnterCount;
    ULONG           TableExitCount;
    ULONG           ReportCount;
    ULONG           LastGpioReadStatus;
    ULONG           LastSlateSyncStatus;

    UKE_HALL_STATE  CurrentState;
    UKE_HALL_STATE  SnapState;
    uke_u8          SnapInitialRaw;
    ULONG           SnapGpioIoCount;
    ULONG           SnapGpioIntCount;
    uke_u8          SnapEnableSleep;
    uke_u8          SnapEnableNativeLid;
    uke_u8          ReportBuf[UKE_HALL_MAX_REPORT_LEN];
} UKE_HALL_CTX, *PUKE_HALL_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_HALL_CTX, UkeHallGetCtx);

static WCHAR g_UkeHallSvcPathBuf[UKE_HALL_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeHallSvcPath = { 0, 0, NULL };
static WCHAR g_UkeHallTracePathBuf[UKE_HALL_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeHallTracePath = { 0, 0, NULL };
static volatile LONG g_UkeHallTraceLines = 0;
static volatile LONG g_UkeHallTraceEnabled = 0;

static VOID UkeHallFormatHex8(_In_ ULONG Val, _Out_writes_(8) CHAR *OutBuf)
{
    static const CHAR hex[] = "0123456789abcdef";
    ULONG i;
    for (i = 0U; i < 8U; ++i) {
        OutBuf[i] = hex[(Val >> ((7U - i) * 4U)) & 0xFU];
    }
}

static VOID UkeHallLoadTracePath(VOID);

static VOID UkeHallTraceDirect(_In_ ULONG Step, _In_ ULONG Extra)
{
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    CHAR line[40];
    ULONG n;
    NTSTATUS st;

    if (InterlockedCompareExchange(&g_UkeHallTraceEnabled, 0, 0) == 0 ||
        KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    n = (ULONG)InterlockedIncrement(&g_UkeHallTraceLines);
    if (n > 64U) {
        return;
    }
    if (g_UkeHallTracePath.Length == 0 || g_UkeHallTracePath.Buffer == NULL) {
        UkeHallLoadTracePath();
    }
    if (g_UkeHallTracePath.Length == 0 || g_UkeHallTracePath.Buffer == NULL) {
        return;
    }

    /* "step=XXXXXXXX v=XXXXXXXX\r\n" (26 bytes) */
    line[0] = 's'; line[1] = 't'; line[2] = 'e'; line[3] = 'p'; line[4] = '=';
    UkeHallFormatHex8(Step, line + 5);
    line[13] = ' '; line[14] = 'v'; line[15] = '=';
    UkeHallFormatHex8(Extra, line + 16);
    line[24] = '\r'; line[25] = '\n';

    InitializeObjectAttributes(&oa, &g_UkeHallTracePath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(
        &hFile,
        FILE_APPEND_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN_IF,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
        NULL,
        0
    );
    if (NT_SUCCESS(st) && hFile != NULL) {
        (void)ZwWriteFile(hFile, NULL, NULL, NULL, &iosb, line, 26U, NULL, NULL);
        ZwClose(hFile);
    }
}

static VOID UkeHallInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }

    charCount = (ULONG)RegistryPath->Length / (ULONG)sizeof(WCHAR);
    if (charCount == 0U || charCount > UKE_HALL_REG_MAX_CHARS) {
        return;
    }

    for (i = 0U; i < charCount; ++i) {
        g_UkeHallSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeHallSvcPathBuf[charCount] = L'\0';

    g_UkeHallSvcPath.Buffer = g_UkeHallSvcPathBuf;
    g_UkeHallSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeHallSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static NTSTATUS UkeHallOpenParametersKey(_In_ ACCESS_MASK Access, _Out_ HANDLE *OutParamsKey)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    NTSTATUS status;

    *OutParamsKey = NULL;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeHallSvcPath.Length == 0 ||
        g_UkeHallSvcPath.Buffer == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeHallSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_READ | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, Access, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ZwClose(svcKey);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    *OutParamsKey = paramsKey;
    return STATUS_SUCCESS;
}

static VOID UkeHallWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    HANDLE paramsKey = NULL;
    UNICODE_STRING uValName;

    if (!NT_SUCCESS(UkeHallOpenParametersKey(KEY_SET_VALUE, &paramsKey))) {
        return;
    }
    RtlInitUnicodeString(&uValName, ValueName);
    (void)ZwSetValueKey(paramsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
    ZwClose(paramsKey);
}

static BOOLEAN UkeHallReadParamDword(_In_ PCWSTR ValueName, _Out_ ULONG *OutValue)
{
    HANDLE paramsKey = NULL;
    UNICODE_STRING uValName;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resLen = 0U;
    NTSTATUS status;

    *OutValue = 0U;
    if (!NT_SUCCESS(UkeHallOpenParametersKey(KEY_READ, &paramsKey))) {
        return FALSE;
    }

    RtlInitUnicodeString(&uValName, ValueName);
    status = ZwQueryValueKey(paramsKey, &uValName, KeyValuePartialInformation, buf, sizeof(buf), &resLen);
    ZwClose(paramsKey);
    if (!NT_SUCCESS(status) || info->Type != REG_DWORD || info->DataLength != sizeof(ULONG)) {
        return FALSE;
    }

    RtlCopyMemory(OutValue, info->Data, sizeof(ULONG));
    return TRUE;
}

static VOID UkeHallLoadTracePath(VOID)
{
    HANDLE paramsKey = NULL;
    UNICODE_STRING uValName;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + (UKE_HALL_REG_MAX_CHARS + 1U) * sizeof(WCHAR)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG resLen = 0U;
    NTSTATUS status;
    ULONG charCount = 0U;

    if (NT_SUCCESS(UkeHallOpenParametersKey(KEY_READ, &paramsKey))) {
        RtlInitUnicodeString(&uValName, L"TraceFile");
        status = ZwQueryValueKey(paramsKey, &uValName, KeyValuePartialInformation, buf, sizeof(buf), &resLen);
        ZwClose(paramsKey);
        if (NT_SUCCESS(status) && info->Type == REG_SZ && info->DataLength >= sizeof(WCHAR)) {
            const WCHAR *src = (const WCHAR *)info->Data;
            ULONG maxChars = info->DataLength / (ULONG)sizeof(WCHAR);
            while (charCount < maxChars && charCount < UKE_HALL_REG_MAX_CHARS && src[charCount] != L'\0') {
                g_UkeHallTracePathBuf[charCount] = src[charCount];
                charCount++;
            }
        }
    }

    if (charCount == 0U) {
        g_UkeHallTracePath.Buffer = NULL;
        g_UkeHallTracePath.Length = 0U;
        g_UkeHallTracePath.MaximumLength = 0U;
        return;
    }
    g_UkeHallTracePathBuf[charCount] = L'\0';
    g_UkeHallTracePath.Buffer = g_UkeHallTracePathBuf;
    g_UkeHallTracePath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeHallTracePath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static VOID UkeHallRecordStepEx(_In_ ULONG Step, _In_ ULONG Extra)
{
    UkeHallWriteParamDword(L"DiagStep", Step);
    UkeHallTraceDirect(Step, Extra);
}

static VOID UkeHallRecordStep(_In_ ULONG Step)
{
    UkeHallRecordStepEx(Step, 0U);
}

static VOID UkeHallRecordFailure(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    UkeHallWriteParamDword(L"FailStep", Step);
    UkeHallWriteParamDword(L"LastError", (ULONG)Status);
    UkeHallTraceDirect(0xF000U | (Step & 0xFFFU), (ULONG)Status);
}

static VOID UkeHallLoadConfig(_In_ PUKE_HALL_CTX Ctx)
{
    ULONG val = 0U;

    if (UkeHallReadParamDword(L"DiagMask", &val)) {
        Ctx->DiagMask = val;
    } else {
        Ctx->DiagMask = 0U;
    }
    InterlockedExchange(
        &g_UkeHallTraceEnabled,
        ((Ctx->DiagMask & UKE_HALL_DIAG_TRACE_FILE) != 0U) ? 1 : 0
    );
    UkeHallWriteParamDword(L"HallDiagMask", Ctx->DiagMask);

    if (UkeHallReadParamDword(L"DebounceMs", &val)) {
        Ctx->DebounceMs = (ULONG)UkeHallClampDebounceMs((uke_u32)val);
    } else {
        Ctx->DebounceMs = UKE_HALL_DEFAULT_DEBOUNCE_MS;
    }

    if (UkeHallReadParamDword(L"ActiveLowMask", &val)) {
        Ctx->ActiveLowMask = (uke_u8)(val & 0x03U);
    } else {
        Ctx->ActiveLowMask = UKE_HALL_DEFAULT_ACTIVE_LOW;
    }

    if (UkeHallReadParamDword(L"EnableSleepOnLidClose", &val)) {
        Ctx->EnableSleepOnLidClose = (val != 0U) ? 1U : 0U;
    } else {
        Ctx->EnableSleepOnLidClose = 0U;
    }

    /* Native Windows Lid Switch (GUID_DEVICE_SYS_BUTTON + GUID_DEVICE_LID) enabled by default. */
    if (UkeHallReadParamDword(L"EnableNativeLidSwitch", &val)) {
        Ctx->EnableNativeLidSwitch = (val != 0U) ? 1U : 0U;
    } else {
        Ctx->EnableNativeLidSwitch = 1U;
    }

    /* Opt-in only: avoid unsolicited PriorityControl\ConvertibleSlateMode kernel writes during PnP start. */
    if (UkeHallReadParamDword(L"SyncSlateModeReg", &val)) {
        Ctx->SyncSlateModeReg = (val != 0U) ? 1U : 0U;
    } else {
        Ctx->SyncSlateModeReg = 0U;
    }
}

static VOID UkeHallSyncConvertibleSlateMode(_In_ PUKE_HALL_CTX Ctx)
{
    int slateVal;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING keyPath;
    UNICODE_STRING valName;
    HANDLE keyHandle = NULL;
    ULONG regVal;
    NTSTATUS status;

    if (Ctx->SyncSlateModeReg == 0U || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }
    slateVal = UkeHallComputeConvertibleSlateMode(&Ctx->CurrentState);
    if (slateVal < 0) {
        return;
    }

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\PriorityControl");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwCreateKey(&keyHandle, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        regVal = (ULONG)slateVal;
        RtlInitUnicodeString(&valName, L"ConvertibleSlateMode");
        status = ZwSetValueKey(keyHandle, &valName, 0, REG_DWORD, &regVal, (ULONG)sizeof(regVal));
        ZwClose(keyHandle);
    }
    if ((ULONG)status != Ctx->LastSlateSyncStatus) {
        Ctx->LastSlateSyncStatus = (ULONG)status;
        UkeHallWriteParamDword(L"HallSlateSyncStatus", (ULONG)status);
    }
}

static VOID UkeHallFormatResHubPath(LARGE_INTEGER ConnId, WCHAR *OutChars, UNICODE_STRING *OutStr)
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

static NTSTATUS UkeHallOpenResHubTarget(
    _In_ WDFDEVICE Device,
    _In_ LARGE_INTEGER ConnId,
    _Out_ WDFIOTARGET *OutTarget
)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    UkeHallFormatResHubPath(ConnId, pathBuf, &pathStr);
    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, GENERIC_READ);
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

static NTSTATUS UkeHallEnsureTargetsOpen(_In_ WDFDEVICE Device, _In_ PUKE_HALL_CTX Ctx)
{
    ULONG i;
    NTSTATUS status;

    if ((Ctx->DiagMask & UKE_HALL_DIAG_SKIP_GPIO_OPEN) != 0U) {
        UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_OPEN_POST, 0x534B4950U);
        return STATUS_SUCCESS;
    }

    for (i = 0U; i < Ctx->GpioIoCount; ++i) {
        if (Ctx->GpioIoTarget[i] == NULL) {
            UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_OPEN_PRE, i);
            status = UkeHallOpenResHubTarget(Device, Ctx->GpioIoConnId[i], &Ctx->GpioIoTarget[i]);
            if (!NT_SUCCESS(status)) {
                UkeHallRecordFailure(UKE_HALL_STEP_OPEN_GPIO, status);
                return status;
            }
            UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_OPEN_POST, i);
        }
    }
    return STATUS_SUCCESS;
}

static VOID UkeHallCloseTargets(_In_ PUKE_HALL_CTX Ctx)
{
    ULONG i;

    for (i = 0U; i < UKE_HALL_MAX_GPIO_IO; ++i) {
        if (Ctx->GpioIoTarget[i] != NULL) {
            WdfIoTargetClose(Ctx->GpioIoTarget[i]);
            WdfObjectDelete(Ctx->GpioIoTarget[i]);
            Ctx->GpioIoTarget[i] = NULL;
        }
    }
}

static NTSTATUS UkeHallReadGpioPinMask(_In_ WDFIOTARGET Target, _Out_ UCHAR *OutMask)
{
    WDF_MEMORY_DESCRIPTOR outDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR pinMask = 0U;
    NTSTATUS status;

    *OutMask = 0U;
    if (Target == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, &pinMask, sizeof(pinMask));
    WDF_REQUEST_SEND_OPTIONS_INIT(&reqOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&reqOpts, WDF_REL_TIMEOUT_IN_MS(UKE_HALL_GPIO_IO_TIMEOUT_MS));
    status = WdfIoTargetSendIoctlSynchronously(Target, NULL, IOCTL_GPIO_READ_PINS, NULL, &outDesc, &reqOpts, NULL);
    if (NT_SUCCESS(status)) {
        *OutMask = pinMask;
    }
    return status;
}

/* Copy current hall sensor metadata into SnapLock-guarded fields for DISPATCH_LEVEL VHF reads. */
static VOID UkeHallUpdateSnapshot(_In_ PUKE_HALL_CTX Ctx)
{
    if (Ctx->SnapLock == NULL) {
        return;
    }

    WdfSpinLockAcquire(Ctx->SnapLock);
    Ctx->SnapState = Ctx->CurrentState;
    Ctx->SnapInitialRaw = Ctx->InitialRaw;
    Ctx->SnapGpioIoCount = Ctx->GpioIoCount;
    Ctx->SnapGpioIntCount = Ctx->GpioIntCount;
    Ctx->SnapEnableSleep = Ctx->EnableSleepOnLidClose;
    Ctx->SnapEnableNativeLid = Ctx->EnableNativeLidSwitch;
    WdfSpinLockRelease(Ctx->SnapLock);
}

/* Complete any waiting IOCTL_GET_SYS_BUTTON_EVENT requests, or latch latest event mask. */
static VOID UkeHallDeliverLidEvent(_Inout_ PUKE_HALL_CTX Ctx, _In_ ULONG EventMask)
{
    WDFREQUEST reqs[4];
    ULONG count = 0U;
    ULONG i;

    if (Ctx->LidLock == NULL || Ctx->LidEventQueue == NULL) {
        return;
    }

    WdfSpinLockAcquire(Ctx->LidLock);
    while (count < ARRAYSIZE(reqs)) {
        WDFREQUEST req = NULL;
        NTSTATUS st = WdfIoQueueRetrieveNextRequest(Ctx->LidEventQueue, &req);
        if (!NT_SUCCESS(st) || req == NULL) {
            break;
        }
        reqs[count++] = req;
    }
    if (count == 0U) {
        Ctx->PendingLidEventMask = EventMask;
        Ctx->HasPendingLidEvent = TRUE;
    } else {
        Ctx->HasPendingLidEvent = FALSE;
    }
    WdfSpinLockRelease(Ctx->LidLock);

    for (i = 0U; i < count; ++i) {
        PULONG outVal = NULL;
        NTSTATUS st = WdfRequestRetrieveOutputBuffer(reqs[i], sizeof(ULONG), (PVOID *)&outVal, NULL);
        if (NT_SUCCESS(st) && outVal != NULL) {
            *outVal = EventMask;
            InterlockedIncrement(&Ctx->SysBtnEventCompCount);
            WdfRequestCompleteWithInformation(reqs[i], STATUS_SUCCESS, sizeof(ULONG));
        } else {
            WdfRequestComplete(reqs[i], STATUS_BUFFER_TOO_SMALL);
        }
    }
}

static VOID EvtHallIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status;

    UNREFERENCED_PARAMETER(InputBufferLength);

    switch (IoControlCode) {
    case IOCTL_GET_SYS_BUTTON_CAPS:
    {
        PULONG outCaps = NULL;
        if (OutputBufferLength < sizeof(ULONG)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, sizeof(ULONG));
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outCaps, NULL);
        if (!NT_SUCCESS(status) || outCaps == NULL) {
            WdfRequestComplete(Request, status);
            return;
        }
        *outCaps = (ctx->EnableNativeLidSwitch != 0U) ? SYS_BUTTON_LID : 0UL;
        InterlockedIncrement(&ctx->SysBtnCapsCount);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
        return;
    }

    case IOCTL_GET_SYS_BUTTON_EVENT:
    {
        BOOLEAN completeNow = FALSE;
        ULONG eventMask = 0U;
        NTSTATUS fwdStatus = STATUS_SUCCESS;

        if (OutputBufferLength < sizeof(ULONG)) {
            WdfRequestCompleteWithInformation(Request, STATUS_BUFFER_TOO_SMALL, sizeof(ULONG));
            return;
        }
        InterlockedIncrement(&ctx->SysBtnEventReqCount);

        WdfSpinLockAcquire(ctx->LidLock);
        if (ctx->HasPendingLidEvent) {
            eventMask = ctx->PendingLidEventMask;
            ctx->HasPendingLidEvent = FALSE;
            completeNow = TRUE;
        } else if (ctx->LidEventQueue != NULL) {
            fwdStatus = WdfRequestForwardToIoQueue(Request, ctx->LidEventQueue);
        } else {
            fwdStatus = STATUS_INVALID_DEVICE_STATE;
        }
        WdfSpinLockRelease(ctx->LidLock);

        if (completeNow) {
            PULONG outVal = NULL;
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(ULONG), (PVOID *)&outVal, NULL);
            if (NT_SUCCESS(status) && outVal != NULL) {
                *outVal = eventMask;
                InterlockedIncrement(&ctx->SysBtnEventCompCount);
                WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(ULONG));
            } else {
                WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            }
        } else if (!NT_SUCCESS(fwdStatus)) {
            WdfRequestComplete(Request, fwdStatus);
        }
        return;
    }

    default:
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
}

static NTSTATUS UkeHallSampleHardware(_In_ PUKE_HALL_CTX Ctx, _Out_ UKE_HALL_STATE *OutState)
{
    UCHAR mask0 = 0U;
    UCHAR mask1 = 0U;
    NTSTATUS status;
    BOOLEAN traceFirst = !Ctx->InitialSampled;

    RtlZeroMemory(OutState, sizeof(*OutState));
    if ((Ctx->DiagMask & (UKE_HALL_DIAG_SKIP_GPIO_OPEN | UKE_HALL_DIAG_SKIP_GPIO_READ)) != 0U) {
        UkeHallDecodeGpioMasks(2U, 1U, 1U, Ctx->ActiveLowMask, OutState);
        if (traceFirst) {
            UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_READ_POST, 0x534B4950U);
        }
        return STATUS_SUCCESS;
    }

    if (Ctx->GpioIoCount == 0U || Ctx->GpioIoTarget[0] == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (traceFirst) {
        UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_READ_PRE, 0U);
    }
    status = UkeHallReadGpioPinMask(Ctx->GpioIoTarget[0], &mask0);
    if (!NT_SUCCESS(status)) {
        if (traceFirst) {
            UkeHallRecordFailure(UKE_HALL_STEP_GPIO_READ_PRE, status);
        }
        return status;
    }

    if (Ctx->GpioIoCount >= 2U) {
        if (Ctx->GpioIoTarget[1] == NULL) {
            return STATUS_INVALID_DEVICE_STATE;
        }
        if (traceFirst) {
            UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_READ_PRE, 1U);
        }
        status = UkeHallReadGpioPinMask(Ctx->GpioIoTarget[1], &mask1);
        if (!NT_SUCCESS(status)) {
            if (traceFirst) {
                UkeHallRecordFailure(UKE_HALL_STEP_GPIO_READ_PRE, status);
            }
            return status;
        }
    }

    UkeHallDecodeGpioMasks((uke_u8)Ctx->GpioIoCount, mask0, mask1, Ctx->ActiveLowMask, OutState);
    if (traceFirst) {
        UkeHallRecordStepEx(UKE_HALL_STEP_GPIO_READ_POST, (ULONG)OutState->PackedRaw);
    }
    return STATUS_SUCCESS;
}

static VOID UkeHallSubmitReport(_In_ PUKE_HALL_CTX Ctx, _In_ uke_u8 ReportId, _In_ uke_u32 Len)
{
    HID_XFER_PACKET pkt;

    if (Ctx->VhfHandle == NULL || !Ctx->VhfStarted || Len == 0U) {
        return;
    }

    pkt.reportBuffer = Ctx->ReportBuf;
    pkt.reportBufferLen = Len;
    pkt.reportId = ReportId;
    if (NT_SUCCESS(VhfReadReportSubmit(Ctx->VhfHandle, &pkt))) {
        Ctx->ReportCount++;
    }
}

static VOID UkeHallWriteDwordOnHandle(_In_ HANDLE ParamsKey, _In_ PCWSTR ValueName, _In_ ULONG Value)
{
    UNICODE_STRING uValName;
    RtlInitUnicodeString(&uValName, ValueName);
    (void)ZwSetValueKey(ParamsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
}

typedef struct _UKE_HALL_TELEM_SNAP {
    BOOLEAN        IsInitial;
    NTSTATUS       ReadStatus;
    BOOLEAN        WriteReadStatus;
    uke_u8         InitialRaw;
    BOOLEAN        HasState;
    UKE_HALL_STATE State;
    BOOLEAN        WriteIrq;
    ULONG          IrqSnap;
    ULONG          ReportCount;
    ULONG          SysBtnCapsCount;
    ULONG          SysBtnEventReqCount;
    ULONG          SysBtnEventCompCount;
    ULONG          LastLidEventMask;
    ULONG          LidCloseCount;
    ULONG          LidOpenCount;
    ULONG          TableEnterCount;
    ULONG          TableExitCount;
} UKE_HALL_TELEM_SNAP;

static VOID UkeHallFlushTelemetrySnap(_In_ const UKE_HALL_TELEM_SNAP *Snap)
{
    HANDLE paramsKey = NULL;

    if (Snap == NULL || !NT_SUCCESS(UkeHallOpenParametersKey(KEY_SET_VALUE, &paramsKey))) {
        return;
    }

    if (Snap->WriteReadStatus) {
        UkeHallWriteDwordOnHandle(paramsKey, L"HallGpioReadStatus", (ULONG)Snap->ReadStatus);
    }

    if (NT_SUCCESS(Snap->ReadStatus) && Snap->HasState) {
        if (Snap->IsInitial) {
            UkeHallWriteDwordOnHandle(paramsKey, L"HallInitialRaw", (ULONG)Snap->InitialRaw);
        }
        UkeHallWriteDwordOnHandle(paramsKey, L"HallCurrentRaw", (ULONG)Snap->State.PackedRaw);
        UkeHallWriteDwordOnHandle(paramsKey, L"HallLidClosed", (ULONG)Snap->State.LidClosed);
        UkeHallWriteDwordOnHandle(paramsKey, L"HallTabletMode", (ULONG)Snap->State.TabletMode);
    }

    if (Snap->WriteIrq) {
        UkeHallWriteDwordOnHandle(paramsKey, L"HallIrqCount", Snap->IrqSnap);
    }
    UkeHallWriteDwordOnHandle(paramsKey, L"HallReportCount", Snap->ReportCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallSysBtnCapsCount", Snap->SysBtnCapsCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallSysBtnEventReqCount", Snap->SysBtnEventReqCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallSysBtnEventCompCount", Snap->SysBtnEventCompCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallLastLidEventMask", Snap->LastLidEventMask);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallLidCloseCount", Snap->LidCloseCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallLidOpenCount", Snap->LidOpenCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallTableEnterCount", Snap->TableEnterCount);
    UkeHallWriteDwordOnHandle(paramsKey, L"HallTableExitCount", Snap->TableExitCount);
    ZwClose(paramsKey);
}

/* Input policy is independent of optional diagnostics. Never reuse a
 * previous boot's persisted sample. Serialized by SampleInFlight or StopPoll. */
static VOID UkeHallPublishLive(_In_ PUKE_HALL_CTX Ctx, _In_ ULONG Mode)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"Live");
    UNICODE_STRING value = RTL_CONSTANT_STRING(L"HallTabletMode");
    HANDLE parent, live;
    OBJECT_ATTRIBUTES oa;
    NTSTATUS status;

    if (Ctx->LivePublished == Mode + 1U ||
        !NT_SUCCESS(UkeHallOpenParametersKey(KEY_CREATE_SUB_KEY, &parent))) {
        return;
    }
    InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, parent, NULL);
    status = ZwCreateKey(&live, KEY_SET_VALUE, &oa, 0, NULL, REG_OPTION_VOLATILE, NULL);
    ZwClose(parent);
    if (NT_SUCCESS(status)) {
        status = ZwSetValueKey(live, &value, 0, REG_DWORD, &Mode, sizeof(Mode));
        if (NT_SUCCESS(status)) {
            Ctx->LivePublished = Mode + 1U;
        }
        ZwClose(live);
    }
}

static VOID UkeHallProcessSample(_In_ PUKE_HALL_CTX Ctx, _In_ BOOLEAN ForceEmit)
{
    UKE_HALL_STATE nextState;
    UKE_HALL_STATE prevState;
    UKE_HALL_TELEM_SNAP telem;
    NTSTATUS status;
    ULONG irqSnap;
    ULONG capsSnap;
    ULONG compSnap;
    uke_u32 written = 0U;
    BOOLEAN isInitial = FALSE;
    BOOLEAN doFlush = FALSE;
    BOOLEAN deliverLidEvent = FALSE;
    ULONG lidEventMask = 0U;
    int changed = 0;
    int lidChanged = 0;
    int tableChanged = 0;

    RtlZeroMemory(&telem, sizeof(telem));

    if (Ctx->StateLock != NULL) {
        WdfWaitLockAcquire(Ctx->StateLock, NULL);
    }

    irqSnap = (ULONG)InterlockedCompareExchange(&Ctx->IrqCount, 0, 0);
    capsSnap = (ULONG)InterlockedCompareExchange(&Ctx->SysBtnCapsCount, 0, 0);
    compSnap = (ULONG)InterlockedCompareExchange(&Ctx->SysBtnEventCompCount, 0, 0);
    status = UkeHallSampleHardware(Ctx, &nextState);
    if (!NT_SUCCESS(status)) {
        isInitial = !Ctx->InitialSampled;
        if ((Ctx->DiagMask & UKE_HALL_DIAG_SKIP_TELEM) == 0U) {
            telem.IsInitial = isInitial;
            telem.ReadStatus = status;
            if (status != (NTSTATUS)Ctx->LastGpioReadStatus || isInitial) {
                Ctx->LastGpioReadStatus = (ULONG)status;
                telem.WriteReadStatus = TRUE;
            }
            if (isInitial || irqSnap != Ctx->LastFlushedIrqCount) {
                Ctx->LastFlushedIrqCount = irqSnap;
                telem.WriteIrq = TRUE;
            }
            telem.IrqSnap = irqSnap;
            telem.ReportCount = Ctx->ReportCount;
            telem.SysBtnCapsCount = capsSnap;
            telem.SysBtnEventReqCount = (ULONG)InterlockedCompareExchange(&Ctx->SysBtnEventReqCount, 0, 0);
            telem.SysBtnEventCompCount = compSnap;
            telem.LastLidEventMask = Ctx->LastLidEventMask;
            telem.LidCloseCount = Ctx->LidCloseCount;
            telem.LidOpenCount = Ctx->LidOpenCount;
            telem.TableEnterCount = Ctx->TableEnterCount;
            telem.TableExitCount = Ctx->TableExitCount;
            doFlush = TRUE;
        }
        if (Ctx->StateLock != NULL) {
            WdfWaitLockRelease(Ctx->StateLock);
        }
        if (Ctx->LiveFailures < 4U) Ctx->LiveFailures++;
        if (Ctx->LiveFailures >= 4U) UkeHallPublishLive(Ctx, 2U);
        if (doFlush) {
            UkeHallFlushTelemetrySnap(&telem);
        }
        return;
    }

    prevState = Ctx->CurrentState;
    if (!Ctx->InitialSampled) {
        isInitial = TRUE;
        Ctx->InitialSampled = TRUE;
        Ctx->InitialRaw = nextState.PackedRaw;
        Ctx->CurrentState = nextState;
        Ctx->DebounceFilter.HasCandidate = 0U;
        Ctx->DebounceFilter.CandidateRaw = nextState.PackedRaw;
        Ctx->DebounceFilter.Streak = 0U;
        changed = 1;
        lidChanged = 1;
        tableChanged = 1;
    } else if (UkeHallDebounceSample(
                   &Ctx->DebounceFilter,
                   Ctx->CurrentState.PackedRaw,
                   nextState.PackedRaw,
                   UKE_HALL_STABLE_SAMPLES)) {
        changed = UkeHallDetectTransition(&prevState, &nextState, &lidChanged, &tableChanged);
        Ctx->CurrentState = nextState;
    }

    UkeHallUpdateSnapshot(Ctx);

    if ((changed || ForceEmit) &&
        UkeHallBuildStateInputReport(&Ctx->CurrentState, Ctx->ReportBuf, sizeof(Ctx->ReportBuf), &written)) {
        if (isInitial) {
            UkeHallRecordStepEx(0x26U, (ULONG)Ctx->CurrentState.PackedRaw);
        }
        UkeHallSubmitReport(Ctx, UKE_HALL_REPORT_ID_STATE, written);
        if (isInitial) {
            UkeHallRecordStepEx(0x27U, Ctx->ReportCount);
        }
    }

    if (!isInitial && lidChanged) {
        if (Ctx->CurrentState.LidClosed != 0U) {
            Ctx->LidCloseCount++;
        } else {
            Ctx->LidOpenCount++;
        }
    }
    if (!isInitial && tableChanged) {
        if (Ctx->CurrentState.TabletMode != 0U) {
            Ctx->TableEnterCount++;
        } else {
            Ctx->TableExitCount++;
        }
    }

    if (Ctx->EnableNativeLidSwitch != 0U && Ctx->CurrentState.LidValid != 0U && (isInitial || lidChanged)) {
        lidEventMask = (ULONG)UkeHallBuildLidEventMask(isInitial ? 1 : 0, Ctx->CurrentState.LidClosed);
        Ctx->LastLidEventMask = lidEventMask;
        deliverLidEvent = TRUE;
    }

    if (UkeHallShouldTriggerSleep(Ctx->EnableSleepOnLidClose, isInitial ? 0 : 1, &prevState, &Ctx->CurrentState)) {
        if (UkeHallBuildSysCtlReport(1U, Ctx->ReportBuf, sizeof(Ctx->ReportBuf), &written)) {
            UkeHallSubmitReport(Ctx, UKE_HALL_REPORT_ID_SYSCTL, written);
        }
        if (UkeHallBuildSysCtlReport(0U, Ctx->ReportBuf, sizeof(Ctx->ReportBuf), &written)) {
            UkeHallSubmitReport(Ctx, UKE_HALL_REPORT_ID_SYSCTL, written);
        }
    }

    if ((Ctx->DiagMask & UKE_HALL_DIAG_SKIP_TELEM) == 0U &&
        (isInitial || changed || ForceEmit || irqSnap != Ctx->LastFlushedIrqCount ||
         capsSnap != Ctx->LastFlushedCapsCount || compSnap != Ctx->LastFlushedEventCompCount)) {
        telem.IsInitial = isInitial;
        telem.ReadStatus = status;
        telem.InitialRaw = Ctx->InitialRaw;
        telem.HasState = TRUE;
        telem.State = Ctx->CurrentState;
        if (status != (NTSTATUS)Ctx->LastGpioReadStatus || isInitial) {
            Ctx->LastGpioReadStatus = (ULONG)status;
            telem.WriteReadStatus = TRUE;
        }
        if (isInitial || irqSnap != Ctx->LastFlushedIrqCount) {
            Ctx->LastFlushedIrqCount = irqSnap;
            telem.WriteIrq = TRUE;
        }
        Ctx->LastFlushedCapsCount = capsSnap;
        Ctx->LastFlushedEventCompCount = compSnap;
        telem.IrqSnap = irqSnap;
        telem.ReportCount = Ctx->ReportCount;
        telem.SysBtnCapsCount = capsSnap;
        telem.SysBtnEventReqCount = (ULONG)InterlockedCompareExchange(&Ctx->SysBtnEventReqCount, 0, 0);
        telem.SysBtnEventCompCount = compSnap;
        telem.LastLidEventMask = Ctx->LastLidEventMask;
        telem.LidCloseCount = Ctx->LidCloseCount;
        telem.LidOpenCount = Ctx->LidOpenCount;
        telem.TableEnterCount = Ctx->TableEnterCount;
        telem.TableExitCount = Ctx->TableExitCount;
        doFlush = TRUE;
    }

    if (Ctx->StateLock != NULL) {
        WdfWaitLockRelease(Ctx->StateLock);
    }

    Ctx->LiveFailures = 0U;
    UkeHallPublishLive(Ctx, Ctx->CurrentState.TableValid ? (ULONG)Ctx->CurrentState.TabletMode : 2U);

    /* Complete pending IOCTL_GET_SYS_BUTTON_EVENT IRPs outside StateLock. */
    if (deliverLidEvent) {
        UkeHallDeliverLidEvent(Ctx, lidEventMask);
        if (doFlush) {
            telem.SysBtnEventCompCount = (ULONG)InterlockedCompareExchange(&Ctx->SysBtnEventCompCount, 0, 0);
        }
    }

    /* Perform registry I/O outside StateLock to avoid holding synchronization locks across hive ops. */
    if (tableChanged &&
        Ctx->SyncSlateModeReg != 0U &&
        (Ctx->DiagMask & UKE_HALL_DIAG_SKIP_SLATE) == 0U) {
        UkeHallRecordStepEx(UKE_HALL_STEP_SLATE_PRE, (ULONG)telem.State.PackedRaw);
        UkeHallSyncConvertibleSlateMode(Ctx);
        UkeHallRecordStepEx(UKE_HALL_STEP_SLATE_POST, Ctx->LastSlateSyncStatus);
    }

    if (doFlush) {
        if (isInitial) {
            UkeHallRecordStepEx(0x28U, (ULONG)telem.State.PackedRaw);
        }
        UkeHallFlushTelemetrySnap(&telem);
        if (isInitial) {
            UkeHallRecordStepEx(0x29U, telem.ReportCount);
        }
    }
}

static VOID UkeHallArmPoll(_In_ PUKE_HALL_CTX Ctx, _In_ BOOLEAN Initial)
{
    ULONG delay = UkeHallPollDelay(
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) != 0,
        (Ctx->DiagMask & UKE_HALL_DIAG_SKIP_TIMER) == 0U && Ctx->DebounceTimer != NULL,
        InterlockedCompareExchange(&Ctx->DisplayOff, 0, 0) != 0,
        Ctx->DebounceFilter.HasCandidate != 0U);

    if (delay != 0U) {
        (void)WdfTimerStart(Ctx->DebounceTimer,
                           WDF_REL_TIMEOUT_IN_MS(Initial ? UKE_HALL_INIT_DELAY_MS : delay));
    }
}

static VOID UkeHallStopPoll(_In_ PUKE_HALL_CTX Ctx)
{
    InterlockedExchange(&Ctx->DeviceReady, 0);
    if (Ctx->DebounceTimer != NULL) {
        (void)WdfTimerStop(Ctx->DebounceTimer, TRUE);
    }
    if (Ctx->SampleWorkItem != NULL) {
        WdfWorkItemFlush(Ctx->SampleWorkItem);
    }
    UkeHallPublishLive(Ctx, 2U);
    Ctx->LivePublished = 0U;
    /* A running worker may have read DeviceReady just before it was cleared. */
    if (Ctx->DebounceTimer != NULL) {
        (void)WdfTimerStop(Ctx->DebounceTimer, TRUE);
    }
}

static NTSTATUS EvtHallDisplayState(_In_ LPCGUID Setting,
                                    _In_reads_bytes_(Length) PVOID Value,
                                    _In_ ULONG Length,
                                    _Inout_opt_ PVOID Context)
{
    PUKE_HALL_CTX ctx = (PUKE_HALL_CTX)Context;
    UNREFERENCED_PARAMETER(Setting);
    if (ctx != NULL && Value != NULL && Length == sizeof(ULONG)) {
        InterlockedExchange(&ctx->DisplayOff, *(const ULONG*)Value == 0U);
    }
    return STATUS_SUCCESS;
}

static VOID EvtSampleWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(WdfWorkItemGetParentObject(WorkItem));
    BOOLEAN forceEmit;

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    if (InterlockedCompareExchange(&ctx->SampleInFlight, 1, 0) != 0) {
        return;
    }

    forceEmit = (InterlockedExchange(&ctx->InitialForceEmitPending, 0) != 0) ? TRUE : FALSE;
    if (forceEmit) {
        UkeHallRecordStepEx(UKE_HALL_STEP_WORK_ENTER, 1U);
    }
    UkeHallProcessSample(ctx, forceEmit);

    InterlockedExchange(&ctx->SampleInFlight, 0);

    /* Re-arm one-shot polling timer cleanly after sample completion so ticks never pile up. */
    UkeHallArmPoll(ctx, FALSE);
}

static VOID EvtDebounceTimerFunc(_In_ WDFTIMER Timer)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(WdfTimerGetParentObject(Timer));

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    if (ctx->SampleWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->SampleWorkItem);
    }
}

static VOID EvtVhfGetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    PUKE_HALL_CTX ctx = (PUKE_HALL_CTX)VhfClientContext;
    UKE_HALL_STATE stateSnap;
    uke_u8 initialRawSnap = 0U;
    uke_u8 featBuf[UKE_HALL_FEATURE_REPORT_LEN];
    uke_u32 written = 0U;
    uke_u16 irq16;
    uke_u8 hwFlags = 0U;
    int built;

    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (ctx == NULL || HidTransferPacket == NULL || HidTransferPacket->reportBuffer == NULL) {
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_INVALID_PARAMETER);
        return;
    }

    RtlZeroMemory(&stateSnap, sizeof(stateSnap));
    if (ctx->SnapLock != NULL) {
        WdfSpinLockAcquire(ctx->SnapLock);
        stateSnap = ctx->SnapState;
        initialRawSnap = ctx->SnapInitialRaw;
        if (ctx->SnapGpioIoCount >= 2U) {
            hwFlags |= UKE_HALL_HW_DUAL_GPIO_IO;
        }
        if (ctx->SnapGpioIntCount > 0U) {
            hwFlags |= UKE_HALL_HW_HAS_INTERRUPTS;
        }
        if (ctx->SnapEnableSleep != 0U) {
            hwFlags |= UKE_HALL_HW_SLEEP_ON_LID;
        }
        if (ctx->SnapEnableNativeLid != 0U) {
            hwFlags |= UKE_HALL_HW_NATIVE_LID_SWITCH;
        }
        WdfSpinLockRelease(ctx->SnapLock);
    }

    {
        ULONG irqTotal = (ULONG)InterlockedCompareExchange(&ctx->IrqCount, 0, 0);
        irq16 = (irqTotal > 0xFFFFU) ? 0xFFFFU : (uke_u16)irqTotal;
    }

    built = UkeHallBuildFeatureReport(
        HidTransferPacket->reportId,
        &stateSnap,
        initialRawSnap,
        irq16,
        hwFlags,
        featBuf,
        sizeof(featBuf),
        &written
    );

    if (built && HidTransferPacket->reportBufferLen >= written) {
        RtlCopyMemory(HidTransferPacket->reportBuffer, featBuf, written);
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
    } else {
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_INVALID_PARAMETER);
    }
}

static VOID EvtVhfNoOpSuccess(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);
    UNREFERENCED_PARAMETER(HidTransferPacket);
    (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG i;
    NTSTATUS status;

    UkeHallRecordStep(UKE_HALL_STEP_PREPARE_HW);
    UkeHallLoadConfig(ctx);
    UNREFERENCED_PARAMETER(ResourcesRaw);
    ctx->GpioIoCount = 0U;
    ctx->GpioIntCount = 0U;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&
            ctx->GpioIoCount < UKE_HALL_MAX_GPIO_IO) {
            ctx->GpioIoConnId[ctx->GpioIoCount].LowPart = desc->u.Connection.IdLowPart;
            ctx->GpioIoConnId[ctx->GpioIoCount].HighPart = desc->u.Connection.IdHighPart;
            ctx->GpioIoCount++;
        } else if (desc->Type == CmResourceTypeInterrupt &&
                   ctx->GpioIntCount < UKE_HALL_MAX_GPIO_INT) {
            /*
             * On SM7675 (uke), GPIO 99/100 interrupts are routed to ADSP (smp2p mi_hall_lid /
             * mi_hall_table). Do not call WdfInterruptCreate here so uke_gpio never reprograms
             * TLMM INTR_CFG/INTR_TARGET away from ADSP; poll GpioIo {99, 100} cleanly instead.
             */
            ctx->GpioIntCount++;
        }
    }

    UkeHallWriteParamDword(L"HallGpioIoCount", ctx->GpioIoCount);
    UkeHallWriteParamDword(L"HallGpioIntCount", ctx->GpioIntCount);

    if (ctx->GpioIoCount == 0U) {
        UkeHallRecordFailure(UKE_HALL_STEP_PREPARE_HW, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (ctx->DebounceTimer == NULL) {
        WDF_TIMER_CONFIG timerCfg;
        WDF_OBJECT_ATTRIBUTES timerAttrs;
        WDF_TIMER_CONFIG_INIT(&timerCfg, EvtDebounceTimerFunc);
        timerCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
        timerAttrs.ParentObject = Device;
        status = WdfTimerCreate(&timerCfg, &timerAttrs, &ctx->DebounceTimer);
        if (!NT_SUCCESS(status)) {
            UkeHallRecordFailure(UKE_HALL_STEP_PREPARE_HW, status);
            return status;
        }
    }

    if (ctx->SampleWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtSampleWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->SampleWorkItem);
        if (!NT_SUCCESS(status)) {
            UkeHallRecordFailure(UKE_HALL_STEP_PREPARE_HW, status);
            return status;
        }
    }

    status = UkeHallEnsureTargetsOpen(Device, ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (ctx->DisplayStateRegistration == NULL) {
        NTSTATUS regStatus = PoRegisterPowerSettingCallback(
            WdfDeviceWdmGetDeviceObject(Device), &GUID_UKE_HALL_DISPLAY_STATE,
            EvtHallDisplayState, ctx, &ctx->DisplayStateRegistration);
        UkeHallWriteParamDword(L"HallDisplayRegStatus", (ULONG)regStatus);
    }

    UkeHallUpdateSnapshot(ctx);
    UkeHallRecordStep(UKE_HALL_STEP_PREPARE_HW_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayStateRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayStateRegistration);
        ctx->DisplayStateRegistration = NULL;
    }
    InterlockedExchange(&ctx->DisplayOff, 0);
    UkeHallStopPoll(ctx);
    UkeHallCloseTargets(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    UkeHallRecordStep(UKE_HALL_STEP_D0_ENTRY);
    UkeHallLoadConfig(ctx);

    status = UkeHallEnsureTargetsOpen(Device, ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if ((ctx->DiagMask & UKE_HALL_DIAG_SKIP_VHF) == 0U &&
        ctx->VhfHandle != NULL && !ctx->VhfStarted) {
        UkeHallRecordStep(UKE_HALL_STEP_VHF_START);
        status = VhfStart(ctx->VhfHandle);
        if (!NT_SUCCESS(status)) {
            UkeHallRecordFailure(UKE_HALL_STEP_VHF_START, status);
            return status;
        }
        ctx->VhfStarted = TRUE;
        UkeHallRecordStep(UKE_HALL_STEP_VHF_START_POST);
    }

    UkeHallUpdateSnapshot(ctx);

    InterlockedExchange(&ctx->DeviceReady, 1);
    /* SelfManagedIoInit owns the first start. On later D0 entries, sample
     * immediately to observe a lid transition that happened while stopped. */
    if (ctx->SampleWorkItem != NULL &&
        UkeHallD0NeedsSample(ctx->PollInitialized, (ctx->DiagMask & UKE_HALL_DIAG_SKIP_TIMER) == 0U,
                           InterlockedCompareExchange(&ctx->InitialForceEmitPending, 0, 0) != 0)) {
        WdfWorkItemEnqueue(ctx->SampleWorkItem);
    }
    UkeHallRecordStep(UKE_HALL_STEP_D0_ENTRY_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    UkeHallStopPoll(ctx);
    RtlZeroMemory(&ctx->DebounceFilter, sizeof(ctx->DebounceFilter));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceSelfManagedIoInit(_In_ WDFDEVICE Device)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);

    UkeHallWriteParamDword(L"FailStep", 0);
    UkeHallWriteParamDword(L"LastError", 0);
    UkeHallRecordStep(UKE_HALL_STEP_SELF_MANAGED_OK);
    ctx->PollInitialized = TRUE;

    /*
     * Defer first GPIO {99, 100} sample via one-shot timer (200 ms) so PnP start and
     * VHF child enumeration finish cleanly before any asynchronous worker executes.
     */
    if ((ctx->DiagMask & UKE_HALL_DIAG_SKIP_INIT_WI) == 0U) {
        InterlockedExchange(&ctx->InitialForceEmitPending, 1);
        if ((ctx->DiagMask & UKE_HALL_DIAG_SKIP_TIMER) == 0U && ctx->DebounceTimer != NULL) {
            UkeHallArmPoll(ctx, TRUE);
        } else if (ctx->SampleWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->SampleWorkItem);
        }
    } else if ((ctx->DiagMask & UKE_HALL_DIAG_SKIP_TIMER) == 0U && ctx->DebounceTimer != NULL) {
        UkeHallArmPoll(ctx, FALSE);
    }

    return STATUS_SUCCESS;
}

static VOID EvtDeviceSelfManagedIoCleanup(_In_ WDFDEVICE Device)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx(Device);
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, TRUE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
}

static VOID EvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    PUKE_HALL_CTX ctx = UkeHallGetCtx((WDFDEVICE)Object);
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, (KeGetCurrentIrql() == PASSIVE_LEVEL) ? TRUE : FALSE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDFDEVICE device;
    PUKE_HALL_CTX ctx;
    VHF_CONFIG vhfCfg;

    UNREFERENCED_PARAMETER(Driver);

    UkeHallRecordStep(UKE_HALL_STEP_DEVICE_ADD);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpCfg.EvtDeviceSelfManagedIoInit = EvtDeviceSelfManagedIoInit;
    pnpCfg.EvtDeviceSelfManagedIoCleanup = EvtDeviceSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_HALL_CTX);
    devAttrs.EvtCleanupCallback = EvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
        return status;
    }

    ctx = UkeHallGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->DebounceMs = UKE_HALL_DEFAULT_DEBOUNCE_MS;
    ctx->ActiveLowMask = UKE_HALL_DEFAULT_ACTIVE_LOW;
    ctx->EnableNativeLidSwitch = 1U;
    ctx->SyncSlateModeReg = 0U;
    ctx->LastSlateSyncStatus = (ULONG)STATUS_UNSUCCESSFUL;

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfWaitLockCreate(&lockAttrs, &ctx->StateLock);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->SnapLock);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->LidLock);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
        return status;
    }

    {
        WDF_IO_QUEUE_CONFIG ioQCfg;
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&ioQCfg, WdfIoQueueDispatchParallel);
        ioQCfg.PowerManaged = WdfFalse;
        ioQCfg.EvtIoDeviceControl = EvtHallIoDeviceControl;
        status = WdfIoQueueCreate(device, &ioQCfg, WDF_NO_OBJECT_ATTRIBUTES, NULL);
        if (!NT_SUCCESS(status)) {
            UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    {
        WDF_IO_QUEUE_CONFIG lidQCfg;
        WDF_IO_QUEUE_CONFIG_INIT(&lidQCfg, WdfIoQueueDispatchManual);
        lidQCfg.PowerManaged = WdfFalse;
        status = WdfIoQueueCreate(device, &lidQCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->LidEventQueue);
        if (!NT_SUCCESS(status)) {
            UkeHallRecordFailure(UKE_HALL_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    {
        NTSTATUS sysBtnIfSt = WdfDeviceCreateDeviceInterface(device, &GUID_UKE_DEVICE_SYS_BUTTON, NULL);
        NTSTATUS lidIfSt = WdfDeviceCreateDeviceInterface(device, &GUID_UKE_DEVICE_LID, NULL);
        UkeHallWriteParamDword(L"HallSysBtnIfStatus", (ULONG)sysBtnIfSt);
        UkeHallWriteParamDword(L"HallLidIfStatus", (ULONG)lidIfSt);
    }

    VHF_CONFIG_INIT(&vhfCfg, WdfDeviceWdmGetDeviceObject(device), UKE_HALL_HID_DESC_LEN, (PUCHAR)g_UkeHallHidDescriptor);
    vhfCfg.VhfClientContext = ctx;
    vhfCfg.VendorID = UKE_HALL_VID;
    vhfCfg.ProductID = UKE_HALL_PID;
    vhfCfg.VersionNumber = 0x0100U;
    vhfCfg.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    vhfCfg.EvtVhfAsyncOperationSetFeature = EvtVhfNoOpSuccess;
    vhfCfg.EvtVhfAsyncOperationWriteReport = EvtVhfNoOpSuccess;

    UkeHallRecordStep(UKE_HALL_STEP_VHF_CREATE);
    status = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_VHF_CREATE, status);
        return status;
    }

    UkeHallRecordStep(UKE_HALL_STEP_DEVICE_ADD_OK);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;
    ULONG diagMask = 0U;

    UkeHallInitTelemetryPath(RegistryPath);
    if (UkeHallReadParamDword(L"DiagMask", &diagMask) &&
        (diagMask & UKE_HALL_DIAG_TRACE_FILE) != 0U) {
        InterlockedExchange(&g_UkeHallTraceEnabled, 1);
    } else {
        InterlockedExchange(&g_UkeHallTraceEnabled, 0);
    }
    UkeHallWriteParamDword(L"FailStep", 0);
    UkeHallWriteParamDword(L"LastError", 0);
    UkeHallRecordStep(UKE_HALL_STEP_DRIVER_ENTRY);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UkeHallRecordFailure(UKE_HALL_STEP_DRIVER_ENTRY, status);
    }
    return status;
}
