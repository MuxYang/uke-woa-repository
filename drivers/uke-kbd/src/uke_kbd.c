/* SPDX-License-Identifier: MIT */
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <reshub.h>
#include <spb.h>
#include <gpio.h>
#include <vhf.h>
#include <ntddvdeo.h>
#pragma warning(pop)
#include "uke_kbd_proto.h"
#include "../../common/tier0_hdr/uke_qtee_if.h"

#define UKE_KBD_DEVAUTH_BUF_BYTES         0x1040U
#define UKE_KBD_DEVAUTH_DATA_MAX          0x1000U
#define UKE_KBD_DEVAUTH_CMD_CHALLENGE_GET 0x2008U
#define UKE_KBD_DEVAUTH_CMD_TOKEN_OFFLINE 0x2020U
#define UKE_KBD_AUTH_MIN_INTERVAL_100NS   (15ULL * 10000000ULL)
#define UKE_KBD_AUTH_RETRY_INTERVAL_100NS (15ULL * 10000000ULL)
#define UKE_KBD_AUTH_RETRY_MAX            10L

#define UKE_KBD_POOL_TAG      'dbKU'
#define UKE_KBD_IO_TIMEOUT_MS 1500U

/*
 * Conservative hardening limits. Recovery paths are bounded and rate-limited so
 * that a healthy keyboard never waits on them and a broken one cannot wedge the
 * PnP worker, an interrupt, or a work item forever.
 */
#define UKE_KBD_READ_LOCK_TIMEOUT_MS        2000U
#define UKE_KBD_WORKITEM_FLUSH_TIMEOUT_MS   5000U
/*
 * Health-watchdog timing (stall window, probe window/rate limit, fail limit,
 * 30 s activation limit and the 30 s input-arm window) lives in
 * uke_kbd_proto.h so the arithmetic is host-testable.
 */
#define UKE_KBD_FW_RETRY_INTERVAL_100NS       (30ULL * 10000000ULL)
/*
 * A 0x5C frame aborts host activation but does not itself prove a ROM
 * bootloader. The 1 Hz diag timer re-enqueues the read work item for a retry
 * even while HostInitDone is clear; attempts are spaced 2 s apart and capped so
 * a dead MCU cannot keep the worker busy forever.
 */
#define UKE_KBD_ACTIVATION_RETRY_INTERVAL_100NS (2ULL * 10000000ULL)
#define UKE_KBD_ACTIVATION_RETRY_MAX          10L

/* Distinct internal status: a 0x5C ROM-bootloader frame, not a 0x57 HID frame. */
#define UKE_KBD_STATUS_BOOTLOADER_FRAME ((NTSTATUS)0xE0000101L)

#define UKE_KBD_SLATE_SYNC_RETRY_MAX    30L

#define IOCTL_UKE_KBD_CLAIM_HOTKEY \
    CTL_CODE(UKE_KBD_CTL_DEVICE_TYPE, UKE_KBD_IOCTL_FUNC_CLAIM, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_UKE_KBD_TRIGGER_BACKLIGHT \
    CTL_CODE(UKE_KBD_CTL_DEVICE_TYPE, UKE_KBD_IOCTL_FUNC_BL_STEP, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _UKE_KBD_FILE_CTX {
    volatile LONG ClaimedHotkey;
} UKE_KBD_FILE_CTX, *PUKE_KBD_FILE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_KBD_FILE_CTX, UkeKbdGetFileCtx);

/* GUID_GPIOBUTTONS_LAPTOPSLATE_INTERFACE {317fc439-3f77-41c8-b09e-08ad63272aa3} */
static const GUID GUID_UKE_GPIOBUTTONS_LAPTOPSLATE_INTERFACE = {
    0x317fc439U, 0x3f77U, 0x41c8U,
    { 0xb0U, 0x9eU, 0x08U, 0xadU, 0x63U, 0x27U, 0x2aU, 0xa3U }
};

/* GUID_DEVICE_INTERFACE_ARRIVAL {cb3a4004-46f0-11d0-b08f-00609713053f} */
static const GUID GUID_UKE_DEVICE_INTERFACE_ARRIVAL = {
    0xcb3a4004U, 0x46f0U, 0x11d0U,
    { 0xb0U, 0x8fU, 0x00U, 0x60U, 0x97U, 0x13U, 0x05U, 0x3fU }
};

typedef struct _UKE_KBD_CTX {
    WDFDEVICE       Device;
    WDFINTERRUPT    Interrupt;
    WDFWORKITEM     ReadWorkItem;
    WDFWORKITEM     LedWorkItem;
    WDFWORKITEM     DiagWorkItem;
    WDFWORKITEM     SlateWorkItem;
    PVOID           SlatePnpNotifEntry;
    WDFTIMER        DiagTimer;
    WDFTIMER        LedRetryTimer;
    PEX_TIMER       HrPollTimer;
    KSPIN_LOCK      TimerLock;
    ULONGLONG       DiagDue;
    ULONGLONG       DiagDirtyDue;
    ULONGLONG       SlateRetryDue;
    ULONGLONG       TabletPollDue;
    volatile LONG   DeadlineReadPending;
    uke_u32         IrqGuardTicks;
    LONG            IrqGuardGeneration;
    BOOLEAN         IrqGuardReadFailed;
    WDFWAITLOCK     ReadLock;
    volatile ULONG *TlmmPin116;
    ULONG           PollTriggerCount;
    volatile LONG   PendingScreenBrightDelta;
    VHFHANDLE       VhfHandle;
    BOOLEAN         VhfStarted;
    volatile LONG   DeviceReady;

    BOOLEAN         HasSpb;
    LARGE_INTEGER   SpbConnId;
    WDFIOTARGET     SpbTarget;

    BOOLEAN         HasGpioOut;
    LARGE_INTEGER   GpioOutConnId;
    WDFIOTARGET     GpioOutTarget;

    BOOLEAN         HasGpioStatus;
    LARGE_INTEGER   GpioStatusConnId;
    WDFIOTARGET     GpioStatusTarget;

    volatile LONG   IrqPending;
    volatile LONG   DetachedIrqSeen;
    volatile LONG64 DetachedSince;
    volatile LONG64 LastReplug;
    volatile LONG ReplugQueries, ReplugReplies, ReplugErrors, ReplugActive;
    volatile LONG   IsrCount;
    volatile LONG   InterruptEnableCount;
    volatile LONG   InterruptDisableCount;
    volatile LONG   FwUploadAttempted;
    volatile LONG   VersionQueried;
    volatile LONG   HostInitDone;
    volatile LONG   NeedReactivate;
    volatile LONG   PendingLedState;
    volatile LONG   DesiredCapsLed;
    volatile LONG   LedAcked;
    volatile LONG   ForceLedResync;
    volatile LONG   PendingBacklightLevel;
    volatile LONG   BacklightHostControlled;
    volatile LONG   BacklightFeatGetCount;
    volatile LONG   BacklightHostWriteCount;
    volatile LONG   BacklightBtnSubmitCount;
    volatile LONG   HotkeyOwnerCount;
    ULONG           LastBacklightHostLevel;
    volatile LONG   TpInputMode;
    volatile LONG   TpSelectiveFlags;
    volatile LONG   TpGetFeatCount;
    volatile LONG   TpSetFeatCount;
    volatile LONG   DiagDirty;

    /* Hardening / recovery state (telemetry and bounded waits). */
    volatile LONG   WorkItemsRunning;
    KEVENT          WorkItemsIdleEvent;
    volatile LONG   ReadLockTimeoutCount;
    volatile LONG   InvalidFrameCount;
    volatile LONG   BootloaderSeen;
    volatile LONG   BootloaderFrameCount;
    volatile LONG   BootloaderRetryPending;
    volatile LONG   FwRetryInProgress;
    volatile LONG   FwRetryAttemptCount;
    volatile LONG   FwUploadDoneFlag;
    volatile LONG   FwBootloaderDetected;
    volatile LONG   FwActivationPending;
    volatile LONG   BootloaderConfirmed;
    volatile LONG   ActivationRetryPending;
    volatile LONG   ActivationRetryCount;
    volatile LONG   ActivationAbortCount;
    volatile LONG64 LastActivationRetryTick;
    uke_u64         LastBootloaderFrameTick;
    uke_u32         BootloaderFrameStreak;
    volatile LONG64 LastFwRetryTick;
    volatile LONG   HealthStallTicks;      /* legacy name: mirrors Health.InputStallTicks */
    volatile LONG   InputStallTicks;       /* consecutive 1 Hz samples without VHF input */
    volatile LONG   WatchdogTriggerCount;
    ULONG           WatchdogPowerCycleCount;
    ULONG           WatchdogFullResetCount;
    NTSTATUS        WatchdogPowerOffStatus;
    volatile LONG   HealthStallPending;
    volatile LONG   ProbePending;
    volatile LONG   ProbeOutstanding;      /* mirror of Health.ProbeOutstanding */
    volatile LONG   ProbeReplySeen;        /* probe read captured a valid 0x57 frame */
    volatile LONG   ProbeStatusSeen;       /* an A2 status arrived during the sent probe */
    volatile LONG   ProbeStatusCount;
    volatile LONG   ProbeKbdVerSeen;       /* a 0x38 0x80 0x01 reply arrived during probe */
    volatile LONG   ProbeKbdVerCount;
    volatile LONG   NoHidFrameCount;       /* valid 0x57 frames with 0 HID & 0 known vendor */
    volatile LONG   NonHidBurstStreak;     /* consecutive NoHid frames since last VHF input */
    volatile LONG64 LastFullResetTick;
    ULONG           LastNoHidDw0;
    ULONG           LastNoHidDw1;
    ULONG           LastNoHidDw2;
    ULONG           LastNoHidDw3;
    ULONG           LastInvalidDw0;
    ULONG           LastInvalidDw1;
    ULONG           PowerCyclesSinceInput;
    volatile LONG   ProbeFailStreak;       /* legacy name: mirrors Health.ProbeFailStreak */
    volatile LONG   ProbeCount;
    volatile LONG   ProbeFailCount;
    volatile LONG   ProbeNoInputCount;     /* cumulative probes with no VHF input */
    volatile LONG   ProbeTimeoutPending;
    LONG            LastProbeWriteStatus;
    LONG            LastProbeReadStatus;
    volatile LONG64 LastInputTick;         /* 100 ns interrupt time of the newest VHF input */
    volatile LONG64 LastProbeSentTick;     /* completed-write time of the outstanding probe */
    volatile LONG64 LastLinkActivityTick; /* 100 ns interrupt time of the newest frame or ISR */
    volatile LONG64 IdleAuthLostSince;    /* first missing Auth bit, in interrupt time */
    volatile LONG   IdleRecoveryPending;  /* a gated recovery attempt is in flight */
    volatile LONG   IdleRecoveryFinished; /* worker completed the queued attempt */
    volatile LONG   IdleResetPending;     /* deferred MCU reset pulse queued for the read worker */
    volatile LONG   IdleReauthFailures;   /* consecutive gated re-auth attempts that did not stick */
    volatile LONG64 LastIdleRecoveryTick; /* 100 ns interrupt time of the newest gated recovery */
    ULONG           IdleRecoveryCount;    /* gated idle/DRIPS recoveries started */
    ULONG           IdleResetCount;       /* gated recoveries that pulsed the MCU reset pin */
    ULONG           IdleRecoveryLastAction; /* last UKE_KBD_IDLE_ACTION_* executed */
    volatile LONG   ReauthRequestCount;   /* explicit 0x24 REAUTH/INIT requests from the MCU */
    ULONG           LastReauthRequestVal; /* last 0x24 payload byte (0x64 REAUTH / 0x01 INIT) */
    UKE_KBD_HEALTH_STATE Health;

    BOOLEAN         InHostInit;
    BOOLEAN         LastConnected;
    uke_u8          BacklightLevel;
    ULONG           DiagReadCount;
    ULONG           LastLoggedI2cStatus;
    ULONG           FirstLoggedPktHdr;
    ULONG           LastLoggedReportId;
    ULONG           LastVhfStatus;
    ULONG           LastVhfFailure;
    ULONG           VhfFailureCount;
    ULONG           VhfReportCount;
    ULONG           VhfAcceptedKbdCount;
    ULONG           VhfAcceptedTpCount;
    ULONG           VhfKbdCount;
    ULONG           VhfNonZeroKbdCount;
    ULONG           VhfTpCount;
    ULONG           VhfMouseCount;
    ULONG           VhfConsCount;
    ULONG           LastKbdDw0;
    ULONG           LastKbdDw1;
    ULONG           LastKbdKeyMax;
    ULONG           LastConsUsage;
    ULONG           LastTpRawDw0;
    ULONG           LastTpRawDw1;
    volatile ULONG  LastPogoRawStatus;
    ULONG           LedWriteCount;
    ULONG           LastLedCapsOn;
    ULONG           LastLedI2cStatus;
    ULONG           LedHist;
    ULONG           LastLedRawDw;
    ULONG           LedAckCount;
    ULONG           ReactivateCount;
    ULONG           FnComboCount;
    ULONG           ConsHist0;
    ULONG           ConsHist1;
    ULONG           KbdKeyHist0;
    ULONG           KbdKeyHist1;
    ULONG           LastConsLogged;
    ULONG           LastKeyLogged;

    uke_u8          RawReadBuf[UKE_KBD_I2C_READ_LEN];
    uke_u8          CmdWriteBuf[UKE_KBD_I2C_CMD_WRITE_LEN];
    uke_u8          BootPktBuf[UKE_KBD_BOOT_DATA_I2C_LEN];
    uke_u8          PtpReportBuf[UKE_KBD_REPORT_LEN_TP_PTP];
    uke_u8          SynthMouseBuf[UKE_KBD_REPORT_LEN_MOUSE];
    uke_u8          LastDelivered[4][UKE_KBD_REPORT_LEN_TP_PTP];
    volatile LONG   HeldInputMask;         /* accepted reports still holding a key, contact or button */
    UKE_KBD_TP_MOUSE_STATE TpMouseState;
    UKE_KBD_FN_STATE       FnState;
    UKE_KBD_PARSED_REPORT  ParsedRep;

    /* Clean-room keyboard mutual authentication state (calls standalone uke_qtee) */
    volatile LONG          AuthPending;
    volatile LONG          AuthCompleted;
    volatile LONG          AuthRetryCount;
    volatile LONG          ReleaseLostInputPending;
    volatile LONG          AuthAttempts;
    volatile LONG          AuthSuccessCount;
    volatile LONG          AuthFailCount;
    volatile LONG          AuthRequestCount;
    ULONG                  LastAuthStep;
    ULONG                  LastAuthStep5Reply;
    NTSTATUS               LastAuthStatus;
    INT32                  LastAuthTaStatus;
    ULONG                  AuthKeyMeta1Dw;
    ULONG                  AuthKeyMeta2Dw;
    volatile LONG64        LastAuthTick;
    UKE_KBD_AUTH_START_RSP AuthStartRsp;
    UKE_KBD_AUTH_STEP3_RSP AuthStep3Rsp;

    /* PNP0C60 Laptop/Slate Mode injection state (synced off ReadLock by SlateWorkItem). */
    volatile LONG          PogoConnected;
    volatile LONG          HallNearState;
    volatile LONG          TabletHallActive;
    volatile LONG          SlateBusy;
    unsigned               HallMisses;
    volatile LONG          SlateDesired;
    volatile LONG          SlateSynced;
    volatile LONG          SlateObserved;
    volatile LONG          SlateSyncStatus;
    volatile LONG          SlateSyncRetryCount;
    volatile LONG          SlateToggleCount;
} UKE_KBD_CTX, *PUKE_KBD_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_KBD_CTX, UkeKbdGetCtx);

static VOID UkeKbdFormatResHubPath(LARGE_INTEGER ConnId, WCHAR *OutChars, UNICODE_STRING *OutStr)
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

#define UKE_KBD_REG_MAX_CHARS 191

enum {
    UKE_KBD_STEP_DRIVER_ENTRY    = 1,
    UKE_KBD_STEP_DEVICE_ADD      = 2,
    UKE_KBD_STEP_VHF_CREATE      = 3,
    UKE_KBD_STEP_DEVICE_ADD_OK   = 4,
    UKE_KBD_STEP_PREPARE_HW      = 5,
    UKE_KBD_STEP_OPEN_SPB        = 6,
    UKE_KBD_STEP_PREPARE_HW_OK   = 7,
    UKE_KBD_STEP_D0_ENTRY        = 8,
    UKE_KBD_STEP_VHF_START       = 9,
    UKE_KBD_STEP_D0_ENTRY_OK     = 10,
    UKE_KBD_STEP_SELF_MANAGED_OK = 11
};

/* DiagStep sub-codes for bounded-recovery events (written without ReadLock). */
enum {
    UKE_KBD_DIAG_SUB_READLOCK_TIMEOUT = 0x20,
    UKE_KBD_DIAG_SUB_INVALID_FRAME    = 0x21,
    UKE_KBD_DIAG_SUB_BOOTLOADER_SEEN  = 0x22,
    UKE_KBD_DIAG_SUB_HEALTH_STALL     = 0x23,
    UKE_KBD_DIAG_SUB_REACTIVATION     = 0x24,
    UKE_KBD_DIAG_SUB_FLUSH_TIMEOUT    = 0x25,
    UKE_KBD_DIAG_SUB_PROBE_TIMEOUT    = 0x26
};

static WCHAR g_UkeKbdSvcPathBuf[UKE_KBD_REG_MAX_CHARS + 1];
static UNICODE_STRING g_UkeKbdSvcPath = { 0, 0, NULL };

static VOID UkeKbdInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    ULONG byteLen;
    ULONG charCount;
    ULONG i;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }

    byteLen = RegistryPath->Length;
    charCount = byteLen / (ULONG)sizeof(WCHAR);
    if (charCount == 0 || charCount > UKE_KBD_REG_MAX_CHARS) {
        return;
    }

    for (i = 0; i < charCount; i++) {
        g_UkeKbdSvcPathBuf[i] = RegistryPath->Buffer[i];
    }
    g_UkeKbdSvcPathBuf[charCount] = L'\0';

    g_UkeKbdSvcPath.Buffer = g_UkeKbdSvcPathBuf;
    g_UkeKbdSvcPath.Length = (USHORT)(charCount * (ULONG)sizeof(WCHAR));
    g_UkeKbdSvcPath.MaximumLength = (USHORT)((charCount + 1U) * (ULONG)sizeof(WCHAR));
}

static VOID UkeKbdScheduleDeadlines(_In_ PUKE_KBD_CTX Ctx);
static VOID UkeKbdArmIrqGuard(_In_ PUKE_KBD_CTX Ctx, BOOLEAN Confirm, BOOLEAN Failed);

static VOID UkeKbdMarkDiagDirty(_In_ PUKE_KBD_CTX Ctx)
{
    KIRQL irql;
    KeAcquireSpinLock(&Ctx->TimerLock, &irql);
    if (Ctx->DiagDirtyDue == 0 && Ctx->DeviceReady != 0) {
        Ctx->DiagDirtyDue = KeQueryInterruptTime() + 10000000ULL;
    }
    InterlockedExchange(&Ctx->DiagDirty, 1);
    KeReleaseSpinLock(&Ctx->TimerLock, irql);
    UkeKbdScheduleDeadlines(Ctx);
}

static VOID UkeKbdWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeKbdSvcPath.Length == 0 ||
        g_UkeKbdSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(
        &oaSvc,
        &g_UkeKbdSvcPath,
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

static VOID UkeKbdRecordStep(_In_ ULONG Step)
{
    UkeKbdWriteParamDword(L"DiagStep", Step);
}

static VOID UkeKbdRecordFailure(_In_ ULONG Step, _In_ NTSTATUS Status)
{
    UkeKbdWriteParamDword(L"FailStep", Step);
    UkeKbdWriteParamDword(L"LastError", (ULONG)Status);
}

/*
 * Recovery-path telemetry. These writes never take ReadLock: a lock timeout must
 * be recordable while the lock is unavailable, and diag must not create a second
 * serialization point with the I2C path.
 */
static VOID UkeKbdRecordDiagSubStep(_In_ ULONG SubStep, _In_ NTSTATUS Status)
{
    UkeKbdWriteParamDword(L"DiagStep", SubStep);
    UkeKbdWriteParamDword(L"LastError", (ULONG)Status);
}

static NTSTATUS UkeKbdOpenResHubTarget(WDFDEVICE Device, LARGE_INTEGER ConnId, ACCESS_MASK Access, WDFIOTARGET *OutTarget)
{
    WCHAR pathBuf[48];
    UNICODE_STRING pathStr;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDFIOTARGET target = NULL;
    NTSTATUS status;

    UkeKbdFormatResHubPath(ConnId, pathBuf, &pathStr);

    status = WdfIoTargetCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &pathStr, Access);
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

static VOID UkeKbdInitTimeoutOpts(_Out_ PWDF_REQUEST_SEND_OPTIONS Opts)
{
    WDF_REQUEST_SEND_OPTIONS_INIT(Opts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(Opts, WDF_REL_TIMEOUT_IN_MS(UKE_KBD_IO_TIMEOUT_MS));
}

static NTSTATUS UkeKbdWriteGpioOutPins(_In_ PUKE_KBD_CTX Ctx, _In_ UCHAR PinMask)
{
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR val = PinMask;

    if (Ctx->GpioOutTarget == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &val, sizeof(val));
    UkeKbdInitTimeoutOpts(&reqOpts);
    return WdfIoTargetSendIoctlSynchronously(Ctx->GpioOutTarget, NULL, IOCTL_GPIO_WRITE_PINS, &inDesc, NULL, &reqOpts, NULL);
}

static VOID UkeKbdSampleGpioStatusPin(_In_ PUKE_KBD_CTX Ctx)
{
    WDF_MEMORY_DESCRIPTOR outDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR pinVal = 0U;
    NTSTATUS status;

    if (Ctx->GpioStatusTarget == NULL) {
        return;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&outDesc, &pinVal, sizeof(pinVal));
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Ctx->GpioStatusTarget, NULL, IOCTL_GPIO_READ_PINS, NULL, &outDesc, &reqOpts, NULL);
    UkeKbdWriteParamDword(L"GpioStatusReadSt", (ULONG)status);
    if (NT_SUCCESS(status)) {
        UkeKbdWriteParamDword(L"GpioStatusPin", (ULONG)pinVal);
    }
}

static VOID UkeKbdPulseResetPin(PUKE_KBD_CTX Ctx)
{
    LARGE_INTEGER delay;
    NTSTATUS status;

    if (Ctx->GpioOutTarget == NULL) {
        return;
    }

    /* Nanosic_GPIO_register: reset=0,sleep=0 (2ms) -> reset=1 (500ms) -> sleep=1 (50ms). */
    status = UkeKbdWriteGpioOutPins(Ctx, 0x00U);
    UkeKbdWriteParamDword(L"GpioOutLowStatus", (ULONG)status);
    delay.QuadPart = -20000LL; /* 2 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &delay);

    status = UkeKbdWriteGpioOutPins(Ctx, 0x02U);
    UkeKbdWriteParamDword(L"GpioOutMidStatus", (ULONG)status);
    delay.QuadPart = -5000000LL; /* 500 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &delay);

    status = UkeKbdWriteGpioOutPins(Ctx, 0x03U);
    UkeKbdWriteParamDword(L"GpioOutStatus", (ULONG)status);
    delay.QuadPart = -500000LL; /* 50 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static VOID UkeKbdRecordConsHist(_In_ PUKE_KBD_CTX Ctx, _In_ ULONG Usage)
{
    if (Usage == 0U || Usage == Ctx->LastConsLogged) {
        return;
    }
    Ctx->LastConsLogged = Usage;
    Ctx->ConsHist1 = (Ctx->ConsHist1 << 16U) | ((Ctx->ConsHist0 >> 16U) & 0xFFFFU);
    Ctx->ConsHist0 = (Ctx->ConsHist0 << 16U) | (Usage & 0xFFFFU);
}

static VOID UkeKbdRecordKeyHist(_In_ PUKE_KBD_CTX Ctx, _In_ ULONG KeyCode)
{
    if (KeyCode == 0U || KeyCode == Ctx->LastKeyLogged) {
        return;
    }
    Ctx->LastKeyLogged = KeyCode;
    Ctx->KbdKeyHist1 = (Ctx->KbdKeyHist1 << 8U) | ((Ctx->KbdKeyHist0 >> 24U) & 0xFFU);
    Ctx->KbdKeyHist0 = (Ctx->KbdKeyHist0 << 8U) | (KeyCode & 0xFFU);
}

static const struct {
    UCHAR Id;
    UCHAR Length;
} UkeKbdTrackedReports[] = {
    { UKE_KBD_REPORT_ID_KBD, UKE_KBD_REPORT_LEN_KBD },
    { UKE_KBD_REPORT_ID_TP, UKE_KBD_REPORT_LEN_TP_PTP },
    { UKE_KBD_REPORT_ID_MOUSE, UKE_KBD_REPORT_LEN_MOUSE },
    { UKE_KBD_REPORT_ID_CONS, UKE_KBD_REPORT_LEN_CONS },
};

static NTSTATUS UkeKbdSubmitInput(PUKE_KBD_CTX Ctx, PHID_XFER_PACKET Packet)
{
    NTSTATUS status = VhfReadReportSubmit(Ctx->VhfHandle, Packet);

    Ctx->LastVhfStatus = (ULONG)status;
    Ctx->LastLoggedReportId = (ULONG)Packet->reportId;
    if (!NT_SUCCESS(status)) {
        Ctx->VhfFailureCount++;
        Ctx->LastVhfFailure = (ULONG)status;
    }
    return status;
}

static VOID UkeKbdSubmitObservedInput(PUKE_KBD_CTX Ctx, PHID_XFER_PACKET Packet,
                                      BOOLEAN FromTouchpad)
{
    NTSTATUS status = UkeKbdSubmitInput(Ctx, Packet);

    if (NT_SUCCESS(status)) {
        UCHAR release[UKE_KBD_REPORT_LEN_TP_PTP];
        ULONG i;
        for (i = 0U; i < RTL_NUMBER_OF(UkeKbdTrackedReports); ++i) {
            if (Packet->reportId == UkeKbdTrackedReports[i].Id &&
                Packet->reportBufferLen == UkeKbdTrackedReports[i].Length) {
                RtlCopyMemory(Ctx->LastDelivered[i], Packet->reportBuffer, Packet->reportBufferLen);
                if (UkeKbdBuildInputRelease(Packet->reportBuffer, Packet->reportBufferLen, 0U,
                                             release, sizeof(release))) {
                    InterlockedOr(&Ctx->HeldInputMask, (LONG)(1UL << i));
                } else {
                    InterlockedAnd(&Ctx->HeldInputMask, ~(LONG)(1UL << i));
                }
                break;
            }
        }
        InterlockedExchange64(&Ctx->LastInputTick, (LONG64)KeQueryInterruptTime());
        Ctx->VhfReportCount++;
        if (FromTouchpad) {
            Ctx->VhfAcceptedTpCount++;
        } else if (Packet->reportId == UKE_KBD_REPORT_ID_KBD) {
            Ctx->VhfAcceptedKbdCount++;
        }
    }
}

static VOID UkeKbdSubmitBacklightButton(_In_ PUKE_KBD_CTX Ctx, _In_ uke_u8 BtnMask)
{
    uke_u8 blBuf[UKE_KBD_REPORT_LEN_BL];
    HID_XFER_PACKET blPkt;

    if (Ctx == NULL || Ctx->VhfHandle == NULL || !Ctx->VhfStarted || BtnMask == 0U) {
        return;
    }

    RtlZeroMemory(&blPkt, sizeof(blPkt));
    blPkt.reportBuffer = blBuf;
    blPkt.reportBufferLen = sizeof(blBuf);
    blPkt.reportId = UKE_KBD_REPORT_ID_BL;

    blBuf[0] = UKE_KBD_REPORT_ID_BL;
    blBuf[1] = BtnMask;
    if (NT_SUCCESS(UkeKbdSubmitInput(Ctx, &blPkt))) {
        InterlockedExchange64(&Ctx->LastInputTick, (LONG64)KeQueryInterruptTime());
        Ctx->VhfReportCount++;
        InterlockedIncrement(&Ctx->BacklightBtnSubmitCount);
    }

    blBuf[1] = 0x00U;
    (void)UkeKbdSubmitInput(Ctx, &blPkt);
}

static VOID UkeKbdTriggerBacklightAction(_In_ PUKE_KBD_CTX Ctx, _In_ uke_u8 BtnMask)
{
    if (Ctx == NULL || BtnMask == 0U) {
        return;
    }

    if (InterlockedCompareExchange(&Ctx->BacklightHostControlled, 0, 0) != 0) {
        UkeKbdSubmitBacklightButton(Ctx, BtnMask);
    } else {
        int dir = ((BtnMask & UKE_KBD_BL_BTN_INC) != 0U)
            ? 1
            : (((BtnMask & UKE_KBD_BL_BTN_DEC) != 0U) ? -1 : 0);
        Ctx->BacklightLevel = UkeKbdStepBacklightLevel(Ctx->BacklightLevel, dir);
        InterlockedExchange(&Ctx->PendingBacklightLevel, (LONG)Ctx->BacklightLevel);
        if (Ctx->LedWorkItem != NULL) {
            WdfWorkItemEnqueue(Ctx->LedWorkItem);
        }
    }
}

static VOID UkeKbdClearIdleState(_In_ PUKE_KBD_CTX Ctx)
{
    InterlockedExchange64(&Ctx->IdleAuthLostSince, 0);
    InterlockedExchange(&Ctx->IdleRecoveryPending, 0);
    InterlockedExchange(&Ctx->IdleRecoveryFinished, 0);
    InterlockedExchange(&Ctx->IdleResetPending, 0);
    InterlockedExchange(&Ctx->IdleReauthFailures, 0);
}

static VOID UkeKbdScheduleSlateSync(_In_ PUKE_KBD_CTX Ctx, _In_ BOOLEAN Force);

/* ReadWorkItem owns accepted input during D0. PnP calls only after it drains. */
static VOID UkeKbdReleaseLostInput(PUKE_KBD_CTX Ctx)
{
    UCHAR release[UKE_KBD_REPORT_LEN_TP_PTP];
    USHORT scanTime = (USHORT)(KeQueryInterruptTime() / 1000ULL);
    ULONG i;

    RtlZeroMemory(&Ctx->FnState, sizeof(Ctx->FnState));
    RtlZeroMemory(&Ctx->TpMouseState, sizeof(Ctx->TpMouseState));
    if (!Ctx->VhfStarted) {
        return;
    }
    for (i = 0U; i < RTL_NUMBER_OF(UkeKbdTrackedReports); ++i) {
        HID_XFER_PACKET pkt;
        pkt.reportBuffer = release;
        pkt.reportBufferLen = UkeKbdTrackedReports[i].Length;
        pkt.reportId = UkeKbdTrackedReports[i].Id;
        if (UkeKbdBuildInputRelease(Ctx->LastDelivered[i], pkt.reportBufferLen, scanTime, release, sizeof(release)) &&
            NT_SUCCESS(UkeKbdSubmitInput(Ctx, &pkt))) {
            RtlZeroMemory(Ctx->LastDelivered[i], pkt.reportBufferLen);
            InterlockedAnd(&Ctx->HeldInputMask, ~(LONG)(1UL << i));
        }
    }
}

static NTSTATUS UkeKbdReadAndDispatchOnce(_In_ PUKE_KBD_CTX Ctx)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR cmdByte = UKE_KBD_I2C_READ_CMD_BYTE;
    ULONG_PTR bytesDone = 0;
    uke_u32 readLen;
    uke_u32 offset;
    ULONG hdr;
    ULONG parsedReports = 0U;
    UKE_KBD_VENDOR_INFO vendorInfo;
    NTSTATUS status;
    BOOLEAN logI2cDiag;
    BOOLEAN validHdr;
    BOOLEAN bootloaderFrame = FALSE;

    if (Ctx->SpbTarget == NULL || !Ctx->VhfStarted ||
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(Ctx->RawReadBuf, sizeof(Ctx->RawReadBuf));

    /* Nanosic_i2c_read: combined 2-msg transfer [W 1B 0x4C, R 68B]. */
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &cmdByte, sizeof(cmdByte));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, Ctx->RawReadBuf, sizeof(Ctx->RawReadBuf));

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &seq, sizeof(seq));
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Ctx->SpbTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inDesc, NULL, &reqOpts, &bytesDone);

    Ctx->DiagReadCount++;
    logI2cDiag = (!NT_SUCCESS(status) || Ctx->DiagReadCount <= 2U || (ULONG)status != Ctx->LastLoggedI2cStatus);
    if (logI2cDiag) {
        Ctx->LastLoggedI2cStatus = (ULONG)status;
        UkeKbdWriteParamDword(L"LastI2cStatus", (ULONG)status);
        UkeKbdWriteParamDword(L"LastI2cBytes", (ULONG)bytesDone);
    }
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* SpbCx/uke-qup-i2c sums TX+RX bytes (69); clamp strictly to RawReadBuf capacity (68). */
    readLen = (bytesDone > (ULONG_PTR)sizeof(Ctx->RawReadBuf))
        ? (uke_u32)sizeof(Ctx->RawReadBuf)
        : (uke_u32)bytesDone;

    validHdr = (BOOLEAN)(UkeKbdValidateFrameHeader(Ctx->RawReadBuf, readLen) != 0);

    /*
     * A Nanosic 803 ROM bootloader reply is a 0x5C-prefixed frame that is not a
     * valid 0x57 HID frame. A single 0x5C is only a retryable activation abort:
     * 0x57 ^ 0x5C = 0x0B, so one flipped HID byte can fake it. Two consecutive
     * 0x5C frames within 2 s are required before the MCU is treated as a real
     * bootloader and the (30 s rate-limited) re-upload is armed.
     */
    if (!validHdr && UkeKbdIsBootloaderFrame(Ctx->RawReadBuf, readLen)) {
        BOOLEAN confirmed;

        bootloaderFrame = TRUE;
        InterlockedIncrement(&Ctx->BootloaderFrameCount);
        confirmed = (BOOLEAN)(UkeKbdNoteBootloaderFrame(
            &Ctx->LastBootloaderFrameTick,
            &Ctx->BootloaderFrameStreak,
            (uke_u64)KeQueryInterruptTime()) != 0);

        if (InterlockedCompareExchange(&Ctx->BootloaderSeen, 1, 0) == 0) {
            UkeKbdWriteParamDword(L"BootloaderSeen", 1U);
        }

        /*
         * The retryable-abort path must work before any activation has run (the
         * very first read can already be 0x5C), so arm it whenever host init is
         * still incomplete. A successful activation clears it.
         */
        if (InterlockedCompareExchange(&Ctx->HostInitDone, 0, 0) == 0) {
            InterlockedExchange(&Ctx->ActivationRetryPending, 1);
        }

        if (confirmed) {
            InterlockedExchange(&Ctx->BootloaderRetryPending, 1);
            if (InterlockedCompareExchange(&Ctx->BootloaderConfirmed, 1, 0) == 0) {
                UkeKbdWriteParamDword(L"BootloaderConfirmed", 1U);
                UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_BOOTLOADER_SEEN, STATUS_SUCCESS);
            }
        }
    } else {
        /*
         * Any non-0x5C frame (valid HID frame or an ordinary corrupt frame)
         * breaks the consecutive-bootloader-frame chain.
         */
        UkeKbdClearBootloaderFrameStreak(&Ctx->BootloaderFrameStreak, &Ctx->LastBootloaderFrameTick);
        if (!validHdr) {
            Ctx->LastInvalidDw0 = ((ULONG)Ctx->RawReadBuf[0]) |
                                  ((ULONG)Ctx->RawReadBuf[1] << 8U) |
                                  ((ULONG)Ctx->RawReadBuf[2] << 16U) |
                                  ((ULONG)Ctx->RawReadBuf[3] << 24U);
            Ctx->LastInvalidDw1 = ((ULONG)Ctx->RawReadBuf[4]) |
                                  ((ULONG)Ctx->RawReadBuf[5] << 8U) |
                                  ((ULONG)Ctx->RawReadBuf[6] << 16U) |
                                  ((ULONG)Ctx->RawReadBuf[7] << 24U);
            InterlockedIncrement(&Ctx->InvalidFrameCount);
            UkeKbdMarkDiagDirty(Ctx);
            UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_INVALID_FRAME, STATUS_UNSUCCESSFUL);
        }
    }

    hdr = ((ULONG)Ctx->RawReadBuf[0]) |
          ((ULONG)Ctx->RawReadBuf[1] << 8U) |
          ((ULONG)Ctx->RawReadBuf[2] << 16U) |
          ((ULONG)Ctx->RawReadBuf[3] << 24U);
    if (hdr != 0U && Ctx->FirstLoggedPktHdr == 0U) {
        Ctx->FirstLoggedPktHdr = hdr;
        UkeKbdWriteParamDword(L"FirstPktHdr", hdr);
    } else if (Ctx->DiagReadCount == 1U) {
        UkeKbdWriteParamDword(L"FirstPktHdr", hdr);
    }

    RtlZeroMemory(&vendorInfo, sizeof(vendorInfo));
    offset = UKE_KBD_I2C_FRAME_HDR_LEN;
    while (UkeKbdParseI2cFrameNext(Ctx->RawReadBuf, readLen, &offset, &Ctx->ParsedRep, &vendorInfo)) {
        HID_XFER_PACKET pkt;

        parsedReports++;
        if (Ctx->TabletHallActive != 0) {
            continue;
        }
        RtlZeroMemory(&pkt, sizeof(pkt));

        if (Ctx->ParsedRep.ReportId == UKE_KBD_REPORT_ID_TP) {
            LONG tpMode = InterlockedCompareExchange(&Ctx->TpInputMode, 0, 0);
            ULONGLONG qit = KeQueryInterruptTime();
            ULONG tpDw0 = ((ULONG)Ctx->ParsedRep.Data[0]) |
                          ((ULONG)Ctx->ParsedRep.Data[1] << 8U) |
                          ((ULONG)Ctx->ParsedRep.Data[2] << 16U) |
                          ((ULONG)Ctx->ParsedRep.Data[3] << 24U);
            ULONG tpDw1 = ((ULONG)Ctx->ParsedRep.Data[4]) |
                          ((ULONG)Ctx->ParsedRep.Data[5] << 8U) |
                          ((ULONG)Ctx->ParsedRep.Data[6] << 16U) |
                          ((ULONG)Ctx->ParsedRep.Data[7] << 24U);

            Ctx->VhfTpCount++;
            if (Ctx->LastTpRawDw0 == 0U && (Ctx->ParsedRep.Data[2] & 0x01U) != 0U) {
                Ctx->LastTpRawDw0 = tpDw0;
                Ctx->LastTpRawDw1 = tpDw1;
            }

            if (tpMode == (LONG)UKE_KBD_TP_INPUT_MODE_PTP) {
                LONG tpSel = InterlockedCompareExchange(&Ctx->TpSelectiveFlags, 0, 0);
                uke_u16 scanTime100us = (uke_u16)((qit / 1000ULL) & 0xFFFFU);
                if (UkeKbdBuildPtpReport(Ctx->ParsedRep.Data, scanTime100us, Ctx->PtpReportBuf, sizeof(Ctx->PtpReportBuf))) {
                    if ((tpSel & 0x01L) == 0L) {
                        RtlZeroMemory(Ctx->PtpReportBuf + 2U, 19U);
                    }
                    if ((tpSel & 0x02L) == 0L) {
                        Ctx->PtpReportBuf[1] = 0U;
                    }
                    pkt.reportBuffer = Ctx->PtpReportBuf;
                    pkt.reportBufferLen = UKE_KBD_REPORT_LEN_TP_PTP;
                    pkt.reportId = UKE_KBD_REPORT_ID_TP;
                    UkeKbdSubmitObservedInput(Ctx, &pkt, TRUE);
                }
            } else {
                uke_u32 nowMs = (uke_u32)(qit / 10000ULL);
                uke_u8 tapClick = 0U;
                if (UkeKbdSynthMouseFromTp(&Ctx->TpMouseState, Ctx->ParsedRep.Data, nowMs, Ctx->SynthMouseBuf, &tapClick)) {
                    pkt.reportBuffer = Ctx->SynthMouseBuf;
                    pkt.reportBufferLen = UKE_KBD_REPORT_LEN_MOUSE;
                    pkt.reportId = UKE_KBD_REPORT_ID_MOUSE;
                    UkeKbdSubmitObservedInput(Ctx, &pkt, TRUE);
                    Ctx->VhfMouseCount++;
                }
                if (tapClick != 0U) {
                    uke_u8 tapBuf[UKE_KBD_REPORT_LEN_MOUSE];
                    RtlZeroMemory(tapBuf, sizeof(tapBuf));
                    tapBuf[0] = UKE_KBD_REPORT_ID_MOUSE;
                    tapBuf[1] = tapClick;
                    pkt.reportBuffer = tapBuf;
                    pkt.reportBufferLen = sizeof(tapBuf);
                    pkt.reportId = UKE_KBD_REPORT_ID_MOUSE;
                    UkeKbdSubmitObservedInput(Ctx, &pkt, TRUE);
                    tapBuf[1] = 0U;
                    UkeKbdSubmitObservedInput(Ctx, &pkt, TRUE);
                    Ctx->VhfMouseCount += 2U;
                }
            }
            UkeKbdMarkDiagDirty(Ctx);
        } else if (Ctx->ParsedRep.ReportId == UKE_KBD_REPORT_ID_KBD) {
            ULONG ki;
            uke_u8 cycleBl = 0U;
            uke_u8 capsReleased = 0U;
            uke_u8 comboBlBtn = 0U;
            int translated;

            Ctx->VhfKbdCount++;
            for (ki = 3U; ki < UKE_KBD_REPORT_LEN_KBD; ++ki) {
                ULONG kc = (ULONG)Ctx->ParsedRep.Data[ki];
                if (kc > Ctx->LastKbdKeyMax) {
                    Ctx->LastKbdKeyMax = kc;
                }
                if (kc != 0U) {
                    UkeKbdRecordKeyHist(Ctx, kc);
                }
            }

            translated = UkeKbdFilterKeyReport(&Ctx->FnState, Ctx->ParsedRep.Data, &cycleBl, &capsReleased);
            if (translated != 0) {
                Ctx->FnComboCount++;
            }
            if (cycleBl != 0U) {
                UkeKbdTriggerBacklightAction(Ctx, UkeKbdMapBacklightKeyToButtonMask(1U, 0U));
            }
            if (InterlockedCompareExchange(&Ctx->HotkeyOwnerCount, 0L, 0L) == 0L) {
                if (UkeKbdFilterBacklightCombo(&Ctx->FnState, Ctx->ParsedRep.Data, &comboBlBtn) != 0 &&
                    comboBlBtn != 0U) {
                    Ctx->FnComboCount++;
                    UkeKbdTriggerBacklightAction(Ctx, comboBlBtn);
                }
            } else {
                Ctx->FnState.PrevBlUpAction = 0U;
                Ctx->FnState.PrevBlDownAction = 0U;
            }
            if (capsReleased != 0U &&
                InterlockedCompareExchange(&Ctx->DesiredCapsLed, 0, 0) != 0 &&
                Ctx->LedRetryTimer != NULL) {
                /* Re-assert Caps Lock LED right after Caps Lock key-up so it never drops on release. */
                InterlockedExchange(&Ctx->ForceLedResync, 1);
                WdfTimerStart(Ctx->LedRetryTimer, WDF_REL_TIMEOUT_IN_MS(40U));
            }

            pkt.reportBuffer = Ctx->ParsedRep.Data;
            pkt.reportBufferLen = Ctx->ParsedRep.ReportLength;
            pkt.reportId = Ctx->ParsedRep.ReportId;
            UkeKbdSubmitObservedInput(Ctx, &pkt, FALSE);

            if ((Ctx->ParsedRep.Data[1] | Ctx->ParsedRep.Data[3] | Ctx->ParsedRep.Data[4] |
                 Ctx->ParsedRep.Data[5] | Ctx->ParsedRep.Data[6] | Ctx->ParsedRep.Data[7] |
                 Ctx->ParsedRep.Data[8]) != 0U) {
                Ctx->VhfNonZeroKbdCount++;
                Ctx->LastKbdDw0 = ((ULONG)Ctx->ParsedRep.Data[0]) |
                                  ((ULONG)Ctx->ParsedRep.Data[1] << 8U) |
                                  ((ULONG)Ctx->ParsedRep.Data[2] << 16U) |
                                  ((ULONG)Ctx->ParsedRep.Data[3] << 24U);
                Ctx->LastKbdDw1 = ((ULONG)Ctx->ParsedRep.Data[4]) |
                                  ((ULONG)Ctx->ParsedRep.Data[5] << 8U) |
                                  ((ULONG)Ctx->ParsedRep.Data[6] << 16U) |
                                  ((ULONG)Ctx->ParsedRep.Data[7] << 24U);
            }
            UkeKbdMarkDiagDirty(Ctx);
        } else {
            if (Ctx->ParsedRep.ReportId == UKE_KBD_REPORT_ID_CONS) {
                ULONG usage = ((ULONG)Ctx->ParsedRep.Data[1]) | ((ULONG)Ctx->ParsedRep.Data[2] << 8U);
                uke_u8 blBtn = (usage <= 0xFFFFUL)
                    ? UkeKbdMapBacklightKeyToButtonMask(0U, (uke_u16)usage)
                    : 0U;

                if (blBtn != 0U) {
                    Ctx->VhfConsCount++;
                    Ctx->LastConsUsage = usage;
                    UkeKbdRecordConsHist(Ctx, usage);
                    if (InterlockedCompareExchange(&Ctx->BacklightHostControlled, 0, 0) != 0) {
                        UkeKbdSubmitBacklightButton(Ctx, blBtn);
                    } else {
                        int dir = (usage == 0x0079U) ? 1 : ((usage == 0x007AU) ? -1 : 0);
                        Ctx->BacklightLevel = UkeKbdStepBacklightLevel(Ctx->BacklightLevel, dir);
                        InterlockedExchange(&Ctx->PendingBacklightLevel, (LONG)Ctx->BacklightLevel);
                        if (Ctx->LedWorkItem != NULL) {
                            WdfWorkItemEnqueue(Ctx->LedWorkItem);
                        }
                    }
                    UkeKbdMarkDiagDirty(Ctx);
                    continue;
                }
            }

            pkt.reportBuffer = Ctx->ParsedRep.Data;
            pkt.reportBufferLen = Ctx->ParsedRep.ReportLength;
            pkt.reportId = Ctx->ParsedRep.ReportId;
            UkeKbdSubmitObservedInput(Ctx, &pkt, FALSE);

            if (Ctx->ParsedRep.ReportId == UKE_KBD_REPORT_ID_MOUSE) {
                Ctx->VhfMouseCount++;
            } else if (Ctx->ParsedRep.ReportId == UKE_KBD_REPORT_ID_CONS) {
                ULONG usage = ((ULONG)Ctx->ParsedRep.Data[1]) | ((ULONG)Ctx->ParsedRep.Data[2] << 8U);
                Ctx->VhfConsCount++;
                if (usage != 0U) {
                    Ctx->LastConsUsage = usage;
                    UkeKbdRecordConsHist(Ctx, usage);
                    if (usage == 0x006FU || usage == 0x0070U) {
                        /* Display Brightness Increment (0x6F) / Decrement (0x70) -> \DosDevices\UkeBacklight */
                        LONG delta = (usage == 0x006FU) ? 10L : -10L;
                        InterlockedAdd(&Ctx->PendingScreenBrightDelta, delta);
                        if (Ctx->LedWorkItem != NULL) {
                            WdfWorkItemEnqueue(Ctx->LedWorkItem);
                        }
                    }
                }
            }
            UkeKbdMarkDiagDirty(Ctx);
        }

    }

    if (vendorInfo.HasPogoStatus) {
        BOOLEAN nowConn = (vendorInfo.Connected != 0U);
        if (Ctx->ReplugActive) InterlockedIncrement(&Ctx->ReplugReplies);
        if (nowConn) {
            InterlockedExchange64(&Ctx->DetachedSince, 0);
        } else {
            InterlockedCompareExchange64(&Ctx->DetachedSince, (LONG64)KeQueryInterruptTime(), 0);
        }
        if (InterlockedCompareExchange(&Ctx->ProbeOutstanding, 0, 0) != 0 &&
            InterlockedCompareExchange64(&Ctx->LastProbeSentTick, 0, 0) != 0 &&
            InterlockedCompareExchange(&Ctx->ProbeStatusSeen, 1, 0) == 0) {
            InterlockedIncrement(&Ctx->ProbeStatusCount);
            UkeKbdMarkDiagDirty(Ctx);
        }
        if ((ULONG)vendorInfo.PogoRawStatus != Ctx->LastPogoRawStatus) {
            /* If the keyboard was previously authenticated (bit 2) and explicitly dropped it, re-auth once. */
            if (nowConn && Ctx->LastConnected &&
                (Ctx->LastPogoRawStatus & 0x04U) != 0U &&
                (vendorInfo.PogoRawStatus & 0x04U) == 0U &&
                InterlockedCompareExchange(&Ctx->AuthCompleted, 0, 1) != 0) {
                InterlockedExchange(&Ctx->AuthRetryCount, 0);
                InterlockedExchange(&Ctx->AuthPending, 1);
            }
            Ctx->LastPogoRawStatus = (ULONG)vendorInfo.PogoRawStatus;
            UkeKbdMarkDiagDirty(Ctx);
        }
        /*
         * Only re-run host activation on a real Disconnected -> Connected pogo hotplug transition.
         * Authenticated Pad 7 firmware reports PogoRawStatus=0x27 (Connected=1, PogoOk=1, Auth=1, Power=1).
         */
        if (!nowConn) {
            InterlockedExchange(&Ctx->AuthCompleted, 0);
            InterlockedExchange(&Ctx->AuthRetryCount, 0);
            UkeKbdReleaseLostInput(Ctx);
        } else if (!Ctx->LastConnected &&
            InterlockedCompareExchange(&Ctx->HostInitDone, 0, 0) != 0 &&
            !Ctx->InHostInit) {
            InterlockedExchange(&Ctx->AuthCompleted, 0);
            InterlockedExchange(&Ctx->AuthRetryCount, 0);
            InterlockedExchange(&Ctx->NeedReactivate, 1);
        }
        BOOLEAN newAttach = nowConn && !Ctx->LastConnected;
        if (!nowConn || newAttach) {
            UkeKbdClearIdleState(Ctx);
            InterlockedExchange64(&Ctx->LastLinkActivityTick, (LONG64)KeQueryInterruptTime());
        } else if ((vendorInfo.PogoRawStatus & 0x04U) != 0U) {
            InterlockedExchange64(&Ctx->IdleAuthLostSince, 0);
        }
        Ctx->LastConnected = nowConn;
        InterlockedExchange(&Ctx->PogoConnected, nowConn ? 1L : 0L);
        UkeKbdArmIrqGuard(Ctx, newAttach, FALSE);
        UkeKbdScheduleSlateSync(Ctx, FALSE);
    }
    if (vendorInfo.HasLedAck) {
        Ctx->LedAckCount++;
        InterlockedExchange(&Ctx->LedAcked, 1);
        UkeKbdMarkDiagDirty(Ctx);
    }
    if (vendorInfo.HasHallStatus) {
        UkeKbdWriteParamDword(L"HallNear", (ULONG)vendorInfo.HallNear);
        InterlockedExchange(&Ctx->HallNearState, (vendorInfo.HallNear != 0U) ? 1L : 0L);
        if (InterlockedCompareExchange(&Ctx->SlateDesired, -1L, -1L) >= 0L) {
            UkeKbdScheduleSlateSync(Ctx, FALSE);
        }
    }
    if (vendorInfo.HasFwVersion) {
        UkeKbdWriteParamDword(L"FwVersionHdr", (ULONG)vendorInfo.FwVersionHdr);
    }
    if (vendorInfo.HasKbdVersion) {
        if (InterlockedCompareExchange(&Ctx->ProbeOutstanding, 0, 0) != 0 &&
            InterlockedCompareExchange64(&Ctx->LastProbeSentTick, 0, 0) != 0 &&
            InterlockedCompareExchange(&Ctx->ProbeKbdVerSeen, 1, 0) == 0) {
            InterlockedIncrement(&Ctx->ProbeKbdVerCount);
            UkeKbdMarkDiagDirty(Ctx);
        }
        UkeKbdWriteParamDword(L"KbdVersion", (ULONG)vendorInfo.KbdVersion);
        UkeKbdWriteParamDword(L"TpVersion", (ULONG)vendorInfo.TpVersion);
    }
    if (vendorInfo.AuthStartRsp.Valid != 0U) {
        Ctx->AuthStartRsp = vendorInfo.AuthStartRsp;
    }
    if (vendorInfo.AuthStep3Rsp.Valid != 0U) {
        Ctx->AuthStep3Rsp = vendorInfo.AuthStep3Rsp;
    }
    if (vendorInfo.HasStep5Reply != 0U) {
        Ctx->LastAuthStep5Reply = (ULONG)vendorInfo.Step5Status | 0x100U;
        UkeKbdMarkDiagDirty(Ctx);
    }
    if (vendorInfo.HasAuthRequest != 0U) {
        InterlockedIncrement(&Ctx->AuthRequestCount);
        /* 0x38 0x80 0x28 also arrives as routine keepalive; only trigger auth if not yet authenticated. */
        if (InterlockedCompareExchange(&Ctx->AuthCompleted, 0, 0) == 0) {
            InterlockedExchange(&Ctx->AuthPending, 1);
        }
        UkeKbdMarkDiagDirty(Ctx);
    }
    if (vendorInfo.HasReauthRequest != 0U) {
        /*
         * The MCU explicitly asks for a new MiAuth handshake (0x24: 0x64 REAUTH / 0x01 INIT).
         * This is not a keepalive: re-authenticate even when the driver still believes it is
         * authenticated, otherwise the keyboard stays dead after Modern Standby / DRIPS idle.
         */
        InterlockedIncrement(&Ctx->ReauthRequestCount);
        Ctx->LastReauthRequestVal = (ULONG)vendorInfo.ReauthRequestVal;
        InterlockedExchange(&Ctx->AuthCompleted, 0);
        InterlockedExchange(&Ctx->AuthRetryCount, 0);
        InterlockedExchange(&Ctx->AuthPending, 1);
        UkeKbdMarkDiagDirty(Ctx);
    }

    if (parsedReports > 0U) {
        InterlockedExchange(&Ctx->NonHidBurstStreak, 0);
        Ctx->PowerCyclesSinceInput = 0U;
    } else if (validHdr && !vendorInfo.HasPogoStatus && !vendorInfo.HasLedAck &&
               !vendorInfo.HasHallStatus && !vendorInfo.HasFwVersion &&
               !vendorInfo.HasKbdVersion && !vendorInfo.HasAuthRequest &&
               !vendorInfo.HasReauthRequest &&
               !vendorInfo.HasStep5Reply && !vendorInfo.HasVendorHeartbeat &&
               !vendorInfo.AuthStartRsp.Valid && !vendorInfo.AuthStep3Rsp.Valid) {
        /* Pure telemetry for unrecognized valid 0x57 frames (e.g. 0x38 0x80 0x28 vendor acks). */
        InterlockedIncrement(&Ctx->NonHidBurstStreak);
        InterlockedIncrement(&Ctx->NoHidFrameCount);
        Ctx->LastNoHidDw0 = ((ULONG)Ctx->RawReadBuf[0]) |
                            ((ULONG)Ctx->RawReadBuf[1] << 8U) |
                            ((ULONG)Ctx->RawReadBuf[2] << 16U) |
                            ((ULONG)Ctx->RawReadBuf[3] << 24U);
        Ctx->LastNoHidDw1 = ((ULONG)Ctx->RawReadBuf[4]) |
                            ((ULONG)Ctx->RawReadBuf[5] << 8U) |
                            ((ULONG)Ctx->RawReadBuf[6] << 16U) |
                            ((ULONG)Ctx->RawReadBuf[7] << 24U);
        Ctx->LastNoHidDw2 = ((ULONG)Ctx->RawReadBuf[8]) |
                            ((ULONG)Ctx->RawReadBuf[9] << 8U) |
                            ((ULONG)Ctx->RawReadBuf[10] << 16U) |
                            ((ULONG)Ctx->RawReadBuf[11] << 24U);
        Ctx->LastNoHidDw3 = ((ULONG)Ctx->RawReadBuf[12]) |
                            ((ULONG)Ctx->RawReadBuf[13] << 8U) |
                            ((ULONG)Ctx->RawReadBuf[14] << 16U) |
                            ((ULONG)Ctx->RawReadBuf[15] << 24U);
        UkeKbdMarkDiagDirty(Ctx);
    }

    /*
     * Recording a valid 0x57 frame here only lets UkeKbdRunHealthProbe skip its
     * confirming read. Only an A2 status confirms transport liveness, and only
     * a new VHF report counts as input progress.
     */
    if (validHdr) {
        InterlockedExchange(&Ctx->ProbeReplySeen, 1);
        /* Any valid frame proves the MCU link is alive: keep the idle/DRIPS gate closed. */
        InterlockedExchange64(&Ctx->LastLinkActivityTick, (LONG64)KeQueryInterruptTime());
    }

    /*
     * Preserve baseline v1.0.0.6 semantics for ordinary invalid frames: the
     * first post-D0 read on this platform is a 0x57 00 00 00 status frame that
     * fails header validation, and activation must still run on it. Only a
     * 0x5C ROM-bootloader frame gets a distinct status so callers know not to
     * set HostInitDone or consume the one-shot version query.
     */
    if (bootloaderFrame) {
        return UKE_KBD_STATUS_BOOTLOADER_FRAME;
    }

    return STATUS_SUCCESS;
}

/*
 * Clear the passive-level probe handoff and its telemetry mirrors after any
 * activation. The input-stall engine itself is owned by the 1 Hz timer (it is
 * reset on D0 entry and whenever host init or the pogo link is down), so this
 * never writes UKE_KBD_CTX::Health from the work item.
 */
static VOID UkeKbdResetHealthProbeState(_In_ PUKE_KBD_CTX Ctx)
{
    InterlockedExchange(&Ctx->HealthStallTicks, 0);
    InterlockedExchange(&Ctx->InputStallTicks, 0);
    InterlockedExchange(&Ctx->ProbeFailStreak, 0);
    InterlockedExchange(&Ctx->ProbePending, 0);
    InterlockedExchange(&Ctx->ProbeOutstanding, 0);
    InterlockedExchange(&Ctx->ProbeReplySeen, 0);
    InterlockedExchange(&Ctx->ProbeStatusSeen, 0);
    InterlockedExchange(&Ctx->ProbeKbdVerSeen, 0);
    InterlockedExchange64(&Ctx->LastProbeSentTick, 0);
}

static VOID UkeKbdSleepMs(_In_ ULONG Millis);
static VOID UkeKbdQueryFirmwareVersion(_In_ PUKE_KBD_CTX Ctx);
static VOID UkeKbdTryBootloaderFirmwareUpload(_In_ PUKE_KBD_CTX Ctx);
static NTSTATUS UkeKbdSendHostCmd1(
    _In_ PUKE_KBD_CTX Ctx,
    _In_ uke_u8 Dst,
    _In_ uke_u8 Target,
    _In_ uke_u8 Cmd,
    _In_ uke_u8 Val
);

static NTSTATUS UkeKbdSendRawCmdBuf(_In_ PUKE_KBD_CTX Ctx, _In_reads_(UKE_KBD_I2C_CMD_WRITE_LEN) const uke_u8 *Buf)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    ULONG_PTR written = 0;
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL || Buf == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, (PVOID)Buf, UKE_KBD_I2C_CMD_WRITE_LEN);
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &writeDesc, NULL, &reqOpts, &written);
    return (NT_SUCCESS(status) && written != UKE_KBD_I2C_CMD_WRITE_LEN)
        ? STATUS_DEVICE_DATA_ERROR : status;
}

static NTSTATUS UkeKbdCallQteeDevAuth(
    _In_ ULONG CmdId,
    _In_reads_bytes_opt_(CopyLen) const uke_u8 *Payload,
    _In_ ULONG CopyLen,
    _In_ ULONG DeclaredLen,
    _Out_writes_bytes_to_(OutCap, *OutLen) uke_u8 *OutData,
    _In_ ULONG OutCap,
    _Out_ ULONG *OutLen,
    _Out_ INT32 *OutTaStatus
)
{
    UNICODE_STRING symName;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hQtee = NULL;
    UKE_QTEE_TA_CMD_REQ *req = NULL;
    UKE_QTEE_TA_CMD_RSP *rsp = NULL;
    NTSTATUS st;
    ULONG dlen;
    ULONG toCopy;

    *OutLen = 0U;
    *OutTaStatus = -1;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || CopyLen > UKE_KBD_DEVAUTH_DATA_MAX ||
        DeclaredLen > UKE_KBD_DEVAUTH_DATA_MAX || CopyLen > DeclaredLen) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlInitUnicodeString(&symName, UKE_QTEE_DOS_NAME_W);
    InitializeObjectAttributes(&oa, &symName, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(
        &hQtee,
        FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0U
    );
    if (!NT_SUCCESS(st) || hQtee == NULL) {
        return st;
    }

    req = (UKE_QTEE_TA_CMD_REQ *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*req), UKE_KBD_POOL_TAG);
    rsp = (UKE_QTEE_TA_CMD_RSP *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*rsp), UKE_KBD_POOL_TAG);
    if (req == NULL || rsp == NULL) {
        st = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    RtlZeroMemory(req, sizeof(*req));
    RtlZeroMemory(rsp, sizeof(*rsp));
    RtlCopyMemory(req->AppName, "devauth", 8U);
    req->ReqLen = UKE_KBD_DEVAUTH_BUF_BYTES;
    req->RspCap = UKE_KBD_DEVAUTH_BUF_BYTES;
    /* DevAuth QSEECom frame: [0]=version(1), [4]=cmdId, [8]=data_len, [12..]=payload */
    req->ReqData[0]  = 1U;
    req->ReqData[4]  = (uke_u8)(CmdId & 0xFFU);
    req->ReqData[5]  = (uke_u8)((CmdId >> 8U) & 0xFFU);
    req->ReqData[6]  = (uke_u8)((CmdId >> 16U) & 0xFFU);
    req->ReqData[7]  = (uke_u8)((CmdId >> 24U) & 0xFFU);
    req->ReqData[8]  = (uke_u8)(DeclaredLen & 0xFFU);
    req->ReqData[9]  = (uke_u8)((DeclaredLen >> 8U) & 0xFFU);
    req->ReqData[10] = (uke_u8)((DeclaredLen >> 16U) & 0xFFU);
    req->ReqData[11] = (uke_u8)((DeclaredLen >> 24U) & 0xFFU);
    if (CopyLen > 0U && Payload != NULL) {
        RtlCopyMemory(req->ReqData + 12U, Payload, CopyLen);
    }

    st = ZwDeviceIoControlFile(
        hQtee, NULL, NULL, NULL, &iosb,
        IOCTL_UKE_QTEE_SEND_TA_CMD,
        req, sizeof(*req),
        rsp, sizeof(*rsp)
    );
    if (!NT_SUCCESS(st)) {
        goto Cleanup;
    }
    if (rsp->TzResult != 0 || rsp->RspLen < 8U) {
        *OutTaStatus = rsp->TzResult;
        st = STATUS_UNSUCCESSFUL;
        goto Cleanup;
    }

    *OutTaStatus = (INT32)(((ULONG)rsp->RspData[0]) |
                           ((ULONG)rsp->RspData[1] << 8U) |
                           ((ULONG)rsp->RspData[2] << 16U) |
                           ((ULONG)rsp->RspData[3] << 24U));
    dlen = ((ULONG)rsp->RspData[4]) |
           ((ULONG)rsp->RspData[5] << 8U) |
           ((ULONG)rsp->RspData[6] << 16U) |
           ((ULONG)rsp->RspData[7] << 24U);
    if (*OutTaStatus != 0 || dlen > UKE_KBD_DEVAUTH_DATA_MAX || (8U + dlen) > rsp->RspLen) {
        st = STATUS_UNSUCCESSFUL;
        goto Cleanup;
    }
    toCopy = (dlen < OutCap) ? dlen : OutCap;
    if (toCopy > 0U && OutData != NULL) {
        RtlCopyMemory(OutData, rsp->RspData + 8U, toCopy);
    }
    *OutLen = dlen;
    st = STATUS_SUCCESS;

Cleanup:
    if (req != NULL) { ExFreePoolWithTag(req, UKE_KBD_POOL_TAG); }
    if (rsp != NULL) { ExFreePoolWithTag(rsp, UKE_KBD_POOL_TAG); }
    if (hQtee != NULL) { ZwClose(hQtee); }
    return st;
}

/*
 * Clean-room 5-step Pogo keyboard mutual authentication executed under ReadLock
 * at PASSIVE_LEVEL. Calls standalone uke_qtee (\DosDevices\UkeQtee) for DevAuth
 * TA challenge (0x2008) and offline token (0x2020) generation.
 */
static VOID UkeKbdRunMutualAuth(_In_ PUKE_KBD_CTX Ctx)
{
    static const char kHex[] = "0123456789abcdef";
    ULONGLONG now;
    LONG64 lastTick;
    NTSTATUS st;
    INT32 taSt = 0;
    ULONG outLen = 0U;
    ULONG poll;
    uke_u8 chalArg[16];
    uke_u8 hostChal[16];
    uke_u8 tokIn[56];
    uke_u8 hostTok[16];
    uke_u8 keyMeta[4];
    ULONG i;

    if (Ctx->SpbTarget == NULL || !Ctx->VhfStarted ||
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0 ||
        InterlockedCompareExchange(&Ctx->HostInitDone, 0, 0) == 0) {
        return;
    }

    now = KeQueryInterruptTime();
    lastTick = InterlockedCompareExchange64(&Ctx->LastAuthTick, 0, 0);
    if (lastTick != 0LL && now >= (ULONGLONG)lastTick &&
        (now - (ULONGLONG)lastTick) < UKE_KBD_AUTH_MIN_INTERVAL_100NS) {
        return;
    }
    InterlockedExchange64(&Ctx->LastAuthTick, (LONG64)now);
    InterlockedIncrement(&Ctx->AuthAttempts);

    /* Step 1: Send AUTH_START (0x31, "MIAUTH") and wait for UID + KeyMeta1 + KeyMeta2 */
    Ctx->LastAuthStep = 1U;
    RtlZeroMemory(&Ctx->AuthStartRsp, sizeof(Ctx->AuthStartRsp));
    if (!UkeKbdBuildAuthStartCmd(Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf))) {
        st = STATUS_INVALID_PARAMETER;
        goto Fail;
    }
    st = UkeKbdSendRawCmdBuf(Ctx, Ctx->CmdWriteBuf);
    if (!NT_SUCCESS(st)) {
        goto Fail;
    }
    for (poll = 0U; poll < 8U && Ctx->AuthStartRsp.Valid == 0U; ++poll) {
        UkeKbdSleepMs(25U);
        (void)UkeKbdReadAndDispatchOnce(Ctx);
    }
    if (Ctx->AuthStartRsp.Valid == 0U) {
        st = STATUS_IO_TIMEOUT;
        goto Fail;
    }
    Ctx->AuthKeyMeta1Dw = ((ULONG)Ctx->AuthStartRsp.KeyMeta1[0]) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta1[1] << 8U) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta1[2] << 16U) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta1[3] << 24U);
    Ctx->AuthKeyMeta2Dw = ((ULONG)Ctx->AuthStartRsp.KeyMeta2[0]) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta2[1] << 8U) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta2[2] << 16U) |
                          ((ULONG)Ctx->AuthStartRsp.KeyMeta2[3] << 24U);
    if (Ctx->AuthKeyMeta1Dw != 0U) {
        RtlCopyMemory(keyMeta, Ctx->AuthStartRsp.KeyMeta1, 4U);
    } else {
        RtlCopyMemory(keyMeta, Ctx->AuthStartRsp.KeyMeta2, 4U);
    }

    /* Step 2: Request 16-byte host challenge from standalone uke_qtee devauth TA (0x2008) */
    Ctx->LastAuthStep = 2U;
    RtlZeroMemory(chalArg, sizeof(chalArg));
    RtlZeroMemory(hostChal, sizeof(hostChal));
    chalArg[0] = 16U;
    st = UkeKbdCallQteeDevAuth(
        UKE_KBD_DEVAUTH_CMD_CHALLENGE_GET,
        chalArg, 16U, 16U,
        hostChal, sizeof(hostChal), &outLen, &taSt
    );
    Ctx->LastAuthTaStatus = taSt;
    if (!NT_SUCCESS(st) || outLen < 16U) {
        goto Fail;
    }

    /* Step 3: Send AUTH_STEP3 (0x32, keyMeta[4] || hostChallenge[16]) -> expect kbdToken + kbdChallenge */
    Ctx->LastAuthStep = 3U;
    RtlZeroMemory(&Ctx->AuthStep3Rsp, sizeof(Ctx->AuthStep3Rsp));
    if (!UkeKbdBuildAuthStep3Cmd(keyMeta, hostChal, Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf))) {
        st = STATUS_INVALID_PARAMETER;
        goto Fail;
    }
    st = UkeKbdSendRawCmdBuf(Ctx, Ctx->CmdWriteBuf);
    if (!NT_SUCCESS(st)) {
        goto Fail;
    }
    for (poll = 0U; poll < 8U && Ctx->AuthStep3Rsp.Valid == 0U; ++poll) {
        UkeKbdSleepMs(25U);
        (void)UkeKbdReadAndDispatchOnce(Ctx);
    }
    if (Ctx->AuthStep3Rsp.Valid == 0U) {
        st = STATUS_IO_TIMEOUT;
        goto Fail;
    }
    if (Ctx->AuthStep3Rsp.HasKbdChallenge == 0U) {
        /* Legacy 16-byte single-way auth response: no Step 4/5 required */
        Ctx->LastAuthStep = 5U;
        Ctx->LastAuthStatus = STATUS_SUCCESS;
        InterlockedExchange(&Ctx->AuthCompleted, 1);
        Ctx->LastPogoRawStatus = UkeKbdStatusAfterAuth(Ctx->LastPogoRawStatus);
        InterlockedExchange64(&Ctx->IdleAuthLostSince, 0);
        InterlockedExchange(&Ctx->AuthRetryCount, 0);
        InterlockedIncrement(&Ctx->AuthSuccessCount);
        UkeKbdMarkDiagDirty(Ctx);
        return;
    }

    /* Step 4: Compute 16-byte hostToken via standalone uke_qtee devauth TA offline key (0x2020) */
    Ctx->LastAuthStep = 4U;
    for (i = 0U; i < 16U; ++i) {
        tokIn[(i * 2U) + 0U] = (uke_u8)kHex[(Ctx->AuthStartRsp.Uid[i] >> 4U) & 0xFU];
        tokIn[(i * 2U) + 1U] = (uke_u8)kHex[Ctx->AuthStartRsp.Uid[i] & 0xFU];
    }
    for (i = 0U; i < 4U; ++i) {
        tokIn[32U + (i * 2U) + 0U] = (uke_u8)kHex[(keyMeta[i] >> 4U) & 0xFU];
        tokIn[32U + (i * 2U) + 1U] = (uke_u8)kHex[keyMeta[i] & 0xFU];
    }
    RtlCopyMemory(tokIn + 40U, Ctx->AuthStep3Rsp.KbdChallenge, 16U);
    RtlZeroMemory(hostTok, sizeof(hostTok));
    st = UkeKbdCallQteeDevAuth(
        UKE_KBD_DEVAUTH_CMD_TOKEN_OFFLINE,
        tokIn, sizeof(tokIn), UKE_KBD_DEVAUTH_DATA_MAX,
        hostTok, sizeof(hostTok), &outLen, &taSt
    );
    Ctx->LastAuthTaStatus = taSt;
    if (!NT_SUCCESS(st) || outLen < 16U) {
        goto Fail;
    }

    /* Step 5: Send AUTH_STEP5 (0x33, hostToken[16]) back to keyboard */
    Ctx->LastAuthStep = 5U;
    Ctx->LastAuthStep5Reply = 0U;
    if (!UkeKbdBuildAuthStep5Cmd(hostTok, Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf))) {
        st = STATUS_INVALID_PARAMETER;
        goto Fail;
    }
    st = UkeKbdSendRawCmdBuf(Ctx, Ctx->CmdWriteBuf);
    if (!NT_SUCCESS(st)) {
        goto Fail;
    }
    for (poll = 0U; poll < 8U && Ctx->LastAuthStep5Reply == 0U; ++poll) {
        UkeKbdSleepMs(25U);
        (void)UkeKbdReadAndDispatchOnce(Ctx);
    }
    /* Query Pogo status (0xA1 -> 0xA2) to refresh PogoRawStatus (expect 0x27 with Auth bit2=1). */
    if (NT_SUCCESS(UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0xA1U, 0x01U))) {
        UkeKbdSleepMs(25U);
        (void)UkeKbdReadAndDispatchOnce(Ctx);
        if ((Ctx->LastPogoRawStatus & 0x04U) == 0U) {
            UkeKbdSleepMs(25U);
            (void)UkeKbdReadAndDispatchOnce(Ctx);
        }
    }

    Ctx->LastAuthStatus = STATUS_SUCCESS;
    InterlockedExchange(&Ctx->AuthCompleted, 1);
    Ctx->LastPogoRawStatus = UkeKbdStatusAfterAuth(Ctx->LastPogoRawStatus);
    InterlockedExchange64(&Ctx->IdleAuthLostSince, 0);
    InterlockedExchange(&Ctx->AuthRetryCount, 0);
    InterlockedIncrement(&Ctx->AuthSuccessCount);
    UkeKbdMarkDiagDirty(Ctx);
    return;

Fail:
    Ctx->LastAuthStatus = st;
    InterlockedIncrement(&Ctx->AuthFailCount);
    InterlockedIncrement(&Ctx->AuthRetryCount);
    UkeKbdMarkDiagDirty(Ctx);
}

static NTSTATUS UkeKbdSendHostCmd1(
    _In_ PUKE_KBD_CTX Ctx,
    _In_ uke_u8 Dst,
    _In_ uke_u8 Target,
    _In_ uke_u8 Cmd,
    _In_ uke_u8 Val
)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    ULONG_PTR written = 0;
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL || !UkeKbdBuildHostCmd1(Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf), Dst, Target, Cmd, Val)) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf));
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &writeDesc, NULL, &reqOpts, &written);
    return NT_SUCCESS(status) && written != sizeof(Ctx->CmdWriteBuf)
        ? STATUS_DEVICE_DATA_ERROR : status;
}

/*
 * One lightweight health probe: the same 0xA1 MCU/pogo status query that the
 * activation sequence sends as its step 3, but without power-on, touchpad
 * enable, version queries, backlight or LED writes. Executed at PASSIVE_LEVEL
 * by EvtReadWorkItem under ReadLock.
 *
 * An A2 reply confirms transport liveness without claiming VHF input.
 * The confirming read captures late status and keeps the I2C stream drained.
 */
static VOID UkeKbdRunHealthProbe(_In_ PUKE_KBD_CTX Ctx)
{
    NTSTATUS writeSt;
    NTSTATUS readSt;
    ULONGLONG sentTick;

    writeSt = UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0xA1U, 0x01U);
    Ctx->LastProbeWriteStatus = writeSt;
    if (!NT_SUCCESS(writeSt)) {
        /*
         * The probe never reached the MCU. Do not let the watchdog charge it as
         * a failed probe: drop the outstanding mark and let the normal 5 s
         * probe rate limit re-arm one.
         */
        InterlockedExchange(&Ctx->ProbeOutstanding, 0);
        InterlockedExchange(&Ctx->ProbePending, 0);
        UkeKbdMarkDiagDirty(Ctx);
        return;
    }

    /*
     * Only a probe the SPB layer accepted on the wire counts as issued. Both
     * ProbeCount and the 5 s input window start after the write completed.
     */
    sentTick = KeQueryInterruptTime();
    InterlockedIncrement(&Ctx->ProbeCount);
    InterlockedExchange64(&Ctx->LastProbeSentTick, (LONG64)sentTick);

    UkeKbdSleepMs(20U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    Ctx->LastProbeReadStatus = readSt;

    /*
     * One confirming read for a slow A2 reply. This is still the same single
     * 0xA1 query; it only widens the passive-side capture window.
     */
    if (InterlockedCompareExchange(&Ctx->ProbeReplySeen, 0, 0) == 0) {
        UkeKbdSleepMs(20U);
        readSt = UkeKbdReadAndDispatchOnce(Ctx);
        Ctx->LastProbeReadStatus = readSt;
    }

    /* Also ping the keyboard-side MCU (0x30/0x38/0x01=0x00) to record real accessory liveness. */
    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) != 0 &&
        NT_SUCCESS(UkeKbdSendHostCmd1(Ctx, 0x30U, 0x38U, 0x01U, 0x00U))) {
        UkeKbdSleepMs(20U);
        (void)UkeKbdReadAndDispatchOnce(Ctx);
    }

    UkeKbdMarkDiagDirty(Ctx);
}

static VOID UkeKbdActivateKeyboardAndTouchpad(_In_ PUKE_KBD_CTX Ctx)
{
    NTSTATUS st;
    NTSTATUS readSt;
    BOOLEAN completed = FALSE;

    if (Ctx->SpbTarget == NULL || !Ctx->VhfStarted ||
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    if (InterlockedCompareExchange(&Ctx->HostInitDone, 0, 0) != 0) {
        UkeKbdReleaseLostInput(Ctx);
        Ctx->ReactivateCount++;
        UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_REACTIVATION, STATUS_SUCCESS);
    }
    Ctx->InHostInit = TRUE;

    /* 1. Screen ON / Set keyboard power on (0x25 = 0x01) */
    st = UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0x25U, 0x01U);
    UkeKbdWriteParamDword(L"PowerOnWriteSt", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        goto HostInitEnd;
    }
    UkeKbdSleepMs(30U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    if (!NT_SUCCESS(readSt)) {
        goto HostInitEnd;
    }

    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        goto HostInitEnd;
    }

    /* 2. Enable Precision Touchpad HID reporting (0x21 = 0x01) */
    st = UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0x21U, 0x01U);
    UkeKbdWriteParamDword(L"TpEnableWriteSt", (ULONG)st);
    if (!NT_SUCCESS(st)) {
        goto HostInitEnd;
    }
    UkeKbdSleepMs(20U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    if (!NT_SUCCESS(readSt)) {
        goto HostInitEnd;
    }

    /* 3. Query MCU / Pogo status (0xA1 = 0x01 -> expects A2 reply). The health
     *    watchdog sends this same query on its own, without re-activation. */
    st = UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0xA1U, 0x01U);
    UkeKbdWriteParamDword(L"StatusQueryWriteSt", (ULONG)st);
    UkeKbdSleepMs(20U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    if (readSt == UKE_KBD_STATUS_BOOTLOADER_FRAME) {
        goto HostInitEnd;
    }

    /* 4. Query Keyboard & Touchpad firmware versions (dst=0x30, target=0x38, cmd=0x01, val=0x00) */
    st = UkeKbdSendHostCmd1(Ctx, 0x30U, 0x38U, 0x01U, 0x00U);
    UkeKbdWriteParamDword(L"KbdVerQueryWriteSt", (ULONG)st);
    UkeKbdSleepMs(20U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    if (readSt == UKE_KBD_STATUS_BOOTLOADER_FRAME) {
        goto HostInitEnd;
    }

    /* 5. Set keyboard backlight level (default 60% = 0x3C on initial boot; preserve on reattach) */
    st = UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, 0x23U, Ctx->BacklightLevel);
    UkeKbdWriteParamDword(L"BacklightWriteSt", (ULONG)st);
    UkeKbdSleepMs(15U);
    readSt = UkeKbdReadAndDispatchOnce(Ctx);
    if (readSt == UKE_KBD_STATUS_BOOTLOADER_FRAME) {
        goto HostInitEnd;
    }

    /* 6. Sync Caps Lock LED preserving DesiredCapsLed (0x2E = 0xFD ON / 0xFC OFF) */
    {
        LONG pend = InterlockedExchange(&Ctx->PendingLedState, -1L);
        LONG desired = (pend >= 0L) ? pend : InterlockedCompareExchange(&Ctx->DesiredCapsLed, 0, 0);
        uke_u8 ledVal = (desired != 0L) ? UKE_KBD_CAPS_LED_ON : UKE_KBD_CAPS_LED_OFF;
        (void)UkeKbdSendHostCmd1(Ctx, 0x31U, 0x38U, UKE_KBD_CAPS_LED_CMD, ledVal);
        Ctx->LastLedCapsOn = (ULONG)(desired != 0L ? 1U : 0U);
        UkeKbdMarkDiagDirty(Ctx);
    }

    completed = TRUE;
HostInitEnd:
    Ctx->InHostInit = FALSE;
    if (completed && InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) != 0) {
        /* Preserve the last Pogo report, including detach during init. */
        InterlockedExchange(&Ctx->HostInitDone, 1);
        /*
         * Consume the one-shot version query only now that activation actually
         * completed. A successful activation also clears the bootloader-abort
         * retry bookkeeping regardless of which path ran it.
         */
        InterlockedExchange(&Ctx->VersionQueried, 1);
        InterlockedExchange(&Ctx->ActivationRetryPending, 0);
        InterlockedExchange(&Ctx->ActivationRetryCount, 0);
        InterlockedExchange64(&Ctx->LastActivationRetryTick, 0);
        UkeKbdWriteParamDword(L"HostInitDone", 1U);
        UkeKbdResetHealthProbeState(Ctx);
        InterlockedExchange(&Ctx->AuthCompleted, 0);
        InterlockedExchange(&Ctx->AuthRetryCount, 0);
        InterlockedExchange(&Ctx->AuthPending, 1);
    } else {
        /* Retry required SPB transactions or a ROM reply while still in D0. */
        InterlockedExchange(&Ctx->HostInitDone, 0);
        UkeKbdWriteParamDword(L"HostInitDone", 0U);
        InterlockedExchange(&Ctx->VersionQueried, 0);
        InterlockedExchange(&Ctx->ActivationRetryPending,
                            InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0));
        InterlockedIncrement(&Ctx->ActivationAbortCount);
        UkeKbdMarkDiagDirty(Ctx);
        UkeKbdResetHealthProbeState(Ctx);
    }
}

static VOID UkeKbdQueryFirmwareVersion(_In_ PUKE_KBD_CTX Ctx)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    ULONG_PTR written = 0;
    LARGE_INTEGER delay;
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL || !Ctx->VhfStarted ||
        InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    UkeKbdBuildVersionQueryCmd(Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, Ctx->CmdWriteBuf, sizeof(Ctx->CmdWriteBuf));
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &writeDesc, NULL, &reqOpts, &written);
    UkeKbdWriteParamDword(L"VerWriteStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        return;
    }

    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    delay.QuadPart = -20000LL; /* 2 ms per Nanosic_i2c_read_version */
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
    status = UkeKbdReadAndDispatchOnce(Ctx);
    UkeKbdWriteParamDword(L"VerReadStatus", (ULONG)status);
}

static VOID UkeKbdSleepMs(_In_ ULONG Millis)
{
    LARGE_INTEGER delay;
    if (Millis == 0U) {
        return;
    }
    delay.QuadPart = -((LONGLONG)Millis * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

static NTSTATUS UkeKbdBootWriteRaw(_In_ PUKE_KBD_CTX Ctx, _In_reads_(Len) const uke_u8 *Buf, _In_ ULONG Len)
{
    WDF_MEMORY_DESCRIPTOR writeDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    ULONG_PTR written = 0;
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL || Buf == NULL || Len == 0U) {
        return STATUS_INVALID_PARAMETER;
    }
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&writeDesc, (PVOID)Buf, Len);
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendWriteSynchronously(Ctx->SpbTarget, NULL, &writeDesc, NULL, &reqOpts, &written);
    UkeKbdSleepMs(3U);
    return status;
}

static NTSTATUS UkeKbdBootWriteCmd1(_In_ PUKE_KBD_CTX Ctx, _In_ uke_u8 Cmd)
{
    uke_u8 wire[2];
    wire[0] = UKE_KBD_BOOT_I2C_PREFIX;
    wire[1] = Cmd;
    return UkeKbdBootWriteRaw(Ctx, wire, sizeof(wire));
}

static NTSTATUS UkeKbdBootRead1(_In_ PUKE_KBD_CTX Ctx, _Out_ uke_u8 *OutByte)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) seq;
    WDF_MEMORY_DESCRIPTOR inDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR prefix = UKE_KBD_BOOT_I2C_PREFIX;
    UCHAR rx = 0U;
    ULONG_PTR done = 0;
    NTSTATUS status;

    *OutByte = 0U;
    if (Ctx->SpbTarget == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }
    SPB_TRANSFER_LIST_INIT(&seq.List, 2);
    seq.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionToDevice, 0, &prefix, sizeof(prefix));
    seq.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(SpbTransferDirectionFromDevice, 0, &rx, sizeof(rx));

    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&inDesc, &seq, sizeof(seq));
    UkeKbdInitTimeoutOpts(&reqOpts);
    status = WdfIoTargetSendIoctlSynchronously(Ctx->SpbTarget, NULL, IOCTL_SPB_EXECUTE_SEQUENCE, &inDesc, NULL, &reqOpts, &done);
    if (NT_SUCCESS(status)) {
        *OutByte = rx;
    }
    return status;
}

static NTSTATUS UkeKbdLoadFirmwareFile(
    _In_ PCWSTR Path,
    _Outptr_result_bytebuffer_(*OutLen) uke_u8 **OutBuf,
    _Out_ ULONG *OutLen
)
{
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    FILE_STANDARD_INFORMATION fsi;
    uke_u8 *buf = NULL;
    ULONG fileLen;
    NTSTATUS status;

    *OutBuf = NULL;
    *OutLen = 0U;

    RtlInitUnicodeString(&uPath, Path);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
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
        0
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    RtlZeroMemory(&fsi, sizeof(fsi));
    status = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(status) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (256LL * 1024LL)) {
        ZwClose(hFile);
        return NT_SUCCESS(status) ? STATUS_INVALID_IMAGE_FORMAT : status;
    }

    fileLen = (ULONG)fsi.EndOfFile.QuadPart;
    buf = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, fileLen, UKE_KBD_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, fileLen, NULL, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(status) || iosb.Information < fileLen) {
        ExFreePoolWithTag(buf, UKE_KBD_POOL_TAG);
        return NT_SUCCESS(status) ? STATUS_END_OF_FILE : status;
    }

    *OutBuf = buf;
    *OutLen = fileLen;
    return STATUS_SUCCESS;
}

static VOID UkeKbdTryBootloaderFirmwareUpload(_In_ PUKE_KBD_CTX Ctx)
{
    static const WCHAR kFwPath[] = L"\\SystemRoot\\System32\\drivers\\uke_nanosic_fw.bin";
    uke_u8 bootId = 0U;
    uke_u8 bootSt = 0U;
    uke_u8 *fwBuf = NULL;
    ULONG fwLen = 0U;
    const uke_u8 *imgSlice = NULL;
    uke_u32 binLen = 0U;
    uke_u32 off = 0U;
    ULONG chunksSent = 0U;
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL || InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }

    InterlockedExchange(&Ctx->FwUploadDoneFlag, 0);
    InterlockedExchange(&Ctx->FwBootloaderDetected, 0);

    /* Probe Nanosic 803 ROM bootloader ID (0x5C, 0x04 -> expect 0xC8). */
    status = UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_READ_ID);
    if (NT_SUCCESS(status)) {
        status = UkeKbdBootRead1(Ctx, &bootId);
    }
    UkeKbdWriteParamDword(L"BootIdStatus", (ULONG)status);
    UkeKbdWriteParamDword(L"BootId", (ULONG)bootId);
    if (!NT_SUCCESS(status) || bootId != UKE_KBD_BOOT_EXPECTED_ID) {
        UkeKbdWriteParamDword(L"FwUploadDone", 0U);
        return;
    }
    InterlockedExchange(&Ctx->FwBootloaderDetected, 1);

    status = UkeKbdLoadFirmwareFile(kFwPath, &fwBuf, &fwLen);
    UkeKbdWriteParamDword(L"FwFileStatus", (ULONG)status);
    UkeKbdWriteParamDword(L"FwFileBytes", fwLen);
    if (!NT_SUCCESS(status) || fwBuf == NULL) {
        return;
    }

    if (!UkeKbdValidateFwImage(fwBuf, fwLen, &imgSlice, &binLen)) {
        UkeKbdWriteParamDword(L"FwValidateOk", 0U);
        ExFreePoolWithTag(fwBuf, UKE_KBD_POOL_TAG);
        return;
    }
    UkeKbdWriteParamDword(L"FwValidateOk", 1U);
    UkeKbdWriteParamDword(L"FwBinBytes", binLen);

    /* Read pre-header status (0x05). */
    if (NT_SUCCESS(UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_STATUS)) &&
        NT_SUCCESS(UkeKbdBootRead1(Ctx, &bootSt))) {
        UkeKbdWriteParamDword(L"BootStatusPre", (ULONG)bootSt);
    }

    /* Send 66-byte header command (0x5C + 0x06 + header + checksums). */
    if (!UkeKbdBuildBootHeaderPkt(imgSlice, binLen, Ctx->BootPktBuf, sizeof(Ctx->BootPktBuf))) {
        ExFreePoolWithTag(fwBuf, UKE_KBD_POOL_TAG);
        return;
    }
    status = UkeKbdBootWriteRaw(Ctx, Ctx->BootPktBuf, UKE_KBD_BOOT_HDR_I2C_LEN);
    UkeKbdWriteParamDword(L"FwHeaderStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(fwBuf, UKE_KBD_POOL_TAG);
        return;
    }

    if (NT_SUCCESS(UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_STATUS)) &&
        NT_SUCCESS(UkeKbdBootRead1(Ctx, &bootSt))) {
        UkeKbdWriteParamDword(L"BootStatusPostHdr", (ULONG)bootSt);
    }

    /* Stream firmware payload in 513-byte I2C packets (0x5C + 0x07 + BE32 off + BE32 len + <=503B data). */
    while (off < binLen) {
        uke_u32 chunkLen = 0U;
        if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
            status = STATUS_CANCELLED;
            break;
        }
        if (!UkeKbdBuildBootDataPkt(
                imgSlice + UKE_KBD_FW_HDR_LEN,
                binLen,
                off,
                Ctx->BootPktBuf,
                sizeof(Ctx->BootPktBuf),
                &chunkLen)) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        status = UkeKbdBootWriteRaw(Ctx, Ctx->BootPktBuf, UKE_KBD_BOOT_DATA_I2C_LEN);
        if (!NT_SUCCESS(status)) {
            break;
        }
        off += chunkLen;
        chunksSent++;
    }
    UkeKbdWriteParamDword(L"FwBinStatus", (ULONG)status);
    UkeKbdWriteParamDword(L"FwChunksSent", chunksSent);
    ExFreePoolWithTag(fwBuf, UKE_KBD_POOL_TAG);
    if (!NT_SUCCESS(status)) {
        return;
    }

    /* Finish (0x08) -> read status (0x05) -> Start application firmware (0x09). */
    status = UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_FINISH);
    if (NT_SUCCESS(status)) {
        if (NT_SUCCESS(UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_STATUS)) &&
            NT_SUCCESS(UkeKbdBootRead1(Ctx, &bootSt))) {
            UkeKbdWriteParamDword(L"BootStatusPostBin", (ULONG)bootSt);
        }
        status = UkeKbdBootWriteCmd1(Ctx, UKE_KBD_BOOT_CMD_START);
    }
    UkeKbdWriteParamDword(L"FwStartStatus", (ULONG)status);
    if (NT_SUCCESS(status)) {
        UkeKbdSleepMs(120U);
        UkeKbdSampleGpioStatusPin(Ctx);
        UkeKbdWriteParamDword(L"FwUploadDone", 1U);
        InterlockedExchange(&Ctx->FwUploadDoneFlag, 1);
        /* The rebooted MCU runs application firmware: activation must re-run. */
        InterlockedExchange(&Ctx->FwActivationPending, 1);
    }
}

/*
 * One bootloader upload attempt. If the MCU answered as a bootloader but the
 * upload did not complete, re-arm the pending flag so the 1 Hz pump can retry
 * after the 30 s rate limit. If it is not in bootloader mode, clear the retry:
 * a later 0x5C frame will arm it again.
 */
static BOOLEAN UkeKbdRunBootloaderUploadAttempt(_In_ PUKE_KBD_CTX Ctx)
{
    UkeKbdTryBootloaderFirmwareUpload(Ctx);
    if (InterlockedCompareExchange(&Ctx->FwUploadDoneFlag, 0, 0) == 0 &&
        InterlockedCompareExchange(&Ctx->FwBootloaderDetected, 0, 0) != 0) {
        InterlockedExchange(&Ctx->BootloaderRetryPending, 1);
        return FALSE;
    }
    return TRUE;
}

/*
 * Re-run the ROM-bootloader firmware upload at most once per 30 s. The pending
 * flag is set by UkeKbdReadAndDispatchOnce when a 0x5C frame is seen; the actual
 * upload stays on the passive-level ReadWorkItem path (same as the one-shot
 * per-D0Entry attempt) and is serialized by FwRetryInProgress.
 */
static BOOLEAN UkeKbdMaybeRetryBootloaderUpload(_In_ PUKE_KBD_CTX Ctx)
{
    ULONGLONG now;
    LONG64 last;
    BOOLEAN noRetryNeeded;

    if (InterlockedCompareExchange(&Ctx->BootloaderRetryPending, 0, 0) == 0) {
        return TRUE;
    }

    now = KeQueryInterruptTime();
    last = InterlockedCompareExchange64(&Ctx->LastFwRetryTick, 0, 0);
    if (last != 0 && (now - (ULONGLONG)last) < UKE_KBD_FW_RETRY_INTERVAL_100NS) {
        return FALSE;
    }

    if (InterlockedCompareExchange(&Ctx->FwRetryInProgress, 1, 0) != 0) {
        return FALSE;
    }

    InterlockedExchange64(&Ctx->LastFwRetryTick, (LONG64)now);
    InterlockedIncrement(&Ctx->FwRetryAttemptCount);
    InterlockedExchange(&Ctx->BootloaderRetryPending, 0);
    noRetryNeeded = UkeKbdRunBootloaderUploadAttempt(Ctx);
    InterlockedExchange(&Ctx->FwRetryInProgress, 0);
    return noRetryNeeded;
}

static VOID UkeKbdWorkItemEnter(_In_ PUKE_KBD_CTX Ctx)
{
    InterlockedIncrement(&Ctx->WorkItemsRunning);
}

static VOID UkeKbdWorkItemExit(_In_ PUKE_KBD_CTX Ctx)
{
    if (InterlockedDecrement(&Ctx->WorkItemsRunning) == 0) {
        KeSetEvent(&Ctx->WorkItemsIdleEvent, IO_NO_INCREMENT, FALSE);
    }
}

static BOOLEAN UkeKbdAcquireReadLock(_In_ PUKE_KBD_CTX Ctx)
{
    LARGE_INTEGER timeout;
    NTSTATUS status;

    if (Ctx->ReadLock == NULL) {
        return TRUE;
    }

    /* Relative 2 s timeout: a work item must never wait on ReadLock forever. */
    timeout.QuadPart = -((LONGLONG)UKE_KBD_READ_LOCK_TIMEOUT_MS * 10000LL);
    status = WdfWaitLockAcquire(Ctx->ReadLock, &timeout.QuadPart);
    /* STATUS_TIMEOUT (0x102) is success-severity: compare against STATUS_SUCCESS. */
    if (status != STATUS_SUCCESS) {
        InterlockedIncrement(&Ctx->ReadLockTimeoutCount);
        UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_READLOCK_TIMEOUT, status);
        return FALSE;
    }
    return TRUE;
}

/*
 * Bounded replacement for WdfWorkItemFlush (which has no timeout). The work
 * items increment WorkItemsRunning before touching any device resource and
 * decrement it on every exit path, signalling WorkItemsIdleEvent at zero.
 * DeviceReady is cleared first, so a late work item returns immediately.
 */
static BOOLEAN UkeKbdWaitForWorkItems(_In_ PUKE_KBD_CTX Ctx)
{
    LARGE_INTEGER timeout;
    const ULONGLONG deadline = KeQueryInterruptTime() + UKE_KBD_WORKITEM_FLUSH_TIMEOUT_MS * 10000ULL;
    NTSTATUS status;

    for (;;) {
        ULONGLONG now;
        KeResetEvent(&Ctx->WorkItemsIdleEvent);
        if (InterlockedCompareExchange(&Ctx->WorkItemsRunning, 0, 0) == 0) {
            return TRUE;
        }
        now = KeQueryInterruptTime();
        if (now >= deadline) {
            status = STATUS_TIMEOUT;
            break;
        }
        timeout.QuadPart = -(LONGLONG)(deadline - now);
        status = KeWaitForSingleObject(&Ctx->WorkItemsIdleEvent, Executive, KernelMode, FALSE, &timeout);
        if (status != STATUS_SUCCESS) {
            break;
        }
        /* Another worker can enter between the last decrement and its signal. */
    }
    UkeKbdWriteParamDword(L"WorkItemFlushTimeout", 1U);
    UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_FLUSH_TIMEOUT, status);
    return FALSE;
}

static VOID UkeKbdRunPendingReactivation(_In_ PUKE_KBD_CTX Ctx)
{
    LONG request;

    if (InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) == 0) {
        return;
    }
    /* Non-destructive software release for stuck held input (never resets or power-cycles MCU). */
    if (InterlockedExchange(&Ctx->ReleaseLostInputPending, 0) != 0 &&
        InterlockedCompareExchange(&Ctx->HeldInputMask, 0, 0) != 0) {
        UkeKbdReleaseLostInput(Ctx);
    }
    request = InterlockedExchange(&Ctx->NeedReactivate, 0);
    if (request == 0) {
        return;
    }
    /* Genuine Pogo hotplug and gated idle/DRIPS recovery both re-run activation. */
    UkeKbdActivateKeyboardAndTouchpad(Ctx);
}

static BOOLEAN UkeKbdReplugReady(PUKE_KBD_CTX ctx, ULONGLONG now)
{
    return (BOOLEAN)UkeKbdReplugDue(now, (ULONGLONG)InterlockedCompareExchange64(&ctx->DetachedSince, 0, 0),
        (ULONGLONG)InterlockedCompareExchange64(&ctx->LastReplug, 0, 0),
        ctx->DeviceReady && ctx->HostInitDone && !ctx->FwRetryInProgress && !ctx->BootloaderRetryPending &&
        !ctx->FwActivationPending, ctx->PogoConnected, ctx->TabletHallActive);
}

static VOID EvtReadWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfWorkItemGetParentObject(WorkItem));
    ULONG iter;
    BOOLEAN requeue = FALSE;
    BOOLEAN idleResetStarted = FALSE;

    UkeKbdWorkItemEnter(ctx);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        goto Done;
    }

    if (!UkeKbdAcquireReadLock(ctx)) {
        /* Bounded 2 s wait expired: skip this iteration, do not block forever. */
        goto Done;
    }

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedExchange(&ctx->FwUploadAttempted, 1) == 0) {
        InterlockedExchange64(&ctx->LastFwRetryTick, (LONG64)KeQueryInterruptTime());
        InterlockedIncrement(&ctx->FwRetryAttemptCount);
        (void)UkeKbdRunBootloaderUploadAttempt(ctx);
    }

    /*
     * Deferred gated idle/DRIPS MCU reset. Only this PASSIVE_LEVEL worker under
     * ReadLock may sample the status pin and pulse the reset pin.
     */
    if (InterlockedExchange(&ctx->IdleResetPending, 0) != 0) {
        ULONGLONG tick = KeQueryInterruptTime();
        ULONG quiet = UkeKbdElapsedSeconds((ULONGLONG)InterlockedCompareExchange64(
            &ctx->LastLinkActivityTick, 0, 0), tick);
        ULONG lost = UkeKbdElapsedSeconds((ULONGLONG)InterlockedCompareExchange64(
            &ctx->IdleAuthLostSince, 0, 0), tick);
        /* Lock contention may have delayed this attempt past recovery or detach. */
        if (ctx->DeviceReady && !ctx->TabletHallActive && !ctx->AuthCompleted &&
            ctx->GpioOutTarget != NULL && ctx->IdleRecoveryPending &&
            UkeKbdIdleRecoveryArmed(ctx->PogoConnected, ctx->HostInitDone,
                (ctx->LastPogoRawStatus & 4U) == 0U, quiet, lost) == UKE_KBD_IDLE_REC_ARM) {
            idleResetStarted = TRUE;
            UkeKbdSampleGpioStatusPin(ctx);
            UkeKbdPulseResetPin(ctx);
            ctx->IdleResetCount++;
            InterlockedCompareExchange(&ctx->NeedReactivate, 1L, 0);
            InterlockedExchange(&ctx->DiagDirty, 1);
        } else {
            UkeKbdClearIdleState(ctx);
        }
    }

    /* Watchdog/pogo-hotplug recovery is executed here at PASSIVE_LEVEL. */
    UkeKbdRunPendingReactivation(ctx);
    if (idleResetStarted) {
        InterlockedExchange(&ctx->IdleRecoveryFinished, 1);
    }

    /*
     * A ROM reply or transient SPB failure interrupted initialization. The 1 Hz
     * diag timer feeds this work item even while HostInitDone is clear, so the
     * complete initialization sequence is retried here without waiting for an
     * external IRQ. One attempt per 2 s, capped at UKE_KBD_ACTIVATION_RETRY_MAX.
     */
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) == 0 &&
        InterlockedCompareExchange(&ctx->ActivationRetryPending, 0, 0) != 0) {
        ULONGLONG nowRetry = KeQueryInterruptTime();
        LONG64 lastRetry = InterlockedCompareExchange64(&ctx->LastActivationRetryTick, 0, 0);
        LONG retryCount = InterlockedCompareExchange(&ctx->ActivationRetryCount, 0, 0);

        if (retryCount >= UKE_KBD_ACTIVATION_RETRY_MAX) {
            /* Give up; a fresh 0x5C observation or IRQ can arm it again. */
            InterlockedExchange(&ctx->ActivationRetryPending, 0);
        } else if (lastRetry == 0 ||
                   (nowRetry - (ULONGLONG)lastRetry) >= UKE_KBD_ACTIVATION_RETRY_INTERVAL_100NS) {
            InterlockedExchange64(&ctx->LastActivationRetryTick, (LONG64)nowRetry);
            InterlockedIncrement(&ctx->ActivationRetryCount);
            InterlockedExchange(&ctx->VersionQueried, 0);
            UkeKbdQueryFirmwareVersion(ctx);
            UkeKbdActivateKeyboardAndTouchpad(ctx);
            if (InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) == 0 &&
                InterlockedCompareExchange(&ctx->ActivationRetryCount, 0, 0) >= UKE_KBD_ACTIVATION_RETRY_MAX) {
                /* Last allowed attempt failed: stop feeding the retry block. */
                InterlockedExchange(&ctx->ActivationRetryPending, 0);
            }
        }
    }

    /* Leave queued authentication pending while the keyboard is folded. */
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) != 0 &&
        !ctx->TabletHallActive &&
        InterlockedExchange(&ctx->AuthPending, 0) != 0) {
        UkeKbdRunMutualAuth(ctx);
        InterlockedExchange(&ctx->IdleRecoveryFinished, 1);
    }

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) != 0 &&
        InterlockedExchange(&ctx->ProbePending, 0) != 0) {
        UkeKbdRunHealthProbe(ctx);
        (void)UkeKbdMaybeRetryBootloaderUpload(ctx);
    }

    for (iter = 0U; iter < 16U; ++iter) {
        NTSTATUS status;
        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
            break;
        }
        if (InterlockedExchange(&ctx->IrqPending, 0) == 0) {
            break;
        }
        status = UkeKbdReadAndDispatchOnce(ctx);
        (void)UkeKbdMaybeRetryBootloaderUpload(ctx);
        if (!NT_SUCCESS(status) &&
            InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) == 0 &&
            InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
            /* The first post-D0 sample may time out before an IRQ is available. */
            InterlockedExchange(&ctx->ActivationRetryPending, 1);
        }
        if (NT_SUCCESS(status) &&
            InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
            InterlockedCompareExchange(&ctx->VersionQueried, 0, 0) == 0) {
            /*
             * Do not consume VersionQueried up front. Activation sets it only
             * when HostInitDone is reached and resets it on a bootloader abort,
             * so the retry path re-runs the whole version-query + activation
             * sequence instead of being locked out.
             */
            UkeKbdQueryFirmwareVersion(ctx);
            UkeKbdActivateKeyboardAndTouchpad(ctx);
        }
        UkeKbdRunPendingReactivation(ctx);
        UkeKbdArmIrqGuard(ctx, FALSE, !NT_SUCCESS(status));
    }

    /* Serialized with IRQ reads. Never issue another query just because a reply raised IRQ. */
    if (iter < 16U && UkeKbdReplugReady(ctx, KeQueryInterruptTime())) {
        NTSTATUS st;
        InterlockedExchange64(&ctx->LastReplug, (LONG64)KeQueryInterruptTime());
        InterlockedIncrement(&ctx->ReplugQueries);
        st = UkeKbdSendHostCmd1(ctx, 0x31U, 0x38U, 0xA1U, 0x01U);
        if (NT_SUCCESS(st)) {
            UkeKbdSleepMs(20U);
            if (ctx->DeviceReady) {
                ctx->ReplugActive = 1;
                st = UkeKbdReadAndDispatchOnce(ctx);
                ctx->ReplugActive = 0;
                UkeKbdRunPendingReactivation(ctx);
            }
        }
        if (!NT_SUCCESS(st)) InterlockedIncrement(&ctx->ReplugErrors);
        if (ctx->ReplugQueries <= 20 || ctx->ReplugQueries % 20 == 0 || ctx->PogoConnected)
            UkeKbdMarkDiagDirty(ctx);
    }

    if (iter == 16U &&
        InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedCompareExchange(&ctx->IrqPending, 1, 1) != 0) {
        requeue = TRUE;
    }

    /* Catches a bootloader frame seen inside activation/version reads. */
    (void)UkeKbdMaybeRetryBootloaderUpload(ctx);

    /*
     * A completed firmware upload reboots the MCU into its application image.
     * Re-run the initialization sequence immediately instead of waiting for an
     * IRQ that the ROM bootloader never raises.
     */
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
        InterlockedExchange(&ctx->FwActivationPending, 0) != 0) {
        InterlockedExchange(&ctx->ActivationRetryPending, 0);
        InterlockedExchange(&ctx->ActivationRetryCount, 0);
        InterlockedExchange64(&ctx->LastActivationRetryTick, 0);
        InterlockedExchange(&ctx->VersionQueried, 0);
        UkeKbdQueryFirmwareVersion(ctx);
        UkeKbdActivateKeyboardAndTouchpad(ctx);
    }

    if (ctx->ReadLock != NULL) {
        WdfWaitLockRelease(ctx->ReadLock);
    }

Done:
    if (requeue && InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
        WdfWorkItemEnqueue(WorkItem);
    }
    InterlockedExchange(&ctx->DeadlineReadPending, 0);
    UkeKbdScheduleDeadlines(ctx);
    UkeKbdWorkItemExit(ctx);
}

static NTSTATUS EvtInterruptEnable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Interrupt);
    InterlockedIncrement(&UkeKbdGetCtx(Device)->InterruptEnableCount);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtInterruptDisable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Interrupt);
    InterlockedIncrement(&UkeKbdGetCtx(Device)->InterruptDisableCount);
    return STATUS_SUCCESS;
}

static BOOLEAN EvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);

    InterlockedIncrement(&ctx->IsrCount);
    InterlockedExchange64(&ctx->LastLinkActivityTick, (LONG64)KeQueryInterruptTime());
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        return TRUE;
    }

    InterlockedExchange(&ctx->IrqPending, 1);
    /* GPIO 116 is delivered through a KMDF passive interrupt. */
    if (ctx->ReadWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
    return TRUE;
}

static VOID UkeKbdAdjustScreenBrightness(_In_ LONG DeltaPct)
{
    UNICODE_STRING devPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hDev = NULL;
    DISPLAY_BRIGHTNESS db;
    LONG curPct;
    LONG newPct;
    NTSTATUS st;

    if (DeltaPct == 0L || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    RtlInitUnicodeString(&devPath, L"\\DosDevices\\UkeBacklight");
    InitializeObjectAttributes(&oa, &devPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(
        &hDev,
        FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
        &oa,
        &iosb,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN,
        FILE_SYNCHRONOUS_IO_NONALERT,
        NULL,
        0
    );
    if (!NT_SUCCESS(st) || hDev == NULL) {
        return;
    }

    RtlZeroMemory(&db, sizeof(db));
    st = ZwDeviceIoControlFile(
        hDev, NULL, NULL, NULL, &iosb,
        IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS,
        NULL, 0, &db, sizeof(db)
    );
    if (NT_SUCCESS(st)) {
        curPct = (LONG)db.ucACBrightness;
        newPct = curPct + DeltaPct;
        if (newPct < 1L) {
            newPct = 1L;
        } else if (newPct > 100L) {
            newPct = 100L;
        }
        db.ucDisplayPolicy = DISPLAYPOLICY_BOTH;
        db.ucACBrightness = (UCHAR)newPct;
        db.ucDCBrightness = (UCHAR)newPct;
        (void)ZwDeviceIoControlFile(
            hDev, NULL, NULL, NULL, &iosb,
            IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS,
            &db, sizeof(db), NULL, 0
        );
    }

    ZwClose(hDev);
}

static VOID EvtLedWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfWorkItemGetParentObject(WorkItem));
    LONG capsOn;
    LONG blLevel;
    LONG screenDelta;

    UkeKbdWorkItemEnter(ctx);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        goto Done;
    }

    screenDelta = InterlockedExchange(&ctx->PendingScreenBrightDelta, 0L);
    if (screenDelta != 0L) {
        UkeKbdAdjustScreenBrightness(screenDelta);
    }

    if (InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) == 0) {
        goto Done;
    }

    if (!UkeKbdAcquireReadLock(ctx)) {
        /* Bounded 2 s wait expired: leave LED/backlight pending for the retry timer. */
        goto Done;
    }

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 && ctx->SpbTarget != NULL) {
        capsOn = InterlockedExchange(&ctx->PendingLedState, -1L);
        if (capsOn >= 0L) {
            uke_u8 val = (capsOn != 0L) ? UKE_KBD_CAPS_LED_ON : UKE_KBD_CAPS_LED_OFF;
            NTSTATUS st = UkeKbdSendHostCmd1(ctx, 0x31U, 0x38U, UKE_KBD_CAPS_LED_CMD, val);
            ctx->LedWriteCount++;
            ctx->LastLedCapsOn = (ULONG)(capsOn != 0L ? 1U : 0U);
            ctx->LastLedI2cStatus = (ULONG)st;
            UkeKbdMarkDiagDirty(ctx);
        }

        blLevel = InterlockedExchange(&ctx->PendingBacklightLevel, -1L);
        if (blLevel >= 0L) {
            NTSTATUS st = UkeKbdSendHostCmd1(ctx, 0x31U, 0x38U, 0x23U, (uke_u8)(blLevel & 0xFFL));
            UkeKbdWriteParamDword(L"BacklightWriteSt", (ULONG)st);
            UkeKbdMarkDiagDirty(ctx);
        }
    }

    if (ctx->ReadLock != NULL) {
        WdfWaitLockRelease(ctx->ReadLock);
    }

Done:
    UkeKbdWorkItemExit(ctx);
}

static VOID UkeKbdUpdateSlateDesired(_In_ PUKE_KBD_CTX Ctx, _In_ BOOLEAN Force, _In_ BOOLEAN Enqueue)
{
    uke_u8 pogo = (InterlockedCompareExchange(&Ctx->PogoConnected, 0L, 0L) != 0L) ? 1U : 0U;
    uke_u8 hall = (InterlockedCompareExchange(&Ctx->HallNearState, 0L, 0L) != 0L) ? 1U : 0U;
    LONG desired = (Ctx->TabletHallActive != 0) ? 0L : (LONG)UkeKbdComputeLaptopMode(pogo, hall);
    LONG prevDesired = InterlockedExchange(&Ctx->SlateDesired, desired);

    if (Force || prevDesired != desired) {
        InterlockedExchange(&Ctx->SlateSyncRetryCount, 0L);
        if (Enqueue && InterlockedCompareExchange(&Ctx->DeviceReady, 0, 0) != 0 &&
            Ctx->SlateWorkItem != NULL) {
            WdfWorkItemEnqueue(Ctx->SlateWorkItem);
        }
    }
}

static VOID UkeKbdScheduleSlateSync(_In_ PUKE_KBD_CTX Ctx, _In_ BOOLEAN Force)
{
    UkeKbdUpdateSlateDesired(Ctx, Force, TRUE);
}

static VOID UkeKbdRefreshTabletHall(_In_ PUKE_KBD_CTX Ctx)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\uke_hall\\Parameters\\Live");
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"HallTabletMode");
    OBJECT_ATTRIBUTES attributes;
    HANDLE key;
    KEY_VALUE_PARTIAL_INFORMATION data;
    PKEY_VALUE_PARTIAL_INFORMATION value = &data;
    ULONG length;
    ULONG active = MAXULONG;
    NTSTATUS status;

    /* Reuse the debounced GPIO 100 state published by uke-hall. */
    InitializeObjectAttributes(&attributes, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&key, KEY_QUERY_VALUE, &attributes);
    if (NT_SUCCESS(status)) {
        status = ZwQueryValueKey(key, &name, KeyValuePartialInformation, value, sizeof(data), &length);
        if (NT_SUCCESS(status) && value->Type == REG_DWORD && value->DataLength == sizeof(active)) {
            RtlCopyMemory(&active, value->Data, sizeof(active));
        }
        ZwClose(key);
    }

    active = UkeKbdLiveHall(active, (unsigned)Ctx->TabletHallActive, &Ctx->HallMisses);
    if (Ctx->TabletHallActive == (LONG)active || !UkeKbdAcquireReadLock(Ctx)) {
        return;
    }
    if (Ctx->DeviceReady != 0) {
        InterlockedExchange(&Ctx->TabletHallActive, (LONG)active);
        if (active != 0U) {
            UkeKbdReleaseLostInput(Ctx);
        }
        UkeKbdClearIdleState(Ctx);
        InterlockedExchange64(&Ctx->LastLinkActivityTick, (LONG64)KeQueryInterruptTime());
        UkeKbdUpdateSlateDesired(Ctx, FALSE, FALSE);
        UkeKbdWriteParamDword(L"TabletHallActive", active);
    }
    if (Ctx->ReadLock != NULL) {
        WdfWaitLockRelease(Ctx->ReadLock);
    }
}

static VOID EvtSlateWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfWorkItemGetParentObject(WorkItem));
    LONG desired;
    PWSTR symLinkList = NULL;
    UNICODE_STRING targetPath;
    WDFIOTARGET target = NULL;
    WDF_IO_TARGET_OPEN_PARAMS openParams;
    WDF_MEMORY_DESCRIPTOR memDesc;
    WDF_REQUEST_SEND_OPTIONS reqOpts;
    UCHAR curByte = 0U;
    UCHAR writeByte = 0U;
    ULONG_PTR bytesDone = 0;
    NTSTATUS status;

    if (InterlockedCompareExchange(&ctx->SlateBusy, 1, 0) != 0) {
        return;
    }
    UkeKbdWorkItemEnter(ctx);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        goto Done;
    }

    UkeKbdRefreshTabletHall(ctx);
    desired = InterlockedCompareExchange(&ctx->SlateDesired, -1L, -1L);
    if (desired < 0L || ctx->SlateSynced == desired ||
        ctx->SlateSyncRetryCount >= UKE_KBD_SLATE_SYNC_RETRY_MAX) {
        goto ExitWorker;
    }
    {
        KIRQL irql;
        ULONGLONG due;
        KeAcquireSpinLock(&ctx->TimerLock, &irql);
        due = ctx->SlateRetryDue;
        KeReleaseSpinLock(&ctx->TimerLock, irql);
        if (!UkeKbdSlateAttemptDue((unsigned)ctx->SlateSyncRetryCount, due, KeQueryInterruptTime())) {
            goto ExitWorker; /* Keep the original deadline when polling early. */
        }
    }

    status = IoGetDeviceInterfaces(&GUID_UKE_GPIOBUTTONS_LAPTOPSLATE_INTERFACE, NULL, 0, &symLinkList);
    if (!NT_SUCCESS(status) || symLinkList == NULL || symLinkList[0] == L'\0') {
        NTSTATUS recSt = NT_SUCCESS(status) ? STATUS_OBJECT_NAME_NOT_FOUND : status;
        if (symLinkList != NULL) {
            ExFreePool(symLinkList);
        }
        InterlockedExchange(&ctx->SlateSyncStatus, (LONG)recSt);
        InterlockedIncrement(&ctx->SlateSyncRetryCount);
        UkeKbdMarkDiagDirty(ctx);
        goto Done;
    }

    RtlInitUnicodeString(&targetPath, symLinkList);
    status = WdfIoTargetCreate(ctx->Device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) {
        ExFreePool(symLinkList);
        InterlockedExchange(&ctx->SlateSyncStatus, (LONG)status);
        InterlockedIncrement(&ctx->SlateSyncRetryCount);
        UkeKbdMarkDiagDirty(ctx);
        goto Done;
    }

    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&openParams, &targetPath, GENERIC_READ | GENERIC_WRITE);
    openParams.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
    openParams.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    status = WdfIoTargetOpen(target, &openParams);
    ExFreePool(symLinkList);
    symLinkList = NULL;

    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        InterlockedExchange(&ctx->SlateSyncStatus, (LONG)status);
        InterlockedIncrement(&ctx->SlateSyncRetryCount);
        UkeKbdMarkDiagDirty(ctx);
        goto Done;
    }

    /* msgpiowin32 EvtIoRead returns 1-byte current ConvertibleSlateMode (0=Slate, 1=Laptop). */
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&memDesc, &curByte, sizeof(curByte));
    UkeKbdInitTimeoutOpts(&reqOpts);
    bytesDone = 0;
    status = WdfIoTargetSendReadSynchronously(target, NULL, &memDesc, NULL, &reqOpts, &bytesDone);
    if (NT_SUCCESS(status) && bytesDone == sizeof(curByte)) {
        uke_u8 curNorm = (curByte != 0U) ? 1U : 0U;

        if (UkeKbdSlateNeedsToggle(curNorm, (uke_u8)desired)) {
            /* msgpiowin32 EvtIoWrite ignores byte value and toggles CurrentState. */
            writeByte = (uke_u8)desired;
            WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&memDesc, &writeByte, sizeof(writeByte));
            UkeKbdInitTimeoutOpts(&reqOpts);
            bytesDone = 0;
            status = WdfIoTargetSendWriteSynchronously(target, NULL, &memDesc, NULL, &reqOpts, &bytesDone);
            if (NT_SUCCESS(status)) {
                UCHAR readBack = 0U;
                ULONG_PTR rbBytes = 0;
                NTSTATUS rbSt;

                InterlockedIncrement(&ctx->SlateToggleCount);
                WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&memDesc, &readBack, sizeof(readBack));
                UkeKbdInitTimeoutOpts(&reqOpts);
                rbSt = WdfIoTargetSendReadSynchronously(target, NULL, &memDesc, NULL, &reqOpts, &rbBytes);
                if (NT_SUCCESS(rbSt) && rbBytes == sizeof(readBack)) {
                    curNorm = (readBack != 0U) ? 1U : 0U;
                } else {
                    curNorm = (uke_u8)desired;
                }
            }
        }

        InterlockedExchange(&ctx->SlateObserved, (LONG)curNorm);
        if (NT_SUCCESS(status) && (LONG)curNorm == desired) {
            InterlockedExchange(&ctx->SlateSynced, desired);
            InterlockedExchange(&ctx->SlateSyncRetryCount, 0L);
        } else {
            InterlockedIncrement(&ctx->SlateSyncRetryCount);
        }
    } else {
        if (NT_SUCCESS(status)) {
            status = STATUS_DEVICE_DATA_ERROR;
        }
        InterlockedIncrement(&ctx->SlateSyncRetryCount);
    }

    WdfIoTargetClose(target);
    WdfObjectDelete(target);
    InterlockedExchange(&ctx->SlateSyncStatus, (LONG)status);
    UkeKbdMarkDiagDirty(ctx);

Done:
    if (ctx->DeviceReady != 0 && ctx->SlateDesired >= 0 &&
        ctx->SlateSynced != ctx->SlateDesired && ctx->SlateSyncRetryCount < UKE_KBD_SLATE_SYNC_RETRY_MAX) {
        KIRQL irql;
        KeAcquireSpinLock(&ctx->TimerLock, &irql);
        ctx->SlateRetryDue = KeQueryInterruptTime() + 10000000ULL;
        KeReleaseSpinLock(&ctx->TimerLock, irql);
        UkeKbdScheduleDeadlines(ctx);
    }
ExitWorker:
    InterlockedExchange(&ctx->SlateBusy, 0);
    UkeKbdWorkItemExit(ctx);
}

static DRIVER_NOTIFICATION_CALLBACK_ROUTINE UkeKbdSlatePnpNotifyCallback;

static NTSTATUS UkeKbdSlatePnpNotifyCallback(
    _In_ PVOID NotificationStructure,
    _Inout_opt_ PVOID Context
)
{
    PDEVICE_INTERFACE_CHANGE_NOTIFICATION notif = (PDEVICE_INTERFACE_CHANGE_NOTIFICATION)NotificationStructure;
    PUKE_KBD_CTX ctx = (PUKE_KBD_CTX)Context;

    if (ctx == NULL || notif == NULL) {
        return STATUS_SUCCESS;
    }

    if (RtlCompareMemory(&notif->Event, &GUID_UKE_DEVICE_INTERFACE_ARRIVAL, sizeof(GUID)) == sizeof(GUID)) {
        InterlockedExchange(&ctx->SlateSynced, -1L);
        InterlockedExchange(&ctx->SlateSyncRetryCount, 0L);
        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
            InterlockedCompareExchange(&ctx->SlateDesired, -1L, -1L) >= 0L &&
            ctx->SlateWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->SlateWorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static VOID EvtDiagWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfWorkItemGetParentObject(WorkItem));

    UkeKbdWorkItemEnter(ctx);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
        goto Done;
    }

    /* Timer detected a stall or probe timeout; registry writes need PASSIVE_LEVEL. */
    if (InterlockedExchange(&ctx->ProbeTimeoutPending, 0) != 0) {
        UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_PROBE_TIMEOUT, STATUS_IO_TIMEOUT);
    }
    if (InterlockedExchange(&ctx->HealthStallPending, 0) != 0) {
        UkeKbdRecordDiagSubStep(UKE_KBD_DIAG_SUB_HEALTH_STALL, STATUS_IO_TIMEOUT);
    }

    UkeKbdWriteParamDword(L"IsrCount", (ULONG)InterlockedCompareExchange(&ctx->IsrCount, 0, 0));
    UkeKbdWriteParamDword(L"InterruptEnableCount", (ULONG)InterlockedCompareExchange(&ctx->InterruptEnableCount, 0, 0));
    UkeKbdWriteParamDword(L"InterruptDisableCount", (ULONG)InterlockedCompareExchange(&ctx->InterruptDisableCount, 0, 0));
    UkeKbdWriteParamDword(L"VhfReportCount", ctx->VhfReportCount);
    UkeKbdWriteParamDword(L"VhfKbdCount", ctx->VhfKbdCount);
    UkeKbdWriteParamDword(L"VhfNonZeroKbdCount", ctx->VhfNonZeroKbdCount);
    UkeKbdWriteParamDword(L"VhfTpCount", ctx->VhfTpCount);
    UkeKbdWriteParamDword(L"VhfMouseCount", ctx->VhfMouseCount);
    UkeKbdWriteParamDword(L"VhfConsCount", ctx->VhfConsCount);
    UkeKbdWriteParamDword(L"TpInputMode", (ULONG)InterlockedCompareExchange(&ctx->TpInputMode, 0, 0));
    UkeKbdWriteParamDword(L"TpGetFeatCount", (ULONG)InterlockedCompareExchange(&ctx->TpGetFeatCount, 0, 0));
    UkeKbdWriteParamDword(L"TpSetFeatCount", (ULONG)InterlockedCompareExchange(&ctx->TpSetFeatCount, 0, 0));
    UkeKbdWriteParamDword(L"LastVhfStatus", ctx->LastVhfStatus);
    UkeKbdWriteParamDword(L"LastVhfFailure", ctx->LastVhfFailure);
    UkeKbdWriteParamDword(L"VhfFailureCount", ctx->VhfFailureCount);
    UkeKbdWriteParamDword(L"VhfAcceptedKbdCount", ctx->VhfAcceptedKbdCount);
    UkeKbdWriteParamDword(L"VhfAcceptedTpCount", ctx->VhfAcceptedTpCount);
    UkeKbdWriteParamDword(L"LastVhfReportId", ctx->LastLoggedReportId);
    UkeKbdWriteParamDword(L"LastTpRawDw0", ctx->LastTpRawDw0);
    UkeKbdWriteParamDword(L"LastTpRawDw1", ctx->LastTpRawDw1);
    UkeKbdWriteParamDword(L"LastKbdKeyMax", ctx->LastKbdKeyMax);
    UkeKbdWriteParamDword(L"LastKbdDw0", ctx->LastKbdDw0);
    UkeKbdWriteParamDword(L"LastKbdDw1", ctx->LastKbdDw1);
    UkeKbdWriteParamDword(L"LastConsUsage", ctx->LastConsUsage);
    UkeKbdWriteParamDword(L"ConsHist0", ctx->ConsHist0);
    UkeKbdWriteParamDword(L"ConsHist1", ctx->ConsHist1);
    UkeKbdWriteParamDword(L"KbdKeyHist0", ctx->KbdKeyHist0);
    UkeKbdWriteParamDword(L"KbdKeyHist1", ctx->KbdKeyHist1);
    UkeKbdWriteParamDword(L"FnComboCount", ctx->FnComboCount);
    UkeKbdWriteParamDword(L"BacklightLevel", (ULONG)ctx->BacklightLevel);
    UkeKbdWriteParamDword(L"PogoRawStatus", ctx->LastPogoRawStatus);
    UkeKbdWriteParamDword(L"ReplugQueries", (ULONG)ctx->ReplugQueries);
    UkeKbdWriteParamDword(L"ReplugReplies", (ULONG)ctx->ReplugReplies);
    UkeKbdWriteParamDword(L"ReplugErrors", (ULONG)ctx->ReplugErrors);
    UkeKbdWriteParamDword(L"ReactivateCount", ctx->ReactivateCount);
    UkeKbdWriteParamDword(L"LedWriteCount", ctx->LedWriteCount);
    UkeKbdWriteParamDword(L"LastLedCapsOn", ctx->LastLedCapsOn);
    UkeKbdWriteParamDword(L"LastLedI2cStatus", ctx->LastLedI2cStatus);
    UkeKbdWriteParamDword(L"LedHist", ctx->LedHist);
    UkeKbdWriteParamDword(L"LastLedRawDw", ctx->LastLedRawDw);
    UkeKbdWriteParamDword(L"LedAckCount", ctx->LedAckCount);
    UkeKbdWriteParamDword(L"PollTriggerCount", ctx->PollTriggerCount);
    UkeKbdWriteParamDword(L"ReadLockTimeoutCount", (ULONG)InterlockedCompareExchange(&ctx->ReadLockTimeoutCount, 0, 0));
    UkeKbdWriteParamDword(L"InvalidFrameCount", (ULONG)InterlockedCompareExchange(&ctx->InvalidFrameCount, 0, 0));
    UkeKbdWriteParamDword(L"BootloaderSeen", (ULONG)InterlockedCompareExchange(&ctx->BootloaderSeen, 0, 0));
    UkeKbdWriteParamDword(L"BootloaderFrameCount", (ULONG)InterlockedCompareExchange(&ctx->BootloaderFrameCount, 0, 0));
    UkeKbdWriteParamDword(L"BootloaderConfirmed", (ULONG)InterlockedCompareExchange(&ctx->BootloaderConfirmed, 0, 0));
    UkeKbdWriteParamDword(L"BootloaderFrameStreak", (ULONG)ctx->BootloaderFrameStreak);
    UkeKbdWriteParamDword(L"HostInitAborts", (ULONG)InterlockedCompareExchange(&ctx->ActivationAbortCount, 0, 0));
    UkeKbdWriteParamDword(L"ActivationRetryCount", (ULONG)InterlockedCompareExchange(&ctx->ActivationRetryCount, 0, 0));
    UkeKbdWriteParamDword(L"FwRetryAttemptCount", (ULONG)InterlockedCompareExchange(&ctx->FwRetryAttemptCount, 0, 0));
    UkeKbdWriteParamDword(L"WatchdogTriggerCount", (ULONG)InterlockedCompareExchange(&ctx->WatchdogTriggerCount, 0, 0));
    UkeKbdWriteParamDword(L"HeldInputMask", (ULONG)InterlockedCompareExchange(&ctx->HeldInputMask, 0, 0));
    UkeKbdWriteParamDword(L"WatchdogPowerCycleCount", ctx->WatchdogPowerCycleCount);
    UkeKbdWriteParamDword(L"WatchdogFullResetCount", ctx->WatchdogFullResetCount);
    UkeKbdWriteParamDword(L"WatchdogPowerOffStatus", (ULONG)ctx->WatchdogPowerOffStatus);
    UkeKbdWriteParamDword(L"NoHidFrameCount", (ULONG)InterlockedCompareExchange(&ctx->NoHidFrameCount, 0, 0));
    UkeKbdWriteParamDword(L"NonHidBurstStreak", (ULONG)InterlockedCompareExchange(&ctx->NonHidBurstStreak, 0, 0));
    UkeKbdWriteParamDword(L"LastNoHidDw0", ctx->LastNoHidDw0);
    UkeKbdWriteParamDword(L"LastNoHidDw1", ctx->LastNoHidDw1);
    UkeKbdWriteParamDword(L"LastNoHidDw2", ctx->LastNoHidDw2);
    UkeKbdWriteParamDword(L"LastNoHidDw3", ctx->LastNoHidDw3);
    UkeKbdWriteParamDword(L"LastInvalidDw0", ctx->LastInvalidDw0);
    UkeKbdWriteParamDword(L"LastInvalidDw1", ctx->LastInvalidDw1);
    UkeKbdWriteParamDword(L"ProbeKbdVerCount", (ULONG)InterlockedCompareExchange(&ctx->ProbeKbdVerCount, 0, 0));
    if (ctx->TlmmPin116 != NULL) {
        UkeKbdWriteParamDword(L"IrqPinLevel", READ_REGISTER_ULONG(&ctx->TlmmPin116[1U]) & 1U);
        UkeKbdWriteParamDword(L"IrqPinConfig", READ_REGISTER_ULONG(&ctx->TlmmPin116[2U]));
        UkeKbdWriteParamDword(L"IrqPinLatched", READ_REGISTER_ULONG(&ctx->TlmmPin116[3U]) & 1U);
    }
    UkeKbdWriteParamDword(L"ProbeCount", (ULONG)InterlockedCompareExchange(&ctx->ProbeCount, 0, 0));
    UkeKbdWriteParamDword(L"IdleRecoveryCount", ctx->IdleRecoveryCount);
    UkeKbdWriteParamDword(L"IdleResetCount", ctx->IdleResetCount);
    UkeKbdWriteParamDword(L"IdleRecoveryLastAction", ctx->IdleRecoveryLastAction);
    UkeKbdWriteParamDword(L"IdleAuthLostTicks", UkeKbdElapsedSeconds(
        (ULONGLONG)InterlockedCompareExchange64(&ctx->IdleAuthLostSince, 0, 0), KeQueryInterruptTime()));
    UkeKbdWriteParamDword(L"IdleReauthFailures", (ULONG)InterlockedCompareExchange(&ctx->IdleReauthFailures, 0, 0));
    UkeKbdWriteParamDword(L"IdleRecoveryPending", (ULONG)InterlockedCompareExchange(&ctx->IdleRecoveryPending, 0, 0));
    UkeKbdWriteParamDword(L"IdleResetPending", (ULONG)InterlockedCompareExchange(&ctx->IdleResetPending, 0, 0));
    UkeKbdWriteParamDword(L"ReauthRequestCount", (ULONG)InterlockedCompareExchange(&ctx->ReauthRequestCount, 0, 0));
    UkeKbdWriteParamDword(L"LastReauthRequestVal", ctx->LastReauthRequestVal);
    UkeKbdWriteParamDword(L"ProbeStatusCount", (ULONG)InterlockedCompareExchange(&ctx->ProbeStatusCount, 0, 0));
    UkeKbdWriteParamDword(L"ProbeFailCount", (ULONG)InterlockedCompareExchange(&ctx->ProbeFailCount, 0, 0));
    UkeKbdWriteParamDword(L"ProbeFailStreak", (ULONG)InterlockedCompareExchange(&ctx->ProbeFailStreak, 0, 0));
    UkeKbdWriteParamDword(L"ProbeNoInputCount", (ULONG)InterlockedCompareExchange(&ctx->ProbeNoInputCount, 0, 0));
    UkeKbdWriteParamDword(L"HealthStallTicks", (ULONG)InterlockedCompareExchange(&ctx->HealthStallTicks, 0, 0));
    UkeKbdWriteParamDword(L"InputStallTicks", (ULONG)InterlockedCompareExchange(&ctx->InputStallTicks, 0, 0));
    {
        LONG64 lastInputTick = InterlockedCompareExchange64(&ctx->LastInputTick, 0, 0);
        /* ms since boot (KeQueryInterruptTime is 100 ns units since boot). */
        UkeKbdWriteParamDword(
            L"LastInputTick",
            (lastInputTick > 0) ? (ULONG)((ULONGLONG)lastInputTick / 10000ULL) : 0U);
    }
    UkeKbdWriteParamDword(L"LastProbeWriteStatus", (ULONG)ctx->LastProbeWriteStatus);
    UkeKbdWriteParamDword(L"LastProbeReadStatus", (ULONG)ctx->LastProbeReadStatus);
    UkeKbdWriteParamDword(L"AuthAttempts", (ULONG)InterlockedCompareExchange(&ctx->AuthAttempts, 0, 0));
    UkeKbdWriteParamDword(L"AuthSuccessCount", (ULONG)InterlockedCompareExchange(&ctx->AuthSuccessCount, 0, 0));
    UkeKbdWriteParamDword(L"AuthFailCount", (ULONG)InterlockedCompareExchange(&ctx->AuthFailCount, 0, 0));
    UkeKbdWriteParamDword(L"AuthRequestCount", (ULONG)InterlockedCompareExchange(&ctx->AuthRequestCount, 0, 0));
    UkeKbdWriteParamDword(L"LastAuthStep", ctx->LastAuthStep);
    UkeKbdWriteParamDword(L"LastAuthStatus", (ULONG)ctx->LastAuthStatus);
    UkeKbdWriteParamDword(L"LastAuthTaStatus", (ULONG)ctx->LastAuthTaStatus);
    UkeKbdWriteParamDword(L"AuthKeyMeta1", ctx->AuthKeyMeta1Dw);
    UkeKbdWriteParamDword(L"AuthKeyMeta2", ctx->AuthKeyMeta2Dw);
    UkeKbdWriteParamDword(L"AuthCompleted", (ULONG)InterlockedCompareExchange(&ctx->AuthCompleted, 0, 0));
    UkeKbdWriteParamDword(L"LastAuthStep5Reply", ctx->LastAuthStep5Reply);
    UkeKbdWriteParamDword(L"SlateDesired", (ULONG)InterlockedCompareExchange(&ctx->SlateDesired, -1L, -1L));
    UkeKbdWriteParamDword(L"SlateSynced", (ULONG)InterlockedCompareExchange(&ctx->SlateSynced, -1L, -1L));
    UkeKbdWriteParamDword(L"SlateObserved", (ULONG)InterlockedCompareExchange(&ctx->SlateObserved, -1L, -1L));
    UkeKbdWriteParamDword(L"SlateSyncStatus", (ULONG)InterlockedCompareExchange(&ctx->SlateSyncStatus, 0L, 0L));
    UkeKbdWriteParamDword(L"SlateToggleCount", (ULONG)InterlockedCompareExchange(&ctx->SlateToggleCount, 0L, 0L));
    UkeKbdWriteParamDword(L"BacklightHostControlled", (ULONG)InterlockedCompareExchange(&ctx->BacklightHostControlled, 0L, 0L));
    UkeKbdWriteParamDword(L"BacklightFeatGetCount", (ULONG)InterlockedCompareExchange(&ctx->BacklightFeatGetCount, 0L, 0L));
    UkeKbdWriteParamDword(L"BacklightHostWriteCount", (ULONG)InterlockedCompareExchange(&ctx->BacklightHostWriteCount, 0L, 0L));
    UkeKbdWriteParamDword(L"BacklightBtnSubmitCount", (ULONG)InterlockedCompareExchange(&ctx->BacklightBtnSubmitCount, 0L, 0L));
    UkeKbdWriteParamDword(L"HotkeyOwnerCount", (ULONG)InterlockedCompareExchange(&ctx->HotkeyOwnerCount, 0L, 0L));
    UkeKbdWriteParamDword(L"LastBacklightHostLevel", ctx->LastBacklightHostLevel);

Done:
    UkeKbdWorkItemExit(ctx);
}

static EXT_CALLBACK UkeKbdHrPollTimerCb;

static VOID UkeKbdArmIrqGuard(_In_ PUKE_KBD_CTX Ctx, BOOLEAN Confirm, BOOLEAN Failed)
{
    KIRQL irql;

    KeAcquireSpinLock(&Ctx->TimerLock, &irql);
    if (Ctx->HrPollTimer != NULL && Ctx->DeviceReady != 0 && Ctx->TlmmPin116 != NULL) {
        LONG generation = Ctx->IsrCount;
        BOOLEAN latched = (READ_REGISTER_ULONG(&Ctx->TlmmPin116[3U]) & 1U) != 0U;
        BOOLEAN high = (READ_REGISTER_ULONG(&Ctx->TlmmPin116[1U]) & 1U) != 0U;

        if (Ctx->PogoConnected == 0) {
            Ctx->IrqGuardTicks = 0;
            (void)ExCancelTimer(Ctx->HrPollTimer, NULL);
        } else if (Confirm ||
                   (Ctx->IrqGuardTicks == 0U &&
                    UkeKbdIrqCheckNeeded(TRUE, latched, high, Failed))) {
            BOOLEAN sameGen = (generation == Ctx->IrqGuardGeneration);
            Ctx->IrqGuardGeneration = generation;
            Ctx->IrqGuardReadFailed = Failed;
            Ctx->IrqGuardTicks = (!Confirm && sameGen && !Failed)
                ? UKE_KBD_IRQ_FALLBACK_TICKS
                : UKE_KBD_IRQ_CONFIRM_TICKS;
            (void)ExSetTimer(Ctx->HrPollTimer, -40000LL, 0LL, NULL);
        }
    }
    KeReleaseSpinLock(&Ctx->TimerLock, irql);
}

static VOID UkeKbdHrPollTimerCb(_In_ PEX_TIMER Timer, _In_opt_ PVOID Context)
{
    PUKE_KBD_CTX ctx = (PUKE_KBD_CTX)Context;
    BOOLEAN enqueue = FALSE;
    KIRQL irql;

    KeAcquireSpinLock(&ctx->TimerLock, &irql);
    if (ctx->IrqGuardTicks != 0 && ctx->DeviceReady != 0 && ctx->PogoConnected != 0 &&
        ctx->HostInitDone != 0 && ctx->TlmmPin116 != NULL) {
        int action = UkeKbdIrqGuardStep(
            &ctx->IrqGuardTicks, ctx->IrqGuardGeneration == ctx->IsrCount,
            UkeKbdIrqCheckNeeded(TRUE, (READ_REGISTER_ULONG(&ctx->TlmmPin116[3U]) & 1U) != 0U,
                                (READ_REGISTER_ULONG(&ctx->TlmmPin116[1U]) & 1U) != 0U,
                                ctx->IrqGuardReadFailed));
        if (action == UKE_KBD_IRQ_GUARD_READ) {
            ctx->PollTriggerCount++;
            enqueue = InterlockedExchange(&ctx->IrqPending, 1) == 0;
        } else if (action == UKE_KBD_IRQ_GUARD_AGAIN) {
            (void)ExSetTimer(Timer, -40000LL, 0LL, NULL);
        }
    } else {
        ctx->IrqGuardTicks = 0;
    }
    KeReleaseSpinLock(&ctx->TimerLock, irql);
    if (enqueue && ctx->ReadWorkItem != NULL && ctx->DeviceReady != 0) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
}

static VOID UkeKbdDumpGicdAndTlmmDiag(VOID)
{
    PHYSICAL_ADDRESS pa;
    volatile ULONG *gic;
    volatile ULONG *tlmm;
    ULONG pin;
    ULONG stuckCnt = 0U;
    ULONG firstStuck = 0xFFFFFFFFU;

    pa.QuadPart = 0x17100000LL;
    gic = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x8000U, PAGE_READONLY | PAGE_NOCACHE);
    if (gic != NULL) {
        UkeKbdWriteParamDword(L"GicdCtlr", READ_REGISTER_ULONG(&gic[0x0000U / 4U]));
        UkeKbdWriteParamDword(L"GicdEn240", READ_REGISTER_ULONG(&gic[0x011CU / 4U]));
        UkeKbdWriteParamDword(L"GicdPend240", READ_REGISTER_ULONG(&gic[0x021CU / 4U]));
        UkeKbdWriteParamDword(L"GicdAct240", READ_REGISTER_ULONG(&gic[0x031CU / 4U]));
        UkeKbdWriteParamDword(L"GicdPrio240", READ_REGISTER_ULONG(&gic[0x04F0U / 4U]));
        UkeKbdWriteParamDword(L"GicdRoute240Lo", READ_REGISTER_ULONG(&gic[0x6780U / 4U]));
        UkeKbdWriteParamDword(L"GicdRoute800Lo", READ_REGISTER_ULONG(&gic[0x7900U / 4U]));
        UkeKbdWriteParamDword(L"GicdPrio388", READ_REGISTER_ULONG(&gic[0x0584U / 4U]));
        UkeKbdWriteParamDword(L"GicdPrio800", READ_REGISTER_ULONG(&gic[0x0720U / 4U]));
        MmUnmapIoSpace((PVOID)gic, 0x8000U);
    }

    pa.QuadPart = 0x0F100000LL;
    tlmm = (volatile ULONG *)MmMapIoSpaceEx(pa, 179U * 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    if (tlmm != NULL) {
        for (pin = 0U; pin < 179U; ++pin) {
            ULONG base;
            ULONG cfg, sts, io;
            if ((pin >= 8U && pin <= 11U) || (pin >= 56U && pin <= 60U)) {
                continue;
            }
            base = (pin * 0x1000U) / 4U;
            io = READ_REGISTER_ULONG(&tlmm[base + 1U]);
            cfg = READ_REGISTER_ULONG(&tlmm[base + 2U]);
            sts = READ_REGISTER_ULONG(&tlmm[base + 3U]);
            if (pin == 54U) {
                UkeKbdWriteParamDword(L"Pin54Io", io);
                UkeKbdWriteParamDword(L"Pin54Cfg", cfg);
                UkeKbdWriteParamDword(L"Pin54Sts", sts);
            } else if (pin == 116U) {
                UkeKbdWriteParamDword(L"Pin116Io", io);
                UkeKbdWriteParamDword(L"Pin116Cfg", cfg);
                UkeKbdWriteParamDword(L"Pin116Sts", sts);
            }
            if ((cfg & 1U) != 0U && ((cfg >> 8U) & 7U) == 3U && (sts & 1U) != 0U) {
                stuckCnt++;
                if (firstStuck == 0xFFFFFFFFU) {
                    firstStuck = pin;
                }
            }
        }
        UkeKbdWriteParamDword(L"TlmmStuckKpssCnt", stuckCnt);
        UkeKbdWriteParamDword(L"TlmmFirstStuckPin", firstStuck);
        MmUnmapIoSpace((PVOID)tlmm, 179U * 0x1000U);
    }
}

/*
 * 1 Hz non-destructive stuck-input guard. Now that QTEE mutual authentication
 * keeps the Nanosic MCU authenticated continuously (PogoRawStatus=0x27), the
 * legacy probe/power-cycle/GPIO-reset disconnect workaround is retired so the
 * keyboard never restarts spuriously during idle pauses.
 *
 * Only if a key/contact remains held for >30 s with zero new VHF reports do we
 * queue a software-only VHF release (zero I2C commands, zero power/GPIO reset).
 */
static BOOLEAN UkeKbdHealthWatchdog(_In_ PUKE_KBD_CTX Ctx)
{
    ULONGLONG now;
    LONG64 lastInput;
    LONG64 lastActivity;
    LONG64 lastRecovery;
    ULONG silentSeconds = 0U;
    ULONG authLostSeconds;
    BOOLEAN authBitLost;
    BOOLEAN intervalOk;
    int action;
    int settledPending = 0;
    int settledFailures = 0;

    if (InterlockedCompareExchange(&Ctx->HostInitDone, 0, 0) == 0 ||
        Ctx->TabletHallActive || !Ctx->PogoConnected || (Ctx->LastPogoRawStatus & 0x01U) == 0U) {
        UkeKbdHealthInit(&Ctx->Health, Ctx->VhfReportCount);
        InterlockedExchange(&Ctx->HealthStallTicks, 0);
        InterlockedExchange(&Ctx->InputStallTicks, 0);
        UkeKbdClearIdleState(Ctx);
        return FALSE;
    }

    now = KeQueryInterruptTime();
    lastActivity = InterlockedCompareExchange64(&Ctx->LastLinkActivityTick, 0, 0);
    if (lastActivity != 0LL && now > (ULONGLONG)lastActivity) {
        silentSeconds = (ULONG)((now - (ULONGLONG)lastActivity) / 10000000ULL);
    }
    authBitLost = (Ctx->LastPogoRawStatus & 0x04U) == 0U;
    if (authBitLost) {
        InterlockedCompareExchange64(&Ctx->IdleAuthLostSince, (LONG64)now, 0);
    } else {
        InterlockedExchange64(&Ctx->IdleAuthLostSince, 0);
    }
    authLostSeconds = UkeKbdElapsedSeconds(
        (ULONGLONG)InterlockedCompareExchange64(&Ctx->IdleAuthLostSince, 0, 0), now);
    if (InterlockedCompareExchange(&Ctx->IdleResetPending, 0, 0) != 0) {
        return TRUE; /* bounded ReadLock acquisition may have timed out */
    }

    /*
     * Modern Standby / DRIPS can leave the MCU unauthenticated or silent while the
     * driver still sees a connected pogo: no Disconnected -> Connected transition
     * arms reactivation, and the retired probe/power-cycle fallback is gone.
     *
     * This path is intentionally independent of UkeKbdHealthTick(): that state machine
     * disarms unless VHF input arrived inside the 30 s arm window, which is exactly the
     * situation after an idle pause. It never probes, so an idle keyboard is untouched.
     */
    if (UkeKbdIdleRecoveryArmed(TRUE, TRUE, authBitLost, silentSeconds, authLostSeconds) ==
        UKE_KBD_IDLE_REC_ARM) {
        /* Resolve the previous attempt first: a restored Auth bit clears the failure streak. */
        settledFailures = UkeKbdIdleSettle(
            1,
            InterlockedCompareExchange(&Ctx->IdleRecoveryPending, 0, 0) != 0,
            InterlockedCompareExchange(&Ctx->IdleRecoveryFinished, 0, 0) != 0,
            InterlockedCompareExchange(&Ctx->AuthCompleted, 0, 0) != 0,
            (int)InterlockedCompareExchange(&Ctx->IdleReauthFailures, 0, 0),
            &settledPending);
        InterlockedExchange(&Ctx->IdleRecoveryPending, settledPending);
        if (settledPending == 0) InterlockedExchange(&Ctx->IdleRecoveryFinished, 0);
        InterlockedExchange(&Ctx->IdleReauthFailures, settledFailures);

        lastRecovery = InterlockedCompareExchange64(&Ctx->LastIdleRecoveryTick, 0, 0);
        intervalOk = (lastRecovery == 0LL) ||
            (now >= (ULONGLONG)lastRecovery &&
             (now - (ULONGLONG)lastRecovery) >=
                 ((ULONGLONG)UKE_KBD_IDLE_MIN_INTERVAL_SECONDS * 10000000ULL));

        action = UkeKbdIdleRecoveryStep(
            InterlockedCompareExchange(&Ctx->IdleRecoveryPending, 0, 0) != 0,
            intervalOk,
            (int)InterlockedCompareExchange(&Ctx->IdleReauthFailures, 0, 0));

        if (action == UKE_KBD_IDLE_ACTION_REAUTH) {
            InterlockedExchange(&Ctx->AuthCompleted, 0);
            InterlockedExchange(&Ctx->AuthRetryCount, 0);
            InterlockedExchange(&Ctx->AuthPending, 1);
            InterlockedExchange(&Ctx->IdleRecoveryPending, 1);
            InterlockedExchange(&Ctx->IdleRecoveryFinished, 0);
            InterlockedExchange64(&Ctx->LastIdleRecoveryTick, (LONG64)now);
            Ctx->IdleRecoveryCount++;
            Ctx->IdleRecoveryLastAction = (ULONG)UKE_KBD_IDLE_ACTION_REAUTH;
            InterlockedExchange(&Ctx->DiagDirty, 1);
            return TRUE;
        }

        if (action == UKE_KBD_IDLE_ACTION_RESET) {
            /*
             * Queue one bounded MCU reset-pin pulse. UkeKbdSampleGpioStatusPin() and
             * UkeKbdPulseResetPin() issue synchronous GPIO I/O, registry writes and
             * KeDelayExecutionThread(), so they must never run in the DISPATCH_LEVEL
             * DiagTimer callback. EvtReadWorkItem performs them at PASSIVE_LEVEL
             * under ReadLock and then arms the normal reactivation pass.
             */
            InterlockedExchange(&Ctx->IdleRecoveryPending, 1);
            InterlockedExchange(&Ctx->IdleRecoveryFinished, 0);
            InterlockedExchange64(&Ctx->LastIdleRecoveryTick, (LONG64)now);
            InterlockedExchange(&Ctx->IdleReauthFailures, 0);
            Ctx->IdleRecoveryCount++;
            Ctx->IdleRecoveryLastAction = (ULONG)UKE_KBD_IDLE_ACTION_RESET;
            InterlockedExchange(&Ctx->IdleResetPending, 1);
            InterlockedExchange(&Ctx->DiagDirty, 1);
            return TRUE;
        }
    } else {
        /*
         * Traffic disarmed the gate. Keep the in-flight attempt and the failure
         * streak unless authentication actually recovered: a partial AUTH_START
         * reply refreshes LastLinkActivityTick without completing step 3, and
         * clearing here would make the two-failure MCU reset unreachable.
         */
        settledFailures = UkeKbdIdleSettle(
            0,
            InterlockedCompareExchange(&Ctx->IdleRecoveryPending, 0, 0) != 0,
            InterlockedCompareExchange(&Ctx->IdleRecoveryFinished, 0, 0) != 0,
            InterlockedCompareExchange(&Ctx->AuthCompleted, 0, 0) != 0,
            (int)InterlockedCompareExchange(&Ctx->IdleReauthFailures, 0, 0),
            &settledPending);
        InterlockedExchange(&Ctx->IdleRecoveryPending, settledPending);
        if (settledPending == 0) InterlockedExchange(&Ctx->IdleRecoveryFinished, 0);
        InterlockedExchange(&Ctx->IdleReauthFailures, settledFailures);
    }

    if (InterlockedCompareExchange(&Ctx->HeldInputMask, 0, 0) == 0) {
        return FALSE;
    }

    lastInput = InterlockedCompareExchange64(&Ctx->LastInputTick, 0, 0);
    if (lastInput != 0LL && now >= (ULONGLONG)lastInput &&
        (now - (ULONGLONG)lastInput) >= UKE_KBD_HEALTH_INPUT_ARM_WINDOW_100NS) {
        InterlockedExchange(&Ctx->ReleaseLostInputPending, 1);
        if (Ctx->TlmmPin116 != NULL) {
            BOOLEAN latched = (READ_REGISTER_ULONG(&Ctx->TlmmPin116[3U]) & 1U) != 0U;
            BOOLEAN high = (READ_REGISTER_ULONG(&Ctx->TlmmPin116[1U]) & 1U) != 0U;
            if (UkeKbdIrqCheckNeeded(TRUE, latched, high, FALSE)) {
                InterlockedExchange(&Ctx->IrqPending, 1);
            }
        }
        return TRUE;
    }
    return FALSE;
}

static VOID UkeKbdConsiderDeadline(ULONGLONG *Earliest, ULONGLONG Candidate)
{
    if (Candidate != 0 && (*Earliest == 0 || Candidate < *Earliest)) {
        *Earliest = Candidate;
    }
}

static VOID UkeKbdScheduleDeadlines(_In_ PUKE_KBD_CTX Ctx)
{
    KIRQL irql;
    ULONGLONG now = KeQueryInterruptTime();
    ULONGLONG deadline = 0;
    LONG64 last;

    KeAcquireSpinLock(&Ctx->TimerLock, &irql);
    if (Ctx->DeviceReady == 0 || Ctx->DiagTimer == NULL) {
        KeReleaseSpinLock(&Ctx->TimerLock, irql);
        return;
    }
    UkeKbdConsiderDeadline(&deadline, Ctx->DiagDirtyDue);
    UkeKbdConsiderDeadline(&deadline, Ctx->SlateRetryDue);
    UkeKbdConsiderDeadline(&deadline, Ctx->TabletPollDue);
    if (Ctx->DeadlineReadPending == 0) {
        if (Ctx->BootloaderRetryPending != 0 && Ctx->FwRetryInProgress == 0) {
            last = InterlockedCompareExchange64(&Ctx->LastFwRetryTick, 0, 0);
            UkeKbdConsiderDeadline(&deadline, last != 0 ? (ULONGLONG)last + UKE_KBD_FW_RETRY_INTERVAL_100NS : now);
        }
        if (Ctx->ActivationRetryPending != 0 && Ctx->HostInitDone == 0 &&
            Ctx->ActivationRetryCount < UKE_KBD_ACTIVATION_RETRY_MAX) {
            last = InterlockedCompareExchange64(&Ctx->LastActivationRetryTick, 0, 0);
            UkeKbdConsiderDeadline(&deadline, last != 0 ? (ULONGLONG)last + UKE_KBD_ACTIVATION_RETRY_INTERVAL_100NS : now);
        }
        if (Ctx->HostInitDone != 0 && Ctx->PogoConnected != 0) {
            if (Ctx->TlmmPin116 != NULL && Ctx->IrqGuardTicks == 0U) {
                /* 1 Hz lightweight TLMM pin 116 sentinel catches latched/low IRQs while idle. */
                UkeKbdConsiderDeadline(&deadline, now + 10000000ULL);
            }
            if (!Ctx->TabletHallActive && Ctx->AuthCompleted == 0 && Ctx->AuthRetryCount < UKE_KBD_AUTH_RETRY_MAX) {
                last = InterlockedCompareExchange64(&Ctx->LastAuthTick, 0, 0);
                UkeKbdConsiderDeadline(&deadline, last != 0 ? (ULONGLONG)last + UKE_KBD_AUTH_RETRY_INTERVAL_100NS : now);
            }
            if (Ctx->HeldInputMask != 0) {
                last = InterlockedCompareExchange64(&Ctx->LastInputTick, 0, 0);
                if (last != 0) {
                    UkeKbdConsiderDeadline(&deadline, (ULONGLONG)last + UKE_KBD_HEALTH_INPUT_ARM_WINDOW_100NS);
                }
            }
            /*
             * Gated idle/DRIPS recovery deadlines. The one-shot DiagTimer has to be
             * re-armed for every state the watchdog must re-sample, otherwise the
             * recovery gate never opens:
             *   - link silence threshold (LastLinkActivityTick + 10 s),
             *   - the monotonic Auth-bit-lost debounce,
             *   - an in-flight attempt that still has to be resolved,
             *   - an outstanding health probe reply window.
             * Re-check at 1 Hz once a threshold has passed so a silent link cannot
             * spin the timer.
             */
            last = InterlockedCompareExchange64(&Ctx->LastLinkActivityTick, 0, 0);
            if (last != 0) {
                ULONGLONG silentDue =
                    (ULONGLONG)last + ((ULONGLONG)UKE_KBD_IDLE_LINK_SILENT_SECONDS * 10000000ULL);
                UkeKbdConsiderDeadline(&deadline, silentDue > now ? silentDue : now + 10000000ULL);
            }
            if ((Ctx->LastPogoRawStatus & 0x04U) == 0U ||
                InterlockedCompareExchange(&Ctx->IdleRecoveryPending, 0, 0) != 0 ||
                InterlockedCompareExchange(&Ctx->IdleResetPending, 0, 0) != 0) {
                /* Debounce counters and pending attempts need a 1 Hz sample. */
                UkeKbdConsiderDeadline(&deadline, now + 10000000ULL);
            }
            if (InterlockedCompareExchange(&Ctx->ProbePending, 0, 0) != 0 ||
                InterlockedCompareExchange(&Ctx->ProbeOutstanding, 0, 0) != 0) {
                last = InterlockedCompareExchange64(&Ctx->LastProbeSentTick, 0, 0);
                {
                    ULONGLONG probeDue = last != 0
                        ? (ULONGLONG)last + UKE_KBD_HEALTH_PROBE_REPLY_WINDOW_100NS
                        : now + 10000000ULL;
                    UkeKbdConsiderDeadline(&deadline, probeDue > now ? probeDue : now + 10000000ULL);
                }
            }
        }
    }
    if (deadline != 0 && (Ctx->DiagDue == 0 || deadline < Ctx->DiagDue)) {
        Ctx->DiagDue = deadline > now ? deadline : now + 10000ULL;
        (void)WdfTimerStart(Ctx->DiagTimer, -(LONGLONG)(Ctx->DiagDue - now));
    }
    KeReleaseSpinLock(&Ctx->TimerLock, irql);
}

static VOID EvtDiagTimer(_In_ WDFTIMER Timer)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfTimerGetParentObject(Timer));
    ULONGLONG now = KeQueryInterruptTime();
    LONG64 last;
    BOOLEAN read = FALSE, diag = FALSE, slate = FALSE, tabletPoll = FALSE;
    KIRQL irql;

    KeAcquireSpinLock(&ctx->TimerLock, &irql);
    ctx->DiagDue = 0;
    if (ctx->DeviceReady == 0) {
        KeReleaseSpinLock(&ctx->TimerLock, irql);
        return;
    }
    if (ctx->DiagDirtyDue != 0 && now >= ctx->DiagDirtyDue) {
        ctx->DiagDirtyDue = 0;
        diag = InterlockedExchange(&ctx->DiagDirty, 0) != 0;
    }
    if (ctx->TabletPollDue != 0 && now >= ctx->TabletPollDue) {
        ctx->TabletPollDue = now + 2500000ULL;
        tabletPoll = TRUE;
    }
    if (ctx->SlateRetryDue != 0 && now >= ctx->SlateRetryDue) {
        ctx->SlateRetryDue = 0;
        slate = TRUE;
    }
    KeReleaseSpinLock(&ctx->TimerLock, irql);

    read = UkeKbdHealthWatchdog(ctx);
    if (tabletPoll && UkeKbdReplugReady(ctx, now)) read = TRUE;
    if (ctx->HostInitDone != 0 && ctx->TlmmPin116 != NULL) {
        if (ctx->PogoConnected != 0) {
            InterlockedExchange(&ctx->DetachedIrqSeen, 0);
            UkeKbdArmIrqGuard(ctx, FALSE, FALSE);
        } else if (tabletPoll && !ctx->TabletHallActive) {
            BOOLEAN latched = (READ_REGISTER_ULONG(&ctx->TlmmPin116[3U]) & 1U) != 0U;
            BOOLEAN high = (READ_REGISTER_ULONG(&ctx->TlmmPin116[1U]) & 1U) != 0U;
            if (!UkeKbdIrqCheckNeeded(TRUE, latched, high, FALSE)) {
                InterlockedExchange(&ctx->DetachedIrqSeen, 0);
            } else if (InterlockedCompareExchange(&ctx->DetachedIrqSeen, 1, 0) == 0) {
                InterlockedExchange(&ctx->IrqPending, 1);
                read = TRUE;
            }
        }
    }
    last = InterlockedCompareExchange64(&ctx->LastFwRetryTick, 0, 0);
    if (ctx->BootloaderRetryPending != 0 && ctx->FwRetryInProgress == 0 &&
        (last == 0 || now >= (ULONGLONG)last + UKE_KBD_FW_RETRY_INTERVAL_100NS)) {
        read = TRUE;
    }
    last = InterlockedCompareExchange64(&ctx->LastActivationRetryTick, 0, 0);
    if (ctx->ActivationRetryPending != 0 && ctx->HostInitDone == 0 &&
        ctx->ActivationRetryCount < UKE_KBD_ACTIVATION_RETRY_MAX &&
        (last == 0 || now >= (ULONGLONG)last + UKE_KBD_ACTIVATION_RETRY_INTERVAL_100NS)) {
        read = TRUE;
    }
    last = InterlockedCompareExchange64(&ctx->LastAuthTick, 0, 0);
    if (ctx->HostInitDone != 0 && ctx->PogoConnected != 0 &&
        !ctx->TabletHallActive && ctx->AuthCompleted == 0 && ctx->AuthRetryCount < UKE_KBD_AUTH_RETRY_MAX &&
        (last == 0 || now >= (ULONGLONG)last + UKE_KBD_AUTH_RETRY_INTERVAL_100NS)) {
        InterlockedExchange(&ctx->AuthPending, 1);
        read = TRUE;
    }
    if (diag && ctx->DiagWorkItem != NULL) {
        WdfWorkItemEnqueue(ctx->DiagWorkItem);
    }
    if (ctx->SlateWorkItem != NULL &&
        (tabletPoll || (slate && ctx->SlateSyncRetryCount < UKE_KBD_SLATE_SYNC_RETRY_MAX))) {
        WdfWorkItemEnqueue(ctx->SlateWorkItem);
    }
    if (read && ctx->ReadWorkItem != NULL &&
        InterlockedCompareExchange(&ctx->DeadlineReadPending, 1, 0) == 0) {
        WdfWorkItemEnqueue(ctx->ReadWorkItem);
    }
    UkeKbdScheduleDeadlines(ctx);
}

static VOID EvtLedRetryTimer(_In_ WDFTIMER Timer)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(WdfTimerGetParentObject(Timer));

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0 ||
        InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) == 0) {
        return;
    }

    if (InterlockedExchange(&ctx->ForceLedResync, 0) != 0 ||
        InterlockedCompareExchange(&ctx->LedAcked, 0, 0) == 0) {
        LONG desired = InterlockedCompareExchange(&ctx->DesiredCapsLed, 0, 0);
        InterlockedExchange(&ctx->PendingLedState, desired);
        if (ctx->LedWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->LedWorkItem);
        }
    }
}

static VOID EvtVhfGetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    PUKE_KBD_CTX ctx = (PUKE_KBD_CTX)VhfClientContext;
    uke_u8 featBuf[UKE_KBD_TP_FEATURE_LEN];
    uke_u32 written = 0U;
    uke_u8 tpMode = UKE_KBD_TP_INPUT_MODE_MOUSE;
    uke_u8 tpSel = 0x03U;
    uke_u8 curBl = 0x3CU;

    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (ctx != NULL) {
        curBl = ctx->BacklightLevel;
    }

    if (HidTransferPacket != NULL &&
        HidTransferPacket->reportBuffer != NULL &&
        UkeKbdBuildBacklightFeatureReport(HidTransferPacket->reportId, curBl, featBuf, sizeof(featBuf), &written) &&
        HidTransferPacket->reportBufferLen >= written) {
        RtlZeroMemory(HidTransferPacket->reportBuffer, HidTransferPacket->reportBufferLen);
        RtlCopyMemory(HidTransferPacket->reportBuffer, featBuf, written);
        if (ctx != NULL) {
            InterlockedIncrement(&ctx->BacklightFeatGetCount);
            UkeKbdMarkDiagDirty(ctx);
        }
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
        return;
    }

    if (ctx != NULL) {
        InterlockedIncrement(&ctx->TpGetFeatCount);
        tpMode = (uke_u8)(InterlockedCompareExchange(&ctx->TpInputMode, 0, 0) & 0xFFL);
        tpSel = (uke_u8)(InterlockedCompareExchange(&ctx->TpSelectiveFlags, 0, 0) & 0x03L);
    }

    if (HidTransferPacket != NULL &&
        HidTransferPacket->reportBuffer != NULL &&
        UkeKbdBuildFeatureReport(HidTransferPacket->reportId, tpMode, tpSel, featBuf, sizeof(featBuf), &written) &&
        HidTransferPacket->reportBufferLen >= written) {
        RtlCopyMemory(HidTransferPacket->reportBuffer, featBuf, written);
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
    } else {
        (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_INVALID_PARAMETER);
    }
}

static VOID EvtVhfSetFeature(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    PUKE_KBD_CTX ctx = (PUKE_KBD_CTX)VhfClientContext;

    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (ctx != NULL && HidTransferPacket != NULL && HidTransferPacket->reportBuffer != NULL &&
        HidTransferPacket->reportBufferLen >= 1U) {
        uke_u8 rid = HidTransferPacket->reportId;
        uke_u8 val = (HidTransferPacket->reportBufferLen >= 2U && HidTransferPacket->reportBuffer[0] == rid)
            ? HidTransferPacket->reportBuffer[1]
            : HidTransferPacket->reportBuffer[0];

        InterlockedIncrement(&ctx->TpSetFeatCount);
        if (rid == UKE_KBD_REPORT_ID_TP_MODE) {
            InterlockedExchange(&ctx->TpInputMode, (LONG)val);
        } else if (rid == UKE_KBD_REPORT_ID_TP_SEL) {
            InterlockedExchange(&ctx->TpSelectiveFlags, (LONG)(val & 0x03U));
        }
    }
    (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static VOID EvtVhfWriteReport(
    _In_ PVOID VhfClientContext,
    _In_ VHFOPERATIONHANDLE VhfOperationHandle,
    _In_opt_ PVOID VhfOperationContext,
    _In_ PHID_XFER_PACKET HidTransferPacket
)
{
    PUKE_KBD_CTX ctx = (PUKE_KBD_CTX)VhfClientContext;
    uke_u8 capsOn = 0U;
    uke_u8 blLevel = 0U;

    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (ctx != NULL && HidTransferPacket != NULL) {
        ULONG b0 = (HidTransferPacket->reportBuffer != NULL && HidTransferPacket->reportBufferLen >= 1U)
            ? (ULONG)HidTransferPacket->reportBuffer[0] : 0U;
        ULONG b1 = (HidTransferPacket->reportBuffer != NULL && HidTransferPacket->reportBufferLen >= 2U)
            ? (ULONG)HidTransferPacket->reportBuffer[1] : 0U;
        ctx->LastLedRawDw = ((ULONG)HidTransferPacket->reportId) |
                            (((ULONG)HidTransferPacket->reportBufferLen & 0xFFU) << 8U) |
                            (b0 << 16U) |
                            (b1 << 24U);

        if (UkeKbdParseLedOutputReport(
                HidTransferPacket->reportId,
                HidTransferPacket->reportBuffer,
                HidTransferPacket->reportBufferLen,
                &capsOn)) {
            ULONG nib = (((ULONG)HidTransferPacket->reportBufferLen & 0x03U) << 2U) |
                        ((capsOn != 0U) ? 2U : 0U) | 1U;
            ctx->LedHist = (ctx->LedHist << 4U) | nib;
            InterlockedExchange(&ctx->DesiredCapsLed, (LONG)capsOn);
            InterlockedExchange(&ctx->PendingLedState, (LONG)capsOn);
            InterlockedExchange(&ctx->LedAcked, 0);
            UkeKbdMarkDiagDirty(ctx);
            if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
                if (ctx->LedWorkItem != NULL) {
                    WdfWorkItemEnqueue(ctx->LedWorkItem);
                }
                if (ctx->LedRetryTimer != NULL) {
                    WdfTimerStart(ctx->LedRetryTimer, WDF_REL_TIMEOUT_IN_MS(80U));
                }
            }
        } else if (UkeKbdParseBacklightOutputReport(
                HidTransferPacket->reportId,
                HidTransferPacket->reportBuffer,
                HidTransferPacket->reportBufferLen,
                &blLevel)) {
            InterlockedExchange(&ctx->BacklightHostControlled, 1L);
            InterlockedIncrement(&ctx->BacklightHostWriteCount);
            ctx->LastBacklightHostLevel = (ULONG)blLevel;
            ctx->BacklightLevel = blLevel;
            InterlockedExchange(&ctx->PendingBacklightLevel, (LONG)blLevel);
            UkeKbdMarkDiagDirty(ctx);
            if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0 &&
                ctx->LedWorkItem != NULL) {
                WdfWorkItemEnqueue(ctx->LedWorkItem);
            }
        }
    }
    (void)VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
}

static NTSTATUS UkeKbdEnsureTargetsOpen(_In_ WDFDEVICE Device, _In_ PUKE_KBD_CTX Ctx)
{
    NTSTATUS status;

    if (Ctx->SpbTarget == NULL && Ctx->HasSpb) {
        UkeKbdRecordStep(UKE_KBD_STEP_OPEN_SPB);
        status = UkeKbdOpenResHubTarget(Device, Ctx->SpbConnId, GENERIC_READ | GENERIC_WRITE, &Ctx->SpbTarget);
        if (!NT_SUCCESS(status)) {
            UkeKbdRecordFailure(UKE_KBD_STEP_OPEN_SPB, status);
            return status;
        }
    }
    if (Ctx->GpioOutTarget == NULL && Ctx->HasGpioOut) {
        status = UkeKbdOpenResHubTarget(Device, Ctx->GpioOutConnId, GENERIC_WRITE, &Ctx->GpioOutTarget);
        UkeKbdWriteParamDword(L"GpioOutStatus", (ULONG)status);
    }
    if (Ctx->GpioStatusTarget == NULL && Ctx->HasGpioStatus) {
        status = UkeKbdOpenResHubTarget(Device, Ctx->GpioStatusConnId, GENERIC_READ, &Ctx->GpioStatusTarget);
        UkeKbdWriteParamDword(L"GpioStatusOpenSt", (ULONG)status);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);
    ULONG i, count = WdfCmResourceListGetCount(ResourcesTranslated);
    WDFINTERRUPT interrupt = NULL;
    NTSTATUS status;

    UkeKbdRecordStep(UKE_KBD_STEP_PREPARE_HW);
    ctx->HasSpb = FALSE;
    ctx->HasGpioOut = FALSE;
    ctx->HasGpioStatus = FALSE;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) {
            continue;
        }
        if (desc->Type == CmResourceTypeConnection &&
            desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_SERIAL &&
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C &&
            !ctx->HasSpb) {
            ctx->SpbConnId.LowPart = desc->u.Connection.IdLowPart;
            ctx->SpbConnId.HighPart = desc->u.Connection.IdHighPart;
            ctx->HasSpb = TRUE;
        } else if (desc->Type == CmResourceTypeConnection &&
                   desc->u.Connection.Class == CM_RESOURCE_CONNECTION_CLASS_GPIO &&
                   desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            if (!ctx->HasGpioOut) {
                ctx->GpioOutConnId.LowPart = desc->u.Connection.IdLowPart;
                ctx->GpioOutConnId.HighPart = desc->u.Connection.IdHighPart;
                ctx->HasGpioOut = TRUE;
            } else if (!ctx->HasGpioStatus) {
                ctx->GpioStatusConnId.LowPart = desc->u.Connection.IdLowPart;
                ctx->GpioStatusConnId.HighPart = desc->u.Connection.IdHighPart;
                ctx->HasGpioStatus = TRUE;
            }
        } else if (desc->Type == CmResourceTypeInterrupt && interrupt == NULL) {
            WDF_INTERRUPT_CONFIG irqCfg;
            if (ctx->Interrupt != NULL) {
                WdfObjectDelete(ctx->Interrupt);
                ctx->Interrupt = NULL;
            }
            WDF_INTERRUPT_CONFIG_INIT(&irqCfg, EvtInterruptIsr, NULL);
            irqCfg.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
            irqCfg.InterruptTranslated = desc;
            irqCfg.PassiveHandling = TRUE;
            irqCfg.EvtInterruptEnable = EvtInterruptEnable;
            irqCfg.EvtInterruptDisable = EvtInterruptDisable;
            status = WdfInterruptCreate(Device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &interrupt);
            if (!NT_SUCCESS(status)) {
                UkeKbdRecordFailure(UKE_KBD_STEP_PREPARE_HW, status);
                return status;
            }
            ctx->Interrupt = interrupt;
        }
    }

    if (!ctx->HasSpb || interrupt == NULL) {
        UkeKbdRecordFailure(UKE_KBD_STEP_PREPARE_HW, STATUS_DEVICE_CONFIGURATION_ERROR);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    if (ctx->ReadWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtReadWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->ReadWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->LedWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtLedWorkItem);
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->LedWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->DiagWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtDiagWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->DiagWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->SlateWorkItem == NULL) {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtSlateWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = Device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->SlateWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->SlatePnpNotifEntry == NULL) {
        (void)IoRegisterPlugPlayNotification(
            EventCategoryDeviceInterfaceChange,
            PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES,
            (PVOID)&GUID_UKE_GPIOBUTTONS_LAPTOPSLATE_INTERFACE,
            WdfDriverWdmGetDriverObject(WdfDeviceGetDriver(Device)),
            UkeKbdSlatePnpNotifyCallback,
            ctx,
            &ctx->SlatePnpNotifEntry
        );
    }

    if (ctx->DiagTimer == NULL) {
        WDF_TIMER_CONFIG tCfg;
        WDF_OBJECT_ATTRIBUTES tAttrs;
        WDF_TIMER_CONFIG_INIT(&tCfg, EvtDiagTimer);
        tCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
        tAttrs.ParentObject = Device;
        status = WdfTimerCreate(&tCfg, &tAttrs, &ctx->DiagTimer);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->LedRetryTimer == NULL) {
        WDF_TIMER_CONFIG tCfg;
        WDF_OBJECT_ATTRIBUTES tAttrs;
        WDF_TIMER_CONFIG_INIT(&tCfg, EvtLedRetryTimer);
        tCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&tAttrs);
        tAttrs.ParentObject = Device;
        status = WdfTimerCreate(&tCfg, &tAttrs, &ctx->LedRetryTimer);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    if (ctx->HrPollTimer == NULL) {
        ctx->HrPollTimer = ExAllocateTimer(UkeKbdHrPollTimerCb, ctx, EX_TIMER_HIGH_RESOLUTION);
    }

    if (ctx->TlmmPin116 == NULL) {
        PHYSICAL_ADDRESS pa;
        pa.QuadPart = 0x0F174000LL; /* SM7675 TLMM GPIO 116 (Nanosic IRQ), H9 read-only */
        ctx->TlmmPin116 = (volatile ULONG *)MmMapIoSpaceEx(pa, 0x1000U, PAGE_READONLY | PAGE_NOCACHE);
    }

    status = UkeKbdEnsureTargetsOpen(Device, ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeKbdRecordStep(UKE_KBD_STEP_PREPARE_HW_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    InterlockedExchange(&ctx->DeviceReady, 0);
    if (ctx->SlatePnpNotifEntry != NULL) {
        (void)IoUnregisterPlugPlayNotificationEx(ctx->SlatePnpNotifEntry);
        ctx->SlatePnpNotifEntry = NULL;
    }
    if (ctx->DiagTimer != NULL) {
        WdfTimerStop(ctx->DiagTimer, TRUE);
    }
    if (ctx->LedRetryTimer != NULL) {
        WdfTimerStop(ctx->LedRetryTimer, TRUE);
    }
    if (ctx->HrPollTimer != NULL) {
        EXT_DELETE_PARAMETERS delParams;
        ExInitializeDeleteTimerParameters(&delParams);
        (void)ExDeleteTimer(ctx->HrPollTimer, TRUE, TRUE, &delParams);
        ctx->HrPollTimer = NULL;
    }
    /*
     * Bounded wait instead of unbounded WdfWorkItemFlush. If a work item is
     * still using the SPB/GPIO targets or the mapped TLMM page after 5 s, leave
     * those resources allocated (leak) rather than tear them down under it.
     */
    if (!UkeKbdWaitForWorkItems(ctx)) {
        return STATUS_SUCCESS;
    }
    if (ctx->SpbTarget != NULL) {
        WdfIoTargetClose(ctx->SpbTarget);
        WdfObjectDelete(ctx->SpbTarget);
        ctx->SpbTarget = NULL;
    }
    if (ctx->GpioOutTarget != NULL) {
        WdfIoTargetClose(ctx->GpioOutTarget);
        WdfObjectDelete(ctx->GpioOutTarget);
        ctx->GpioOutTarget = NULL;
    }
    if (ctx->GpioStatusTarget != NULL) {
        WdfIoTargetClose(ctx->GpioStatusTarget);
        WdfObjectDelete(ctx->GpioStatusTarget);
        ctx->GpioStatusTarget = NULL;
    }
    if (ctx->Interrupt != NULL) {
        WdfObjectDelete(ctx->Interrupt);
        ctx->Interrupt = NULL;
    }
    if (ctx->TlmmPin116 != NULL) {
        MmUnmapIoSpace((PVOID)ctx->TlmmPin116, 0x1000U);
        ctx->TlmmPin116 = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    UkeKbdRecordStep(UKE_KBD_STEP_D0_ENTRY);
    if (!UkeKbdWaitForWorkItems(ctx)) {
        return STATUS_IO_TIMEOUT;
    }
    InterlockedExchange(&ctx->FwUploadAttempted, 0);
    InterlockedExchange(&ctx->VersionQueried, 0);
    InterlockedExchange(&ctx->HostInitDone, 0);
    InterlockedExchange(&ctx->NeedReactivate, 0);
    InterlockedExchange(&ctx->AuthCompleted, 0);
    InterlockedExchange(&ctx->AuthRetryCount, 0);
    InterlockedExchange(&ctx->ReleaseLostInputPending, 0);
    InterlockedExchange(&ctx->SlateSynced, -1L);
    InterlockedExchange(&ctx->SlateSyncRetryCount, 0L);
    InterlockedExchange(&ctx->BootloaderSeen, 0);
    InterlockedExchange(&ctx->BootloaderRetryPending, 0);
    InterlockedExchange(&ctx->BootloaderConfirmed, 0);
    InterlockedExchange(&ctx->ActivationRetryPending, 0);
    InterlockedExchange(&ctx->ActivationRetryCount, 0);
    InterlockedExchange64(&ctx->LastActivationRetryTick, 0);
    InterlockedExchange(&ctx->FwUploadDoneFlag, 0);
    InterlockedExchange(&ctx->FwBootloaderDetected, 0);
    InterlockedExchange(&ctx->FwActivationPending, 0);
    UkeKbdClearBootloaderFrameStreak(&ctx->BootloaderFrameStreak, &ctx->LastBootloaderFrameTick);
    InterlockedExchange(&ctx->HealthStallPending, 0);
    InterlockedExchange(&ctx->ProbeTimeoutPending, 0);
    InterlockedExchange(&ctx->NonHidBurstStreak, 0);
    InterlockedExchange64(&ctx->LastFullResetTick, 0);
    ctx->PowerCyclesSinceInput = 0U;
    UkeKbdResetHealthProbeState(ctx);
    InterlockedExchange(&ctx->ProbeFailStreak, 0);
    InterlockedExchange(&ctx->ProbeNoInputCount, 0);
    InterlockedExchange(&ctx->HealthStallTicks, 0);
    InterlockedExchange(&ctx->InputStallTicks, 0);
    UkeKbdClearIdleState(ctx);
    InterlockedExchange64(&ctx->LastIdleRecoveryTick, 0);
    InterlockedExchange64(&ctx->LastLinkActivityTick, (LONG64)KeQueryInterruptTime());
    InterlockedExchange64(&ctx->LastInputTick, 0);
    UkeKbdHealthInit(&ctx->Health, ctx->VhfReportCount);

    status = UkeKbdEnsureTargetsOpen(Device, ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeKbdPulseResetPin(ctx);
    UkeKbdSampleGpioStatusPin(ctx);

    if (ctx->VhfHandle != NULL && !ctx->VhfStarted) {
        UkeKbdRecordStep(UKE_KBD_STEP_VHF_START);
        status = VhfStart(ctx->VhfHandle);
        if (!NT_SUCCESS(status)) {
            UkeKbdRecordFailure(UKE_KBD_STEP_VHF_START, status);
            return status;
        }
        ctx->VhfStarted = TRUE;
    }

    UkeKbdReleaseLostInput(ctx);
    InterlockedExchange(&ctx->DetachedIrqSeen, 0);
    ctx->IrqGuardGeneration = -1;
    ctx->TabletPollDue = KeQueryInterruptTime();
    InterlockedExchange(&ctx->DeviceReady, 1);
    UkeKbdMarkDiagDirty(ctx);
    UkeKbdRecordStep(UKE_KBD_STEP_D0_ENTRY_OK);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);

    KIRQL irql;
    KeAcquireSpinLock(&ctx->TimerLock, &irql);
    InterlockedExchange(&ctx->DeviceReady, 0);
    ctx->DiagDue = 0;
    ctx->DiagDirtyDue = 0;
    ctx->SlateRetryDue = 0;
    ctx->TabletPollDue = 0;
    InterlockedExchange(&ctx->DeadlineReadPending, 0);
    ctx->IrqGuardTicks = 0;
    KeReleaseSpinLock(&ctx->TimerLock, irql);
    if (ctx->DiagTimer != NULL) {
        WdfTimerStop(ctx->DiagTimer, TRUE);
    }
    if (ctx->LedRetryTimer != NULL) {
        WdfTimerStop(ctx->LedRetryTimer, TRUE);
    }
    if (ctx->HrPollTimer != NULL) {
        (void)ExCancelTimer(ctx->HrPollTimer, NULL);
    }
    if (!UkeKbdWaitForWorkItems(ctx)) {
        /* A work item may still own the SPB/GPIO targets; skip the sleep writes. */
        return STATUS_SUCCESS;
    }
    UkeKbdReleaseLostInput(ctx);
    if (ctx->SpbTarget != NULL && InterlockedCompareExchange(&ctx->HostInitDone, 0, 0) != 0) {
        /* Set keyboard power low (0x25 = 0x00) cleanly before driving sleep_pin = 0. */
        (void)UkeKbdSendHostCmd1(ctx, 0x31U, 0x38U, 0x25U, 0x00U);
    }
    if (ctx->GpioOutTarget != NULL) {
        /* Nanosic_PM_sleep: keep reset_pin=1, drive sleep_pin=0. */
        (void)UkeKbdWriteGpioOutPins(ctx, 0x02U);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceSelfManagedIoInit(_In_ WDFDEVICE Device)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);

    UkeKbdWriteParamDword(L"FailStep", 0);
    UkeKbdWriteParamDword(L"LastError", 0);
    UkeKbdDumpGicdAndTlmmDiag();
    UkeKbdRecordStep(UKE_KBD_STEP_SELF_MANAGED_OK);
    /* Probe I2C3 @ 0x4C once after wake/interrupt setup to verify Nanosic ACK & drain any latched boot packet. */
    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
        InterlockedExchange(&ctx->IrqPending, 1);
        if (ctx->ReadWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->ReadWorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceSelfManagedIoRestart(_In_ WDFDEVICE Device)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);

    if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) != 0) {
        InterlockedExchange(&ctx->IrqPending, 1);
        if (ctx->ReadWorkItem != NULL) {
            WdfWorkItemEnqueue(ctx->ReadWorkItem);
        }
    }
    return STATUS_SUCCESS;
}

static VOID EvtDeviceSelfManagedIoCleanup(_In_ WDFDEVICE Device)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(Device);
    InterlockedExchange(&ctx->DeviceReady, 0);
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, TRUE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
}

static VOID EvtDeviceCleanup(_In_ WDFOBJECT Object)
{
    PUKE_KBD_CTX ctx = UkeKbdGetCtx((WDFDEVICE)Object);
    InterlockedExchange(&ctx->DeviceReady, 0);
    if (ctx->VhfHandle != NULL) {
        VhfDelete(ctx->VhfHandle, (KeGetCurrentIrql() == PASSIVE_LEVEL) ? TRUE : FALSE);
        ctx->VhfHandle = NULL;
        ctx->VhfStarted = FALSE;
    }
}

static VOID EvtKbdFileCleanup(_In_ WDFFILEOBJECT FileObject)
{
    WDFDEVICE device = WdfFileObjectGetDevice(FileObject);
    PUKE_KBD_CTX ctx = (device != NULL) ? UkeKbdGetCtx(device) : NULL;
    PUKE_KBD_FILE_CTX fctx = UkeKbdGetFileCtx(FileObject);

    if (ctx != NULL && fctx != NULL &&
        InterlockedExchange(&fctx->ClaimedHotkey, 0L) != 0L) {
        InterlockedDecrement(&ctx->HotkeyOwnerCount);
        UkeKbdMarkDiagDirty(ctx);
    }
}

static VOID EvtKbdIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PUKE_KBD_CTX ctx = UkeKbdGetCtx(device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;

    UNREFERENCED_PARAMETER(OutputBufferLength);

    if (IoControlCode == IOCTL_UKE_KBD_CLAIM_HOTKEY) {
        WDFFILEOBJECT fileObj = WdfRequestGetFileObject(Request);
        PUKE_KBD_FILE_CTX fctx = (fileObj != NULL) ? UkeKbdGetFileCtx(fileObj) : NULL;
        ULONG claim = 1U;

        if (fctx == NULL) {
            WdfRequestComplete(Request, STATUS_INVALID_HANDLE);
            return;
        }
        if (InputBufferLength >= sizeof(ULONG)) {
            PULONG inVal = NULL;
            status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&inVal, NULL);
            if (!NT_SUCCESS(status)) {
                WdfRequestComplete(Request, status);
                return;
            }
            claim = (*inVal != 0U) ? 1U : 0U;
        }
        if (claim != 0U) {
            if (InterlockedExchange(&fctx->ClaimedHotkey, 1L) == 0L) {
                InterlockedIncrement(&ctx->HotkeyOwnerCount);
                UkeKbdMarkDiagDirty(ctx);
            }
        } else {
            if (InterlockedExchange(&fctx->ClaimedHotkey, 0L) != 0L) {
                InterlockedDecrement(&ctx->HotkeyOwnerCount);
                UkeKbdMarkDiagDirty(ctx);
            }
        }
        WdfRequestComplete(Request, STATUS_SUCCESS);
        return;
    }

    if (IoControlCode == IOCTL_UKE_KBD_TRIGGER_BACKLIGHT) {
        PULONG inMask = NULL;
        ULONG rawMask;

        if (InputBufferLength < sizeof(ULONG)) {
            WdfRequestComplete(Request, STATUS_BUFFER_TOO_SMALL);
            return;
        }
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(ULONG), (PVOID *)&inMask, NULL);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
            return;
        }
        rawMask = *inMask;
        if (rawMask == 0U || (rawMask & ~UKE_KBD_BL_BTN_VALID_MASK) != 0U) {
            WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        if (InterlockedCompareExchange(&ctx->DeviceReady, 0, 0) == 0) {
            WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
            return;
        }
        UkeKbdTriggerBacklightAction(ctx, (uke_u8)rawMask);
        UkeKbdMarkDiagDirty(ctx);
        WdfRequestComplete(Request, STATUS_SUCCESS);
        return;
    }

    WdfRequestComplete(Request, status);
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDFDEVICE device;
    PUKE_KBD_CTX ctx;
    VHF_CONFIG vhfCfg;

    UNREFERENCED_PARAMETER(Driver);

    UkeKbdRecordStep(UKE_KBD_STEP_DEVICE_ADD);

    {
        DECLARE_CONST_UNICODE_STRING(devName, L"\\Device\\UkeKbd");
        status = WdfDeviceInitAssignName(DeviceInit, &devName);
        if (!NT_SUCCESS(status)) {
            UkeKbdRecordFailure(UKE_KBD_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    status = WdfDeviceInitAssignSDDLString(DeviceInit, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!NT_SUCCESS(status)) {
        UkeKbdRecordFailure(UKE_KBD_STEP_DEVICE_ADD, status);
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    pnpCfg.EvtDeviceSelfManagedIoInit = EvtDeviceSelfManagedIoInit;
    pnpCfg.EvtDeviceSelfManagedIoRestart = EvtDeviceSelfManagedIoRestart;
    pnpCfg.EvtDeviceSelfManagedIoCleanup = EvtDeviceSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    {
        WDF_FILEOBJECT_CONFIG fileCfg;
        WDF_OBJECT_ATTRIBUTES fileAttrs;
        WDF_FILEOBJECT_CONFIG_INIT(&fileCfg, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, EvtKbdFileCleanup);
        fileCfg.FileObjectClass = WdfFileObjectWdfCanUseFsContext2;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fileAttrs, UKE_KBD_FILE_CTX);
        WdfDeviceInitSetFileObjectConfig(DeviceInit, &fileCfg, &fileAttrs);
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_KBD_CTX);
    devAttrs.EvtCleanupCallback = EvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        UkeKbdRecordFailure(UKE_KBD_STEP_DEVICE_ADD, status);
        return status;
    }

    ctx = UkeKbdGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    KeInitializeSpinLock(&ctx->TimerLock);
    ctx->Device = device;
    KeInitializeEvent(&ctx->WorkItemsIdleEvent, NotificationEvent, TRUE);
    ctx->PendingLedState = -1L;
    ctx->PendingBacklightLevel = -1L;
    ctx->BacklightHostControlled = 0L;
    ctx->SlateDesired = -1L;
    ctx->SlateSynced = -1L;
    ctx->SlateObserved = -1L;
    ctx->TpInputMode = (LONG)UKE_KBD_TP_INPUT_MODE_MOUSE;
    ctx->TpSelectiveFlags = 0x03L;
    ctx->BacklightLevel = 0x3CU;

    {
        WDF_OBJECT_ATTRIBUTES lockAttrs;
        WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
        lockAttrs.ParentObject = device;
        status = WdfWaitLockCreate(&lockAttrs, &ctx->ReadLock);
        if (!NT_SUCCESS(status)) {
            UkeKbdRecordFailure(UKE_KBD_STEP_DEVICE_ADD, status);
            return status;
        }
    }

    VHF_CONFIG_INIT(&vhfCfg, WdfDeviceWdmGetDeviceObject(device), UKE_KBD_HID_DESC_LEN, (PUCHAR)g_UkeKbdHidDescriptor);
    vhfCfg.VhfClientContext = ctx;
    vhfCfg.VendorID = UKE_KBD_VID;
    vhfCfg.ProductID = UKE_KBD_PID;
    vhfCfg.VersionNumber = 0x0100U;
    vhfCfg.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    vhfCfg.EvtVhfAsyncOperationSetFeature = EvtVhfSetFeature;
    vhfCfg.EvtVhfAsyncOperationWriteReport = EvtVhfWriteReport;

    UkeKbdRecordStep(UKE_KBD_STEP_VHF_CREATE);
    status = VhfCreate(&vhfCfg, &ctx->VhfHandle);
    if (!NT_SUCCESS(status)) {
        UkeKbdRecordFailure(UKE_KBD_STEP_VHF_CREATE, status);
        return status;
    }

    {
        UNICODE_STRING linkName;
        WDF_IO_QUEUE_CONFIG qCfg;
        RtlInitUnicodeString(&linkName, L"\\DosDevices\\UkeKbd");
        (void)WdfDeviceCreateSymbolicLink(device, &linkName);

        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
        qCfg.PowerManaged = WdfFalse;
        qCfg.EvtIoDeviceControl = EvtKbdIoDeviceControl;
        (void)WdfIoQueueCreate(device, &qCfg, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    }

    UkeKbdRecordStep(UKE_KBD_STEP_DEVICE_ADD_OK);
    return STATUS_SUCCESS;
}

DRIVER_INITIALIZE DriverEntry;

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UkeKbdInitTelemetryPath(RegistryPath);
    UkeKbdWriteParamDword(L"FailStep", 0);
    UkeKbdWriteParamDword(L"LastError", 0);
    UkeKbdRecordStep(UKE_KBD_STEP_DRIVER_ENTRY);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UkeKbdRecordFailure(UKE_KBD_STEP_DRIVER_ENTRY, status);
    }
    return status;
}
