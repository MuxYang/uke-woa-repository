/* SPDX-License-Identifier: MIT */
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
#include <vhf.h>
#include <wdmsec.h>
#pragma warning(pop)
#include <initguid.h>
#include "uke_touch_pen_abi.h"
#include "uke_touch_proto.h"

#define UKE_TOUCH_POOL_TAG       'hcTU'
#define UKE_TOUCH_SPI_BUF_SIZE   (UKE_TOUCH_MAX_SPI_PAYLOAD + UKE_TOUCH_SPI_TURNAROUND)
#define UKE_TOUCH_SPB_TIMEOUT_MS 1500U
#define UKE_TOUCH_POLL_IDLE_MS   50U
#define UKE_TOUCH_POLL_CONFIRM_MS 10U
#define UKE_TOUCH_POLL_FALLBACK_MS 4U
#define UKE_TOUCH_TELEMETRY_INTERVAL_100NS 50000000ULL /* 5 s */

static const GUID kConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u}
};

typedef struct _UKE_TOUCH_CTX {
    WDFDEVICE       Device;
    WDFINTERRUPT    Interrupt;
    WDFWORKITEM     ReadWorkItem;
    WDFWORKITEM     ProbeWorkItem;
    WDFWORKITEM     TelemetryWorkItem;
    WDFTIMER        PollTimer;
    PCALLBACK_OBJECT PenCaptureCallback;
    WDFTIMER        PenTrialTimer;
    ULONG           TrialBaselineFrames;
    BOOLEAN         TrialUsed;
    WDFWAITLOCK     ReadLock;
    WDFSPINLOCK     PollLock;
    PVOID           DisplayRegistration;
    volatile LONG   DisplayPaused;
    BOOLEAN         PollStopping;
    volatile ULONG *TlmmPin54;
    LONG            LastPollIsrCount;
    ULONG           StuckIrqTicks;
    ULONG           PollTriggerCount;
    BOOLEAN         PollFallbackActive;
    ULONGLONG       LastTelemetryFlushTime;
    VHFHANDLE       VhfHandle;
    BOOLEAN         VhfStarted;
    volatile LONG   DeviceReady;
    volatile LONG   ProbeDone;
    volatile LONG   TrimReady;
    volatile LONG   MissedIrqDuringProbe;

    BOOLEAN         HasSpb;
    LARGE_INTEGER   SpbConnId;
    WDFIOTARGET     SpbTarget;

    BOOLEAN         HasLcdIdGpio;
    LARGE_INTEGER   LcdIdConnId;
    NTSTATUS        LastLcdIdStatus;
    uke_u8          LcdIdValue;

    uke_u32         DetectedChipId;
    BOOLEAN         TrimMatched;
    uke_u32         MatchedProfileIdx;
    NTSTATUS        LastProbeStatus;
    uke_u8          LastTrimBytes[6];

    BOOLEAN         IsCascade;
    uke_u32         EventBufAddr;
    uke_u32         RawPipe0Addr;
    uke_u32         SwrstN8Addr;
    BOOLEAN         FwInfoValid;
    uke_u8          FwVer;
    uke_u16         FwPid;
    uke_u8          FwXNum;
    uke_u8          FwYNum;

    NTSTATUS        FwLoadStatus;
    NTSTATUS        FwDlStatus;
    ULONG           FwDlStage;
    ULONG           FwDlAttempts;
    ULONG           FwCrcFlags;
    ULONG           FwResetState;
    BOOLEAN         FwDownloaded;
    BOOLEAN         FwScanning;

    volatile LONG   IsrCount;
    ULONG           ThpFramesRead;
    ULONG           ThpFramesValid;
    ULONG           ThpStrictOk;
    ULONG           ThpRelaxedOk;
    ULONG           ThpLastCounter;
    ULONG           ThpLastType;
    ULONG           ThpHdrDw[4];
    ULONG           WatchdogResets;
    ULONG           PointChecksumsOk;
    ULONG           PrevContactCount;
    UKE_TOUCH_CONTACT PrevContacts[UKE_TOUCH_MAX_CONTACTS];
    ULONG           ContactsTotal;
    ULONG           LastContactCount;
    ULONG           LastContactX;
    ULONG           LastContactY;
    ULONG           HidReportsSent;
    ULONG           TelemetryFlushCounter;
    BOOLEAN         FirstContactLogged;

    UKE_TOUCH_THP_STATE ThpState;
    UKE_TOUCH_TRACK_CORE *TrackCore;
    uke_u8          SpiTxBuf[UKE_TOUCH_SPI_BUF_SIZE];
    uke_u8          SpiRxBuf[UKE_TOUCH_SPI_BUF_SIZE];
    uke_u8          ThpFrameBuf[UKE_TOUCH_THP_FRAME_SIZE];
    uke_u8          InputReport[UKE_TOUCH_INPUT_REPORT_LEN];
    uke_u16         ScanTicks;

    /*
     * Format-independent pen capture producer.  Every successful SPI frame
     * read is copied here (full 5432 bytes plus the 296-byte tail) and
     * published as a UKE_PEN_FRAME.  The THP subtype byte at frame +0x138
     * gates the touch parser: only 0x03 is touch, while 0x1D (stylus hand
     * packet) and 0x11 (posture) are published without touch parsing.
     * PenLock protects all members below.
     */
    UKE_PEN_FRAME   PenFrame;
    UKE_TOUCH_HAND_CAPTURE LastHand;
    WDFSPINLOCK     PenLock;
    WDFQUEUE        PenQueue;
    uke_u32         PenSequence;
    uke_u32         PenFramesPublished;
    uke_u32         PenFramesInvalid;
    uke_u32         PenSpiFailures;
    uke_u32         PenTailNonZeroFrames;
    uke_u32         PenLastSpiStatus;
    uke_u32         PenLastSubtype;
    uke_u32         PenHandFrames;
    uke_u32         PenPostureFrames;
    uke_u32         PenTouchFrames;
    BOOLEAN         PenHandPresent;
    BOOLEAN         PenEnable;
    BOOLEAN         PenPalmRejectEnabled;
    BOOLEAN         PenModeApplied;
    uke_u32         PenModeAppliedState;
    UINT64          PenPalmRejectUntil100ns;
    BOOLEAN         PenPalmSuppressing; /* protected by ReadLock */
    LONG            PenPalmSuppressedFrames;
    LONG            PenTornRetries;
    uke_u32         PenSwitchState;
    NTSTATUS        PenStylusStatus;
    NTSTATUS        PenSwitchStatus;
    uke_u32         PenStylusAttempts;
    uke_u32         PenSwitchAttempts;
    /* Double-buffered seqlock slots for lock-free 5432-byte pen capture reads. */
    struct {
        volatile LONG Seq; /* odd = writer active, even = stable */
        UKE_PEN_FRAME Frame;
        uke_u8        Raw[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
    }               PenSlots[2];
    volatile LONG   PenPublishedSlot;
    uke_u8          PenTail[UKE_TOUCH_PEN_TAIL_LEN];
} UKE_TOUCH_CTX, *PUKE_TOUCH_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_TOUCH_CTX, UkeTouchGetCtx);

static VOID UkeTouchFormatResHubPath(LARGE_INTEGER ConnId, WCHAR *OutChars, UNICODE_STRING *OutStr)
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

#define UKE_TOUCH_REG_MAX_CHARS 260

enum {
    UKE_TOUCH_STEP_DRIVER_ENTRY    = 1,
    UKE_TOUCH_STEP_DEVICE_ADD      = 2,
    UKE_TOUCH_STEP_VHF_CREATE      = 3,
    UKE_TOUCH_STEP_DEVICE_ADD_OK   = 4,
    UKE_TOUCH_STEP_PREPARE_HW      = 5,
    UKE_TOUCH_STEP_OPEN_SPB        = 6,
    UKE_TOUCH_STEP_PREPARE_HW_OK   = 7,
    UKE_TOUCH_STEP_D0_ENTRY        = 8,
    UKE_TOUCH_STEP_VHF_START       = 9,
    UKE_TOUCH_STEP_D0_ENTRY_OK     = 10,
    UKE_TOUCH_STEP_SELF_MANAGED_OK = 11,
    /* 1.0.0.6 DeviceAdd sub-steps (high byte keeps the old step readable). */
    UKE_TOUCH_STEP_ADD_SDDL        = 0x102,
    UKE_TOUCH_STEP_ADD_DEVICE      = 0x103,
    UKE_TOUCH_STEP_ADD_LOCKS       = 0x104,
    UKE_TOUCH_STEP_ADD_VHF         = 0x105,
    UKE_TOUCH_STEP_ADD_QUEUE       = 0x106,
    UKE_TOUCH_STEP_ADD_IFACE       = 0x107
};

enum {
    UKE_TOUCH_PREP_PARSE_RES       = 1,
    UKE_TOUCH_PREP_IRQ_CREATE      = 2,
    UKE_TOUCH_PREP_READ_WI_CREATE  = 3,
    UKE_TOUCH_PREP_PROBE_WI_CREATE = 4,
    UKE_TOUCH_PREP_OPEN_SPB        = 5,
    UKE_TOUCH_PREP_OK              = 6
};

enum {
    UKE_TOUCH_PROBE_ENTER          = 1,
    UKE_TOUCH_PROBE_LCD_ID_OPEN    = 2,
    UKE_TOUCH_PROBE_LCD_ID_DONE    = 3,
    UKE_TOUCH_PROBE_ENG_RST        = 4,
    UKE_TOUCH_PROBE_BOOT_RST       = 5,
    UKE_TOUCH_PROBE_TRIM_IO        = 6,
    UKE_TOUCH_PROBE_MMAP_FWINFO    = 7,
    UKE_TOUCH_PROBE_TELEMETRY      = 8,
    UKE_TOUCH_PROBE_DONE           = 9
};

static WCHAR g_UkeTouchSvcPathBuf[UKE_TOUCH_REG_MAX_CHARS + 1];
static UNICODE_STRING g_UkeTouchSvcPath = { 0, 0, NULL };

static VOID UkeTouchInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG byteLen;
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }

    byteLen = RegistryPath->Length;
    if ((byteLen % (ULONG)sizeof(WCHAR)) != 0U) {
        return;
    }
    charCount = byteLen / (ULONG)sizeof(WCHAR);
    if (charCount == 0 || charCount > UKE_TOUCH_REG_MAX_CHARS) {
        return;
    }

    RtlZeroMemory(g_UkeTouchSvcPathBuf, sizeof(g_UkeTouchSvcPathBuf));
    for (i = 0; i < charCount; i++) {
        g_UkeTouchSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeTouchSvcPathBuf[charCount] = L'\0';

    g_UkeTouchSvcPath.Buffer = g_UkeTouchSvcPathBuf;
    g_UkeTouchSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeTouchSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static VOID UkeTouchWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeTouchSvcPath.Length == 0 ||
        g_UkeTouchSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(
        &oaSvc,
        &g_UkeTouchSvcPath,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
        NULL,
        NULL
    );
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(
        &oaParams,
        &paramsSubkey,
        OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
        svcKey,
        NULL
    );
    status = ZwCreateKey(
        &paramsKey,
        KEY_SET_VALUE,
        &oaParams,
        0,
        NULL,
        REG_OPTION_NON_VOLATILE,
        NULL
    );
    if (NT_SUCCESS(status)) {
        RtlInitUnicodeString(&uValName, ValueName);
        (void)ZwSetValueKey(paramsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static VOID UkeTouchRecordStep(_In_ ULONG Step)
{
    UkeTouchWriteParamDword(L"DiagStep", Step);
}

static VOID UkeTouchRecordFailure(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    UkeTouchWriteParamDword(L"FailStep", Step);
    UkeTouchWriteParamDword(L"LastError", (ULONG)Status);
}

static VOID UkeTouchRecordPrepStep(_In_ ULONG Step)
{
    UkeTouchWriteParamDword(L"PrepStep", Step);
}

static VOID UkeTouchRecordProbeStep(_In_ ULONG Step)
{
    UkeTouchWriteParamDword(L"ProbeStep", Step);
}

static VOID UkeTouchRecordProbeFailure(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    UkeTouchWriteParamDword(L"ProbeFailStep", Step);
    UkeTouchWriteParamDword(L"ProbeLastError", (ULONG)Status);
}

/* Read an optional DWORD registry value under the device key; absent values keep Default. */
static ULONG UkeTouchReadDeviceDword(_In_ WDFDEVICE Device, _In_ PCWSTR ValueName, _In_ ULONG Default)
{
    WDFKEY key = NULL;
    UNICODE_STRING valueName;
    ULONG value = Default;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return Default;
    }
    if (!NT_SUCCESS(WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        return Default;
    }
    RtlInitUnicodeString(&valueName, ValueName);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &valueName, &value))) {
        value = Default;
    }
    WdfRegistryClose(key);
    return value;
}

static NTSTATUS UkeTouchOpenResHubTarget(
    WDFDEVICE Device,
    LARGE_INTEGER ConnId,
    ACCESS_MASK DesiredAccess,
    WDFIOTARGET *OutTarget
)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    UkeTouchFormatResHubPath(ConnId, pathBuf, &pathStr);
    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, DesiredAccess);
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

static VOID UkeTouchDelayMs(_In_ ULONG Ms)
{
    LARGE_INTEGER interval;

    if (Ms == 0U || KeGetCurrentIrql() > APC_LEVEL) {
        return;
    }
    interval.QuadPart = -((LONGLONG)Ms * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
}

static VOID UkeTouchInitTimeoutOpts(_Out_ PWDF_REQUEST_SEND_OPTIONS Opts)
{
    WDF_REQUEST_SEND_OPTIONS_INIT(Opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(Opts, WDF_REL_TIMEOUT_IN_MS(UKE_TOUCH_SPB_TIMEOUT_MS));
}

static BOOLEAN UkeTouchIsFatalBusStatus(_In_ NTSTATUS Status)
{
    return (Status == STATUS_IO_TIMEOUT ||
            Status == STATUS_CANCELLED ||
            Status == STATUS_DEVICE_NOT_CONNECTED ||
            Status == STATUS_NO_SUCH_DEVICE ||
            Status == STATUS_INVALID_DEVICE_STATE ||
            Status == STATUS_IO_DEVICE_ERROR);
}

static NTSTATUS UkeTouchSpiSetPage(PUKE_TOUCH_CTX Ctx, uke_u32 Addr)
{
    uke_u8 pageCmd[3];
    WDF_MEMORY_DESCRIPTOR wrDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;

    if (Ctx == NULL || Ctx->SpbTarget == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    UkeTouchBuildSetPageCmd(Addr, pageCmd);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&wrDesc, pageCmd, sizeof(pageCmd));
    UkeTouchInitTimeoutOpts(&reqOpts);
    return WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &wrDesc, NULL, &reqOpts, NULL);
}

static NTSTATUS UkeTouchSpiWriteAddr(
    PUKE_TOUCH_CTX Ctx,
    uke_u32 Addr,
    const uke_u8 *Payload,
    uke_u32 PayloadLen
)
{
    WDF_MEMORY_DESCRIPTOR wrDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    uke_u32 wireLen = 0U;
    NTSTATUS status;

    if (Ctx == NULL || Ctx->SpbTarget == NULL || Payload == NULL ||
        PayloadLen == 0U || PayloadLen > (sizeof(Ctx->SpiTxBuf) - 1U)) {
        return STATUS_INVALID_PARAMETER;
    }

    status = UkeTouchSpiSetPage(Ctx, Addr);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeTouchPrepareSpiWrite((uke_u8)(Addr & 0x7FU), Payload, PayloadLen, Ctx->SpiTxBuf, &wireLen);
    if (wireLen == 0U || wireLen > sizeof(Ctx->SpiTxBuf)) {
        return STATUS_INVALID_PARAMETER;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&wrDesc, Ctx->SpiTxBuf, wireLen);
    UkeTouchInitTimeoutOpts(&reqOpts);
    return WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &wrDesc, NULL, &reqOpts, NULL);
}

static NTSTATUS UkeTouchSpiWriteByte(PUKE_TOUCH_CTX Ctx, uke_u32 Addr, uke_u8 Val)
{
    return UkeTouchSpiWriteAddr(Ctx, Addr, &Val, 1U);
}

static NTSTATUS UkeTouchSpiReadAddr(PUKE_TOUCH_CTX Ctx, uke_u32 Addr, uke_u8 *OutBuf, uke_u32 PayloadLen)
{
    WDF_MEMORY_DESCRIPTOR ioctlDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) fdList;
    uke_u32 wireLen = 0U;
    NTSTATUS status;

    if (Ctx == NULL || Ctx->SpbTarget == NULL || OutBuf == NULL || PayloadLen == 0U ||
        PayloadLen > (sizeof(Ctx->SpiTxBuf) - UKE_TOUCH_SPI_TURNAROUND) ||
        PayloadLen > (sizeof(Ctx->SpiRxBuf) - UKE_TOUCH_SPI_TURNAROUND)) {
        return STATUS_INVALID_PARAMETER;
    }

    status = UkeTouchSpiSetPage(Ctx, Addr);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeTouchPrepareSpiRead((uke_u8)(Addr & 0x7FU), PayloadLen, Ctx->SpiTxBuf, &wireLen);
    if (wireLen <= UKE_TOUCH_SPI_TURNAROUND || wireLen > sizeof(Ctx->SpiTxBuf)) {
        return STATUS_INVALID_PARAMETER;
    }
    SPB_TRANSFER_LIST_INIT(&fdList.List, 2);
    fdList.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, Ctx->SpiTxBuf, wireLen);
    fdList.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, Ctx->SpiRxBuf, wireLen);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&ioctlDesc, &fdList, sizeof(fdList));
    UkeTouchInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Ctx->SpbTarget, NULL, IOCTL_SPB_FULL_DUPLEX, &ioctlDesc, NULL, &reqOpts, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (!UkeTouchExtractSpiReadPayload(Ctx->SpiRxBuf, wireLen, OutBuf, PayloadLen)) {
        return STATUS_DATA_ERROR;
    }
    return STATUS_SUCCESS;
}

/* Send raw bytes with no page switch and no framing (used by the pen vendor commands). */
static NTSTATUS UkeTouchSpiRawWrite(PUKE_TOUCH_CTX Ctx, const uke_u8 *Data, uke_u32 DataLen)
{
    WDF_MEMORY_DESCRIPTOR wrDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;

    if (Ctx == NULL || Ctx->SpbTarget == NULL || Data == NULL ||
        DataLen == 0U || DataLen > sizeof(Ctx->SpiTxBuf)) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(Ctx->SpiTxBuf, Data, DataLen);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&wrDesc, Ctx->SpiTxBuf, DataLen);
    UkeTouchInitTimeoutOpts(&reqOpts);
    return WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &wrDesc, NULL, &reqOpts, NULL);
}

/* Full-duplex raw transfer; vendor ack reads send {0x50, 0xFF} and use RX byte 1. */
static NTSTATUS UkeTouchSpiRawRead(
    PUKE_TOUCH_CTX Ctx,
    const uke_u8 *TxData,
    uke_u8 *RxData,
    uke_u32 DataLen
)
{
    WDF_MEMORY_DESCRIPTOR ioctlDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) fdList;
    NTSTATUS status;

    if (Ctx == NULL || Ctx->SpbTarget == NULL || TxData == NULL || RxData == NULL ||
        DataLen == 0U || DataLen > sizeof(Ctx->SpiTxBuf) || DataLen > sizeof(Ctx->SpiRxBuf)) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlCopyMemory(Ctx->SpiTxBuf, TxData, DataLen);
    RtlZeroMemory(Ctx->SpiRxBuf, DataLen);
    SPB_TRANSFER_LIST_INIT(&fdList.List, 2);
    fdList.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, Ctx->SpiTxBuf, DataLen);
    fdList.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, Ctx->SpiRxBuf, DataLen);

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&ioctlDesc, &fdList, sizeof(fdList));
    UkeTouchInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Ctx->SpbTarget, NULL, IOCTL_SPB_FULL_DUPLEX, &ioctlDesc, NULL, &reqOpts, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlCopyMemory(RxData, Ctx->SpiRxBuf, DataLen);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeTouchPenReadAck(
    PUKE_TOUCH_CTX Ctx,
    const UKE_TOUCH_PEN_INIT_STEP *Step,
    uke_u8 *OutAck
)
{
    uke_u8 rx[3] = {0U};
    NTSTATUS status;

    if (Step == NULL || OutAck == NULL || Step->AckLen != sizeof(rx) || Step->AckIndex >= Step->AckLen) {
        return STATUS_INVALID_PARAMETER;
    }
    status = UkeTouchSpiRawRead(Ctx, Step->AckTx, rx, Step->AckLen);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    *OutAck = rx[Step->AckIndex];
    return STATUS_SUCCESS;
}

/*
 * Execute one vendor pen command: page switch, CTP_SPI_WRITE, then poll the
 * {0x50, 0xFF, 0x00} wire ack (RX[2] must be 0).  Both commands retry with
 * 10-20 ms waits; the retry count comes from the plan (5 stylus / 10 switch).
 */
static NTSTATUS UkeTouchPenSendInitStep(
    PUKE_TOUCH_CTX Ctx,
    const UKE_TOUCH_PEN_INIT_STEP *Step,
    uke_u32 *OutAttempts
)
{
    uke_u32 attempt;
    NTSTATUS status;

    if (OutAttempts != NULL) {
        *OutAttempts = 0U;
    }
    if (Ctx == NULL || Step == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    status = STATUS_IO_TIMEOUT;
    for (attempt = 0U; attempt < Step->MaxAttempts; ++attempt) {
        uke_u8 ack = 0xFFU;

        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            return STATUS_CANCELLED;
        }
        /* Vendor page switch: CTP_SPI_WRITE {0xFF, addr >> 15, addr >> 7}. */
        status = UkeTouchSpiRawWrite(Ctx, Step->PageCmd, 3U);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        /* Vendor command write: byte0 already carries bit7 (0xD0). */
        status = UkeTouchSpiRawWrite(Ctx, Step->Wire, Step->WireLen);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        UkeTouchDelayMs(Step->DelayMs);
        status = UkeTouchPenReadAck(Ctx, Step, &ack);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        if (OutAttempts != NULL) {
            *OutAttempts = attempt + 1U;
        }
        if (ack == 0U) {
            return STATUS_SUCCESS;
        }
        UkeTouchDelayMs(Step->RetryDelayMs);
    }
    return STATUS_IO_TIMEOUT;
}

/* Only the explicit, bounded trial enables these two vendor commands. */
static NTSTATUS UkeTouchPenIssueInitCommands(PUKE_TOUCH_CTX Ctx)
{
    UKE_TOUCH_PEN_INIT_PLAN plan;
    uke_u32 i;

    if (Ctx == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    UkeTouchPenBuildInitPlan(
        Ctx->EventBufAddr,
        (Ctx->PenEnable != FALSE) ? 1U : 0U,
        Ctx->PenSwitchState,
        &plan
    );
    if (plan.Count == 0U) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    for (i = 0U; i < plan.Count && i < UKE_TOUCH_PEN_INIT_STEPS; ++i) {
        uke_u32 attempts = 0U;
        NTSTATUS status;

        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            return STATUS_CANCELLED;
        }
        status = UkeTouchPenSendInitStep(Ctx, &plan.Steps[i], &attempts);
        WdfSpinLockAcquire(Ctx->PenLock);
        if (i == 0U) {
            Ctx->PenStylusStatus = status;
            Ctx->PenStylusAttempts = attempts;
        } else {
            Ctx->PenSwitchStatus = status;
            Ctx->PenSwitchAttempts = attempts;
        }
        WdfSpinLockRelease(Ctx->PenLock);
        if (!NT_SUCCESS(status)) return status;
    }
    return STATUS_SUCCESS;
}

static VOID UkeTouchReadLcdIdGpio(PUKE_TOUCH_CTX Ctx)
{
    WDFIOTARGET gpioTarget = NULL;
    WDF_MEMORY_DESCRIPTOR outDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR pinVal = 0xFFU;
    NTSTATUS status;

    Ctx->LcdIdValue = 0xFFU;
    if (!Ctx->HasLcdIdGpio) {
        Ctx->LastLcdIdStatus = STATUS_NOT_FOUND;
        return;
    }
    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        Ctx->LastLcdIdStatus = STATUS_CANCELLED;
        return;
    }

    status = UkeTouchOpenResHubTarget(Ctx->Device, Ctx->LcdIdConnId, GENERIC_READ, &gpioTarget);
    if (!NT_SUCCESS(status)) {
        Ctx->LastLcdIdStatus = status;
        return;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, &pinVal, sizeof(pinVal));
    UkeTouchInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(gpioTarget, NULL, IOCTL_GPIO_READ_PINS, NULL, &outDesc, &reqOpts, NULL);
    Ctx->LastLcdIdStatus = status;
    if (NT_SUCCESS(status)) {
        Ctx->LcdIdValue = (uke_u8)(pinVal & 0x01U);
    }

    WdfIoTargetClose(gpioTarget);
    WdfObjectDelete(gpioTarget);
}

static NTSTATUS UkeTouchSpiWrite3(PUKE_TOUCH_CTX Ctx, uke_u32 Addr, uke_u32 Val)
{
    uke_u8 b[3];
    b[0] = (uke_u8)(Val & 0xFFU);
    b[1] = (uke_u8)((Val >> 8) & 0xFFU);
    b[2] = (uke_u8)((Val >> 16) & 0xFFU);
    return UkeTouchSpiWriteAddr(Ctx, Addr, b, 3U);
}

static NTSTATUS UkeTouchSpiWrite4(PUKE_TOUCH_CTX Ctx, uke_u32 Addr, uke_u32 Val)
{
    uke_u8 b[4];
    b[0] = (uke_u8)(Val & 0xFFU);
    b[1] = (uke_u8)((Val >> 8) & 0xFFU);
    b[2] = (uke_u8)((Val >> 16) & 0xFFU);
    b[3] = (uke_u8)((Val >> 24) & 0xFFU);
    return UkeTouchSpiWriteAddr(Ctx, Addr, b, 4U);
}

static NTSTATUS UkeTouchLoadFwFile(_In_ PCWSTR Path, _Outptr_ uke_u8 **OutBuf, _Out_ uke_u32 *OutSize)
{
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    HANDLE hFile = NULL;
    uke_u8 *buf = NULL;
    uke_u32 totalBytes = 0U;
    uke_u32 readSoFar = 0U;
    NTSTATUS status;

    *OutBuf = NULL;
    *OutSize = 0U;

    RtlInitUnicodeString(&uPath, Path);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    RtlZeroMemory(&iosb, sizeof(iosb));
    status = ZwCreateFile(
        &hFile,
        GENERIC_READ | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE,
        NULL,
        0U
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlZeroMemory(&fsi, sizeof(fsi));
    RtlZeroMemory(&iosb, sizeof(iosb));
    status = ZwQueryInformationFile(hFile, &iosb, &fsi, (ULONG)sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(status)) {
        ZwClose(hFile);
        return status;
    }

    if (fsi.EndOfFile.QuadPart < 0x40LL || fsi.EndOfFile.QuadPart > (512LL * 1024LL)) {
        ZwClose(hFile);
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    totalBytes = (uke_u32)fsi.EndOfFile.QuadPart;
    buf = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, totalBytes, UKE_TOUCH_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    while (readSoFar < totalBytes) {
        RtlZeroMemory(&iosb, sizeof(iosb));
        status = ZwReadFile(
            hFile,
            NULL,
            NULL,
            NULL,
            &iosb,
            buf + readSoFar,
            totalBytes - readSoFar,
            NULL,
            NULL
        );
        if (!NT_SUCCESS(status) || iosb.Information == 0U) {
            if (NT_SUCCESS(status)) {
                status = STATUS_END_OF_FILE;
            }
            ExFreePoolWithTag(buf, UKE_TOUCH_POOL_TAG);
            ZwClose(hFile);
            return status;
        }
        readSoFar += (uke_u32)iosb.Information;
    }

    ZwClose(hFile);
    *OutBuf = buf;
    *OutSize = totalBytes;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeTouchSetCustomCmd(PUKE_TOUCH_CTX Ctx, uke_u8 Cmd, uke_u16 Value)
{
    uke_u32 tries;
    NTSTATUS st = STATUS_IO_TIMEOUT;

    UkeTouchDelayMs(35U);
    for (tries = 0U; tries < 5U; ++tries) {
        uke_u8 buf[5];
        uke_u8 ack = 0xFFU;

        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            return STATUS_CANCELLED;
        }
        buf[0] = 0xBFU;
        buf[1] = Cmd;
        buf[2] = 0x00U;
        buf[3] = (uke_u8)(Value & 0xFFU);
        buf[4] = (uke_u8)((Value >> 8) & 0xFFU);
        st = UkeTouchSpiWriteAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_EVENT_HOST_CMD_OFF, buf, sizeof(buf));
        if (!NT_SUCCESS(st)) {
            return st;
        }
        UkeTouchDelayMs(20U);
        st = UkeTouchSpiReadAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_EVENT_HOST_CMD_OFF, &ack, 1U);
        if (!NT_SUCCESS(st)) {
            return st;
        }
        if (ack == 0U) {
            return STATUS_SUCCESS;
        }
    }
    return STATUS_IO_TIMEOUT;
}

static NTSTATUS UkeTouchStartScanning(PUKE_TOUCH_CTX Ctx)
{
    uke_u8 dozeDelay[2] = { 120U, 0U };
    NTSTATUS scSt = UkeTouchSetCustomCmd(Ctx, 0x19U, 0x0000U);
    if (NT_SUCCESS(scSt)) {
        scSt = UkeTouchSpiWriteAddr(Ctx, UKE_NVT_DOZE_DELAY_ADDR, dozeDelay, sizeof(dozeDelay));
    }
    if (NT_SUCCESS(scSt)) {
        scSt = UkeTouchSetCustomCmd(Ctx, 0x01U, 0x0002U);
    }
    Ctx->FwScanning = NT_SUCCESS(scSt);
    return scSt;
}

static NTSTATUS UkeTouchDownloadAndStartScanning(PUKE_TOUCH_CTX Ctx)
{
    PCWSTR fwPath = (Ctx->LcdIdValue == 0U)
        ? L"\\SystemRoot\\System32\\drivers\\novatek_nt36532_o82_fw_tm.bin"
        : L"\\SystemRoot\\System32\\drivers\\novatek_nt36532_o82_fw_csot.bin";
    uke_u8 *fwBuf = NULL;
    uke_u32 fwSize = 0U;
    UKE_NVT_FW_IMAGE *fw = NULL;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    uke_u32 attempt;
    uke_u8 crcFlags = 0U;

    Ctx->FwDownloaded = FALSE;
    Ctx->FwScanning = FALSE;
    Ctx->FwDlStage = 0U;
    Ctx->FwDlAttempts = 0U;
    Ctx->FwCrcFlags = 0U;
    Ctx->FwResetState = 0U;

    st = UkeTouchLoadFwFile(fwPath, &fwBuf, &fwSize);
    Ctx->FwLoadStatus = st;
    if (!NT_SUCCESS(st)) {
        Ctx->FwDlStatus = st;
        return st;
    }

    fw = (UKE_NVT_FW_IMAGE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*fw), UKE_TOUCH_POOL_TAG);
    if (fw == NULL) {
        ExFreePoolWithTag(fwBuf, UKE_TOUCH_POOL_TAG);
        Ctx->FwDlStatus = STATUS_INSUFFICIENT_RESOURCES;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    if (!UkeTouchParseFwImage(fwBuf, fwSize, fw) || fw->Count < 2U || fw->Parts[0].Size == 0U || fw->Parts[1].Size == 0U) {
        ExFreePoolWithTag(fw, UKE_TOUCH_POOL_TAG);
        ExFreePoolWithTag(fwBuf, UKE_TOUCH_POOL_TAG);
        Ctx->FwDlStatus = STATUS_INVALID_IMAGE_FORMAT;
        return STATUS_INVALID_IMAGE_FORMAT;
    }

    for (attempt = 0U; attempt < 3U; ++attempt) {
        uke_u32 i;
        uke_u8 clear7[7];

        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            st = STATUS_CANCELLED;
            break;
        }
        Ctx->FwDlAttempts = attempt + 1U;

        /* Stage 1: Bootloader reset */
        Ctx->FwDlStage = 1U;
        st = UkeTouchSpiWriteByte(Ctx, Ctx->SwrstN8Addr, UKE_NVT_CMD_BOOTLOADER_RST);
        if (!NT_SUCCESS(st)) {
            continue;
        }
        UkeTouchDelayMs(5U);

        /* Stage 2: Program ILM/DLM SRAM destinations, lengths, and golden CRC-32 */
        Ctx->FwDlStage = 2U;
        st = UkeTouchSpiWrite3(Ctx, UKE_NVT_ILM_DES_ADDR, fw->Parts[0].SramAddr);
        if (NT_SUCCESS(st)) st = UkeTouchSpiWrite3(Ctx, UKE_NVT_ILM_LEN_ADDR, fw->Parts[0].Size);
        if (NT_SUCCESS(st)) st = UkeTouchSpiWrite4(Ctx, UKE_NVT_G_ILM_CRC_ADDR, fw->Parts[0].Crc);
        if (NT_SUCCESS(st)) st = UkeTouchSpiWrite3(Ctx, UKE_NVT_DLM_DES_ADDR, fw->Parts[1].SramAddr);
        if (NT_SUCCESS(st)) st = UkeTouchSpiWrite3(Ctx, UKE_NVT_DLM_LEN_ADDR, fw->Parts[1].Size);
        if (NT_SUCCESS(st)) st = UkeTouchSpiWrite4(Ctx, UKE_NVT_G_DLM_CRC_ADDR, fw->Parts[1].Crc);
        if (!NT_SUCCESS(st)) {
            continue;
        }

        /* Stage 3: Enable TX auto-copy for Cascade 2nd header */
        if (fw->Cascade2ndHeader != 0U) {
            Ctx->FwDlStage = 3U;
            st = UkeTouchSpiWriteByte(Ctx, UKE_NVT_TX_AUTO_COPY_EN_ADDR, 0x56U);
            if (!NT_SUCCESS(st)) {
                continue;
            }
        }

        /* Stage 4: Stream all partitions into SRAM in 4 KiB chunks (size + 1 per vendor spec, clamped to image) */
        Ctx->FwDlStage = 4U;
        for (i = 0U; i < fw->Count; ++i) {
            const UKE_NVT_FW_PARTITION *p = &fw->Parts[i];
            uke_u32 rem;
            uke_u32 sramOff = p->SramAddr;
            uke_u32 binOff = p->BinAddr;

            if (p->Size == 0U) {
                continue;
            }
            rem = p->Size + 1U;
            if (rem > (fwSize - binOff)) {
                rem = p->Size;
            }
            while (rem > 0U) {
                uke_u32 chunk = (rem > UKE_NVT_FW_CHUNK_BYTES) ? UKE_NVT_FW_CHUNK_BYTES : rem;
                st = UkeTouchSpiWriteAddr(Ctx, sramOff, fwBuf + binOff, chunk);
                if (!NT_SUCCESS(st)) {
                    break;
                }
                sramOff += chunk;
                binOff += chunk;
                rem -= chunk;
            }
            if (!NT_SUCCESS(st)) {
                break;
            }
        }
        if (!NT_SUCCESS(st)) {
            continue;
        }

        /* Stage 5: Wait for Cascade TX auto-copy completion */
        if (fw->Cascade2ndHeader != 0U) {
            uke_u32 poll;
            Ctx->FwDlStage = 5U;
            st = STATUS_IO_TIMEOUT;
            for (poll = 0U; poll < 200U; ++poll) {
                uke_u8 v = 0xFFU;
                NTSTATUS rSt = UkeTouchSpiReadAddr(Ctx, UKE_NVT_TX_AUTO_COPY_EN_ADDR, &v, 1U);
                if (!NT_SUCCESS(rSt)) {
                    st = rSt;
                    break;
                }
                if (v == 0U) {
                    st = STATUS_SUCCESS;
                    break;
                }
                UkeTouchDelayMs(1U);
            }
            if (!NT_SUCCESS(st)) {
                continue;
            }
        }

        /* Stage 6: Clear reset-complete buffer and enable FW CRC */
        Ctx->FwDlStage = 6U;
        RtlZeroMemory(clear7, sizeof(clear7));
        st = UkeTouchSpiWriteAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_EVENT_RESET_COMP_OFF, clear7, sizeof(clear7));
        if (NT_SUCCESS(st)) {
            st = UkeTouchSpiWriteByte(Ctx, Ctx->EventBufAddr + UKE_NVT_EVENT_HOST_CMD_OFF, UKE_NVT_HOST_CMD_ENABLE_CRC);
        }
        if (!NT_SUCCESS(st)) {
            continue;
        }

        /* Stage 7: Assert BOOT_RDY */
        Ctx->FwDlStage = 7U;
        st = UkeTouchSpiWriteByte(Ctx, UKE_NVT_BOOT_RDY_ADDR, 1U);
        if (!NT_SUCCESS(st)) {
            continue;
        }
        UkeTouchDelayMs(5U);

        /* Stage 8: Poll reset-complete state (0xA0..0xAF) up to 60 x 10 ms */
        {
            uke_u32 poll;
            Ctx->FwDlStage = 8U;
            st = STATUS_IO_TIMEOUT;
            for (poll = 0U; poll <= 60U; ++poll) {
                uke_u8 rst[5];
                NTSTATUS rSt;
                RtlZeroMemory(rst, sizeof(rst));
                rSt = UkeTouchSpiReadAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_EVENT_RESET_COMP_OFF, rst, sizeof(rst));
                if (!NT_SUCCESS(rSt)) {
                    st = rSt;
                    break;
                }
                Ctx->FwResetState = (ULONG)rst[0] | ((ULONG)rst[1] << 8) | ((ULONG)rst[2] << 16) | ((ULONG)rst[3] << 24);
                if (rst[0] >= UKE_NVT_RESET_STATE_MIN && rst[0] <= UKE_NVT_RESET_STATE_MAX) {
                    st = STATUS_SUCCESS;
                    break;
                }
                UkeTouchDelayMs(10U);
            }
            if (NT_SUCCESS(st)) {
                Ctx->FwDlStage = 0U;
                Ctx->FwDownloaded = TRUE;
                break;
            }
        }
    }

    if (NT_SUCCESS(UkeTouchSpiReadAddr(Ctx, UKE_NVT_BLD_CRC_FLAGS_ADDR, &crcFlags, 1U))) {
        Ctx->FwCrcFlags = (ULONG)crcFlags;
    }

    ExFreePoolWithTag(fw, UKE_TOUCH_POOL_TAG);
    ExFreePoolWithTag(fwBuf, UKE_TOUCH_POOL_TAG);
    Ctx->FwDlStatus = st;
    if (!NT_SUCCESS(st)) {
        return st;
    }

    /* Read running FW info block (version, PID, X/Y matrix dimensions) */
    {
        uke_u32 tries;
        uke_u8 fwInfo[UKE_NVT_FW_INFO_PAYLOAD_LEN];
        for (tries = 0U; tries < 4U; ++tries) {
            if (NT_SUCCESS(UkeTouchSpiReadAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_FW_INFO_OFFSET, fwInfo, sizeof(fwInfo)))) {
                uke_u16 maxX = 0U, maxY = 0U;
                if (UkeTouchValidateFwInfo(fwInfo, sizeof(fwInfo), &Ctx->FwVer, &maxX, &maxY)) {
                    Ctx->FwInfoValid = TRUE;
                    Ctx->FwXNum = fwInfo[2];
                    Ctx->FwYNum = fwInfo[3];
                    Ctx->FwPid = (uke_u16)(((uke_u16)fwInfo[35] << 8) | (uke_u16)fwInfo[34]);
                    break;
                }
            }
            UkeTouchDelayMs(10U);
        }
    }

    return UkeTouchStartScanning(Ctx);
}

static VOID UkeTouchProbeTrim(PUKE_TOUCH_CTX Ctx)
{
    static const uke_u8 kZero6[6] = { 0U, 0U, 0U, 0U, 0U, 0U };
    uke_u32 retry;
    uke_u32 profIdx;
    uke_u8 cascadeReg = 0U;
    uke_u8 fwInfo[UKE_NVT_FW_INFO_PAYLOAD_LEN];
    NTSTATUS st = STATUS_UNSUCCESSFUL;

    InterlockedExchange(&Ctx->TrimReady, 0);
    Ctx->TrimMatched = FALSE;
    Ctx->DetectedChipId = 0U;
    Ctx->MatchedProfileIdx = 0xFFFFFFFFU;
    Ctx->IsCascade = TRUE;
    Ctx->EventBufAddr = UKE_NVT_CASCADE_EVENT_BUF_ADDR;
    Ctx->RawPipe0Addr = UKE_NVT_CASCADE_RAW_PIPE0_ADDR;
    Ctx->SwrstN8Addr = g_UkeNvtRegProfiles[0].SwrstN8Addr;
    Ctx->FwInfoValid = FALSE;
    Ctx->FwVer = 0U;
    RtlZeroMemory(Ctx->LastTrimBytes, sizeof(Ctx->LastTrimBytes));

    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        Ctx->LastProbeStatus = STATUS_CANCELLED;
        return;
    }

    /* nvt_ts_probe: nvt_eng_reset() (0x7FFF80 <- 0x5A, 1ms + 10ms) */
    UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_ENG_RST);
    st = UkeTouchSpiWriteByte(Ctx, UKE_NVT_ENG_RST_ADDR, UKE_NVT_CMD_ENG_RST);
    if (!NT_SUCCESS(st)) {
        Ctx->LastProbeStatus = st;
        UkeTouchRecordProbeFailure(UKE_TOUCH_PROBE_ENG_RST, st);
        return;
    }
    UkeTouchDelayMs(11U);

    for (retry = 0U; retry < 5U; ++retry) {
        BOOLEAN fatalBus = FALSE;

        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            Ctx->LastProbeStatus = STATUS_CANCELLED;
            return;
        }

        for (profIdx = 0U; profIdx < UKE_NVT_REG_PROFILE_COUNT; ++profIdx) {
            const UKE_NVT_REG_PROFILE *prof = &g_UkeNvtRegProfiles[profIdx];

            if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
                Ctx->LastProbeStatus = STATUS_CANCELLED;
                return;
            }

            /* nvt_bootloader_reset() (SwrstN8Addr <- 0x69, 5ms) */
            UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_BOOT_RST);
            st = UkeTouchSpiWriteByte(Ctx, prof->SwrstN8Addr, UKE_NVT_CMD_BOOTLOADER_RST);
            if (!NT_SUCCESS(st)) {
                fatalBus = UkeTouchIsFatalBusStatus(st);
                UkeTouchRecordProbeFailure(UKE_TOUCH_PROBE_BOOT_RST, st);
                break;
            }
            UkeTouchDelayMs(5U);
            if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
                Ctx->LastProbeStatus = STATUS_CANCELLED;
                return;
            }

            /* Latch-clear write of 6 zeros before reading trim ID */
            UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_TRIM_IO);
            st = UkeTouchSpiWriteAddr(Ctx, prof->TrimAddr, kZero6, sizeof(kZero6));
            if (!NT_SUCCESS(st)) {
                fatalBus = UkeTouchIsFatalBusStatus(st);
                UkeTouchRecordProbeFailure(UKE_TOUCH_PROBE_TRIM_IO, st);
                break;
            }

            st = UkeTouchSpiReadAddr(Ctx, prof->TrimAddr, Ctx->LastTrimBytes, sizeof(Ctx->LastTrimBytes));
            if (!NT_SUCCESS(st)) {
                fatalBus = UkeTouchIsFatalBusStatus(st);
                UkeTouchRecordProbeFailure(UKE_TOUCH_PROBE_TRIM_IO, st);
                break;
            }

            if (UkeTouchMatchTrimId(Ctx->LastTrimBytes, &Ctx->DetectedChipId)) {
                Ctx->TrimMatched = TRUE;
                Ctx->MatchedProfileIdx = profIdx;
                Ctx->SwrstN8Addr = prof->SwrstN8Addr;

                UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_MMAP_FWINFO);
                if (NT_SUCCESS(UkeTouchSpiReadAddr(Ctx, UKE_NVT_CASCADE_ID_ADDR, &cascadeReg, 1U))) {
                    Ctx->IsCascade = UkeTouchSelectMmap(cascadeReg, &Ctx->EventBufAddr, &Ctx->RawPipe0Addr) ? TRUE : FALSE;
                }

                (void)UkeTouchDownloadAndStartScanning(Ctx);
                if (!Ctx->FwInfoValid &&
                    NT_SUCCESS(UkeTouchSpiReadAddr(Ctx, Ctx->EventBufAddr + UKE_NVT_FW_INFO_OFFSET, fwInfo, sizeof(fwInfo)))) {
                    uke_u16 maxX = 0U;
                    uke_u16 maxY = 0U;
                    if (UkeTouchValidateFwInfo(fwInfo, sizeof(fwInfo), &Ctx->FwVer, &maxX, &maxY)) {
                        Ctx->FwInfoValid = TRUE;
                        Ctx->FwXNum = fwInfo[2];
                        Ctx->FwYNum = fwInfo[3];
                        Ctx->FwPid = (uke_u16)(((uke_u16)fwInfo[35] << 8) | (uke_u16)fwInfo[34]);
                    }
                }

                if (Ctx->PenEnable != FALSE && Ctx->FwScanning != FALSE) {
                    NTSTATUS penSt = UkeTouchPenIssueInitCommands(Ctx);
                    if (NT_SUCCESS(penSt)) {
                        WdfSpinLockAcquire(Ctx->PenLock);
                        Ctx->PenModeApplied = TRUE;
                        Ctx->PenModeAppliedState = Ctx->PenSwitchState;
                        WdfSpinLockRelease(Ctx->PenLock);
                        (void)UkeTouchStartScanning(Ctx);
                    }
                }
                (void)UkeTouchSpiSetPage(Ctx, Ctx->EventBufAddr);
                InterlockedExchange(&Ctx->TrimReady, 1);
                Ctx->LastProbeStatus = STATUS_SUCCESS;
                return;
            }
        }

        if (fatalBus || (!NT_SUCCESS(st) && retry >= 1U)) {
            break;
        }
        UkeTouchDelayMs(10U);
    }

    if (NT_SUCCESS(st) && !Ctx->TrimMatched) {
        st = STATUS_DEVICE_DATA_ERROR;
    }
    Ctx->LastProbeStatus = st;
    if (!NT_SUCCESS(st)) {
        UkeTouchRecordProbeFailure(UKE_TOUCH_PROBE_TRIM_IO, st);
    }
}

static VOID UkeTouchRecordTelemetry(PUKE_TOUCH_CTX Ctx)
{
    WDFKEY key = NULL;
    ULONG trimLo = (ULONG)Ctx->LastTrimBytes[0] |
                   ((ULONG)Ctx->LastTrimBytes[1] << 8) |
                   ((ULONG)Ctx->LastTrimBytes[2] << 16) |
                   ((ULONG)Ctx->LastTrimBytes[3] << 24);
    ULONG trimHi = (ULONG)Ctx->LastTrimBytes[4] |
                   ((ULONG)Ctx->LastTrimBytes[5] << 8);
    ULONG penSequence = 0U;
    ULONG penFramesPublished = 0U;
    ULONG penFramesInvalid = 0U;
    ULONG penSpiFailures = 0U;
    ULONG penTailNonZero = 0U;
    ULONG penLastFrameFlags = 0U;
    ULONG penEnable = 0U;
    ULONG penSwitchState = 0U;
    ULONG penStylusStatus = 0U;
    ULONG penStylusAttempts = 0U;
    ULONG penSwitchStatus = 0U;
    ULONG penSwitchAttempts = 0U;
    ULONG penLastSpiStatus = 0U;
    ULONG penLastFrameBytes = 0U;
    ULONG penLastSubtype = 0U;
    ULONG penHandFrames = 0U;
    ULONG penPostureFrames = 0U;
    ULONG penTouchFrames = 0U;
    DECLARE_CONST_UNICODE_STRING(uChipId, L"DetectedChipId");
    DECLARE_CONST_UNICODE_STRING(uMatched, L"TrimMatched");
    DECLARE_CONST_UNICODE_STRING(uProfIdx, L"MatchedProfileIdx");
    DECLARE_CONST_UNICODE_STRING(uStatus, L"LastProbeStatus");
    DECLARE_CONST_UNICODE_STRING(uEventBuf, L"EventBufAddr");
    DECLARE_CONST_UNICODE_STRING(uCascade, L"IsCascade");
    DECLARE_CONST_UNICODE_STRING(uFwValid, L"FwInfoValid");
    DECLARE_CONST_UNICODE_STRING(uFwVer, L"FwVer");
    DECLARE_CONST_UNICODE_STRING(uLcdId, L"LcdIdValue");
    DECLARE_CONST_UNICODE_STRING(uLcdStat, L"LastLcdIdStatus");
    DECLARE_CONST_UNICODE_STRING(uHasSpb, L"HasSpb");
    DECLARE_CONST_UNICODE_STRING(uHasLcdId, L"HasLcdIdGpio");
    DECLARE_CONST_UNICODE_STRING(uHasIrq, L"HasInterrupt");
    DECLARE_CONST_UNICODE_STRING(uTrimLo, L"TrimBytesLo");
    DECLARE_CONST_UNICODE_STRING(uTrimHi, L"TrimBytesHi");
    DECLARE_CONST_UNICODE_STRING(uIsrCnt, L"IsrCount");
    DECLARE_CONST_UNICODE_STRING(uFwLoadSt, L"FwLoadStatus");
    DECLARE_CONST_UNICODE_STRING(uFwDlSt, L"FwDlStatus");
    DECLARE_CONST_UNICODE_STRING(uFwDlStage, L"FwDlStage");
    DECLARE_CONST_UNICODE_STRING(uFwDlAtt, L"FwDlAttempts");
    DECLARE_CONST_UNICODE_STRING(uFwCrcFl, L"FwCrcFlags");
    DECLARE_CONST_UNICODE_STRING(uFwRstSt, L"FwResetState");
    DECLARE_CONST_UNICODE_STRING(uFwDlOk, L"FwDownloaded");
    DECLARE_CONST_UNICODE_STRING(uFwScan, L"FwScanning");
    DECLARE_CONST_UNICODE_STRING(uFwPid, L"FwPid");
    DECLARE_CONST_UNICODE_STRING(uFwXNum, L"FwXNum");
    DECLARE_CONST_UNICODE_STRING(uFwYNum, L"FwYNum");
    DECLARE_CONST_UNICODE_STRING(uThpRd, L"ThpFramesRead");
    DECLARE_CONST_UNICODE_STRING(uThpVal, L"ThpFramesValid");
    DECLARE_CONST_UNICODE_STRING(uThpStr, L"ThpStrictOk");
    DECLARE_CONST_UNICODE_STRING(uThpRel, L"ThpRelaxedOk");
    DECLARE_CONST_UNICODE_STRING(uThpCnt, L"ThpLastCounter");
    DECLARE_CONST_UNICODE_STRING(uThpTyp, L"ThpLastType");
    DECLARE_CONST_UNICODE_STRING(uThpH0, L"ThpHdrDw0");
    DECLARE_CONST_UNICODE_STRING(uThpH1, L"ThpHdrDw1");
    DECLARE_CONST_UNICODE_STRING(uThpH2, L"ThpHdrDw2");
    DECLARE_CONST_UNICODE_STRING(uThpH3, L"ThpHdrDw3");
    DECLARE_CONST_UNICODE_STRING(uCntTot, L"ContactsTotal");
    DECLARE_CONST_UNICODE_STRING(uCntLst, L"LastContactCount");
    DECLARE_CONST_UNICODE_STRING(uLstX, L"LastContactX");
    DECLARE_CONST_UNICODE_STRING(uLstY, L"LastContactY");
    DECLARE_CONST_UNICODE_STRING(uHidRpts, L"HidReportsSent");
    DECLARE_CONST_UNICODE_STRING(uPenSeq, L"PenSequence");
    DECLARE_CONST_UNICODE_STRING(uPenPub, L"PenFramesPublished");
    DECLARE_CONST_UNICODE_STRING(uPenInv, L"PenFramesInvalid");
    DECLARE_CONST_UNICODE_STRING(uPenSpi, L"PenSpiFailures");
    DECLARE_CONST_UNICODE_STRING(uPenTailNz, L"PenTailNonZeroFrames");
    DECLARE_CONST_UNICODE_STRING(uPenFrameFl, L"PenLastFrameFlags");
    DECLARE_CONST_UNICODE_STRING(uPenEnable, L"PenEnable");
    DECLARE_CONST_UNICODE_STRING(uPenState, L"PenSwitchState");
    DECLARE_CONST_UNICODE_STRING(uPenStylSt, L"PenStylusStatus");
    DECLARE_CONST_UNICODE_STRING(uPenStylAtt, L"PenStylusAttempts");
    DECLARE_CONST_UNICODE_STRING(uPenSwSt, L"PenSwitchStatus");
    DECLARE_CONST_UNICODE_STRING(uPenSwAtt, L"PenSwitchAttempts");
    DECLARE_CONST_UNICODE_STRING(uPenLastSpi, L"PenLastSpiStatus");
    DECLARE_CONST_UNICODE_STRING(uPenLastBytes, L"PenLastFrameBytes");
    DECLARE_CONST_UNICODE_STRING(uPenSubtype, L"PenSubtype");
    DECLARE_CONST_UNICODE_STRING(uHandFrames, L"HandFrames");
    DECLARE_CONST_UNICODE_STRING(uPostureFrames, L"PostureFrames");
    DECLARE_CONST_UNICODE_STRING(uTouchFrames, L"TouchFrames");
    DECLARE_CONST_UNICODE_STRING(uPalmSupp, L"PenPalmSuppressedFrames");
    DECLARE_CONST_UNICODE_STRING(uTornRetries, L"PenTornRetries");
    DECLARE_CONST_UNICODE_STRING(uPollTrig, L"PollTriggerCount");
    DECLARE_CONST_UNICODE_STRING(uPollFall, L"PollFallbackActive");
    DECLARE_CONST_UNICODE_STRING(uWdgRst, L"WatchdogResets");
    DECLARE_CONST_UNICODE_STRING(uPin54Cfg, L"Pin54Cfg");
    DECLARE_CONST_UNICODE_STRING(uPin54Sts, L"Pin54Sts");
    ULONG pin54Cfg = 0xFFFFFFFFU;
    ULONG pin54Sts = 0xFFFFFFFFU;
    ULONG pollTrig = 0U;
    ULONG pollFall = 0U;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    if (Ctx->PenLock != NULL) {
        WdfSpinLockAcquire(Ctx->PenLock);
        penSequence = (ULONG)Ctx->PenSequence;
        penFramesPublished = (ULONG)Ctx->PenFramesPublished;
        penFramesInvalid = (ULONG)Ctx->PenFramesInvalid;
        penSpiFailures = (ULONG)Ctx->PenSpiFailures;
        penTailNonZero = (ULONG)Ctx->PenTailNonZeroFrames;
        penLastFrameFlags = (ULONG)Ctx->PenFrame.Flags;
        penEnable = (Ctx->PenEnable != FALSE) ? 1UL : 0UL;
        penSwitchState = (ULONG)Ctx->PenSwitchState;
        penStylusStatus = (ULONG)Ctx->PenStylusStatus;
        penStylusAttempts = (ULONG)Ctx->PenStylusAttempts;
        penSwitchStatus = (ULONG)Ctx->PenSwitchStatus;
        penSwitchAttempts = (ULONG)Ctx->PenSwitchAttempts;
        penLastSpiStatus = (ULONG)Ctx->PenLastSpiStatus;
        penLastFrameBytes = ((Ctx->PenFrame.Flags & UKE_PEN_FRAME_FLAG_VALID) != 0U)
            ? (ULONG)UKE_TOUCH_PEN_RAW_FRAME_SIZE : 0UL;
        penLastSubtype = (ULONG)Ctx->PenLastSubtype;
        penHandFrames = (ULONG)Ctx->PenHandFrames;
        penPostureFrames = (ULONG)Ctx->PenPostureFrames;
        penTouchFrames = (ULONG)Ctx->PenTouchFrames;
        WdfSpinLockRelease(Ctx->PenLock);
    }

    if (Ctx->PollLock != NULL) {
        WdfSpinLockAcquire(Ctx->PollLock);
        pollTrig = Ctx->PollTriggerCount;
        pollFall = Ctx->PollFallbackActive ? 1U : 0U;
        WdfSpinLockRelease(Ctx->PollLock);
    }
    if (Ctx->TlmmPin54 != NULL) {
        pin54Cfg = READ_REGISTER_ULONG(&Ctx->TlmmPin54[0x08U / 4U]);
        pin54Sts = READ_REGISTER_ULONG(&Ctx->TlmmPin54[0x0CU / 4U]);
    }

    if (NT_SUCCESS(WdfDeviceOpenRegistryKey(Ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_WRITE, WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        (void)WdfRegistryAssignULong(key, &uChipId, Ctx->DetectedChipId);
        (void)WdfRegistryAssignULong(key, &uMatched, Ctx->TrimMatched ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uProfIdx, Ctx->MatchedProfileIdx);
        (void)WdfRegistryAssignULong(key, &uStatus, (ULONG)Ctx->LastProbeStatus);
        (void)WdfRegistryAssignULong(key, &uEventBuf, Ctx->EventBufAddr);
        (void)WdfRegistryAssignULong(key, &uCascade, Ctx->IsCascade ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uFwValid, Ctx->FwInfoValid ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uFwVer, (ULONG)Ctx->FwVer);
        (void)WdfRegistryAssignULong(key, &uLcdId, (ULONG)Ctx->LcdIdValue);
        (void)WdfRegistryAssignULong(key, &uLcdStat, (ULONG)Ctx->LastLcdIdStatus);
        (void)WdfRegistryAssignULong(key, &uHasSpb, Ctx->HasSpb ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uHasLcdId, Ctx->HasLcdIdGpio ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uHasIrq, (Ctx->Interrupt != NULL) ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uTrimLo, trimLo);
        (void)WdfRegistryAssignULong(key, &uTrimHi, trimHi);
        (void)WdfRegistryAssignULong(key, &uIsrCnt, (ULONG)InterlockedCompareExchange(&Ctx->IsrCount, 0, 0));
        (void)WdfRegistryAssignULong(key, &uFwLoadSt, (ULONG)Ctx->FwLoadStatus);
        (void)WdfRegistryAssignULong(key, &uFwDlSt, (ULONG)Ctx->FwDlStatus);
        (void)WdfRegistryAssignULong(key, &uFwDlStage, Ctx->FwDlStage);
        (void)WdfRegistryAssignULong(key, &uFwDlAtt, Ctx->FwDlAttempts);
        (void)WdfRegistryAssignULong(key, &uFwCrcFl, Ctx->FwCrcFlags);
        (void)WdfRegistryAssignULong(key, &uFwRstSt, Ctx->FwResetState);
        (void)WdfRegistryAssignULong(key, &uFwDlOk, Ctx->FwDownloaded ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uFwScan, Ctx->FwScanning ? 1U : 0U);
        (void)WdfRegistryAssignULong(key, &uFwPid, (ULONG)Ctx->FwPid);
        (void)WdfRegistryAssignULong(key, &uFwXNum, (ULONG)Ctx->FwXNum);
        (void)WdfRegistryAssignULong(key, &uFwYNum, (ULONG)Ctx->FwYNum);
        (void)WdfRegistryAssignULong(key, &uThpRd, Ctx->ThpFramesRead);
        (void)WdfRegistryAssignULong(key, &uThpVal, Ctx->ThpFramesValid);
        (void)WdfRegistryAssignULong(key, &uThpStr, Ctx->ThpStrictOk);
        (void)WdfRegistryAssignULong(key, &uThpRel, Ctx->ThpRelaxedOk);
        (void)WdfRegistryAssignULong(key, &uThpCnt, Ctx->ThpLastCounter);
        (void)WdfRegistryAssignULong(key, &uThpTyp, Ctx->ThpLastType);
        (void)WdfRegistryAssignULong(key, &uThpH0, Ctx->ThpHdrDw[0]);
        (void)WdfRegistryAssignULong(key, &uThpH1, Ctx->ThpHdrDw[1]);
        (void)WdfRegistryAssignULong(key, &uThpH2, Ctx->ThpHdrDw[2]);
        (void)WdfRegistryAssignULong(key, &uThpH3, Ctx->ThpHdrDw[3]);
        (void)WdfRegistryAssignULong(key, &uCntTot, Ctx->ContactsTotal);
        (void)WdfRegistryAssignULong(key, &uCntLst, Ctx->LastContactCount);
        (void)WdfRegistryAssignULong(key, &uLstX, Ctx->LastContactX);
        (void)WdfRegistryAssignULong(key, &uLstY, Ctx->LastContactY);
        (void)WdfRegistryAssignULong(key, &uHidRpts, Ctx->HidReportsSent);
        (void)WdfRegistryAssignULong(key, &uPenSeq, penSequence);
        (void)WdfRegistryAssignULong(key, &uPenPub, penFramesPublished);
        (void)WdfRegistryAssignULong(key, &uPenInv, penFramesInvalid);
        (void)WdfRegistryAssignULong(key, &uPenSpi, penSpiFailures);
        (void)WdfRegistryAssignULong(key, &uPenTailNz, penTailNonZero);
        (void)WdfRegistryAssignULong(key, &uPenFrameFl, penLastFrameFlags);
        (void)WdfRegistryAssignULong(key, &uPenEnable, penEnable);
        (void)WdfRegistryAssignULong(key, &uPenState, penSwitchState);
        (void)WdfRegistryAssignULong(key, &uPenStylSt, penStylusStatus);
        (void)WdfRegistryAssignULong(key, &uPenStylAtt, penStylusAttempts);
        (void)WdfRegistryAssignULong(key, &uPenSwSt, penSwitchStatus);
        (void)WdfRegistryAssignULong(key, &uPenSwAtt, penSwitchAttempts);
        (void)WdfRegistryAssignULong(key, &uPenLastSpi, penLastSpiStatus);
        (void)WdfRegistryAssignULong(key, &uPenLastBytes, penLastFrameBytes);
        (void)WdfRegistryAssignULong(key, &uPenSubtype, penLastSubtype);
        (void)WdfRegistryAssignULong(key, &uHandFrames, penHandFrames);
        (void)WdfRegistryAssignULong(key, &uPostureFrames, penPostureFrames);
        (void)WdfRegistryAssignULong(key, &uTouchFrames, penTouchFrames);
        (void)WdfRegistryAssignULong(key, &uPalmSupp, (ULONG)InterlockedCompareExchange(&Ctx->PenPalmSuppressedFrames, 0, 0));
        (void)WdfRegistryAssignULong(key, &uTornRetries, (ULONG)InterlockedCompareExchange(&Ctx->PenTornRetries, 0, 0));
        (void)WdfRegistryAssignULong(key, &uPollTrig, pollTrig);
        (void)WdfRegistryAssignULong(key, &uPollFall, pollFall);
        (void)WdfRegistryAssignULong(key, &uWdgRst, Ctx->WatchdogResets);
        (void)WdfRegistryAssignULong(key, &uPin54Cfg, pin54Cfg);
        (void)WdfRegistryAssignULong(key, &uPin54Sts, pin54Sts);
        WdfRegistryClose(key);
    }
}

static VOID EvtTelemetryWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfWorkItemGetParentObject(WorkItem));

    if (ctx == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    UkeTouchRecordTelemetry(ctx);
}

static VOID UkeTouchMaybeScheduleTelemetry(PUKE_TOUCH_CTX Ctx, BOOLEAN Force)
{
    ULONGLONG now100ns;

    if (Ctx == NULL || Ctx->TelemetryWorkItem == NULL ||
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    now100ns = KeQueryInterruptTime();
    if (Force || (now100ns - Ctx->LastTelemetryFlushTime) >= UKE_TOUCH_TELEMETRY_INTERVAL_100NS) {
        Ctx->LastTelemetryFlushTime = now100ns;
        WdfWorkItemEnqueue(Ctx->TelemetryWorkItem);
    }
}

/* Copy the capture and publish a valid record.  Caller holds ReadLock and must not hold PenLock. */
static VOID UkeTouchPenPublishCapture(PUKE_TOUCH_CTX Ctx, const uke_u8 *Frame)
{
    LARGE_INTEGER now;
    uke_u32 flags;
    uke_u8 subtype;
    ULONG nextSlot;
    BOOLEAN applyMode = FALSE;
    uke_u32 switchState = 0U;
    uke_u32 seqLocal = 0U;
    UKE_PEN_FRAME frameRec;

    if (Ctx == NULL || Ctx->PenLock == NULL || Frame == NULL) {
        return;
    }
    subtype = UkeTouchFrameSubtype(Frame, UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    KeQuerySystemTimePrecise(&now);

    WdfSpinLockAcquire(Ctx->PenLock);
    seqLocal = Ctx->PenSequence;
    if (Ctx->PenEnable &&
        Ctx->PenStylusStatus == STATUS_SUCCESS && Ctx->PenSwitchStatus == STATUS_SUCCESS &&
        Ctx->PenStylusAttempts != 0U && Ctx->PenSwitchAttempts != 0U) {
        applyMode = TRUE;
        switchState = Ctx->PenSwitchState;
    }
    WdfSpinLockRelease(Ctx->PenLock);

    /* Copy the 5432-byte raw frame into the inactive double-buffer slot outside PenLock. */
    nextSlot = ((ULONG)InterlockedCompareExchange(&Ctx->PenPublishedSlot, 0, 0) ^ 1U) & 1U;
    InterlockedIncrement(&Ctx->PenSlots[nextSlot].Seq);
    KeMemoryBarrier();
    RtlCopyMemory(Ctx->PenSlots[nextSlot].Raw, Frame, UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    flags = UkeTouchPenPublishFrame(
        &frameRec,
        &seqLocal,
        Frame,
        UKE_TOUCH_PEN_RAW_FRAME_SIZE,
        (uke_u64)now.QuadPart
    );
    if (applyMode) {
        flags = UkeTouchPenFrameWithMode(flags, switchState);
        frameRec.Flags = flags;
    }
    Ctx->PenSlots[nextSlot].Frame = frameRec;
    KeMemoryBarrier();
    InterlockedIncrement(&Ctx->PenSlots[nextSlot].Seq);
    InterlockedExchange(&Ctx->PenPublishedSlot, (LONG)nextSlot);

    WdfSpinLockAcquire(Ctx->PenLock);
    Ctx->PenFrame = frameRec;
    Ctx->PenSequence = seqLocal;
    (void)UkeTouchPenCopyTail(Frame, UKE_TOUCH_PEN_RAW_FRAME_SIZE, Ctx->PenTail, UKE_TOUCH_PEN_TAIL_LEN);
    Ctx->PenFramesPublished++;
    UkeTouchUpdateHandCapture(&Ctx->LastHand, &Ctx->PenFrame, Frame, KeQueryInterruptTime());
    Ctx->PenLastSpiStatus = (uke_u32)STATUS_SUCCESS;
    Ctx->PenLastSubtype = (uke_u32)subtype;
    Ctx->PenHandPresent = (subtype == UKE_TOUCH_PEN_SUBTYPE_HAND) ? TRUE : FALSE;
    if (subtype == UKE_TOUCH_PEN_SUBTYPE_TOUCH) {
        Ctx->PenTouchFrames++;
    } else if (subtype == UKE_TOUCH_PEN_SUBTYPE_HAND) {
        Ctx->PenHandFrames++;
    } else if (subtype == UKE_TOUCH_PEN_SUBTYPE_POSTURE) {
        Ctx->PenPostureFrames++;
    }
    if ((flags & UKE_PEN_FRAME_FLAG_TAIL_NONZERO) != 0U) {
        Ctx->PenTailNonZeroFrames++;
    }
    ULONG sequence = (ULONG)Ctx->PenSequence;
    WdfSpinLockRelease(Ctx->PenLock);
    if (Ctx->PenCaptureCallback != NULL) {
        ULONG kind = UkeTouchPenCaptureNotice(TRUE, subtype == UKE_TOUCH_PEN_SUBTYPE_HAND);
        ExNotifyCallback(Ctx->PenCaptureCallback, (PVOID)(ULONG_PTR)sequence, (PVOID)(ULONG_PTR)kind);
    }
}

/* Invalidate the published record on D0Entry and ReleaseHardware. */
static VOID UkeTouchPenPublishInvalid(PUKE_TOUCH_CTX Ctx)
{
    LARGE_INTEGER now;
    ULONG nextSlot;
    uke_u32 seqLocal = 0U;
    UKE_PEN_FRAME frameRec;

    if (Ctx == NULL || Ctx->PenLock == NULL) {
        return;
    }
    KeQuerySystemTimePrecise(&now);

    WdfSpinLockAcquire(Ctx->PenLock);
    seqLocal = Ctx->PenSequence;
    WdfSpinLockRelease(Ctx->PenLock);

    nextSlot = ((ULONG)InterlockedCompareExchange(&Ctx->PenPublishedSlot, 0, 0) ^ 1U) & 1U;
    InterlockedIncrement(&Ctx->PenSlots[nextSlot].Seq);
    KeMemoryBarrier();
    RtlZeroMemory(Ctx->PenSlots[nextSlot].Raw, UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    (void)UkeTouchPenPublishFrame(&frameRec, &seqLocal, NULL, 0U, (uke_u64)now.QuadPart);
    Ctx->PenSlots[nextSlot].Frame = frameRec;
    KeMemoryBarrier();
    InterlockedIncrement(&Ctx->PenSlots[nextSlot].Seq);
    InterlockedExchange(&Ctx->PenPublishedSlot, (LONG)nextSlot);

    WdfSpinLockAcquire(Ctx->PenLock);
    Ctx->PenFrame = frameRec;
    Ctx->PenSequence = seqLocal;
    RtlZeroMemory(Ctx->PenTail, UKE_TOUCH_PEN_TAIL_LEN);
    Ctx->PenFramesInvalid++;
    UkeTouchUpdateHandCapture(&Ctx->LastHand, NULL, NULL, 0);
    Ctx->PenLastSubtype = 0U;
    Ctx->PenHandPresent = FALSE;
    ULONG sequence = (ULONG)Ctx->PenSequence;
    WdfSpinLockRelease(Ctx->PenLock);
    if (Ctx->PenCaptureCallback != NULL) {
        ULONG kind = UkeTouchPenCaptureNotice(FALSE, FALSE);
        ExNotifyCallback(Ctx->PenCaptureCallback, (PVOID)(ULONG_PTR)sequence, (PVOID)(ULONG_PTR)kind);
    }
}

static VOID UkeTouchPenFillInfo(PUKE_TOUCH_CTX Ctx, UKE_PEN_INFO *OutInfo)
{
    RtlZeroMemory(OutInfo, sizeof(*OutInfo));
    OutInfo->Size = (UINT32)sizeof(*OutInfo);
    OutInfo->Version = UKE_TOUCH_PEN_ABI_VERSION;
    OutInfo->FrameRecordSize = (UINT32)sizeof(UKE_PEN_FRAME);
    OutInfo->RawFrameSize = UKE_TOUCH_PEN_RAW_FRAME_SIZE;
    OutInfo->CaptureSize = UKE_TOUCH_PEN_CAPTURE_SIZE;
    OutInfo->Flags = UKE_PEN_INFO_FLAG_HAND_CAPTURE;
    OutInfo->TailOffset = UKE_TOUCH_PEN_TAIL_OFFSET;
    OutInfo->TailSize = UKE_TOUCH_PEN_TAIL_LEN;
    OutInfo->HandOffset = UKE_TOUCH_PEN_HAND_OFFSET;
    OutInfo->HandSize = UKE_TOUCH_PEN_HAND_SIZE;
    OutInfo->MatrixC1 = UKE_TOUCH_PEN_MATRIX_C1;
    OutInfo->MatrixR1 = UKE_TOUCH_PEN_MATRIX_R1;
    OutInfo->MatrixC2 = UKE_TOUCH_PEN_MATRIX_C2;
    OutInfo->MatrixR2 = UKE_TOUCH_PEN_MATRIX_R2;

    WdfSpinLockAcquire(Ctx->PenLock);
    if ((Ctx->PenFrame.Flags & UKE_PEN_FRAME_FLAG_VALID) != 0U) {
        OutInfo->Flags |= UKE_PEN_INFO_FLAG_READY;
        OutInfo->LastFrameBytes = UKE_TOUCH_PEN_RAW_FRAME_SIZE;
    }
    if (Ctx->PenEnable != FALSE) {
        OutInfo->Flags |= UKE_PEN_INFO_FLAG_PEN_ENABLE;
        if (Ctx->PenStylusStatus == STATUS_SUCCESS &&
            Ctx->PenSwitchStatus == STATUS_SUCCESS &&
            Ctx->PenStylusAttempts != 0U &&
            Ctx->PenSwitchAttempts != 0U) {
            OutInfo->Flags |= UKE_PEN_INFO_FLAG_PEN_SWITCH_OK;
        }
    }
    if (Ctx->LcdIdValue != 0U && Ctx->LcdIdValue != 0xFFU) {
        OutInfo->Flags |= UKE_PEN_INFO_FLAG_PANEL_CSOT;
    }
    if (Ctx->PenPalmRejectEnabled != FALSE) {
        OutInfo->Flags |= UKE_PEN_INFO_FLAG_PALM_REJECT;
    }
    OutInfo->Sequence = Ctx->PenSequence;
    OutInfo->LastFrameFlags = Ctx->PenFrame.Flags;
    OutInfo->FramesCaptured = Ctx->PenFramesPublished;
    OutInfo->FramesInvalid = Ctx->PenFramesInvalid;
    OutInfo->SpiReadFailures = Ctx->PenSpiFailures;
    OutInfo->TailNonZeroFrames = Ctx->PenTailNonZeroFrames;
    OutInfo->PenEnable = (Ctx->PenEnable != FALSE) ? 1U : 0U;
    OutInfo->PenSwitchState = Ctx->PenSwitchState;
    OutInfo->PenStylusStatus = (UINT32)Ctx->PenStylusStatus;
    OutInfo->PenStylusAttempts = Ctx->PenStylusAttempts;
    OutInfo->PenSwitchStatus = (UINT32)Ctx->PenSwitchStatus;
    OutInfo->PenSwitchAttempts = Ctx->PenSwitchAttempts;
    OutInfo->LastSpiStatus = Ctx->PenLastSpiStatus;
    OutInfo->Subtype = Ctx->PenLastSubtype;
    OutInfo->HandPresent = (Ctx->PenHandPresent != FALSE) ? 1U : 0U;
    OutInfo->HandFrames = Ctx->PenHandFrames;
    OutInfo->PostureFrames = Ctx->PenPostureFrames;
    OutInfo->TouchFrames = Ctx->PenTouchFrames;
    WdfSpinLockRelease(Ctx->PenLock);
}

/* Emit explicit TipSwitch=0 lift reports for any active contacts; caller holds ReadLock. */
static VOID UkeTouchReleaseActiveContacts(_In_ PUKE_TOUCH_CTX Ctx)
{
    if (Ctx == NULL || Ctx->PrevContactCount == 0U) {
        return;
    }
    if (Ctx->VhfStarted && Ctx->VhfHandle != NULL) {
        UKE_TOUCH_CONTACT releaseContacts[UKE_TOUCH_MAX_CONTACTS];
        uke_u32 releaseCount = 0U;
        Ctx->ScanTicks += 80U;
        UkeTouchMergeLiftContacts(
            Ctx->PrevContacts,
            Ctx->PrevContactCount,
            NULL,
            0U,
            releaseContacts,
            UKE_TOUCH_MAX_CONTACTS,
            &releaseCount
        );
        if (releaseCount > 0U) {
            HID_XFER_PACKET pkt;
            UkeTouchBuildInputReport(releaseContacts, releaseCount, Ctx->ScanTicks, Ctx->InputReport);
            pkt.reportBuffer = Ctx->InputReport;
            pkt.reportBufferLen = UKE_TOUCH_INPUT_REPORT_LEN;
            pkt.reportId = UKE_TOUCH_REPORT_ID_INPUT;
            if (NT_SUCCESS(VhfReadReportSubmit(Ctx->VhfHandle, &pkt))) {
                Ctx->HidReportsSent++;
            } else {
                return; /* retry the same lifts on the next frame */
            }
        }
    }
    Ctx->PrevContactCount = 0U;
    Ctx->LastContactCount = 0U;
}

/* Lift active contacts and reset tracking baseline after mode/reset transitions; caller holds ReadLock. */
static VOID UkeTouchResetTrackingAndLift(_In_ PUKE_TOUCH_CTX Ctx)
{
    if (Ctx == NULL) {
        return;
    }
    UkeTouchReleaseActiveContacts(Ctx);
    if (Ctx->TrackCore != NULL) {
        /* Pad 7 landscape: short axis (rows 0..39) is bottom-to-top -> InvertY = 1 */
        UkeTouchTrackCoreReset(Ctx->TrackCore, 0U, 1U);
    }
    Ctx->PenPalmSuppressing = FALSE;
}

/* ReadLock excludes both a new touch report and a concurrent mode reset. */
static VOID UkeTouchEnterPenSuppression(PUKE_TOUCH_CTX ctx)
{
    if (!ctx->PenPalmSuppressing) {
        UkeTouchTrackClearSlots(ctx->TrackCore); /* retain the pre-pen reference */
        ctx->PenPalmSuppressing = TRUE;
    }
    UkeTouchReleaseActiveContacts(ctx);
}

/* Restore the ordinary D0 probe independently of GPIO activity or the caller. */
static VOID EvtPenTrialTimer(_In_ WDFTIMER Timer)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfTimerGetParentObject(Timer));
    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    if (ctx->PenEnable && InterlockedCompareExchange(&ctx->DeviceReady, 0, 0)) {
        WdfSpinLockAcquire(ctx->PenLock);
        ctx->PenEnable = FALSE;
        ctx->PenSwitchState = UKE_TOUCH_PEN_SWITCH_M80P;
        WdfSpinLockRelease(ctx->PenLock);
        InterlockedExchange(&ctx->ProbeDone, 0);
        InterlockedExchange(&ctx->TrimReady, 0);
        ctx->TrialBaselineFrames = 0;
        UkeTouchPenPublishInvalid(ctx);
        WdfWorkItemEnqueue(ctx->ProbeWorkItem);
    }
    WdfWaitLockRelease(ctx->ReadLock);
}

static NTSTATUS UkeTouchStartPenTrial(PUKE_TOUCH_CTX Ctx, ULONG PenSwitchState)
{
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    WdfWaitLockAcquire(Ctx->ReadLock, NULL);
    if (Ctx->TrialUsed) {
        status = STATUS_DEVICE_BUSY;
    } else if (!Ctx->DisplayPaused && InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) &&
               InterlockedCompareExchange(&Ctx->ProbeDone, 0, 0) &&
               InterlockedCompareExchange(&Ctx->TrimReady, 0, 0) &&
               Ctx->FwScanning && Ctx->TrialBaselineFrames >= 2U &&
               Ctx->PrevContactCount == 0 && Ctx->PenTrialTimer != NULL) {
        Ctx->TrialUsed = TRUE;
        WdfSpinLockAcquire(Ctx->PenLock);
        Ctx->PenEnable = TRUE;
        Ctx->PenSwitchState = PenSwitchState;
        Ctx->PenSwitchStatus = STATUS_PENDING;
        Ctx->PenStylusStatus = STATUS_PENDING;
        WdfSpinLockRelease(Ctx->PenLock);
        UkeTouchPenPublishInvalid(Ctx);
        WdfTimerStart(Ctx->PenTrialTimer, WDF_REL_TIMEOUT_IN_MS(15000));
        status = UkeTouchPenIssueInitCommands(Ctx);
        if (!InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0)) status = STATUS_CANCELLED;
        if (NT_SUCCESS(status)) status = UkeTouchStartScanning(Ctx);
        if (NT_SUCCESS(status)) {
            UkeTouchResetTrackingAndLift(Ctx);
            status = UkeTouchSpiSetPage(Ctx, Ctx->EventBufAddr);
        }
        if (!NT_SUCCESS(status)) WdfTimerStart(Ctx->PenTrialTimer, WDF_REL_TIMEOUT_IN_MS(1));
        UkeTouchRecordTelemetry(Ctx);
    }
    WdfWaitLockRelease(Ctx->ReadLock);
    return status;
}

static NTSTATUS UkeTouchSetPenModePersistent(
    PUKE_TOUCH_CTX Ctx,
    ULONG Enable,
    ULONG SwitchState
)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG normState = (SwitchState == UKE_TOUCH_PEN_SWITCH_M80P)
        ? UKE_TOUCH_PEN_SWITCH_M80P : UKE_TOUCH_PEN_SWITCH_P81C;
    BOOLEAN needApply = FALSE;
    BOOLEAN wasApplied = FALSE;

    if (Ctx == NULL || Ctx->ReadLock == NULL || Ctx->PenLock == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WdfWaitLockAcquire(Ctx->ReadLock, NULL);
    if (Ctx->PenTrialTimer != NULL) {
        (void)WdfTimerStop(Ctx->PenTrialTimer, FALSE);
    }
    Ctx->TrialUsed = FALSE;

    WdfSpinLockAcquire(Ctx->PenLock);
    Ctx->PenEnable = (Enable != 0U) ? TRUE : FALSE;
    Ctx->PenSwitchState = normState;
    wasApplied = Ctx->PenModeApplied;
    needApply = (Ctx->PenEnable != FALSE &&
                 (!Ctx->PenModeApplied || Ctx->PenModeAppliedState != normState))
        ? TRUE : FALSE;
    WdfSpinLockRelease(Ctx->PenLock);

    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedCompareExchange(&Ctx->TrimReady, 0, 0) != 0 &&
        Ctx->FwScanning != FALSE) {
        if (Enable != 0U) {
            if (needApply) {
                WdfSpinLockAcquire(Ctx->PenLock);
                Ctx->PenStylusStatus = STATUS_PENDING;
                Ctx->PenSwitchStatus = STATUS_PENDING;
                WdfSpinLockRelease(Ctx->PenLock);
                status = UkeTouchPenIssueInitCommands(Ctx);
                if (NT_SUCCESS(status)) {
                    WdfSpinLockAcquire(Ctx->PenLock);
                    Ctx->PenModeApplied = TRUE;
                    Ctx->PenModeAppliedState = normState;
                    WdfSpinLockRelease(Ctx->PenLock);
                    status = UkeTouchStartScanning(Ctx);
                    if (NT_SUCCESS(status)) {
                        UkeTouchResetTrackingAndLift(Ctx);
                        status = UkeTouchSpiSetPage(Ctx, Ctx->EventBufAddr);
                    }
                }
            }
        } else if (wasApplied) {
            UKE_TOUCH_PEN_INIT_PLAN disablePlan;
            uke_u32 attempts = 0U;
            UkeTouchPenBuildDisablePlan(Ctx->EventBufAddr, &disablePlan);
            status = UkeTouchPenSendInitStep(Ctx, &disablePlan.Steps[0], &attempts);
            WdfSpinLockAcquire(Ctx->PenLock);
            Ctx->PenModeApplied = FALSE;
            Ctx->PenStylusStatus = status;
            Ctx->PenStylusAttempts = attempts;
            WdfSpinLockRelease(Ctx->PenLock);
            (void)UkeTouchStartScanning(Ctx);
            (void)UkeTouchSpiSetPage(Ctx, Ctx->EventBufAddr);
            UkeTouchResetTrackingAndLift(Ctx);
            UkeTouchPenPublishInvalid(Ctx);
        }
    }
    UkeTouchRecordTelemetry(Ctx);
    WdfWaitLockRelease(Ctx->ReadLock);
    return status;
}

/*
 * Producer IOCTLs.  GET_PEN_INFO always answers with UKE_PEN_INFO.
 * GET_PEN_FRAME answers with the 40-byte UKE_PEN_FRAME record, plus the raw
 * 5432-byte frame when the caller provides UKE_TOUCH_PEN_CAPTURE_SIZE bytes.
 * Before the first capture both GET_PEN_FRAME forms return STATUS_DEVICE_NOT_READY.
 *
 * For a subtype 0x1D capture the raw frame (and therefore the full capture at
 * offset UKE_TOUCH_PEN_FRAME_SIZE + 0x140) carries the stylus hand packet:
 * 0xF38 bytes, 0x24-byte header with the hover byte at packet +0x10, then
 * four contiguous s16 LE matrices A1 8x60, A2 40x12, A3 8x60, A4 40x12.
 */
static VOID EvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(device);
    UKE_TOUCH_PEN_IOCTL_RESULT result;
    NTSTATUS status;
    size_t outSize = 0U;
    int hasValidFrame = 0;


    if (ctx == NULL || ctx->PenLock == NULL) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_STATE);
        return;
    }

    if (IoControlCode == IOCTL_UKE_TOUCH_GET_HAND_CAPTURE) {
        UKE_TOUCH_HAND_CAPTURE *out = NULL;
        if (InputBufferLength != 0U) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*out), (PVOID *)&out, NULL);
        if (NT_SUCCESS(status)) {
            WdfSpinLockAcquire(ctx->PenLock);
            if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) &&
                UkeTouchHandCaptureReady(&ctx->LastHand, KeQueryInterruptTime())) {
                RtlCopyMemory(out, &ctx->LastHand, sizeof(*out));
            } else {
                status = STATUS_DEVICE_NOT_READY;
            }
            WdfSpinLockRelease(ctx->PenLock);
        }
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? sizeof(*out) : 0);
        return;
    }
    if (IoControlCode == IOCTL_UKE_TOUCH_TRIAL_M80P ||
        IoControlCode == IOCTL_UKE_TOUCH_TRIAL_P81C) {
        ULONG penSwitchState = (IoControlCode == IOCTL_UKE_TOUCH_TRIAL_P81C)
            ? UKE_TOUCH_PEN_SWITCH_P81C : UKE_TOUCH_PEN_SWITCH_M80P;
        status = (InputBufferLength || OutputBufferLength)
            ? STATUS_INVALID_PARAMETER : UkeTouchStartPenTrial(ctx, penSwitchState);
        WdfRequestComplete(Request, status);
        return;
    }
    if (IoControlCode == IOCTL_UKE_TOUCH_SET_PEN_MODE) {
        UKE_TOUCH_PEN_MODE_REQ *req = NULL;
        uke_u32 en = 0U;
        uke_u32 sw = UKE_TOUCH_PEN_SWITCH_P81C;
        if (OutputBufferLength != 0U || InputBufferLength < sizeof(*req)) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(status)) {
            if (UkeTouchValidatePenModeReq(req, &en, &sw) == 0) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                status = UkeTouchSetPenModePersistent(ctx, (ULONG)en, (ULONG)sw);
            }
        }
        WdfRequestComplete(Request, status);
        return;
    }
    if (IoControlCode == IOCTL_UKE_TOUCH_SET_PEN_ACTIVE) {
        UKE_TOUCH_PEN_ACTIVE_REQ *req = NULL;
        if (OutputBufferLength != 0U || InputBufferLength < sizeof(*req)) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(status)) {
            if (req->Size != (UINT32)sizeof(*req) ||
                req->Version != UKE_TOUCH_PEN_ABI_VERSION) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                UINT64 deadline = UkeTouchComputePalmRejectDeadline(
                    KeQueryInterruptTime(), req->PenInRange, req->HoldMs);
                WdfWaitLockAcquire(ctx->ReadLock, NULL);
                WdfSpinLockAcquire(ctx->PenLock);
                ctx->PenPalmRejectUntil100ns = deadline;
                WdfSpinLockRelease(ctx->PenLock);
                if (req->PenInRange != 0U &&
                    ctx->PenPalmRejectEnabled &&
                    InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
                    UkeTouchEnterPenSuppression(ctx);
                }
                WdfWaitLockRelease(ctx->ReadLock);
                status = STATUS_SUCCESS;
            }
        }
        WdfRequestComplete(Request, status);
        return;
    }
    WdfSpinLockAcquire(ctx->PenLock);
    hasValidFrame = ((ctx->PenFrame.Flags & UKE_PEN_FRAME_FLAG_VALID) != 0U) ? 1 : 0;
    WdfSpinLockRelease(ctx->PenLock);

    result = UkeTouchPenValidateIoctl((uke_u32)IoControlCode, (uke_u32)OutputBufferLength, hasValidFrame);
    if (result == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL) {
        WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    if (result == UKE_TOUCH_PEN_IOCTL_NOT_READY) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (result != UKE_TOUCH_PEN_IOCTL_OK) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }

    if (IoControlCode == IOCTL_UKE_TOUCH_GET_PEN_INFO) {
        UKE_PEN_INFO *info = NULL;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_PEN_INFO), (PVOID *)&info, &outSize);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
            return;
        }
        UkeTouchPenFillInfo(ctx, info);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, (ULONG_PTR)sizeof(UKE_PEN_INFO));
        return;
    }

    {
        uke_u32 responseLen = UkeTouchPenFrameResponseLength((uke_u32)OutputBufferLength);
        uke_u8 *frameOut = NULL;

        if (responseLen == 0U) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveOutputBuffer(Request, (size_t)responseLen, (PVOID *)&frameOut, &outSize);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
            return;
        }

        NTSTATUS readSt = STATUS_DEVICE_NOT_READY;
        ULONG attempt;

        for (attempt = 0U; attempt < 4U; ++attempt) {
            ULONG slotIdx = (ULONG)InterlockedCompareExchange(&ctx->PenPublishedSlot, 0, 0) & 1U;
            LONG seq1 = InterlockedCompareExchange(&ctx->PenSlots[slotIdx].Seq, 0, 0);
            if ((seq1 & 1L) != 0L) {
                continue;
            }
            KeMemoryBarrier();
            if ((ctx->PenSlots[slotIdx].Frame.Flags & UKE_PEN_FRAME_FLAG_VALID) == 0U) {
                KeMemoryBarrier();
                if (InterlockedCompareExchange(&ctx->PenSlots[slotIdx].Seq, 0, 0) == seq1) {
                    readSt = STATUS_DEVICE_NOT_READY;
                    break;
                }
                continue;
            }
            RtlCopyMemory(frameOut, &ctx->PenSlots[slotIdx].Frame, sizeof(UKE_PEN_FRAME));
            if (responseLen >= (uke_u32)UKE_TOUCH_PEN_CAPTURE_SIZE) {
                RtlCopyMemory(frameOut + sizeof(UKE_PEN_FRAME), ctx->PenSlots[slotIdx].Raw, UKE_TOUCH_PEN_RAW_FRAME_SIZE);
            }
            KeMemoryBarrier();
            if (InterlockedCompareExchange(&ctx->PenSlots[slotIdx].Seq, 0, 0) == seq1) {
                readSt = STATUS_SUCCESS;
                break;
            }
        }
        WdfRequestCompleteWithInformation(Request, readSt, NT_SUCCESS(readSt) ? (ULONG_PTR)responseLen : 0U);
    }
}

static VOID EvtReadWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfWorkItemGetParentObject(WorkItem));
    UKE_TOUCH_CONTACT contacts[UKE_TOUCH_MAX_CONTACTS];
    uke_u32 count = 0U;
    uke_u8 resetCode = 0U;
    NTSTATUS status;

    if (ctx == NULL || ctx->ReadLock == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0 ||
        ctx->DisplayPaused || ctx->SpbTarget == NULL ||
        !ctx->VhfStarted) {
        WdfWaitLockRelease(ctx->ReadLock);
        return;
    }
    if (InterlockedCompareExchange(&ctx->ProbeDone, 0, 0) == 0) {
        InterlockedExchange(&ctx->MissedIrqDuringProbe, 1);
        WdfWaitLockRelease(ctx->ReadLock);
        return;
    }
    if (!ctx->TrimMatched || InterlockedCompareExchange(&ctx->TrimReady, 0, 0) == 0) {
        WdfWaitLockRelease(ctx->ReadLock);
        return;
    }

    status = UkeTouchSpiReadAddr(ctx, ctx->EventBufAddr, ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE);
    if (!NT_SUCCESS(status)) {
        WdfSpinLockAcquire(ctx->PenLock);
        ctx->PenSpiFailures++;
        ctx->PenLastSpiStatus = (uke_u32)status;
        WdfSpinLockRelease(ctx->PenLock);
        WdfWaitLockRelease(ctx->ReadLock);
        return;
    }
    if (ctx->PenEnable != FALSE &&
        UkeTouchIsPenHandFrameTorn(ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE) != 0) {
        InterlockedIncrement(&ctx->PenTornRetries);
        status = UkeTouchSpiReadAddr(ctx, ctx->EventBufAddr, ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE);
        if (!NT_SUCCESS(status) ||
            UkeTouchIsPenHandFrameTorn(ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE) != 0) {
            WdfWaitLockRelease(ctx->ReadLock);
            return;
        }
    }
    ctx->ThpFramesRead++;

    /*
     * Pen capture is independent of the touch strict/relaxOk/watchdog gates.
     * Publishing before any validation keeps pen-only frames that the touch
     * parser would reject (or treat as a watchdog stall) available to user mode.
     */
    UkeTouchPenPublishCapture(ctx, ctx->ThpFrameBuf);

    /*
     * THP subtype gate.  Only subtype 0x03 is a touch frame.  The 0x1D
     * stylus hand packet and the 0x11 posture frame pass the relaxed header
     * check and would otherwise be parsed as a 40x60 touch matrix, so they
     * must never reach UkeTouchTrackProcessThp or emit touch contacts.  They
     * have already been published above with HAND/POSTURE in UKE_PEN_FRAME.
     */
    if (!UkeTouchFrameIsTouch(ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE)) {
        BOOLEAN forceFlush = (ctx->ThpFramesRead == 1U);
        WdfWaitLockRelease(ctx->ReadLock);
        UkeTouchMaybeScheduleTelemetry(ctx, forceFlush);
        return;
    }

    {
        UINT64 palmDeadline = 0ULL;
        BOOLEAN palmRejectOn = FALSE;

        WdfSpinLockAcquire(ctx->PenLock);
        palmRejectOn = ctx->PenPalmRejectEnabled;
        palmDeadline = ctx->PenPalmRejectUntil100ns;
        WdfSpinLockRelease(ctx->PenLock);

        if (palmRejectOn != FALSE &&
            UkeTouchPalmRejectActive(KeQueryInterruptTime(), palmDeadline) != 0) {
            LONG suppressed;
            UkeTouchEnterPenSuppression(ctx);
            suppressed = InterlockedIncrement(&ctx->PenPalmSuppressedFrames);
            WdfWaitLockRelease(ctx->ReadLock);
            UkeTouchMaybeScheduleTelemetry(ctx, suppressed == 1);
            return;
        }
        ctx->PenPalmSuppressing = FALSE;
    }

    {
        const uke_u8 *h = ctx->ThpFrameBuf + UKE_TOUCH_THP_HDR_OFFSET;
        uke_u16 fCnt = 0U;
        uke_u8 fType = 0U;
        BOOLEAN strictOk = UkeTouchValidateThpPacket(ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE, &fCnt, &fType) ? TRUE : FALSE;
        BOOLEAN relaxOk = strictOk ? TRUE : (UkeTouchCheckThpHeader(ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE, &fCnt, &fType) ? TRUE : FALSE);
        BOOLEAN flushTelemetry = FALSE;

        if (ctx->ThpFramesRead == 1U || strictOk) {
            ctx->ThpHdrDw[0] = (ULONG)h[0] | ((ULONG)h[1] << 8) | ((ULONG)h[2] << 16) | ((ULONG)h[3] << 24);
            ctx->ThpHdrDw[1] = (ULONG)h[4] | ((ULONG)h[5] << 8) | ((ULONG)h[6] << 16) | ((ULONG)h[7] << 24);
            ctx->ThpHdrDw[2] = (ULONG)h[8] | ((ULONG)h[9] << 8) | ((ULONG)h[10] << 16) | ((ULONG)h[11] << 24);
            ctx->ThpHdrDw[3] = (ULONG)h[12] | ((ULONG)h[13] << 8) | ((ULONG)h[14] << 16) | ((ULONG)h[15] << 24);
        }

        if (UkeTouchCheckWatchdog(&ctx->ThpState, ctx->ThpFrameBuf, UKE_TOUCH_THP_FRAME_SIZE, &resetCode)) {
            if (resetCode != 0U) {
                ctx->WatchdogResets++;
                (void)UkeTouchSpiWriteByte(ctx, ctx->SwrstN8Addr, UKE_NVT_CMD_SW_RST_IDLE);
                if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
                    UkeTouchDelayMs(15U);
                    (void)UkeTouchStartScanning(ctx);
                    if (ctx->PenEnable) {
                        (void)UkeTouchPenIssueInitCommands(ctx);
                        (void)UkeTouchStartScanning(ctx);
                    }
                    UkeTouchResetTrackingAndLift(ctx);
                    (void)UkeTouchSpiSetPage(ctx, ctx->EventBufAddr);
                }
            }
            WdfWaitLockRelease(ctx->ReadLock);
            if (resetCode != 0U) {
                UkeTouchMaybeScheduleTelemetry(ctx, TRUE);
            }
            return;
        }

        if (strictOk) {
            ctx->ThpStrictOk++;
        } else if (relaxOk) {
            ctx->ThpRelaxedOk++;
        }

        if (strictOk && ctx->PollFallbackActive && ctx->ThpFramesValid > 0U &&
            (ULONG)fCnt == ctx->ThpLastCounter) {
            /* High-res poll fallback read the same hardware scan counter twice; skip duplicate tracking. */
            WdfWaitLockRelease(ctx->ReadLock);
            UkeTouchMaybeScheduleTelemetry(ctx, FALSE);
            return;
        }

        if (strictOk && ctx->TrackCore != NULL &&
            UkeTouchTrackProcessThp(ctx->TrackCore, ctx->ThpFrameBuf, contacts, UKE_TOUCH_MAX_CONTACTS, &count)) {
            UKE_TOUCH_CONTACT emitContacts[UKE_TOUCH_MAX_CONTACTS];
            uke_u32 emitCount = 0U;

            if (ctx->TrialBaselineFrames == 0U || ctx->ThpLastCounter != (ULONG)fCnt) {
                if (ctx->TrialBaselineFrames < 2U) ++ctx->TrialBaselineFrames;
            }
            ctx->ThpFramesValid++;
            ctx->ThpLastCounter = (ULONG)fCnt;
            ctx->ThpLastType = (ULONG)fType;
            ctx->ScanTicks += 80U;

            UkeTouchMergeLiftContacts(
                ctx->PrevContacts,
                ctx->PrevContactCount,
                contacts,
                count,
                emitContacts,
                UKE_TOUCH_MAX_CONTACTS,
                &emitCount
            );
            if (emitCount > 0U) {
                HID_XFER_PACKET pkt;
                UkeTouchBuildInputReport(emitContacts, emitCount, ctx->ScanTicks, ctx->InputReport);
                pkt.reportBuffer = ctx->InputReport;
                pkt.reportBufferLen = UKE_TOUCH_INPUT_REPORT_LEN;
                pkt.reportId = UKE_TOUCH_REPORT_ID_INPUT;
                if (NT_SUCCESS(VhfReadReportSubmit(ctx->VhfHandle, &pkt))) {
                    uke_u32 i;
                    ctx->HidReportsSent++;
                    ctx->PrevContactCount = 0U;
                    for (i = 0U; i < emitCount; ++i) {
                        if (emitContacts[i].TipSwitch) {
                            ctx->PrevContacts[ctx->PrevContactCount++] = emitContacts[i];
                        }
                    }
                }
            }
            ctx->LastContactCount = count;
            if (count > 0U) {
                ctx->ContactsTotal += count;
                ctx->LastContactX = contacts[0].X;
                ctx->LastContactY = contacts[0].Y;
                if (!ctx->FirstContactLogged) {
                    ctx->FirstContactLogged = TRUE;
                    flushTelemetry = TRUE;
                }
            }
            if (ctx->ThpFramesValid == 1U) {
                flushTelemetry = TRUE;
            }
        } else if (UkeTouchValidatePointChecksum(ctx->ThpFrameBuf, 65U)) {
            ctx->PointChecksumsOk++;
        } else if (ctx->ThpFramesRead == 1U) {
            flushTelemetry = TRUE;
        }

        WdfWaitLockRelease(ctx->ReadLock);
        UkeTouchMaybeScheduleTelemetry(ctx, flushTelemetry);
        return;
    }
}

static VOID EvtProbeWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfWorkItemGetParentObject(WorkItem));
    BOOLEAN enqueueRead = FALSE;

    if (ctx == NULL || ctx->ReadLock == NULL || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_ENTER);
    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 && !ctx->DisplayPaused && ctx->SpbTarget != NULL) {
        RtlZeroMemory(&ctx->ThpState, sizeof(ctx->ThpState));
        UkeTouchResetTrackingAndLift(ctx);
        UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_LCD_ID_OPEN);
        UkeTouchReadLcdIdGpio(ctx);
        UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_LCD_ID_DONE);
        UkeTouchProbeTrim(ctx);
        UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_TELEMETRY);
        UkeTouchRecordTelemetry(ctx);
        InterlockedExchange(&ctx->ProbeDone, 1);
        UkeTouchRecordProbeStep(UKE_TOUCH_PROBE_DONE);
        if (ctx->TrimMatched &&
            InterlockedCompareExchange(&ctx->TrimReady, 0, 0) != 0 &&
            (ctx->FwScanning || InterlockedExchange(&ctx->MissedIrqDuringProbe, 0) != 0)) {
            enqueueRead = TRUE;
        }
    }
    WdfWaitLockRelease(ctx->ReadLock);

    if (enqueueRead && InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 && ctx->ReadWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
}

static BOOLEAN EvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);

    if (ctx == NULL) {
        return FALSE;
    }

    InterlockedIncrement(&ctx->IsrCount);
    if (ctx->DisplayPaused || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return TRUE;
    }
    if (InterlockedCompareExchange(&ctx->ProbeDone, 0, 0) == 0) {
        InterlockedExchange(&ctx->MissedIrqDuringProbe, 1);
        return TRUE;
    }
    if (InterlockedCompareExchange(&ctx->TrimReady, 0, 0) == 0) {
        return TRUE;
    }
    if (ctx->ReadWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
    return TRUE;
}

static VOID EvtPollTimer(_In_ WDFTIMER Timer)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(WdfTimerGetParentObject(Timer));
    LONG curIsr;
    ULONG sts;
    ULONG nextMs = UKE_TOUCH_POLL_IDLE_MS;
    BOOLEAN enqueueRead = FALSE;

    if (ctx == NULL || ctx->PollLock == NULL) {
        return;
    }

    WdfSpinLockAcquire(ctx->PollLock);
    if (ctx->DisplayPaused || ctx->PollStopping || InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        WdfSpinLockRelease(ctx->PollLock);
        return;
    }

    if (ctx->TlmmPin54 != NULL &&
        InterlockedCompareExchange(&ctx->ProbeDone, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->TrimReady, 0, 0) != 0) {
        curIsr = InterlockedCompareExchange(&ctx->IsrCount, 0, 0);
        if (curIsr != ctx->LastPollIsrCount) {
            ctx->LastPollIsrCount = curIsr;
            ctx->StuckIrqTicks = 0U;
            ctx->PollFallbackActive = FALSE;
            nextMs = UKE_TOUCH_POLL_IDLE_MS;
        } else {
            /* H9: Only uke-gpio configures and acknowledges pin 54. If the edge
             * latch stays asserted with no ISR progress, shift smoothly into
             * 4 ms (~250 Hz) high-resolution passive drain until ISRs resume. */
            sts = READ_REGISTER_ULONG(&ctx->TlmmPin54[0x0CU / 4U]);
            if ((sts & 1U) == 0U) {
                ctx->StuckIrqTicks = 0U;
                ctx->PollFallbackActive = FALSE;
                nextMs = UKE_TOUCH_POLL_IDLE_MS;
            } else {
                if (!ctx->PollFallbackActive) {
                    ctx->StuckIrqTicks++;
                    if (ctx->StuckIrqTicks >= 2U) {
                        ctx->PollFallbackActive = TRUE;
                    }
                }
                if (ctx->PollFallbackActive) {
                    ctx->PollTriggerCount++;
                    enqueueRead = TRUE;
                    nextMs = UKE_TOUCH_POLL_FALLBACK_MS;
                } else {
                    nextMs = UKE_TOUCH_POLL_CONFIRM_MS;
                }
            }
        }
    }

    if (!ctx->PollStopping && InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
        (void)WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(nextMs));
    }
    WdfSpinLockRelease(ctx->PollLock);

    if (enqueueRead && ctx->ReadWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
}

static VOID EvtVhfGetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (HidTransferPacket != NULL &&
        HidTransferPacket->reportBuffer != NULL &&
        HidTransferPacket->reportId == UKE_TOUCH_REPORT_ID_MAXCNT &&
        HidTransferPacket->reportBufferLen >= UKE_TOUCH_MAXCNT_FEAT_LEN) {
        HidTransferPacket->reportBuffer[0] = UKE_TOUCH_REPORT_ID_MAXCNT;
        HidTransferPacket->reportBuffer[1] = (UCHAR)UKE_TOUCH_MAX_CONTACTS;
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

static NTSTATUS UkeTouchDisplayChanged(LPCGUID Guid, PVOID Value, ULONG Length, PVOID Context)
{
    PUKE_TOUCH_CTX ctx = Context;
    LONG paused;

    UNREFERENCED_PARAMETER(Guid);
    if (Value == NULL || Length < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    paused = (*(const ULONG *)Value == 0U);

    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    if (ctx->DisplayPaused != paused) {
        WdfSpinLockAcquire(ctx->PollLock);
        InterlockedExchange(&ctx->DisplayPaused, paused);
        if (!ctx->PollStopping && ctx->PollTimer != NULL) {
            if (paused) {
                (void)WdfTimerStop(ctx->PollTimer, FALSE);
            } else {
                ctx->StuckIrqTicks = 0U;
                ctx->PollFallbackActive = FALSE;
                ctx->LastPollIsrCount = ctx->IsrCount;
                (void)WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(UKE_TOUCH_POLL_IDLE_MS));
            }
        }
        WdfSpinLockRelease(ctx->PollLock);

        if (ctx->DeviceReady) {
            UkeTouchResetTrackingAndLift(ctx);
            RtlZeroMemory(&ctx->ThpState, sizeof(ctx->ThpState));
            WdfSpinLockAcquire(ctx->PenLock);
            ctx->PenPalmRejectUntil100ns = 0ULL;
            ctx->PenPalmSuppressing = FALSE;
            WdfSpinLockRelease(ctx->PenLock);
            UkeTouchPenPublishInvalid(ctx);
            if (!paused) {
                if (ctx->ProbeDone) {
                    WdfWorkItemEnqueue(ctx->ReadWorkItem);
                } else {
                    WdfWorkItemEnqueue(ctx->ProbeWorkItem);
                }
            }
        }
    }
    WdfWaitLockRelease(ctx->ReadLock);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(Device);
    ULONG i, count;
    NTSTATUS status;

    if (ctx == NULL || ResourcesTranslated == NULL) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, STATUS_INVALID_PARAMETER);
        return STATUS_INVALID_PARAMETER;
    }

    UkeTouchRecordStep(UKE_TOUCH_STEP_PREPARE_HW);
    UkeTouchRecordPrepStep(UKE_TOUCH_PREP_PARSE_RES);
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    ctx->HasSpb = FALSE;
    ctx->HasLcdIdGpio = FALSE;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }
        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_SPI &&
            !ctx->HasSpb) {
            ctx->SpbConnId.LowPart = desc->u.Connection.IdLowPart;
            ctx->SpbConnId.HighPart = desc->u.Connection.IdHighPart;
            ctx->HasSpb = TRUE;
        } else if (desc->Type == CmResourceTypeConnection &&
                   desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                   desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&
                   !ctx->HasLcdIdGpio) {
            ctx->LcdIdConnId.LowPart = desc->u.Connection.IdLowPart;
            ctx->LcdIdConnId.HighPart = desc->u.Connection.IdHighPart;
            ctx->HasLcdIdGpio = TRUE;
        } else if (desc->Type == CmResourceTypeInterrupt && ctx->Interrupt == NULL) {
            PCM_PARTIAL_RESOURCE_DESCRIPTOR rawDesc = (ResourcesRaw != NULL) ? WdfCmResourceListGetDescriptor(ResourcesRaw, i) : NULL;
            WDF_INTERRUPT_CONFIG irqCfg;

            UkeTouchRecordPrepStep(UKE_TOUCH_PREP_IRQ_CREATE);
            if (rawDesc == NULL) {
                UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, STATUS_DEVICE_CONFIGURATION_ERROR);
                return STATUS_DEVICE_CONFIGURATION_ERROR;
            }
            WDF_INTERRUPT_CONFIG_INIT(&irqCfg, EvtInterruptIsr, NULL);
            irqCfg.InterruptRaw = rawDesc;
            irqCfg.InterruptTranslated = desc;
            irqCfg.PassiveHandling = TRUE;
            status = WdfInterruptCreate(Device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
            if (!NT_SUCCESS(status)) {
                UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, status);
                return status;
            }
        }
    }

    if (!ctx->HasSpb) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (ctx->ReadWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        UkeTouchRecordPrepStep(UKE_TOUCH_PREP_READ_WI_CREATE);
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtReadWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->ReadWorkItem);
        if (!NT_SUCCESS(status)) {
            UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, status);
            return status;
        }
    }

    if (ctx->ProbeWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        UkeTouchRecordPrepStep(UKE_TOUCH_PREP_PROBE_WI_CREATE);
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtProbeWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->ProbeWorkItem);
        if (!NT_SUCCESS(status)) {
            UkeTouchRecordFailure(UKE_TOUCH_STEP_PREPARE_HW, status);
            return status;
        }
    }

    if (ctx->TelemetryWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtTelemetryWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        (void)WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->TelemetryWorkItem);
    }

    if (ctx->SpbTarget == NULL && ctx->HasSpb) {
        UkeTouchRecordPrepStep(UKE_TOUCH_PREP_OPEN_SPB);
        UkeTouchRecordStep(UKE_TOUCH_STEP_OPEN_SPB);
        status = UkeTouchOpenResHubTarget(Device, ctx->SpbConnId, GENERIC_READ | GENERIC_WRITE, &ctx->SpbTarget);
        if (!NT_SUCCESS(status)) {
            UkeTouchRecordFailure(UKE_TOUCH_STEP_OPEN_SPB, status);
            return status;
        }
    }

    if (ctx->TlmmPin54 == NULL) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = 0x0F136000LL; /* SM7675 TLMM GPIO 54 (Novatek IRQ) */
        ctx->TlmmPin54 = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }

    if (ctx->PenTrialTimer == NULL) {
        WDF_TIMER_CONFIG config;
        WDF_OBJECT_ATTRIBUTES attrs;
        WDF_TIMER_CONFIG_INIT(&config, EvtPenTrialTimer);
        config.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
        attrs.ParentObject = Device;
        attrs.ExecutionLevel = WdfExecutionLevelPassive;
        /* Failure disables the experiment while preserving ordinary touch. */
        (void)WdfTimerCreate(&config, &attrs, &ctx->PenTrialTimer);
    }

    if (ctx->PollTimer == NULL) {
        WDF_TIMER_CONFIG tCfg;
        WDF_OBJECT_ATTRIBUTES tAttrs;
        WDF_TIMER_CONFIG_INIT(&tCfg, EvtPollTimer);
        tCfg.AutomaticSerialization = FALSE;
        tCfg.UseHighResolutionTimer = TRUE;
        WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
        tAttrs.ParentObject = Device;
        (void)WdfTimerCreate(&tCfg, &tAttrs, &ctx->PollTimer);
    }

    if (ctx->DisplayRegistration == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
            &kConsoleDisplayState, UkeTouchDisplayChanged, ctx, &ctx->DisplayRegistration);
    }
    UkeTouchRecordPrepStep(UKE_TOUCH_PREP_OK);
    UkeTouchRecordStep(UKE_TOUCH_STEP_PREPARE_HW_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayRegistration);
        ctx->DisplayRegistration = NULL;
    }
    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->ProbeDone, 0);
    InterlockedExchange(&ctx->TrimReady, 0);
    InterlockedExchange(&ctx->MissedIrqDuringProbe, 0);
    /* The capture queue remains power-independent. A trial that passed its
     * readiness check must finish under ReadLock before targets/timers drain. */
    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    WdfWaitLockRelease(ctx->ReadLock);
    if (ctx->PollLock != NULL) {
        WdfSpinLockAcquire(ctx->PollLock);
        ctx->PollStopping = TRUE;
        WdfSpinLockRelease(ctx->PollLock);
    }
    if (ctx->PenTrialTimer != NULL) WdfTimerStop(ctx->PenTrialTimer, TRUE);
    if (ctx->PollTimer != NULL) {
        WdfTimerStop(ctx->PollTimer, TRUE);
    }
    if (ctx->ProbeWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ProbeWorkItem);
    }
    if (ctx->ReadWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ReadWorkItem);
    }
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }
    /* No producer can run after the flush: invalidate the published capture. */
    UkeTouchPenPublishInvalid(ctx);
    if (ctx->TlmmPin54 != NULL) {
        MmUnmapIoSpace((PVOID)ctx->TlmmPin54, 0x1000U);
        ctx->TlmmPin54 = NULL;
    }
    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(Device);
    NTSTATUS status;

    UkeTouchRecordStep(UKE_TOUCH_STEP_D0_ENTRY);
    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    ctx->TrialUsed = FALSE;
    ctx->TrialBaselineFrames = 0;
    if (PreviousState == WdfPowerDeviceD3Final) {
        ULONG regPenEn = UkeTouchReadDeviceDword(Device, L"PenEnable", 0U);
        ULONG regPenSw = UkeTouchReadDeviceDword(Device, L"PenSwitchState", UKE_TOUCH_PEN_SWITCH_P81C);
        ULONG regPalm = UkeTouchReadDeviceDword(Device, L"PenPalmReject", 1U);
        WdfSpinLockAcquire(ctx->PenLock);
        ctx->PenEnable = (regPenEn != 0U) ? TRUE : FALSE;
        ctx->PenSwitchState = (regPenSw == UKE_TOUCH_PEN_SWITCH_M80P)
            ? UKE_TOUCH_PEN_SWITCH_M80P : UKE_TOUCH_PEN_SWITCH_P81C;
        ctx->PenPalmRejectEnabled = (regPalm != 0U) ? TRUE : FALSE;
        ctx->PenModeApplied = FALSE;
        ctx->PenModeAppliedState = 0U;
        ctx->PenPalmRejectUntil100ns = 0ULL;
        ctx->PenPalmSuppressing = FALSE;
        WdfSpinLockRelease(ctx->PenLock);
    } else {
        WdfSpinLockAcquire(ctx->PenLock);
        ctx->PenModeApplied = FALSE;
        ctx->PenModeAppliedState = 0U;
        ctx->PenPalmRejectUntil100ns = 0ULL;
        ctx->PenPalmSuppressing = FALSE;
        WdfSpinLockRelease(ctx->PenLock);
    }
    WdfWaitLockRelease(ctx->ReadLock);
    /* A new power session starts with no published capture. */
    UkeTouchPenPublishInvalid(ctx);
    InterlockedExchange(&ctx->ProbeDone, 0);
    InterlockedExchange(&ctx->TrimReady, 0);
    InterlockedExchange(&ctx->MissedIrqDuringProbe, 0);

    if (ctx->SpbTarget == NULL && ctx->HasSpb) {
        UkeTouchRecordStep(UKE_TOUCH_STEP_OPEN_SPB);
        status = UkeTouchOpenResHubTarget(Device, ctx->SpbConnId, GENERIC_READ | GENERIC_WRITE, &ctx->SpbTarget);
        if (!NT_SUCCESS(status)) {
            UkeTouchRecordFailure(UKE_TOUCH_STEP_OPEN_SPB, status);
            return status;
        }
    }

    if (ctx->VhfHandle != NULL && !ctx->VhfStarted) {
        UkeTouchRecordStep(UKE_TOUCH_STEP_VHF_START);
        status = VhfStart(ctx->VhfHandle);
        if (!NT_SUCCESS(status)) {
            UkeTouchRecordFailure(UKE_TOUCH_STEP_VHF_START, status);
            return status;
        }
        ctx->VhfStarted = TRUE;
    }

    InterlockedExchange(&ctx->DeviceReady, 1);
    if (ctx->PollLock != NULL) {
        WdfSpinLockAcquire(ctx->PollLock);
        ctx->PollStopping = FALSE;
        ctx->StuckIrqTicks = 0U;
        ctx->PollFallbackActive = FALSE;
        ctx->LastPollIsrCount = InterlockedCompareExchange(&ctx->IsrCount, 0, 0);
        if (!ctx->DisplayPaused && ctx->PollTimer != NULL) {
            (void)WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(UKE_TOUCH_POLL_IDLE_MS));
        }
        WdfSpinLockRelease(ctx->PollLock);
    }
    if (ctx->ProbeWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ProbeWorkItem);
    }
    UkeTouchRecordStep(UKE_TOUCH_STEP_D0_ENTRY_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->ProbeDone, 0);
    InterlockedExchange(&ctx->TrimReady, 0);
    InterlockedExchange(&ctx->MissedIrqDuringProbe, 0);
    /* The capture queue remains power-independent. A trial that passed its
     * readiness check must finish under ReadLock before targets/timers drain.
     * Lift any active touch contacts so none remain stuck across suspend. */
    WdfWaitLockAcquire(ctx->ReadLock, NULL);
    UkeTouchReleaseActiveContacts(ctx);
    WdfWaitLockRelease(ctx->ReadLock);
    if (ctx->PollLock != NULL) {
        WdfSpinLockAcquire(ctx->PollLock);
        ctx->PollStopping = TRUE;
        WdfSpinLockRelease(ctx->PollLock);
    }
    if (ctx->PenTrialTimer != NULL) WdfTimerStop(ctx->PenTrialTimer, TRUE);
    if (ctx->PollTimer != NULL) {
        WdfTimerStop(ctx->PollTimer, TRUE);
    }
    if (ctx->ProbeWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ProbeWorkItem);
    }
    if (ctx->ReadWorkItem != NULL) {
        WdfWorkItemFlush(ctx->ReadWorkItem);
    }
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }
    UkeTouchPenPublishInvalid(ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceSelfManagedIoInit(_In_ WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);

    UkeTouchWriteParamDword(L"FailStep", 0);
    UkeTouchWriteParamDword(L"LastError", 0);
    UkeTouchRecordStep(UKE_TOUCH_STEP_SELF_MANAGED_OK);
    return STATUS_SUCCESS;
}

static VOID EvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    PUKE_TOUCH_CTX ctx = UkeTouchGetCtx((WDFDEVICE)Object);
    if (ctx == NULL) {
        return;
    }
    InterlockedExchange(&ctx->DeviceReady, 0);
    InterlockedExchange(&ctx->ProbeDone, 0);
    InterlockedExchange(&ctx->TrimReady, 0);
    if (ctx->PenCaptureCallback != NULL) {
        ObDereferenceObject(ctx->PenCaptureCallback);
        ctx->PenCaptureCallback = NULL;
    }
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, (KeGetCurrentIrql() == PASSIVE_LEVEL) ? TRUE : FALSE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
    if (ctx->TrackCore != NULL) {
        ExFreePoolWithTag(ctx->TrackCore, UKE_TOUCH_POOL_TAG);
        ctx->TrackCore = NULL;
    }
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDF_IO_QUEUE_CONFIG queueCfg;
    WDF_OBJECT_ATTRIBUTES queueAttrs;
    WDFDEVICE device;
    PUKE_TOUCH_CTX ctx;
    VHF_CONFIG vhfCfg;

    UNREFERENCED_PARAMETER(Driver);

    UkeTouchRecordStep(UKE_TOUCH_STEP_DEVICE_ADD);

    /*
     * 1.0.0.7: default device security. Both the wdmsec constant and a
     * literal SDDL made WdfDeviceCreate fail with 0xC0000079
     * (STATUS_INVALID_SECURITY_DESCR) on this build. The pen bridge runs as
     * SYSTEM; the capture IOCTLs do not need world access for this test.
     */
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpCfg.EvtDeviceSelfManagedIoInit = EvtDeviceSelfManagedIoInit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_TOUCH_CTX);
    devAttrs.EvtCleanupCallback = EvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_DEVICE, status);
        return status;
    }

    ctx = UkeTouchGetCtx(device);
    if (ctx == NULL) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_DEVICE, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES callbackAttrs;
        RtlInitUnicodeString(&name, UKE_TOUCH_PEN_CAPTURE_CALLBACK);
        InitializeObjectAttributes(&callbackAttrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
        status = ExCreateCallback(&ctx->PenCaptureCallback, &callbackAttrs, TRUE, TRUE);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    ctx->MatchedProfileIdx = 0xFFFFFFFFU;
    ctx->IsCascade = TRUE;
    ctx->EventBufAddr = UKE_NVT_CASCADE_EVENT_BUF_ADDR;
    ctx->RawPipe0Addr = UKE_NVT_CASCADE_RAW_PIPE0_ADDR;
    ctx->SwrstN8Addr = g_UkeNvtRegProfiles[0].SwrstN8Addr;
    ctx->LcdIdValue = 0xFFU;
    ctx->LastLcdIdStatus = STATUS_NOT_FOUND;
    ctx->TrackCore = (UKE_TOUCH_TRACK_CORE *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*ctx->TrackCore), UKE_TOUCH_POOL_TAG);
    if (ctx->TrackCore == NULL) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_DEVICE, STATUS_INSUFFICIENT_RESOURCES);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    UkeTouchTrackCoreReset(ctx->TrackCore, 0U, 1U);

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfWaitLockCreate(&lockAttrs, &ctx->ReadLock);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_LOCKS, status);
        return status;
    }

    ctx->PenEnable = FALSE;
    ctx->PenSwitchState = UKE_TOUCH_PEN_SWITCH_M80P;
    ctx->PenStylusStatus = STATUS_SUCCESS;
    ctx->PenSwitchStatus = STATUS_SUCCESS;

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->PenLock);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_LOCKS, status);
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->PollLock);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_LOCKS, status);
        return status;
    }

    VHF_CONFIG_INIT(&vhfCfg, WdfDeviceWdmGetDeviceObject(device), UKE_TOUCH_HID_DESC_LEN, (PUCHAR)g_UkeTouchHidDescriptor);
    vhfCfg.VhfClientContext = ctx;
    vhfCfg.VendorID = 0x0603U;
    vhfCfg.ProductID = 0x6532U;
    vhfCfg.VersionNumber = 0x0100U;
    vhfCfg.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    vhfCfg.EvtVhfAsyncOperationSetFeature = EvtVhfNoOpSuccess;
    vhfCfg.EvtVhfAsyncOperationWriteReport = EvtVhfNoOpSuccess;

    UkeTouchRecordStep(UKE_TOUCH_STEP_VHF_CREATE);
    status = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_VHF, status);
        return status;
    }

    /*
     * Non-power-managed default queue: the capture IOCTLs remain reachable
     * across D0 transitions and answer STATUS_DEVICE_NOT_READY when no frame
     * has been published yet.
     */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchSequential);
    queueCfg.PowerManaged = WdfFalse;
    queueCfg.EvtIoDeviceControl = EvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&queueAttrs);
    queueAttrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &queueCfg, &queueAttrs, &ctx->PenQueue);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_QUEUE, status);
        return status;
    }

    status = WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_TOUCH_PEN, NULL);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_ADD_IFACE, status);
        return status;
    }

    UkeTouchRecordStep(UKE_TOUCH_STEP_DEVICE_ADD_OK);
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UkeTouchInitTelemetryPath(RegistryPath);
    UkeTouchWriteParamDword(L"FailStep", 0);
    UkeTouchWriteParamDword(L"LastError", 0);
    UkeTouchWriteParamDword(L"PrepStep", 0);
    UkeTouchWriteParamDword(L"ProbeStep", 0);
    UkeTouchWriteParamDword(L"ProbeFailStep", 0);
    UkeTouchWriteParamDword(L"ProbeLastError", 0);
    UkeTouchRecordStep(UKE_TOUCH_STEP_DRIVER_ENTRY);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UkeTouchRecordFailure(UKE_TOUCH_STEP_DRIVER_ENTRY, status);
    }
    return status;
}
