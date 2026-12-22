// SPDX-License-Identifier: MIT
#pragma once

/*
 * Internal kernel-mode bridge between uke_wpss.c (KMDF HW / PIL / SMMU / QMI / CE / DP / WMI)
 * and uke_wpss_wificx.cpp (Windows 11 WiFiCx 1.2 + NetAdapterCx 2.5 adapter layer).
 *
 * Lock hierarchy (strictly ordered, NEVER invert):
 *   1. UkeWpssWifiLock (WDFWAITLOCK, PASSIVE_LEVEL, bounded 20 s)
 *   2. DpTxLock        (KSPIN_LOCK,  DISPATCH_LEVEL)
 *   3. RxRingLock / BssLock (KSPIN_LOCK, DISPATCH_LEVEL)
 */

/*
 * Release / WDI-close DiagStep sub-codes (0x100..). They are written through
 * UkeWpssWifiWriteDiag (registry telemetry) and never while ctx->Lock is held,
 * so a wedged lock cannot also wedge the telemetry trail.
 */
#define UKE_WPSS_DIAG_STEP_RELEASE_ENTER        0x100U
#define UKE_WPSS_DIAG_STEP_RELEASE_PRE_STOP     0x101U
#define UKE_WPSS_DIAG_STEP_RELEASE_POST_STOP    0x102U
#define UKE_WPSS_DIAG_STEP_RELEASE_PRE_FLUSH    0x103U
#define UKE_WPSS_DIAG_STEP_RELEASE_POST_FLUSH   0x104U
#define UKE_WPSS_DIAG_STEP_RELEASE_PRE_LOCK     0x105U
#define UKE_WPSS_DIAG_STEP_RELEASE_POST_LOCK    0x106U
#define UKE_WPSS_DIAG_STEP_RELEASE_POST_F2B     0x107U
#define UKE_WPSS_DIAG_STEP_RELEASE_POST_UNMAP   0x108U
#define UKE_WPSS_DIAG_STEP_STOP_POLL_TIMEOUT    0x109U
#define UKE_WPSS_DIAG_STEP_CLOSE_ENTER          0x110U
#define UKE_WPSS_DIAG_STEP_CLOSE_PRE_SHUTDOWN   0x111U
#define UKE_WPSS_DIAG_STEP_CLOSE_POST_SHUTDOWN  0x112U
#define UKE_WPSS_DIAG_STEP_D0EXIT_ENTER         0x113U
#define UKE_WPSS_DIAG_STEP_D0EXIT_POST_DISC     0x114U
#define UKE_WPSS_DIAG_STEP_D0EXIT_POST_STOP     0x115U
#define UKE_WPSS_DIAG_STEP_D0EXIT_DEGRADED      0x116U
#define UKE_WPSS_DIAG_STEP_D0ENTRY_RESUME_FAIL  0x117U
#define UKE_WPSS_DIAG_STEP_WDOG_RESTART         0x118U
#define UKE_WPSS_DIAG_STEP_CMD_QUIESCE_TIMEOUT  0x12EU

/*
 * Cross-translation-unit timing contract:
 *  - the WDI command work item is quiesced (bounded) before the poll thread is
 *    stopped on release, so a BootStack in flight cannot restart polling;
 *  - the poll-thread stop wait covers one 20 s ctx->Lock wait plus a 2 s poll
 *    iteration and margin.
 *  - D0Exit uses much tighter bounds so power-down IRPs never block for 35 s+.
 */
#define UKE_WPSS_CMD_QUIESCE_TIMEOUT_MS         10000U
#define UKE_WPSS_POLL_STOP_TIMEOUT_MS           25000U
#define UKE_WPSS_D0EXIT_QUIESCE_TIMEOUT_MS      2000U
#define UKE_WPSS_D0EXIT_POLL_STOP_TIMEOUT_MS    3000U
#define UKE_WPSS_D0EXIT_SHUTDOWN_BUDGET_MS     12000U

#ifdef UKE_KERNEL_BUILD

#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#pragma warning(pop)

#include "uke_wpss_dp.h"
#include "uke_wpss_wmi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*PFN_UKE_WIFI_ON_MGMT_RX)(
    void *CbCtx,
    UINT16 FrameCtrl,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    const UINT8 *FrameBuf,
    UINT32 FrameLen
);

typedef void (*PFN_UKE_WIFI_ON_RX_ETH)(
    void *CbCtx,
    const UINT8 *EthFrame,
    UINT32 FrameLen,
    const UKE_DP_RX_META *Meta
);

typedef void (*PFN_UKE_WIFI_ON_TX_COMP)(
    void *CbCtx,
    UINT32 SwCookie,
    UINT32 ReleaseStatus
);

typedef void (*PFN_UKE_WIFI_ON_LINK_LOST)(
    void *CbCtx,
    UINT32 VdevId,
    UINT32 Reason
);

/* --- Hooks called BY uke_wpss.c INTO uke_wpss_wificx.cpp --- */
NTSTATUS UkeWifiOnDeviceInit(_Inout_ PWDFDEVICE_INIT DeviceInit);
NTSTATUS UkeWifiOnDeviceCreated(_In_ WDFDEVICE Device);
NTSTATUS UkeWifiOnPrepareHardware(_In_ WDFDEVICE Device);
VOID UkeWpssPollReference(WDFDEVICE Device);
VOID UkeWpssPollDereference(WDFDEVICE Device);
VOID UkeWifiSignalPoll(_In_ WDFDEVICE Device);
BOOLEAN UkeWpssWifiNeedsPollRetry(_In_ WDFDEVICE Device);
VOID UkeWifiOnD0Entry(_In_ WDFDEVICE Device);
NTSTATUS UkeWifiOnD0EntryPostInterruptsEnabled(_In_ WDFDEVICE Device);
NTSTATUS UkeWifiOnD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE Target);
VOID UkeWifiOnSurpriseRemoval(_In_ WDFDEVICE Device);
typedef enum {
    UkeLogEnter = 1, UkeLogSuspend, UkeLogExit, UkeLogRemove, UkeLogRelease,
    UkeLogStart, UkeLogReady, UkeLogStop, UkeLogStopped, UkeLogWatchdog,
    UkeLogQueue, UkeLogTake, UkeLogAck, UkeLogFinish, UkeLogCancel, UkeLogAbort,
    UkeLogAdapter, UkeLogRxCancel, UkeLogTxCancel, UkeLogPower, UkeLogRestart,
    UkeLogPil, UkeLogQmi, UkeLogScan, UkeLogReceive, UkeLogIndicate, UkeLogDisconnect,
    UkeLogHibernate, UkeLogPas, UkeLogPasStop, UkeLogRecovery, UkeLogQmiProgress,
    UkeLogSmmu
} UKE_WIFI_EVENT;
VOID UkeWpssRecord(_In_ WDFDEVICE Device, UKE_WIFI_EVENT Event, ULONG Detail, ULONG Value);
VOID UkeWpssReportResumeFailure(_In_ WDFDEVICE Device, _In_ ULONG Attempt, _In_ NTSTATUS Reason);
BOOLEAN UkeWpssClaimBoot(_In_ WDFDEVICE Device, _Out_ ULONG *Attempt);
VOID UkeWpssQuiesce(_In_ WDFDEVICE Device, NTSTATUS Reason, BOOLEAN Leave);
BOOLEAN UkeWpssCanReuse(_In_ WDFDEVICE Device);
NTSTATUS UkeWifiOnSelfManagedIoSuspend(_In_ WDFDEVICE Device);
NTSTATUS UkeWifiOnSelfManagedIoRestart(_In_ WDFDEVICE Device);
VOID UkeWifiOnWdogFault(_In_ WDFDEVICE Device);
/* Release-side teardown, in this exact order:
 *   1. UkeWifiQuiesceCmdWorkItem()  (bounded UKE_WPSS_CMD_QUIESCE_TIMEOUT_MS)
 *   2. UkeWifiStopPollThread()      (bounded UKE_WPSS_POLL_STOP_TIMEOUT_MS)
 *   3. UkeWpssWifiShutdownStack()
 * Returns non-success when the poll thread could not be stopped. The caller
 * must then fail the release and skip ShutdownStack/unmap/free (fail-safe:
 * the leaked thread may still touch the control stack). */
NTSTATUS UkeWifiOnReleaseHardware(_In_ WDFDEVICE Device);

/* Called after a successful REAL BootStack (one that actually re-ran PIL):
 * clears the latched WiFiCx watchdog-dump flag so the watchdog can re-arm.
 * Never called by the idempotent fast path. */
VOID     UkeWifiOnStackBooted(_In_ WDFDEVICE Device);

/* TRUE when removal failed: UkeWifiStopPollThread() could not prove the poll
 * thread stopped (PollLeaked), or the fail-safe release aborted even though a
 * stop was still in progress (ReleaseFailed). The KTHREAD/WDM device-object
 * references are then intentionally leaked and ReleaseHardware freed nothing.
 * WDF still destroys its own objects and contexts at removal, so this latch is
 * a last-resort guard only: it does NOT make those frees use-after-free-safe. */
BOOLEAN  UkeWifiIsPollThreadLeaked(_In_ WDFDEVICE Device);

/* TRUE when the poll thread has been asked to stop (Removing). Checked between
 * poll work items so a stop request is honoured inside a single iteration. */
BOOLEAN  UkeWpssWifiPollAbortRequested(_In_ WDFDEVICE Device);
BOOLEAN  UkeWifiTaskAborting(_In_ WDFDEVICE Device);
BOOLEAN  UkeWifiCommandsQuiescing(_In_ WDFDEVICE Device);

/* F2B IOCTL / release serialization with the WDI command work item:
 * quiesce gates new BootStack attempts, then waits (<= TimeoutMs) for the
 * current work item to go idle; resume clears the gate. ReleaseHardware
 * quiesces but never resumes: after it starts, no boot may reopen the stack. */
NTSTATUS UkeWifiQuiesceCmdWorkItem(_In_ WDFDEVICE Device, _In_ ULONG TimeoutMs);
VOID     UkeWifiResumeCmdWorkItem(_In_ WDFDEVICE Device);

/* --- Operations called BY uke_wpss_wificx.cpp INTO uke_wpss.c --- */
VOID UkeWpssWifiRegisterCallbacks(
    _In_ WDFDEVICE Device,
    _In_opt_ PFN_UKE_WIFI_ON_MGMT_RX OnMgmtRx,
    _In_opt_ PFN_UKE_WIFI_ON_RX_ETH OnRxEth,
    _In_opt_ PFN_UKE_WIFI_ON_TX_COMP OnTxComp,
    _In_opt_ void *CbCtx
);

VOID UkeWpssWifiRegisterLinkLostCallback(
    _In_ WDFDEVICE Device,
    _In_opt_ PFN_UKE_WIFI_ON_LINK_LOST OnLinkLost
);

/* Full WPSS boot (PowerOn -> PIL -> SMMU -> QMI Mission -> WMI Init + DP UMAC/HTT + TxPools) */
NTSTATUS UkeWpssWifiPublishReady(_In_ WDFDEVICE Device, ULONG Attempt);
NTSTATUS UkeWpssWifiBootStack(_In_ WDFDEVICE Device);

/* Clean WPSS shutdown (WMI/DP/CE/QMI/SMMU/PIL/Power) */
NTSTATUS UkeWpssWifiShutdownStack(_In_ WDFDEVICE Device);
NTSTATUS UkeWpssWifiShutdownStackEx(_In_ WDFDEVICE Device, _In_ ULONG BudgetMs);

/* Immediately disable BAR MMIO access across all IRQLs (including DISPATCH_LEVEL TX). */
VOID UkeWpssWifiDisableBarMmio(_In_ WDFDEVICE Device);

/* Control-path lock (PASSIVE_LEVEL only, bounded 20 s). Re-checks
 * ShutdownInProgress after acquiring; STATUS_DEVICE_BUSY on timeout or when a
 * shutdown owns the stack (the lock is NOT held in either failure case). */
NTSTATUS UkeWpssWifiLock(_In_ WDFDEVICE Device);
VOID UkeWpssWifiUnlock(_In_ WDFDEVICE Device);

/* Accessors (caller holds UkeWpssWifiLock for WMI/DP control ops) */
UKE_WMI_CTX  *UkeWpssWifiGetWmiCtx(_In_ WDFDEVICE Device);
UKE_DP_STATE *UkeWpssWifiGetDpState(_In_ WDFDEVICE Device);
BOOLEAN       UkeWpssWifiIsStackReady(_In_ WDFDEVICE Device);
/* TRUE while the F2B orchestrator owns/tears down the stack. Checked by the
 * poll-thread start path and after BootStack returns so a WDI boot that raced
 * with a shutdown never opens the stack or restarts polling. */
BOOLEAN       UkeWpssWifiIsShutdownInProgress(_In_ WDFDEVICE Device);
VOID          UkeWpssWifiGetPermanentMac(_In_ WDFDEVICE Device, _Out_writes_bytes_(6) UINT8 OutMac[6]);
UINT64        UkeWpssWifiGetTimeUs(_In_ WDFDEVICE Device);

/* Poll WMI RX (CE2) + HTT RX (CE1) + REO RX + WBM TX completions (PASSIVE_LEVEL) */
UINT32 UkeWpssWifiPollOnce(_In_ WDFDEVICE Device, _Out_ BOOLEAN *TxOutstanding);

/* Transmit an Ethernet II frame via TCL_DATA[0] (safe at <= DISPATCH_LEVEL!) */
NTSTATUS UkeWpssWifiTransmitEthFrame(
    _In_ WDFDEVICE Device,
    _In_reads_bytes_(FrameLen) const UINT8 *EthFrame,
    _In_ UINT32 FrameLen,
    _In_reads_bytes_(6) const UINT8 PeerBssid[6],
    _In_ UINT8 VdevId,
    _In_ UINT8 EncryptType,
    _In_ UINT8 Tid,
    _Out_opt_ UINT32 *OutTxCookie
);

/* Write WiFiCx diagnostic DWORD into Parameters\Diag (NEVER ZwFlushKey) */
VOID UkeWpssWifiWriteDiag(_In_ PCWSTR Name, _In_ ULONG Value);

/* Check if WPSS watchdog IRQ has fired */
BOOLEAN UkeWpssWifiIsWdogFired(_In_ WDFDEVICE Device);

/* Append full DP/SMMU/WDOG/SMEM-CrashReason X-ray snapshot to C:\UkeDrivers\wpss_diag.txt (PASSIVE_LEVEL).
 * Returns STATUS_SUCCESS only when the snapshot was taken under ctx->Lock and
 * written; a lock timeout/allocation failure returns non-success and the
 * caller resets its one-shot WdogDumped latch so a later watchdog retries. */
NTSTATUS UkeWpssWifiDumpDiagLog(
    _In_ WDFDEVICE Device,
    _In_ PCSTR Tag,
    _In_ ULONG Param1,
    _In_ ULONG Param2,
    _In_ ULONG TxOk,
    _In_ ULONG TxDrop,
    _In_ ULONG RxQueued,
    _In_ ULONG RxDelivered,
    _In_ ULONG QueueFlags,
    _In_reads_opt_(CmdHistCount) const UINT16 *CmdHist,
    _In_ ULONG CmdHistCount
);

#ifdef __cplusplus
}
#endif

#endif /* UKE_KERNEL_BUILD */
