// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4201 4214 4324)
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <initguid.h>
#pragma warning(pop)

#include "../../common/include/uke/ipcc_lpass.h"
#include "uke_wpss_hw.h"
#include "uke_wpss_power.h"
#include "uke_wpss_pil.h"
#include "uke_wpss_qmi.h"
#include "uke_wpss_smmu.h"
#include "uke_wpss_ce.h"
#include "uke_wpss_dp.h"
#include "uke_wpss_wmi.h"
#include "uke_wpss_internal.h"
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier3_km/uke_km_spmi_client.h"
#include "../../common/tier0_hdr/uke_dma_quarantine.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeWpssTrace, "UkeWoA.Wpss", UKE_ETW_GUID_WPSS);

/* {554B4502-5750-5353-0000-000000000008} */
static const GUID GUID_UKE_ARB_CLIENT_WPSS = {
    0x554B4502U, 0x5750U, 0x5353U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x08U }
};

#define UKE_WPSS_POOL_TAG                   'WekU'
#define UKE_WPSS_QMI_POOL_TAG               'QekU'
#define UKE_WPSS_FW_POOL_TAG                'FekU'
#define UKE_WPSS_WMI_POOL_TAG               'MekU'
#define UKE_WPSS_DP_POOL_TAG                'DekU'

#define UKE_WPSS_DIAG_STEP_DEVICE_ADD       1U
#define UKE_WPSS_DIAG_STEP_PREPARE_HW_OK    2U
#define UKE_WPSS_DIAG_STEP_D0_ENTRY         3U
#define UKE_WPSS_DIAG_STEP_SMC_PROBED       4U
#define UKE_WPSS_DIAG_STEP_RELEASE_HW       5U
#define UKE_WPSS_DIAG_STEP_F2A_PROBED       6U
#define UKE_WPSS_DIAG_STEP_SMMU_RO_PROBED   7U
#define UKE_WPSS_DIAG_STEP_F2B_POWER_ON     8U
#define UKE_WPSS_DIAG_STEP_F2B_PIL_BOOT     9U
#define UKE_WPSS_DIAG_STEP_F2B_SMMU_INIT    10U
#define UKE_WPSS_DIAG_STEP_F2B_QMI_MISSION  11U
#define UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN     12U
#define UKE_WPSS_DIAG_STEP_F3_WMI_INIT      13U
#define UKE_WPSS_DIAG_STEP_F3_WIFI_SCAN     14U

/*
 * Bounded lock / F2B shutdown budget: no PnP or WDI callback may wait forever.
 *
 * 20 s covers a legitimate WMI scan: UkeWpssExecuteF3WifiScanLocked may spend
 * up to ~15 s waiting for scan results while holding ctx->Lock, so the old
 * 5 s lock timeout could abort a healthy scan. Every ctx->Lock acquisition is
 * bounded by this value (or by the remaining F2B budget, whichever is lower).
 */
#define UKE_WPSS_LOCK_TIMEOUT_MS            20000U
/* Floor for the final F2B reacquire: a legitimately consumed budget must not
 * degrade the last acquisition to a 1 ms spin (which can never succeed while
 * another thread is active). The soft deadline may slip by at most this much. */
#define UKE_WPSS_LOCK_MIN_TIMEOUT_MS        2000U
/* Whole F2B teardown: lock + QMI OFF + stop-ack + SMC + power-off/unmap. */
#define UKE_WPSS_F2B_SHUTDOWN_BUDGET_MS     30000U
/* Reserve for the post-SMC reacquire + QMP/VRM power-off + mapping teardown. */
#define UKE_WPSS_F2B_POST_RESERVE_MS        5000U
/* A single poll-thread iteration (16 WMI RX pumps + one DP poll) is bounded. */
#define UKE_WPSS_POLL_ITERATION_BUDGET_MS   2000U

/* Lock-timeout / F2B-shutdown DiagStep sub-codes (written WITHOUT ctx->Lock). */
#define UKE_WPSS_DIAG_STEP_PREPARE_LOCK_TIMEOUT   0x120U
#define UKE_WPSS_DIAG_STEP_RELEASE_LOCK_TIMEOUT   0x121U
#define UKE_WPSS_DIAG_STEP_D0_LOCK_TIMEOUT        0x122U
#define UKE_WPSS_DIAG_STEP_BOOT_LOCK_TIMEOUT      0x123U
#define UKE_WPSS_DIAG_STEP_SHUTDOWN_LOCK_TIMEOUT  0x124U
#define UKE_WPSS_DIAG_STEP_POLL_LOCK_TIMEOUT      0x125U
#define UKE_WPSS_DIAG_STEP_DIAG_LOCK_TIMEOUT      0x126U
#define UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT     0x127U
#define UKE_WPSS_DIAG_STEP_WDI_LOCK_TIMEOUT       0x128U
#define UKE_WPSS_DIAG_STEP_F2B_DEADLINE           0x129U
#define UKE_WPSS_DIAG_STEP_F2B_NO_STOP_ACK        0x12AU
#define UKE_WPSS_DIAG_STEP_F2B_STALE_ACK          0x12BU
#define UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN_BUSY      0x12CU
#define UKE_WPSS_DIAG_STEP_BOOT_NOT_REAL          0x12DU
#define UKE_WPSS_DIAG_STEP_CLEANUP_LEAKED         0x12FU
#define UKE_WPSS_DIAG_STEP_F2B_ACK_UNKNOWN        0x130U

/* Internal UKE_WPSS_F2B_SHUTDOWN_REPORT.ErrorCode values */
#define UKE_WPSS_ERR_F2B_LOCK_TIMEOUT        0x0000B001U
#define UKE_WPSS_ERR_F2B_DEADLINE            0x0000B002U

#define UKE_WPSS_MAX_HOST_CHUNKS            UKE_WMI_MAX_HOST_MEM_CHUNKS
#define UKE_WPSS_MAX_HOST_CHUNK_TOTAL_BYTES (32U * 1024U * 1024U) /* 32 MiB hard cap */
#define UKE_WPSS_DP_DMA_POOL_IOVA_BASE      UKE_DP_DMA_POOL_IOVA_BASE
#define UKE_WPSS_DP_DMA_POOL_BYTES          UKE_DP_DMA_POOL_MIN_SIZE /* 4 MiB contiguous DP DMA pool */

/* IPCC MPROC APPS register offsets (Spec 02 Sec 1.2) */
#define UKE_IPCC_REG_CLIENT_CONFIG          0x0008U
#define UKE_IPCC_REG_RECV_ID                0x0010U
#define UKE_IPCC_REG_RECV_SIGNAL_ENABLE     0x0014U
#define UKE_IPCC_REG_RECV_SIGNAL_DISABLE    0x0018U
#define UKE_IPCC_REG_RECV_SIGNAL_CLEAR      0x001CU

#define UKE_IPCC_SIG_AOP_QMP                ((0x0000U << 16U) | 0x0000U)
#define UKE_IPCC_SIG_WPSS_GLINK_ENC         ((0x0018U << 16U) | 0x0000U)
#define UKE_IPCC_SIG_WPSS_SMP2P_ENC         ((0x0018U << 16U) | 0x0002U)

/* WCN0 ACPI interrupt GSI constants (rev47) */
#define UKE_WPSS_WDOG_GSI                   0x000000E8U /* 232 */
#define UKE_WPSS_CE0_GSI                    0x00000320U /* 800 */
#define UKE_WPSS_CE9_GSI                    0x00000329U /* 809 */

#define UKE_IRQ_KIND_IPCC                   1U
#define UKE_IRQ_KIND_WDOG                   2U
#define UKE_IRQ_KIND_CE                     3U

#define UKE_WPSS_FW_BOUNCE_BYTES            65536U
#define UKE_WPSS_HTC_READY_TIMEOUT_MS       3000U

typedef struct _UKE_MMIO_RES_DESC {
    PHYSICAL_ADDRESS Start;
    ULONG            Length;
    BOOLEAN          Found;
} UKE_MMIO_RES_DESC;

typedef struct _UKE_HOST_MEM_ALLOC {
    PUCHAR           Va;
    UINT64           Pa;
    UINT64           Iova;
    ULONG            AllocBytes;
    UINT32           ReqId;
} UKE_HOST_MEM_ALLOC;

typedef struct _UKE_IRQ_CTX {
    UINT32 Kind;
    UINT32 CeId;
    UINT32 RawGsi;
    UINT32 Vector;
} UKE_IRQ_CTX, *PUKE_IRQ_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_IRQ_CTX, UkeWpssGetIrqCtx);

typedef struct _UKE_WPSS_CTX {
    WDFDEVICE               Device;
    WDFWAITLOCK             Lock;

    /* Set while an F2B shutdown owns the stack (ctx->Lock may be dropped across
     * the PAS_SHUTDOWN SMC); BootStack/Poll must not touch a half-torn stack.
     * ShutdownInProgress is a transient hint: every path clears it. */
    volatile LONG           ShutdownInProgress;
    /* Set when a shutdown lost ctx->Lock after the PAS_SHUTDOWN SMC, so the
     * stack is partially torn down and must not be used until a fresh
     * EvtPrepareHardware. Kept separate so ShutdownInProgress can be cleared
     * on every path without allowing BootStack to run on a broken stack. */
    volatile LONG           StackInvalid;
    volatile LONG           PollLockTimeouts;

    /* Connected WCN0 interrupts (slot 0 = IPCC 0x105, 1 = wdog 0xE8, 2..11 = CE0..CE9) */
    UINT32                  IrqConnectedCount;

    /* Res[0] & Res[1]: mapped MmNonCached in EvtPrepareHardware (proven safe in Gate F1) */
    PUCHAR                  IpccVa;
    ULONG                   IpccSpan;
    PUCHAR                  SmemVa;
    ULONG                   SmemSpan;

    /* Res[2..6]: PA/len stored ONLY in EvtPrepareHardware; mapped on-demand inside IOCTLs */
    UKE_MMIO_RES_DESC       CmdDbRes;       /* Res[2]: 0x81C60000 (0x20000) */
    UKE_MMIO_RES_DESC       RscRes;         /* Res[3]: 0x17A20000 (0x10000) */
    UKE_MMIO_RES_DESC       QmpRes;         /* Res[4]: 0x0C300000 (0x1000)  */
    UKE_MMIO_RES_DESC       TcsrLock3Res;   /* Res[5]: 0x01F43000 (0x1000)  */
    UKE_MMIO_RES_DESC       SmmuRes;        /* Res[6]: 0x15000000 (up to 0x100000 in rev47) */
    UINT32                  MemResourceCount;

    /* Persistent Gate F2b MMIO mappings (allocated ONLY on F2b IOCTLs, freed on Shutdown/Release) */
    PUCHAR                  CmdDbVa;
    ULONG                   CmdDbSpan;
    PUCHAR                  RscVa;
    ULONG                   RscSpan;
    PUCHAR                  QmpVa;
    ULONG                   QmpSpan;
    PUCHAR                  TcsrLock3Va;
    ULONG                   TcsrLock3Span;
    PUCHAR                  SmmuGrVa;
    ULONG                   SmmuGrSpan;
    PUCHAR                  SmmuCbVa;
    ULONG                   SmmuCbSpan;
    PUCHAR                  BarVa;
    ULONG                   BarSpan;
    UINT64                  BarPhysAddr;

    /* Contiguous DMA allocations for SMMU 3-level LPAE tables, CE0..CE4/CE7, and 4 MiB DP pool */
    PUCHAR                  SmmuPtPoolVa;
    UINT64                  SmmuPtPoolPa;
    ULONG                   SmmuPtPoolBytes;
    PUCHAR                  DmaPoolVa;
    UINT64                  DmaPoolPa;
    ULONG                   DmaPoolBytes;
    PUCHAR                  DpDmaPoolVa;
    UINT64                  DpDmaPoolPa;
    ULONG                   DpDmaPoolBytes;
    BOOLEAN                 DpDmaPoolMapped;
    UKE_DMA_QUARANTINE_LEDGER DmaQuarantine;

    /* Interrupt telemetry (atomic counters updated by ISRs) */
    volatile LONG           F2bIpccActive;
    WDFINTERRUPT            IpccInterrupt;
    BOOLEAN                 CeControlInterrupt;
    BOOLEAN                 WdogInterrupt;
    WDFWAITLOCK             LpassLock;
    PCALLBACK_OBJECT        LpassNotify;
    PCALLBACK_OBJECT        LpassRequests;
    PVOID                   LpassRegistration;
    BOOLEAN                 LpassSubscriber;
    BOOLEAN                 LpassD0;
    BOOLEAN                 LpassQuiescing;
    BOOLEAN                 LpassArmRequested;
    volatile LONG           LpassArmed;
    volatile LONG           LpassPending;
    volatile LONG           LpassIrqCount;
    volatile LONG64         LpassNextPublish;
    WDFWORKITEM             LpassTelemetry;
    volatile LONG           IrqCount;
    volatile LONG           IpccAopIrqCount;
    volatile LONG           IpccWpssIrqCount;
    volatile LONG           WdogIrqCount;
    volatile LONG           TotalCeIrqCount;
    volatile LONG           CeIrqCount[UKE_WPSS_F2B_CE_IRQ_SLOTS];

    /* Gate F1 / F2a counters & cached reports */
    UINT32                  SmcProbeCount;
    UINT32                  F2aProbeCount;
    UINT32                  SmmuRoProbeCount;
    BOOLEAN                 HasSmcReport;
    BOOLEAN                 HasF2aReport;
    BOOLEAN                 HasSmmuRoReport;
    UKE_WPSS_INFO           Info;
    UKE_WPSS_SMC_REPORT     LastSmcReport;
    UKE_WPSS_F2A_REPORT     LastF2aReport;
    UKE_WPSS_SMMU_RO_REPORT LastSmmuRoReport;

    /* Gate F2b / F3 active subsystem contexts & state */
    BOOLEAN                 PowerActive;
    BOOLEAN                 PilBooted;
    BOOLEAN                 Smp2pActive;
    UINT32                  Smp2pWlanSeq;
    UINT32                  Smp2pEpPsSeq;
    UKE_POWER_CTX           PowerCtx;
    UKE_PIL_CTX             PilCtx;
    UKE_SMMU_STATE          SmmuState;
    UKE_ARB_CLIENT_SESSION  Arb;
    UKE_CE_STATE            CeState;
    UKE_QMI_CTX            *QmiCtx;         /* NonPagedPool (87,528 B; NEVER on stack!) */
    UKE_WMI_CTX            *WmiCtx;         /* NonPagedPool (~16 KiB; NEVER on stack!) */
    UKE_DP_STATE           *DpState;        /* NonPagedPool (~2.5 KiB; NEVER on stack!) */

    /* Gate F3 dynamic SMMU-mapped contiguous host memory chunks (<= 32 chunks, <= 32 MiB) */
    UKE_HOST_MEM_ALLOC      HostChunks[UKE_WPSS_MAX_HOST_CHUNKS];
    UINT32                  HostChunkCount;
    UINT64                  HostChunkTotalBytes;
    UINT64                  HostChunkNextIova;

    /* Transient per-IOCTL diagnostics */
    NTSTATUS                LastFwNtStatus;
    UINT32                  LastFwFailedSeg;
    UINT32                  HandoverProxyDropped;
    UINT32                  LastCprEffectiveMv;
    UINT32                  LastSmpb3Unvoted;

    /* WiFiCx 1.2 + NetAdapterCx 2.5 data-path spinlock & upper-layer callbacks */
    KSPIN_LOCK                DpTxLock;
    PFN_UKE_WIFI_ON_MGMT_RX   WifiOnMgmtRx;
    PFN_UKE_WIFI_ON_RX_ETH    WifiOnRxEth;
    PFN_UKE_WIFI_ON_TX_COMP   WifiOnTxComp;
    PFN_UKE_WIFI_ON_LINK_LOST WifiOnLinkLost;
    void                     *WifiCbCtx;
} UKE_WPSS_CTX, *PUKE_WPSS_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_WPSS_CTX, UkeWpssGetCtx);

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD UkeWpssEvtDeviceAdd;
static EVT_WDF_OBJECT_CONTEXT_CLEANUP UkeWpssEvtDeviceCleanup;
static EVT_WDF_DEVICE_PREPARE_HARDWARE UkeWpssEvtPrepareHardware;
static EVT_WDF_DEVICE_RELEASE_HARDWARE UkeWpssEvtReleaseHardware;
static EVT_WDF_DEVICE_D0_ENTRY UkeWpssEvtD0Entry;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL UkeWpssEvtIoDeviceControl;
static EVT_WDF_INTERRUPT_ISR UkeWpssEvtIpccIsr;
static EVT_WDF_INTERRUPT_ISR UkeWpssEvtEdgeIsr;

/* =========================================================================
 * Bounded Lock / F2B Deadline Helpers
 *
 * Every ctx->Lock acquisition in the PnP, WDI, poll and diagnostic paths is
 * bounded; a stuck lock holder can no longer wedge the PnP worker or a WDI
 * work item forever.
 * ========================================================================= */

static LONGLONG UkeWpssMakeRelativeTimeout(_In_ ULONG Milliseconds)
{
    if (Milliseconds == 0U) {
        Milliseconds = 1U;
    }
    return -((LONGLONG)Milliseconds * 10000LL);
}

/*
 * WdfWaitLockAcquire returns STATUS_TIMEOUT (0x102) when the relative timeout
 * expires. STATUS_TIMEOUT is a success-severity value, so NT_SUCCESS() is TRUE
 * for it. Every lock check in this driver MUST compare against STATUS_SUCCESS
 * exactly; "!NT_SUCCESS(status)" would take the success path without holding
 * the lock. Keep this helper's return contract: STATUS_SUCCESS == lock held.
 */
static NTSTATUS UkeWpssAcquireLockTimed(_In_ PUKE_WPSS_CTX Ctx, _In_ ULONG Milliseconds)
{
    LONGLONG timeout;

    if (Ctx == NULL || Ctx->Lock == NULL) {
        return STATUS_SUCCESS;
    }
    timeout = UkeWpssMakeRelativeTimeout(Milliseconds);
    return WdfWaitLockAcquire(Ctx->Lock, &timeout);
}

/*
 * Acquire ctx->Lock AND re-check the shutdown state while holding it.
 *
 * ShutdownInProgress is set by the F2B orchestrator before it takes the lock,
 * so the pre-lock check in BootStack/the WDI layer is only a fast-path hint.
 * The authoritative check happens here, after acquisition: either we see the
 * flag and bail with STATUS_DEVICE_BUSY (releasing the lock), or the
 * orchestrator must wait for this holder before it can start. StackInvalid is
 * a persistent "a shutdown lost the lock mid-teardown" marker cleared only by
 * EvtPrepareHardware.
 */
static NTSTATUS UkeWpssAcquireLockChecked(_In_ PUKE_WPSS_CTX Ctx, _In_ ULONG Milliseconds)
{
    NTSTATUS status;

    if (Ctx == NULL || Ctx->Lock == NULL) {
        return STATUS_SUCCESS;
    }
    status = UkeWpssAcquireLockTimed(Ctx, Milliseconds);
    if (status != STATUS_SUCCESS) {
        return status;
    }
    if (InterlockedCompareExchange(&Ctx->ShutdownInProgress, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&Ctx->StackInvalid, 0L, 0L) != 0L) {
        WdfWaitLockRelease(Ctx->Lock);
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

static UINT64 UkeWpssF2bDeadlineFromNow(VOID)
{
    return (UINT64)KeQueryInterruptTime() + ((UINT64)UKE_WPSS_F2B_SHUTDOWN_BUDGET_MS * 10000ULL);
}

static ULONG UkeWpssF2bRemainingMs(_In_ UINT64 Deadline)
{
    UINT64 now = (UINT64)KeQueryInterruptTime();

    if (now >= Deadline) {
        return 0U;
    }
    return (ULONG)((Deadline - now) / 10000ULL);
}

static ULONG UkeWpssDeadlineLockTimeoutMs(_In_ UINT64 Deadline)
{
    ULONG remainingMs = UkeWpssF2bRemainingMs(Deadline);

    /* Floor the final reacquire: a consumed budget must not turn it into a
     * 1 ms attempt that cannot win against any active lock holder (e.g. a
     * healthy 15 s WMI scan finishing just past the soft deadline). */
    if (remainingMs < UKE_WPSS_LOCK_MIN_TIMEOUT_MS) {
        remainingMs = UKE_WPSS_LOCK_MIN_TIMEOUT_MS;
    }
    return (remainingMs > UKE_WPSS_LOCK_TIMEOUT_MS) ? UKE_WPSS_LOCK_TIMEOUT_MS : remainingMs;
}

/* Remaining budget for a pre-SMC phase, keeping a reserve for the post-SMC
 * reacquire + QMP/VRM power-off. Returns 0 when the reserve is all that is left. */
static ULONG UkeWpssF2bPhaseMs(_In_ UINT64 Deadline)
{
    ULONG remainingMs = UkeWpssF2bRemainingMs(Deadline);

    if (remainingMs <= UKE_WPSS_F2B_POST_RESERVE_MS) {
        return 0U;
    }
    return remainingMs - UKE_WPSS_F2B_POST_RESERVE_MS;
}

typedef struct _UKE_WPSS_DIAG_DWORD {
    PCWSTR Name;
    ULONG  Value;
} UKE_WPSS_DIAG_DWORD;

typedef struct _UKE_WPSS_RES_SUMMARY {
    ULONG MemResourceCount;
    ULONG CmdDbResLength;
    ULONG RscResLength;
    ULONG QmpResLength;
    ULONG TcsrLock3ResLength;
    ULONG SmmuResLength;
    ULONG IrqConnectedCount;
} UKE_WPSS_RES_SUMMARY;

/* =========================================================================
 * WDF Registry Diagnostics (NEVER calling ZwFlushKey)
 * ========================================================================= */

static NTSTATUS UkeWpssOpenDiagKey(_Out_ WDFKEY *OutDiagKey)
{
    WDFDRIVER driver = WdfGetDriver();
    WDFKEY paramsKey = NULL;
    WDFKEY diagKey = NULL;
    NTSTATUS status;
    UNICODE_STRING uParams;
    UNICODE_STRING uDiag;

    *OutDiagKey = NULL;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || driver == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlInitUnicodeString(&uParams, L"Parameters");
    RtlInitUnicodeString(&uDiag, L"Diag");

    status = WdfDriverOpenParametersRegistryKey(
        driver,
        KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_READ,
        WDF_NO_OBJECT_ATTRIBUTES,
        &paramsKey
    );
    if (!NT_SUCCESS(status)) {
        PCWSTR svcPathStr = WdfDriverGetRegistryPath(driver);
        WDFKEY svcKey = NULL;
        UNICODE_STRING uSvcPath;

        if (svcPathStr == NULL || svcPathStr[0] == L'\0') {
            return status;
        }
        RtlInitUnicodeString(&uSvcPath, svcPathStr);
        status = WdfRegistryOpenKey(
            NULL,
            &uSvcPath,
            KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_READ,
            WDF_NO_OBJECT_ATTRIBUTES,
            &svcKey
        );
        if (!NT_SUCCESS(status)) {
            return status;
        }
        status = WdfRegistryCreateKey(
            svcKey,
            &uParams,
            KEY_CREATE_SUB_KEY | KEY_SET_VALUE | KEY_READ,
            REG_OPTION_NON_VOLATILE,
            NULL,
            WDF_NO_OBJECT_ATTRIBUTES,
            &paramsKey
        );
        WdfRegistryClose(svcKey);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    status = WdfRegistryCreateKey(
        paramsKey,
        &uDiag,
        KEY_SET_VALUE | KEY_READ,
        REG_OPTION_VOLATILE,
        NULL,
        WDF_NO_OBJECT_ATTRIBUTES,
        &diagKey
    );
    WdfRegistryClose(paramsKey);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    *OutDiagKey = diagKey;
    return STATUS_SUCCESS;
}

static VOID UkeWpssWriteDiagDwords(
    _In_reads_(Count) const UKE_WPSS_DIAG_DWORD *Entries,
    _In_ ULONG Count
)
{
    WDFKEY diagKey = NULL;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Entries == NULL || Count == 0U) {
        return;
    }

    if (!NT_SUCCESS(UkeWpssOpenDiagKey(&diagKey))) {
        return;
    }

    for (i = 0U; i < Count; ++i) {
        UNICODE_STRING uName;
        RtlInitUnicodeString(&uName, Entries[i].Name);
        (VOID)WdfRegistryAssignULong(diagKey, &uName, Entries[i].Value);
    }

    WdfRegistryClose(diagKey);
}

static VOID UkeWpssPublishInfoDiag(
    _In_ const UKE_WPSS_INFO *Info,
    _In_opt_ const UKE_WPSS_RES_SUMMARY *ResSummary
)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",               Info->DiagStep },
        { L"Flags",                  Info->Flags },
        { L"IpccLength",             Info->IpccLength },
        { L"IpccVersion",            Info->IpccVersion },
        { L"SmemLength",             Info->SmemLength },
        { L"SmemTocOffset",          Info->SmemTocOffset },
        { L"SmemTocMagic",           Info->SmemTocMagic },
        { L"SmemTocVersion",         Info->SmemTocVersion },
        { L"SmemTocNumEntries",      Info->SmemTocNumEntries },
        { L"SmemTocValid",           Info->SmemTocValid },
        { L"WpssPartFound",          Info->WpssPartFound },
        { L"WpssPartOffset",         Info->WpssPartOffset },
        { L"WpssPartSize",           Info->WpssPartSize },
        { L"WpssPartCacheline",      Info->WpssPartCacheline },
        { L"WpssHdrMagic",           Info->WpssHdrMagic },
        { L"WpssHdrValid",           Info->WpssHdrValid },
        { L"WpssOffsetFreeUncached", Info->WpssOffsetFreeUncached },
        { L"WpssOffsetFreeCached",   Info->WpssOffsetFreeCached },
        { L"WpssUncachedScanned",    Info->WpssUncachedItemsScanned },
        { L"WpssCachedScanned",      Info->WpssCachedItemsScanned },
        { L"WpssScanError",          Info->WpssScanError },
        { L"GlinkDescFound",         Info->GlinkDesc.Found },
        { L"GlinkDescOffset",        Info->GlinkDesc.SmemOffset },
        { L"GlinkDescSize",          Info->GlinkDesc.DataSize },
        { L"GlinkFifoFound",         Info->GlinkFifo.Found },
        { L"GlinkFifoOffset",        Info->GlinkFifo.SmemOffset },
        { L"GlinkFifoSize",          Info->GlinkFifo.DataSize },
        { L"Smp2pInFound",           Info->Smp2pIn.Found },
        { L"Smp2pInOffset",          Info->Smp2pIn.SmemOffset },
        { L"Smp2pInSize",            Info->Smp2pIn.DataSize },
        { L"Smp2pOutFound",          Info->Smp2pOut.Found },
        { L"Smp2pOutOffset",         Info->Smp2pOut.SmemOffset },
        { L"Smp2pOutSize",           Info->Smp2pOut.DataSize },
        { L"IrqConnected",           Info->IrqConnected },
        { L"IrqRawVector",           Info->IrqRawVector },
        { L"IrqCount",               Info->IrqCount }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));

    if (ResSummary != NULL) {
        const UKE_WPSS_DIAG_DWORD resEntries[] = {
            { L"MemResourceCount",   ResSummary->MemResourceCount },
            { L"CmdDbResLength",     ResSummary->CmdDbResLength },
            { L"RscResLength",       ResSummary->RscResLength },
            { L"QmpResLength",       ResSummary->QmpResLength },
            { L"TcsrLock3ResLength", ResSummary->TcsrLock3ResLength },
            { L"SmmuResLength",      ResSummary->SmmuResLength },
            { L"IrqConnectedCount",  ResSummary->IrqConnectedCount }
        };
        UkeWpssWriteDiagDwords(resEntries, ARRAYSIZE(resEntries));
    }
}

static VOID UkeWpssPublishSmcDiag(
    _In_ ULONG DiagStep,
    _In_ const UKE_WPSS_SMC_REPORT *Report
)
{
    ULONG fallbackMask = 0U;
    ULONG i;

    for (i = 0U; i < UKE_WPSS_SMC_PROBE_COUNT; ++i) {
        if (Report->Entries[i].FallbackUsed != 0U) {
            fallbackMask |= (1U << i);
        }
    }

    {
        const UKE_WPSS_DIAG_DWORD entries[] = {
            { L"DiagStep",            DiagStep },
            { L"SmcProbeCount",       Report->ProbeCount },
            { L"SmcFallbackMask",     fallbackMask },
            { L"SmcAvailPasSup",      Report->AvailPasSup },
            { L"SmcAvailPasInit",     Report->AvailPasInit },
            { L"SmcWpssSupported",    Report->WpssSupported },
            { L"SmcAdspSupported",    Report->AdspSupported },
            { L"SmcCdspSupported",    Report->CdspSupported },
            { L"SmcAvailPasSupR0",    (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_SUP].R0 },
            { L"SmcAvailPasSupR1",    (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_SUP].R1 },
            { L"SmcAvailPasSupMode",  Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_SUP].ModeUsed },
            { L"SmcAvailPasInitR0",   (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_INIT].R0 },
            { L"SmcAvailPasInitR1",   (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_INIT].R1 },
            { L"SmcAvailPasInitMode", Report->Entries[UKE_WPSS_SMC_IDX_AVAIL_PAS_INIT].ModeUsed },
            { L"SmcWpssSupR0",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_WPSS].R0 },
            { L"SmcWpssSupR1",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_WPSS].R1 },
            { L"SmcWpssSupMode",      Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_WPSS].ModeUsed },
            { L"SmcAdspSupR0",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_ADSP].R0 },
            { L"SmcAdspSupR1",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_ADSP].R1 },
            { L"SmcAdspSupMode",      Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_ADSP].ModeUsed },
            { L"SmcCdspSupR0",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_CDSP].R0 },
            { L"SmcCdspSupR1",        (ULONG)Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_CDSP].R1 },
            { L"SmcCdspSupMode",      Report->Entries[UKE_WPSS_SMC_IDX_PAS_SUP_CDSP].ModeUsed }
        };
        UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
    }
}

static VOID UkeWpssPublishF2aDiag(
    _In_ ULONG DiagStep,
    _In_ const UKE_WPSS_F2A_REPORT *Report
)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",             DiagStep },
        { L"F2aProbeCount",        Report->ProbeCount },
        { L"F2aFlags",             Report->Flags },
        { L"MemResourceCount",     Report->MemResourceCount },
        { L"CmdDbValid",           Report->CmdDbValid },
        { L"CmdDbMagic",           Report->CmdDbMagic },
        { L"CmdDbVersion",         Report->CmdDbVersion },
        { L"CmdDbStandalone",      Report->CmdDbStandalone },
        { L"CmdDbSlaveCount",      Report->CmdDbSlaveCount },
        { L"CmdDbTotalEntries",    Report->CmdDbTotalEntries },
        { L"CmdDbAllTargetsFound", Report->CmdDbAllTargetsFound },
        { L"CmdDbError",           Report->CmdDbError },
        { L"CmdDbCxAddr",          Report->CmdDbEntries[UKE_CMDDB_IDX_CX_LVL].Addr },
        { L"CmdDbMxAddr",          Report->CmdDbEntries[UKE_CMDDB_IDX_MX_LVL].Addr },
        { L"CmdDbXoAddr",          Report->CmdDbEntries[UKE_CMDDB_IDX_XO_LVL].Addr },
        { L"CmdDbSmpb1Addr",       Report->CmdDbEntries[UKE_CMDDB_IDX_SMPB1].Addr },
        { L"CmdDbSmpb2Addr",       Report->CmdDbEntries[UKE_CMDDB_IDX_SMPB2].Addr },
        { L"CmdDbSmpb3Addr",       Report->CmdDbEntries[UKE_CMDDB_IDX_SMPB3].Addr },
        { L"RscMapped",            Report->RscMapped },
        { L"RscId",                Report->RscId },
        { L"RscMajorVer",          Report->RscMajorVer },
        { L"RscMinorVer",          Report->RscMinorVer },
        { L"RscSolverConfig",      Report->RscSolverConfig },
        { L"RscPrntChldConfig",    Report->RscPrntChldConfig },
        { L"RscTcs3Status",        Report->RscTcs3.Status },
        { L"RscTcs4Status",        Report->RscTcs4.Status },
        { L"QmpMapped",            Report->QmpMapped },
        { L"QmpValid",             Report->QmpValid },
        { L"QmpMagic",             Report->QmpMagic },
        { L"QmpVersion",           Report->QmpVersion },
        { L"QmpUcoreLinkState",    Report->QmpUcoreLinkState },
        { L"QmpMcoreLinkState",    Report->QmpMcoreLinkState },
        { L"QmpMcoreMboxSize",     Report->QmpMcoreMboxSize },
        { L"QmpMcoreMboxOffset",   Report->QmpMcoreMboxOffset },
        { L"TcsrLock3Mapped",      Report->TcsrLock3Mapped },
        { L"TcsrLock3Value",       Report->TcsrLock3Value },
        { L"PhysMemChecked",       Report->PhysMemChecked },
        { L"PhysMemRangeCount",    Report->PhysMemRangeCount },
        { L"WpssRamOverlap",       Report->WpssRamOverlap },
        { L"MsaRamOverlap",        Report->MsaRamOverlap }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishSmmuRoDiag(
    _In_ ULONG DiagStep,
    _In_ const UKE_WPSS_SMMU_RO_REPORT *Report
)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",                DiagStep },
        { L"SmmuRoProbeCount",        Report->ProbeCount },
        { L"SmmuRoFlags",             Report->Flags },
        { L"SmmuValid",               Report->SmmuValid },
        { L"SmmuMappedLength",        Report->SmmuMappedLength },
        { L"SmmuCbarReadable",        Report->CbarReadable },
        { L"SmmuCr0",                 Report->Cr0 },
        { L"SmmuIdr0",                Report->Idr0 },
        { L"SmmuIdr1",                Report->Idr1 },
        { L"SmmuIdr2",                Report->Idr2 },
        { L"SmmuIdr7",                Report->Idr7 },
        { L"SmmuNumSmrg",             Report->NumSmrg },
        { L"SmmuNumCb",               Report->NumCb },
        { L"SmmuPageSizeBytes",       Report->PageSizeBytes },
        { L"SmmuNumPageNdxb",         Report->NumPageNdxb },
        { L"SmmuValidSmrCount",       Report->ValidSmrCount },
        { L"SmmuNonZeroCbarCount",    Report->NonZeroCbarCount },
        { L"SmmuDisplayHandoffFound", Report->DisplayHandoffFound },
        { L"SmmuDisplayHandoffSmr",   Report->DisplayHandoffSmrIdx },
        { L"SmmuDisplayHandoffCb",    Report->DisplayHandoffCbIdx },
        { L"SmmuFirstFreeSmr",        Report->FirstFreeSmr },
        { L"SmmuFirstFreeCb",         Report->FirstFreeCb }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF2bPowerDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F2B_POWER_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",           DiagStep },
        { L"F2bPwrError",        r->ErrorCode },
        { L"F2bPwrStep",         r->LastStep },
        { L"F2bPwrFlags",        r->Flags },
        { L"F2bPwrRscId",        r->RscId },
        { L"F2bPwrVrmMask",      r->VrmVotedMask },
        { L"F2bPwrProxyMask",    r->ProxyVotedMask },
        { L"F2bPwrQmpOpened",    r->QmpOpened },
        { L"F2bPwrLoadStateOn",  r->QmpLoadStateOn }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF2bPilDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F2B_PIL_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",              DiagStep },
        { L"F2bPilError",           r->ErrorCode },
        { L"F2bPilStep",            r->LastStep },
        { L"F2bPilFlags",           r->Flags },
        { L"F2bPilNtFileStatus",    r->NtFileStatus },
        { L"F2bPilSegsLoaded",      r->SegmentsLoaded },
        { L"F2bPilSmp2pOutOff",     r->Smp2pOutOffset },
        { L"F2bPilSmp2pInOff",      r->Smp2pInOffset },
        { L"F2bPilReady",           r->ReadyReceived },
        { L"F2bPilHandover",        r->HandoverReceived },
        { L"F2bPilProxyDropped",    r->HandoverProxyDropped },
        { L"F2bPilWdogIrqs",        r->WdogIrqCount },
        { L"F2bPilSmcR0",           (ULONG)r->LastSmcResult.R0 }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF2bSmmuDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F2B_SMMU_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",           DiagStep },
        { L"F2bSmmuError",       r->ErrorCode },
        { L"F2bSmmuFlags",       r->Flags },
        { L"F2bSmmuSmrIdx",      r->SmrIdx },
        { L"F2bSmmuCbIdx",       r->CbIdx },
        { L"F2bSmmuCbPhysLo",    (ULONG)(r->CbPhysAddr & 0xFFFFFFFFULL) },
        { L"F2bSmmuSmrRb",       r->ReadbackSmr },
        { L"F2bSmmuS2crRb",      r->ReadbackS2cr },
        { L"F2bSmmuCbarRb",      r->ReadbackCbar },
        { L"F2bSmmuSctlrRb",     r->ReadbackSctlr },
        { L"F2bSmmuFsr",         r->Fsr },
        { L"F2bSmmuMsiIovaLo",   (ULONG)(r->MsiDoorbellIova & 0xFFFFFFFFULL) },
        { L"F2bSmmuDmaPaLo",     (ULONG)(r->DmaPoolPa & 0xFFFFFFFFULL) }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF2bMissionDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F2B_MISSION_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",           DiagStep },
        { L"F2bMisError",        r->ErrorCode },
        { L"F2bMisCeError",      r->CeErrorCode },
        { L"F2bMisStep",         r->LastStep },
        { L"F2bMisFlags",        r->Flags },
        { L"F2bMisWlfwNode",     r->WlfwNode },
        { L"F2bMisWlfwPort",     r->WlfwPort },
        { L"F2bMisCprMv",        r->CprVoltageMv },
        { L"F2bMisCprEffMv",     r->CprEffectiveMv },
        { L"F2bMisBarAddrLo",    (ULONG)(r->BarAddr & 0xFFFFFFFFULL) },
        { L"F2bMisBarAddrHi",    (ULONG)(r->BarAddr >> 32U) },
        { L"F2bMisBarSize",      r->BarSize },
        { L"F2bMisRegdbChunks",  r->RegdbChunksSent },
        { L"F2bMisBdfChunks",    r->BdfChunksSent },
        { L"F2bMisFwReady",      r->FwReadyReceived },
        { L"F2bMisMission",      r->MissionModeActive },
        { L"F2bMisCeInit",       r->CeInitialized },
        { L"F2bMisHtcReady",     r->HtcReadyReceived },
        { L"F2bMisHtcMsgId",     r->HtcMessageId },
        { L"F2bMisHtcCredits",   r->HtcCreditCount },
        { L"F2bMisCe2RxPkts",    r->Ce2RxPackets },
        { L"F2bMisCe2IrqCount",  r->CeIrqCount[2] },
        { L"F2bMisTotalCeIrqs",  r->TotalCeIrqCount },
        { L"F2bMisSmmuFsr",      r->SmmuFsr }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF2bShutdownDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F2B_SHUTDOWN_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",           DiagStep },
        { L"F2bSdError",         r->ErrorCode },
        { L"F2bSdCeTornDown",    r->CeTornDown },
        { L"F2bSdQmiOffErr",     r->QmiOffError },
        { L"F2bSdSmmuTornDown",  r->SmmuTornDown },
        { L"F2bSdSmmuFinalFsr",  r->SmmuFinalFsr },
        { L"F2bSdPilErr",        r->PilShutdownError },
        { L"F2bSdStopAck",       r->StopAckReceived },
        { L"F2bSdPwrErr",        r->PowerOffError }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

typedef struct _UKE_DP_DIAG_SNAP {
    ULONG LastError;
    ULONG LastStep;
    ULONG UmacInit;
    ULONG HttAttached;
    ULONG HttVerMajor;
    ULONG HttVerMinor;
    ULONG SringSetupCount;
    ULONG RxRingCfgSent;
    ULONG PoolUsed;
    ULONG Ce4TxCount;
    ULONG PdevParamsSent;
    UKE_DP_RING_DIAG RingDiag;
} UKE_DP_DIAG_SNAP;

static VOID UkeWpssPublishF3DpDiag(_In_ const UKE_DP_DIAG_SNAP *d)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"F3DpError",           d->LastError },
        { L"F3DpStep",            d->LastStep },
        { L"F3DpUmacInit",        d->UmacInit },
        { L"F3DpHttAttached",     d->HttAttached },
        { L"F3DpHttVerMajor",     d->HttVerMajor },
        { L"F3DpHttVerMinor",     d->HttVerMinor },
        { L"F3DpSringSetupCount", d->SringSetupCount },
        { L"F3DpRxRingCfgSent",   d->RxRingCfgSent },
        { L"F3DpPoolUsed",        d->PoolUsed },
        { L"F3DpCe4TxCount",      d->Ce4TxCount },
        { L"F3PdevParamsSent",    d->PdevParamsSent },
        { L"F3DpReoDrained",      d->RingDiag.ReoDrainedCount },
        { L"F3DpWbmRelDrained",   d->RingDiag.WbmRelDrainedCount },
        { L"F3DpErrDstDrained",   d->RingDiag.ErrDstDrainedCount },
        { L"F3DpMonDstDrained",   d->RingDiag.MonDstDrainedCount },
        { L"F3DpLinkDescRet",     d->RingDiag.LinkDescReturnedCount },
        { L"F3DpRxBufRecycled",   d->RingDiag.RxBufRecycledCount },
        { L"F3DpPollCalls",       d->RingDiag.PollCallCount },
        { L"F3DpHttOtherT2h",     d->RingDiag.HttOtherT2hCount },
        { L"F3DpHttT2hFirstW0",   d->RingDiag.HttOtherT2hFirstW0 },
        { L"F3DpHttT2hLastW0",    d->RingDiag.HttOtherT2hLastW0 },
        { L"F3DpUmacNzDstMask",   d->RingDiag.UmacNonZeroDstMask },
        { L"F3DpB8HpTp",          d->RingDiag.B8HpTp },
        { L"F3DpB9HpTp",          d->RingDiag.B9HpTp },
        { L"F3DpBdHpTp",          d->RingDiag.BdHpTp },
        { L"F3DpBaHpTp",          d->RingDiag.BaHpTp },
        { L"F3DpBcHpTp",          d->RingDiag.BcHpTp },
        { L"F3DpBeHpTp",          d->RingDiag.BeHpTp },
        { L"F3DpBfHpTp",          d->RingDiag.BfHpTp },
        { L"F3DpWbmIdleHpTp",     d->RingDiag.WbmIdleHpTp },
        { L"F3DpReo0HpTp",        d->RingDiag.Reo0HpTp },
        { L"F3DpWbm1HpTp",        d->RingDiag.Wbm1HpTp },
        { L"F3DpWbm3HpTp",        d->RingDiag.Wbm3HpTp },
        { L"F3DpReoIx0Rb",        d->RingDiag.ReoIx0Readback },
        { L"F3DpReoIx2Rb",        d->RingDiag.ReoIx2Readback },
        { L"F3DpReoErrIx0Rb",     d->RingDiag.ReoErrIx0Readback },
        { L"F3DpReoErrIx1Rb",     d->RingDiag.ReoErrIx1Readback },
        { L"F3DpWbmIdleMiscRb",   d->RingDiag.PostHttWbmIdleMisc },
        { L"F3DpPostHttWbmHpTp",  d->RingDiag.PostHttWbmIdleHpTp }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF3WmiInitDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F3_WMI_INIT_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",             DiagStep },
        { L"F3InitError",          r->ErrorCode },
        { L"F3InitStep",           r->LastStep },
        { L"F3InitFlags",          r->Flags },
        { L"F3InitWmiEp",          r->WmiEpId },
        { L"F3InitHttEp",          r->HttEpId },
        { L"F3InitWmacEp",         r->WmacEpId },
        { L"F3InitCreditsCur",     r->HtcCurrentCredits },
        { L"F3InitCreditsRet",     r->HtcCreditsReturned },
        { L"F3InitFwSwVer",        r->FwSwVersion },
        { L"F3InitFwReadyStatus",  r->FwReadyStatus },
        { L"F3InitHostMemChunks",  r->HostMemChunkCount },
        { L"F3InitHostMemBytesLo", (ULONG)(r->HostMemTotalBytes & 0xFFFFFFFFULL) },
        { L"F3InitVdevCreated",    r->VdevCreated },
        { L"F3InitSmmuFsr",        r->SmmuFsr }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

static VOID UkeWpssPublishF3ScanDiag(_In_ ULONG DiagStep, _In_ const UKE_WPSS_F3_SCAN_REPORT *r)
{
    const UKE_WPSS_DIAG_DWORD entries[] = {
        { L"DiagStep",           DiagStep },
        { L"F3ScanError",        r->ErrorCode },
        { L"F3ScanStep",         r->LastStep },
        { L"F3ScanFlags",        r->Flags },
        { L"F3ScanDurationMs",   r->ScanDurationMs },
        { L"F3ScanEventsCount",  r->ScanEventsCount },
        { L"F3ScanEventMask",    r->ScanEventMask },
        { L"F3ScanMgmtRx",       r->MgmtRxCount },
        { L"F3ScanBeacons",      r->BeaconRxCount },
        { L"F3ScanProbeResps",   r->ProbeRespRxCount },
        { L"F3ScanApCount",      r->ApCount },
        { L"F3ScanXiaomiF29f",   r->XiaomiF29fFound },
        { L"F3ScanTotalCeIrqs",  r->TotalCeIrqCount },
        { L"F3ScanSmmuFsr",      r->SmmuFsr }
    };
    UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
}

/* =========================================================================
 * Platform Callbacks (Time, Delay, Cache Maintenance, Contiguous DMA, Files)
 * ========================================================================= */

static UINT64 UkeKernelGetTimeUs(_In_opt_ void *UserCtx)
{
    LARGE_INTEGER freq;
    LARGE_INTEGER cnt;
    UINT64 c;
    UINT64 f;

    UNREFERENCED_PARAMETER(UserCtx);
    cnt = KeQueryPerformanceCounter(&freq);
    c = (UINT64)cnt.QuadPart;
    f = (UINT64)freq.QuadPart;
    if (f == 0ULL) {
        return 0ULL;
    }
    return ((c / f) * 1000000ULL) + (((c % f) * 1000000ULL) / f);
}

static void UkeKernelDelayUs(_In_opt_ void *UserCtx, _In_ UINT32 Microseconds)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Microseconds == 0U) {
        return;
    }
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && Microseconds >= 500U) {
        LARGE_INTEGER interval;
        interval.QuadPart = -((LONGLONG)Microseconds * 10LL);
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &interval);
    } else {
        ULONG chunk = (Microseconds > 50U) ? 50U : Microseconds;
        ULONG rem = Microseconds;
        while (rem > 0U) {
            ULONG step = (rem > chunk) ? chunk : rem;
            KeStallExecutionProcessor(step);
            rem -= step;
        }
    }
}

static void UkeKernelDcCivacRange(_In_opt_ void *UserCtx, _In_ void *Va, _In_ UINT64 Length)
{
    UNREFERENCED_PARAMETER(UserCtx);
#if defined(_M_ARM64)
    if (Va != NULL && Length > 0ULL) {
        UkeArmDcCivacRange(Va, (SIZE_T)Length);
    }
#else
    UNREFERENCED_PARAMETER(Va);
    UNREFERENCED_PARAMETER(Length);
    KeMemoryBarrier();
#endif
}

static PVOID UkeAllocContigSpecify(
    _In_ ULONG SizeBytes,
    _In_ MEMORY_CACHING_TYPE CacheType,
    _In_ BOOLEAN Allow36BitFallback,
    _Out_ UINT64 *OutPhysAddr
)
{
    PHYSICAL_ADDRESS low;
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary;
    PVOID va;

    *OutPhysAddr = 0ULL;
    low.QuadPart = 0LL;
    boundary.QuadPart = 0LL;

    /* Prefer < 4 GiB first */
    high.QuadPart = (LONGLONG)0xFFFFFFFFULL;
    va = MmAllocateContiguousMemorySpecifyCache(SizeBytes, low, high, boundary, CacheType);
    if (va == NULL && Allow36BitFallback) {
        /* Fallback to full 36-bit Pad 7 SMMU OAS (64 GiB) */
        high.QuadPart = (LONGLONG)0xFFFFFFFFFULL;
        va = MmAllocateContiguousMemorySpecifyCache(SizeBytes, low, high, boundary, CacheType);
    }
    if (va != NULL) {
        *OutPhysAddr = (UINT64)MmGetPhysicalAddress(va).QuadPart;
    }
    return va;
}

static UINT32 UkeKernelAllocMetaBuf(
    _In_opt_ void *UserCtx,
    _In_ UINT32 Size,
    _Out_ void **OutVa,
    _Out_ UINT64 *OutPa
)
{
    ULONG allocSize = (Size + 4095U) & ~4095U;
    PVOID va;
    UINT64 pa = 0ULL;

    UNREFERENCED_PARAMETER(UserCtx);
    *OutVa = NULL;
    *OutPa = 0ULL;
    if (allocSize == 0U) {
        return 1U;
    }

    va = UkeAllocContigSpecify(allocSize, MmNonCached, FALSE, &pa);
    if (va == NULL || pa == 0ULL) {
        return 1U;
    }
    RtlZeroMemory(va, allocSize);
    *OutVa = va;
    *OutPa = pa;
    return 0U;
}

static void UkeKernelFreeMetaBuf(
    _In_opt_ void *UserCtx,
    _In_ void *Va,
    _In_ UINT64 Pa,
    _In_ UINT32 Size
)
{
    ULONG allocSize = (Size + 4095U) & ~4095U;
    UNREFERENCED_PARAMETER(UserCtx);
    UNREFERENCED_PARAMETER(Pa);

    if (Va != NULL && allocSize > 0U) {
        MmFreeContiguousMemorySpecifyCache(Va, allocSize, MmNonCached);
    }
}

static UINT32 UkeKernelMapPilRam(
    _In_opt_ void *UserCtx,
    _In_ UINT64 PhysAddr,
    _In_ UINT32 Size,
    _Out_ volatile UINT8 **OutVa
)
{
    PHYSICAL_ADDRESS pa;
    PVOID va;

    UNREFERENCED_PARAMETER(UserCtx);
    *OutVa = NULL;

    if (PhysAddr != UKE_WPSS_PIL_MEM_PHYS || Size != UKE_WPSS_PIL_MEM_SIZE) {
        return 1U;
    }

    pa.QuadPart = (LONGLONG)PhysAddr;
    /* Map cached for fast 25 MiB copy; UkePilBoot runs UkeArmDcCivacRange + UnmapPilRam BEFORE PAS_AUTH_AND_RESET! */
    va = MmMapIoSpaceEx(pa, Size, PAGE_READWRITE);
    if (va == NULL) {
        return 1U;
    }
    *OutVa = (volatile UINT8 *)va;
    return 0U;
}

static void UkeKernelUnmapPilRam(
    _In_opt_ void *UserCtx,
    _In_ volatile UINT8 *Va,
    _In_ UINT32 Size
)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Va != NULL && Size > 0U) {
        MmUnmapIoSpace((PVOID)Va, Size);
    }
}

/* Build NUL-terminated wide path: prefix + fileName (no CRT formatting dependencies) */
static BOOLEAN UkeBuildFwPathW(
    _Out_writes_(DstChars) WCHAR *Dst,
    _In_ ULONG DstChars,
    _In_ PCWSTR Prefix,
    _In_ PCWSTR FileName
)
{
    ULONG pos = 0U;
    ULONG i;

    for (i = 0U; Prefix[i] != L'\0'; ++i) {
        if (pos + 1U >= DstChars) {
            return FALSE;
        }
        Dst[pos++] = Prefix[i];
    }
    for (i = 0U; FileName[i] != L'\0'; ++i) {
        if (pos + 1U >= DstChars) {
            return FALSE;
        }
        Dst[pos++] = FileName[i];
    }
    Dst[pos] = L'\0';
    return TRUE;
}

static NTSTATUS UkeOpenFirmwareFile(
    _In_ PCWSTR FileName,
    _Out_ HANDLE *OutHandle,
    _Out_ ULONG *OutFileSize
)
{
    /*
     * Load firmware exclusively from trusted System32\drivers\ directories
     * (never from user-creatable C:\ or X:\ paths, preventing S3 shadowing).
     */
    static PCWSTR const kPrefixes[2] = {
        L"\\SystemRoot\\System32\\drivers\\firmware\\",
        L"\\SystemRoot\\System32\\drivers\\uke_wpss\\"
    };
    WCHAR pathBuf[260];
    NTSTATUS lastStatus = STATUS_OBJECT_NAME_NOT_FOUND;
    ULONG p;

    *OutHandle = NULL;
    *OutFileSize = 0U;

    for (p = 0U; p < ARRAYSIZE(kPrefixes); ++p) {
        UNICODE_STRING uPath;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK iosb;
        HANDLE hFile = NULL;
        FILE_STANDARD_INFORMATION fsi;
        NTSTATUS st;

        if (!UkeBuildFwPathW(pathBuf, ARRAYSIZE(pathBuf), kPrefixes[p], FileName)) {
            return STATUS_NAME_TOO_LONG;
        }

        RtlInitUnicodeString(&uPath, pathBuf);
        InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
        RtlZeroMemory(&iosb, sizeof(iosb));

        st = ZwCreateFile(
            &hFile,
            FILE_GENERIC_READ,
            &oa,
            &iosb,
            NULL,
            FILE_ATTRIBUTE_NORMAL,
            FILE_SHARE_READ,
            FILE_OPEN,
            FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_OPEN_REPARSE_POINT,
            NULL,
            0U
        );
        if (!NT_SUCCESS(st)) {
            lastStatus = st;
            continue;
        }

        RtlZeroMemory(&fsi, sizeof(fsi));
        RtlZeroMemory(&iosb, sizeof(iosb));
        st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
        if (!NT_SUCCESS(st) ||
            fsi.EndOfFile.QuadPart <= 0LL ||
            fsi.EndOfFile.QuadPart > (LONGLONG)UKE_WPSS_PIL_MEM_SIZE) {
            ZwClose(hFile);
            return NT_SUCCESS(st) ? STATUS_FILE_INVALID : st;
        }

        *OutHandle   = hFile;
        *OutFileSize = (ULONG)fsi.EndOfFile.QuadPart;
        return STATUS_SUCCESS;
    }

    return lastStatus;
}

static NTSTATUS UkeReadWholeFirmwareFile(
    _In_ PCWSTR FileName,
    _Out_ PUCHAR *OutBuf,
    _Out_ ULONG *OutSize
)
{
    HANDLE hFile = NULL;
    ULONG fileSize = 0U;
    PUCHAR buf = NULL;
    ULONG totalRead = 0U;
    NTSTATUS st;

    *OutBuf  = NULL;
    *OutSize = 0U;

    st = UkeOpenFirmwareFile(FileName, &hFile, &fileSize);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    buf = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, fileSize, UKE_WPSS_FW_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    while (totalRead < fileSize) {
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER byteOff;
        ULONG toRead = fileSize - totalRead;
        if (toRead > UKE_WPSS_FW_BOUNCE_BYTES) {
            toRead = UKE_WPSS_FW_BOUNCE_BYTES;
        }
        RtlZeroMemory(&iosb, sizeof(iosb));
        byteOff.QuadPart = (LONGLONG)totalRead;
        st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf + totalRead, toRead, &byteOff, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0U) {
            ExFreePoolWithTag(buf, UKE_WPSS_FW_POOL_TAG);
            ZwClose(hFile);
            return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
        }
        totalRead += (ULONG)iosb.Information;
    }

    ZwClose(hFile);
    *OutBuf  = buf;
    *OutSize = fileSize;
    return STATUS_SUCCESS;
}

static UINT32 UkeKernelReadPilSegment(
    _In_opt_ void *UserCtx,
    _In_ UINT32 SegIndex,
    _Out_writes_bytes_(ExpectedBytes) UINT8 *DstBuf,
    _In_ UINT32 ExpectedBytes
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    WCHAR fileName[16];
    HANDLE hFile = NULL;
    ULONG fileSize = 0U;
    PUCHAR bounce = NULL;
    ULONG totalRead = 0U;
    NTSTATUS st;

    if (DstBuf == NULL || ExpectedBytes == 0U || SegIndex > 99U) {
        return 1U;
    }

    /* Format "wpss.b%02u" without CRT printf */
    fileName[0]  = L'w';
    fileName[1]  = L'p';
    fileName[2]  = L's';
    fileName[3]  = L's';
    fileName[4]  = L'.';
    fileName[5]  = L'b';
    fileName[6]  = (WCHAR)(L'0' + (SegIndex / 10U));
    fileName[7]  = (WCHAR)(L'0' + (SegIndex % 10U));
    fileName[8]  = L'\0';

    st = UkeOpenFirmwareFile(fileName, &hFile, &fileSize);
    if (!NT_SUCCESS(st) || fileSize < ExpectedBytes) {
        if (ctx != NULL) {
            ctx->LastFwNtStatus  = NT_SUCCESS(st) ? STATUS_FILE_INVALID : st;
            ctx->LastFwFailedSeg = SegIndex;
        }
        if (hFile != NULL) {
            ZwClose(hFile);
        }
        return 1U;
    }

    /* Read via NonPagedPool bounce buffer so ZwReadFile never builds an MDL over MmMapIoSpace VA */
    bounce = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, UKE_WPSS_FW_BOUNCE_BYTES, UKE_WPSS_FW_POOL_TAG);
    if (bounce == NULL) {
        if (ctx != NULL) {
            ctx->LastFwNtStatus  = STATUS_INSUFFICIENT_RESOURCES;
            ctx->LastFwFailedSeg = SegIndex;
        }
        ZwClose(hFile);
        return 1U;
    }

    while (totalRead < ExpectedBytes) {
        IO_STATUS_BLOCK iosb;
        LARGE_INTEGER byteOff;
        ULONG toRead = ExpectedBytes - totalRead;
        if (toRead > UKE_WPSS_FW_BOUNCE_BYTES) {
            toRead = UKE_WPSS_FW_BOUNCE_BYTES;
        }
        RtlZeroMemory(&iosb, sizeof(iosb));
        byteOff.QuadPart = (LONGLONG)totalRead;
        st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, bounce, toRead, &byteOff, NULL);
        if (!NT_SUCCESS(st) || iosb.Information == 0U) {
            if (ctx != NULL) {
                ctx->LastFwNtStatus  = NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
                ctx->LastFwFailedSeg = SegIndex;
            }
            ExFreePoolWithTag(bounce, UKE_WPSS_FW_POOL_TAG);
            ZwClose(hFile);
            return 1U;
        }
        RtlCopyMemory(DstBuf + totalRead, bounce, (SIZE_T)iosb.Information);
        totalRead += (ULONG)iosb.Information;
    }

    ExFreePoolWithTag(bounce, UKE_WPSS_FW_POOL_TAG);
    ZwClose(hFile);
    return 0U;
}

static void UkeKernelOnPilHandover(_In_opt_ void *UserCtx)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->PowerActive) {
        if (UkePowerProxyArcOff(&ctx->PowerCtx) == UKE_PWR_OK) {
            ctx->HandoverProxyDropped = 1U;
        }
    }
}

static UINT32 UkeKernelCheckWdogFired(_In_opt_ void *UserCtx)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx == NULL) {
        return 0U;
    }
    return (InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L) != 0L) ? 1U : 0U;
}

static UINT32 UkeKernelScanQuiescing(_In_ void *UserCtx)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    return UkeWifiCommandsQuiescing(ctx->Device) ? 1U : 0U;
}

/* =========================================================================
 * Persistent MMIO Helpers (Called ONLY from Passive-Level F2b IOCTLs / Shutdown)
 * ========================================================================= */

static VOID UkeWpssUnmapCoreResources(_Inout_ PUKE_WPSS_CTX Ctx)
{
    if (Ctx->SmemVa != NULL) {
        MmUnmapIoSpace(Ctx->SmemVa, Ctx->SmemSpan);
        Ctx->SmemVa = NULL;
        Ctx->SmemSpan = 0U;
    }
    if (Ctx->IpccVa != NULL) {
        MmUnmapIoSpace(Ctx->IpccVa, Ctx->IpccSpan);
        Ctx->IpccVa = NULL;
        Ctx->IpccSpan = 0U;
    }
}

static VOID UkeWpssFreeHostChunksLocked(_Inout_ PUKE_WPSS_CTX Ctx, _In_ BOOLEAN Quarantine)
{
    UINT32 i;
    uke_u64 nowMs = (uke_u64)(KeQueryInterruptTime() / 10000ULL);
    for (i = 0U; i < UKE_WPSS_MAX_HOST_CHUNKS; ++i) {
        if (Ctx->HostChunks[i].Va != NULL && Ctx->HostChunks[i].AllocBytes > 0U) {
            if (Quarantine) {
                (void)UkeDmaQuarantineAdd(
                    &Ctx->DmaQuarantine,
                    (uke_u64)(ULONG_PTR)Ctx->HostChunks[i].Va,
                    Ctx->HostChunks[i].Pa,
                    (uke_u64)Ctx->HostChunks[i].AllocBytes,
                    nowMs,
                    UKE_DMA_Q_REASON_STOP_TIMEOUT,
                    0x100U + i
                );
            } else {
                MmFreeContiguousMemorySpecifyCache(
                    Ctx->HostChunks[i].Va,
                    Ctx->HostChunks[i].AllocBytes,
                    MmCached
                );
            }
        }
        RtlZeroMemory(&Ctx->HostChunks[i], sizeof(Ctx->HostChunks[i]));
    }
    Ctx->HostChunkCount      = 0U;
    Ctx->HostChunkTotalBytes = 0ULL;
    Ctx->HostChunkNextIova   = UKE_SMMU_IOVA_DYNAMIC_BASE;
}

static VOID UkeWpssFreeWmiAndHostChunksLocked(_Inout_ PUKE_WPSS_CTX Ctx)
{
    if (Ctx->WmiCtx != NULL) {
        ExFreePoolWithTag(Ctx->WmiCtx, UKE_WPSS_WMI_POOL_TAG);
        Ctx->WmiCtx = NULL;
    }
    UkeWpssFreeHostChunksLocked(Ctx, FALSE);
}

static VOID UkeWpssFreeF2bMappingsAndDmaEx(_Inout_ PUKE_WPSS_CTX Ctx, _In_ BOOLEAN QuarantineDma)
{
    uke_u64 nowMs = (uke_u64)(KeQueryInterruptTime() / 10000ULL);

    if (Ctx->WmiCtx != NULL) {
        ExFreePoolWithTag(Ctx->WmiCtx, UKE_WPSS_WMI_POOL_TAG);
        Ctx->WmiCtx = NULL;
    }
    UkeWpssFreeHostChunksLocked(Ctx, QuarantineDma);
    if (Ctx->BarVa != NULL) {
        MmUnmapIoSpace(Ctx->BarVa, Ctx->BarSpan);
        Ctx->BarVa = NULL;
        Ctx->BarSpan = 0U;
        Ctx->BarPhysAddr = 0ULL;
    }
    if (Ctx->SmmuCbVa != NULL) {
        MmUnmapIoSpace(Ctx->SmmuCbVa, Ctx->SmmuCbSpan);
        Ctx->SmmuCbVa = NULL;
        Ctx->SmmuCbSpan = 0U;
    }
    if (Ctx->SmmuGrVa != NULL) {
        MmUnmapIoSpace(Ctx->SmmuGrVa, Ctx->SmmuGrSpan);
        Ctx->SmmuGrVa = NULL;
        Ctx->SmmuGrSpan = 0U;
    }
    if (Ctx->SmmuPtPoolVa != NULL) {
        if (QuarantineDma) {
            (void)UkeDmaQuarantineAdd(&Ctx->DmaQuarantine, (uke_u64)(ULONG_PTR)Ctx->SmmuPtPoolVa,
                                      Ctx->SmmuPtPoolPa, (uke_u64)Ctx->SmmuPtPoolBytes,
                                      nowMs, UKE_DMA_Q_REASON_STOP_TIMEOUT, 1U);
        } else {
            MmFreeContiguousMemorySpecifyCache(Ctx->SmmuPtPoolVa, Ctx->SmmuPtPoolBytes, MmNonCached);
        }
        Ctx->SmmuPtPoolVa = NULL;
        Ctx->SmmuPtPoolPa = 0ULL;
        Ctx->SmmuPtPoolBytes = 0U;
    }
    if (Ctx->DmaPoolVa != NULL) {
        if (QuarantineDma) {
            (void)UkeDmaQuarantineAdd(&Ctx->DmaQuarantine, (uke_u64)(ULONG_PTR)Ctx->DmaPoolVa,
                                      Ctx->DmaPoolPa, (uke_u64)Ctx->DmaPoolBytes,
                                      nowMs, UKE_DMA_Q_REASON_STOP_TIMEOUT, 2U);
        } else {
            MmFreeContiguousMemorySpecifyCache(Ctx->DmaPoolVa, Ctx->DmaPoolBytes, MmCached);
        }
        Ctx->DmaPoolVa = NULL;
        Ctx->DmaPoolPa = 0ULL;
        Ctx->DmaPoolBytes = 0U;
    }
    if (Ctx->DpDmaPoolVa != NULL) {
        if (QuarantineDma) {
            (void)UkeDmaQuarantineAdd(&Ctx->DmaQuarantine, (uke_u64)(ULONG_PTR)Ctx->DpDmaPoolVa,
                                      Ctx->DpDmaPoolPa, (uke_u64)Ctx->DpDmaPoolBytes,
                                      nowMs, UKE_DMA_Q_REASON_STOP_TIMEOUT, 3U);
        } else {
            MmFreeContiguousMemorySpecifyCache(Ctx->DpDmaPoolVa, Ctx->DpDmaPoolBytes, MmCached);
        }
        Ctx->DpDmaPoolVa = NULL;
        Ctx->DpDmaPoolPa = 0ULL;
        Ctx->DpDmaPoolBytes = 0U;
    }
    if (QuarantineDma && Ctx->DmaQuarantine.QuarantinedRegions > 0U) {
        UKE_TRACE_DMA_QUARANTINE(
            g_UkeWpssTrace,
            UKE_DMA_Q_REASON_STOP_TIMEOUT,
            Ctx->DmaQuarantine.QuarantinedRegions,
            Ctx->DmaQuarantine.QuarantinedBytes,
            UkeDmaQuarantineOldestAgeMs(&Ctx->DmaQuarantine, nowMs),
            Ctx->DmaQuarantine.Degraded
        );
    }
    Ctx->DpDmaPoolMapped = FALSE;
    if (Ctx->CmdDbVa != NULL) {
        MmUnmapIoSpace(Ctx->CmdDbVa, Ctx->CmdDbSpan);
        Ctx->CmdDbVa = NULL;
        Ctx->CmdDbSpan = 0U;
    }
    if (Ctx->RscVa != NULL) {
        MmUnmapIoSpace(Ctx->RscVa, Ctx->RscSpan);
        Ctx->RscVa = NULL;
        Ctx->RscSpan = 0U;
    }
    if (Ctx->QmpVa != NULL) {
        MmUnmapIoSpace(Ctx->QmpVa, Ctx->QmpSpan);
        Ctx->QmpVa = NULL;
        Ctx->QmpSpan = 0U;
    }
    if (Ctx->TcsrLock3Va != NULL) {
        MmUnmapIoSpace(Ctx->TcsrLock3Va, Ctx->TcsrLock3Span);
        Ctx->TcsrLock3Va = NULL;
        Ctx->TcsrLock3Span = 0U;
    }
    if (Ctx->QmiCtx != NULL) {
        ExFreePoolWithTag(Ctx->QmiCtx, UKE_WPSS_QMI_POOL_TAG);
        Ctx->QmiCtx = NULL;
    }
    {
        KIRQL oldIrql;
        UKE_DP_STATE *dpToFree;
        KeAcquireSpinLock(&Ctx->DpTxLock, &oldIrql);
        dpToFree = Ctx->DpState;
        Ctx->DpState = NULL;
        KeReleaseSpinLock(&Ctx->DpTxLock, oldIrql);
        if (dpToFree != NULL) {
            ExFreePoolWithTag(dpToFree, UKE_WPSS_DP_POOL_TAG);
        }
    }
}

static VOID UkeWpssTeardownDpSynchronized(_Inout_ PUKE_WPSS_CTX Ctx)
{
    KIRQL oldIrql;
    if (Ctx == NULL) {
        return;
    }
    KeAcquireSpinLock(&Ctx->DpTxLock, &oldIrql);
    if (Ctx->DpState != NULL && Ctx->DpState->UmacInitialized != 0U) {
        UkeDpTeardown(Ctx->DpState);
    }
    KeReleaseSpinLock(&Ctx->DpTxLock, oldIrql);
}

static VOID UkeWpssFreeF2bMappingsAndDma(_Inout_ PUKE_WPSS_CTX Ctx)
{
    UkeWpssFreeF2bMappingsAndDmaEx(Ctx, FALSE);
}

static BOOLEAN UkeWpssEnsureF2bPowerMmioLocked(_Inout_ PUKE_WPSS_CTX Ctx)
{
    if (Ctx->CmdDbVa == NULL && Ctx->CmdDbRes.Found) {
        ULONG len = (Ctx->CmdDbRes.Length > UKE_WPSS_CMDDB_SPAN) ? UKE_WPSS_CMDDB_SPAN : Ctx->CmdDbRes.Length;
        if (len >= UKE_CMDDB_HDR_SIZE && UkeWpssIsForbiddenPhysRange((UINT64)Ctx->CmdDbRes.Start.QuadPart, len) == 0) {
            Ctx->CmdDbVa = (PUCHAR)MmMapIoSpaceEx(Ctx->CmdDbRes.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
            if (Ctx->CmdDbVa != NULL) {
                Ctx->CmdDbSpan = len;
            }
        }
    }
    if (Ctx->RscVa == NULL && Ctx->RscRes.Found) {
        ULONG len = (Ctx->RscRes.Length > UKE_WPSS_RSC_SPAN) ? UKE_WPSS_RSC_SPAN : Ctx->RscRes.Length;
        if (len >= UKE_WPSS_RSC_RO_MAP_SPAN && UkeWpssIsForbiddenPhysRange((UINT64)Ctx->RscRes.Start.QuadPart, len) == 0) {
            Ctx->RscVa = (PUCHAR)MmMapIoSpaceEx(Ctx->RscRes.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
            if (Ctx->RscVa != NULL) {
                Ctx->RscSpan = len;
            }
        }
    }
    if (Ctx->QmpVa == NULL && Ctx->QmpRes.Found) {
        ULONG len = (Ctx->QmpRes.Length > UKE_WPSS_QMP_SPAN) ? UKE_WPSS_QMP_SPAN : Ctx->QmpRes.Length;
        if (len >= UKE_QMP_MIN_RO_SPAN && UkeWpssIsForbiddenPhysRange((UINT64)Ctx->QmpRes.Start.QuadPart, len) == 0) {
            Ctx->QmpVa = (PUCHAR)MmMapIoSpaceEx(Ctx->QmpRes.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
            if (Ctx->QmpVa != NULL) {
                Ctx->QmpSpan = len;
            }
        }
    }
    if (Ctx->TcsrLock3Va == NULL && Ctx->TcsrLock3Res.Found) {
        ULONG len = (Ctx->TcsrLock3Res.Length > UKE_WPSS_TCSR_LOCK3_SPAN) ? UKE_WPSS_TCSR_LOCK3_SPAN : Ctx->TcsrLock3Res.Length;
        if (len >= sizeof(ULONG) && UkeWpssIsForbiddenPhysRange((UINT64)Ctx->TcsrLock3Res.Start.QuadPart, len) == 0) {
            Ctx->TcsrLock3Va = (PUCHAR)MmMapIoSpaceEx(Ctx->TcsrLock3Res.Start, len, PAGE_READWRITE | PAGE_NOCACHE);
            if (Ctx->TcsrLock3Va != NULL) {
                Ctx->TcsrLock3Span = len;
            }
        }
    }
    return (Ctx->CmdDbVa != NULL && Ctx->RscVa != NULL && Ctx->QmpVa != NULL && Ctx->IpccVa != NULL) ? TRUE : FALSE;
}

static VOID UkeWpssLpassTelemetry(WDFWORKITEM WorkItem)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(WdfWorkItemGetParentObject(WorkItem));
    WdfWaitLockAcquire(ctx->LpassLock, NULL);
    UkeWpssWifiWriteDiag(L"LpassOnline", (ULONG)InterlockedCompareExchange(&ctx->LpassArmed, 0, 0));
    UkeWpssWifiWriteDiag(L"LpassIrqCount", (ULONG)InterlockedCompareExchange(&ctx->LpassIrqCount, 0, 0));
    WdfWaitLockRelease(ctx->LpassLock);
}

static BOOLEAN UkeWpssSetLpassSignalSync(WDFINTERRUPT Interrupt, WDFCONTEXT Context)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)Context;
    ULONG offset = ctx->LpassArmRequested ?
        UKE_IPCC_REG_RECV_SIGNAL_ENABLE : UKE_IPCC_REG_RECV_SIGNAL_DISABLE;
    UNREFERENCED_PARAMETER(Interrupt);

    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->IpccVa + offset), UKE_IPCC_LPASS_GLINK_ID);
    WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->IpccVa + offset), UKE_IPCC_LPASS_SMP2P_ID);
    InterlockedExchange(&ctx->LpassArmed, ctx->LpassArmRequested ? 1 : 0);
    if (!ctx->LpassArmRequested) {
        InterlockedExchange(&ctx->LpassPending, 0);
    }
    return TRUE;
}

static VOID UkeWpssUpdateLpassLocked(PUKE_WPSS_CTX Ctx, BOOLEAN Reply)
{
    LONG old = InterlockedCompareExchange(&Ctx->LpassArmed, 0, 0);
    BOOLEAN arm = Ctx->LpassSubscriber && Ctx->LpassD0 && !Ctx->LpassQuiescing && Ctx->F2bIpccActive != 0 &&
                  Ctx->IpccInterrupt != NULL && Ctx->IpccVa != NULL;
    LONG now;

    if (arm != (old != 0) && Ctx->IpccInterrupt != NULL && Ctx->IpccVa != NULL) {
        Ctx->LpassArmRequested = arm;
        (void)WdfInterruptSynchronize(Ctx->IpccInterrupt, UkeWpssSetLpassSignalSync, Ctx);
    }
    now = InterlockedCompareExchange(&Ctx->LpassArmed, 0, 0);
    if (old != now && Ctx->LpassTelemetry != NULL) {
        WdfWorkItemEnqueue(Ctx->LpassTelemetry);
    }
    if (Ctx->LpassNotify != NULL && (old != now || Reply)) {
        ExNotifyCallback(Ctx->LpassNotify, (PVOID)(ULONG_PTR)(now ?
                         UKE_IPCC_LPASS_ONLINE : UKE_IPCC_LPASS_OFFLINE), NULL);
    }
}

static VOID UkeWpssLpassRequest(PVOID Context, PVOID Operation, PVOID Reserved)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)Context;
    ULONG_PTR operation = (ULONG_PTR)Operation;
    UNREFERENCED_PARAMETER(Reserved);

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        (operation != UKE_IPCC_LPASS_SUBSCRIBE && operation != UKE_IPCC_LPASS_UNSUBSCRIBE)) {
        return;
    }
    WdfWaitLockAcquire(ctx->LpassLock, NULL);
    ctx->LpassSubscriber = operation == UKE_IPCC_LPASS_SUBSCRIBE;
    UkeWpssUpdateLpassLocked(ctx, ctx->LpassSubscriber);
    WdfWaitLockRelease(ctx->LpassLock);
}

static NTSTATUS UkeWpssCreateLpassCallbacks(PUKE_WPSS_CTX Ctx)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attrs;
    NTSTATUS status;

    RtlInitUnicodeString(&name, UKE_IPCC_LPASS_NOTIFICATIONS);
    InitializeObjectAttributes(&attrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    status = ExCreateCallback(&Ctx->LpassNotify, &attrs, TRUE, TRUE);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    RtlInitUnicodeString(&name, UKE_IPCC_LPASS_REQUESTS);
    status = ExCreateCallback(&Ctx->LpassRequests, &attrs, TRUE, TRUE);
    if (NT_SUCCESS(status)) {
        Ctx->LpassRegistration = ExRegisterCallback(Ctx->LpassRequests, UkeWpssLpassRequest, Ctx);
        if (Ctx->LpassRegistration == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        }
    }
    return status;
}

static VOID UkeWpssConfigureIpccF2bLocked(_Inout_ PUKE_WPSS_CTX Ctx, _In_ BOOLEAN Enable)
{
    if (Ctx->IpccVa == NULL || Ctx->IpccSpan < 0x20U) {
        return;
    }

    WdfWaitLockAcquire(Ctx->LpassLock, NULL);
    if (Enable) {
        ULONG cfg = READ_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_CLIENT_CONFIG));
        cfg &= ~1UL; /* Explicit clear via +0x1C (qcom-ipcc.ko parity) */
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_CLIENT_CONFIG), cfg);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_CLEAR), UKE_IPCC_SIG_AOP_QMP);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_CLEAR), UKE_IPCC_SIG_WPSS_GLINK_ENC);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_CLEAR), UKE_IPCC_SIG_WPSS_SMP2P_ENC);
        InterlockedExchange(&Ctx->F2bIpccActive, 1L);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_ENABLE), UKE_IPCC_SIG_AOP_QMP);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_ENABLE), UKE_IPCC_SIG_WPSS_GLINK_ENC);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_ENABLE), UKE_IPCC_SIG_WPSS_SMP2P_ENC);
    } else {
        InterlockedExchange(&Ctx->F2bIpccActive, 0L);
        UkeWpssUpdateLpassLocked(Ctx, FALSE);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_DISABLE), UKE_IPCC_SIG_AOP_QMP);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_DISABLE), UKE_IPCC_SIG_WPSS_GLINK_ENC);
        WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_DISABLE), UKE_IPCC_SIG_WPSS_SMP2P_ENC);
    }
    if (Enable) {
        Ctx->LpassQuiescing = FALSE;
        UkeWpssUpdateLpassLocked(Ctx, FALSE);
    }
    WdfWaitLockRelease(Ctx->LpassLock);
}

/* =========================================================================
 * Gate F1 / F2a Read-Only Probe Helpers (100% Preserved)
 * ========================================================================= */

static VOID UkeWpssRefreshHardwareInfoLocked(_Inout_ PUKE_WPSS_CTX Ctx)
{
    if (Ctx->IpccVa != NULL && Ctx->IpccSpan >= sizeof(ULONG)) {
        Ctx->Info.IpccVersion = (UINT32)READ_REGISTER_ULONG(
            (volatile ULONG *)(Ctx->IpccVa + UKE_IPCC_REG_VERSION)
        );
    }

    if (Ctx->SmemVa != NULL && Ctx->SmemSpan > 0U) {
        (VOID)UkeSmemParseAndScan(Ctx->SmemVa, (UINT32)Ctx->SmemSpan, &Ctx->Info);
    }

    Ctx->Info.IrqCount = (UINT32)InterlockedCompareExchange(&Ctx->IrqCount, 0L, 0L);
}

static VOID UkeWpssExecuteF2aProbeLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2A_REPORT *Report
)
{
    PPHYSICAL_MEMORY_RANGE physRanges = NULL;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version          = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize       = (UINT32)sizeof(UKE_WPSS_F2A_REPORT);
    Report->ProbeCount       = Ctx->F2aProbeCount;
    Report->MemResourceCount = Ctx->MemResourceCount;

    (VOID)UkeCmdDbParse(NULL, 0U, Report);
    Report->CmdDbError = UKE_CMDDB_ERR_NONE;

    if (Ctx->CmdDbRes.Found) {
        UINT64 pa = (UINT64)Ctx->CmdDbRes.Start.QuadPart;
        ULONG mapLen = (Ctx->CmdDbRes.Length > UKE_WPSS_CMDDB_SPAN) ? UKE_WPSS_CMDDB_SPAN : Ctx->CmdDbRes.Length;
        Report->CmdDbPhysAddr  = pa;
        Report->CmdDbResLength = (UINT32)Ctx->CmdDbRes.Length;
        Report->Flags |= UKE_F2A_FLAG_CMDDB_RES_FOUND;

        if (mapLen >= UKE_CMDDB_HDR_SIZE && UkeWpssIsForbiddenPhysRange(pa, (UINT32)mapLen) == 0) {
            PVOID va = MmMapIoSpaceEx(Ctx->CmdDbRes.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
            if (va != NULL) {
                Report->Flags |= UKE_F2A_FLAG_CMDDB_MAPPED;
                (VOID)UkeCmdDbParse((const volatile UINT8 *)va, (UINT32)mapLen, Report);
                MmUnmapIoSpace(va, mapLen);
            }
        }
    }

    if (Ctx->RscRes.Found) {
        UINT64 pa = (UINT64)Ctx->RscRes.Start.QuadPart;
        ULONG mapLen = (Ctx->RscRes.Length > UKE_WPSS_RSC_RO_MAP_SPAN) ? UKE_WPSS_RSC_RO_MAP_SPAN : Ctx->RscRes.Length;
        Report->RscPhysAddr  = pa;
        Report->RscResLength = (UINT32)Ctx->RscRes.Length;
        Report->Flags |= UKE_F2A_FLAG_RSC_RES_FOUND;

        if (mapLen >= 0x10U && UkeWpssIsForbiddenPhysRange(pa, (UINT32)mapLen) == 0) {
            PVOID va = MmMapIoSpaceEx(Ctx->RscRes.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
            if (va != NULL) {
                Report->RscMapped = 1U;
                Report->Flags |= UKE_F2A_FLAG_RSC_MAPPED;
                UkeRscReadRo((const volatile UINT8 *)va, (UINT32)mapLen, Report);
                MmUnmapIoSpace(va, mapLen);
            }
        }
    }

    if (Ctx->QmpRes.Found) {
        UINT64 pa = (UINT64)Ctx->QmpRes.Start.QuadPart;
        ULONG mapLen = (Ctx->QmpRes.Length > UKE_WPSS_QMP_SPAN) ? UKE_WPSS_QMP_SPAN : Ctx->QmpRes.Length;
        Report->QmpPhysAddr  = pa;
        Report->QmpResLength = (UINT32)Ctx->QmpRes.Length;
        Report->Flags |= UKE_F2A_FLAG_QMP_RES_FOUND;

        if (mapLen >= UKE_QMP_MIN_RO_SPAN && UkeWpssIsForbiddenPhysRange(pa, (UINT32)mapLen) == 0) {
            PVOID va = MmMapIoSpaceEx(Ctx->QmpRes.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
            if (va != NULL) {
                Report->QmpMapped = 1U;
                Report->Flags |= UKE_F2A_FLAG_QMP_MAPPED;
                UkeQmpReadRo((const volatile UINT8 *)va, (UINT32)mapLen, Report);
                MmUnmapIoSpace(va, mapLen);
            }
        }
    }

    if (Ctx->TcsrLock3Res.Found) {
        UINT64 pa = (UINT64)Ctx->TcsrLock3Res.Start.QuadPart;
        ULONG mapLen = (Ctx->TcsrLock3Res.Length > UKE_WPSS_TCSR_LOCK3_SPAN) ? UKE_WPSS_TCSR_LOCK3_SPAN : Ctx->TcsrLock3Res.Length;
        Report->TcsrLock3PhysAddr  = pa;
        Report->TcsrLock3ResLength = (UINT32)Ctx->TcsrLock3Res.Length;
        Report->Flags |= UKE_F2A_FLAG_TCSR_RES_FOUND;

        if (mapLen >= sizeof(ULONG) && UkeWpssIsForbiddenPhysRange(pa, (UINT32)mapLen) == 0) {
            PVOID va = MmMapIoSpaceEx(Ctx->TcsrLock3Res.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
            if (va != NULL) {
                Report->TcsrLock3Mapped = 1U;
                Report->Flags |= UKE_F2A_FLAG_TCSR_MAPPED;
                Report->TcsrLock3Value = (UINT32)READ_REGISTER_ULONG(
                    (volatile ULONG *)((PUCHAR)va + UKE_TCSR_LOCK_REG_OFFSET)
                );
                MmUnmapIoSpace(va, mapLen);
            }
        }
    }

    physRanges = MmGetPhysicalMemoryRanges();
    if (physRanges != NULL) {
        ULONG idx;

        Report->PhysMemChecked = 1U;
        Report->Flags |= UKE_F2A_FLAG_PHYSMEM_CHECKED;

        for (idx = 0U; idx < 4096U; ++idx) {
            UINT64 base = (UINT64)physRanges[idx].BaseAddress.QuadPart;
            UINT64 size = (UINT64)physRanges[idx].NumberOfBytes.QuadPart;

            if (base == 0ULL && size == 0ULL) {
                break;
            }

            Report->PhysMemRangeCount++;
            Report->TotalOsRamBytes += size;

            if (UkeWpssRangesOverlap64(base, size, UKE_FORBIDDEN_WPSS_BASE, UKE_FORBIDDEN_WPSS_SPAN) != 0) {
                if (Report->WpssRamOverlap == 0U) {
                    Report->WpssOverlapBase = base;
                    Report->WpssOverlapSize = size;
                }
                Report->WpssRamOverlap = 1U;
            }
            if (UkeWpssRangesOverlap64(base, size, UKE_FORBIDDEN_MSA_BASE, UKE_FORBIDDEN_MSA_SPAN) != 0) {
                if (Report->MsaRamOverlap == 0U) {
                    Report->MsaOverlapBase = base;
                    Report->MsaOverlapSize = size;
                }
                Report->MsaRamOverlap = 1U;
            }
        }

        ExFreePool(physRanges);
    }
}

static VOID UkeWpssExecuteSmmuRoProbeLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_SMMU_RO_REPORT *Report
)
{
    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version              = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize           = (UINT32)sizeof(UKE_WPSS_SMMU_RO_REPORT);
    Report->ProbeCount           = Ctx->SmmuRoProbeCount;
    Report->DisplayHandoffSmrIdx = UKE_SMMU_INVALID_IDX;
    Report->DisplayHandoffCbIdx  = UKE_SMMU_INVALID_IDX;
    Report->FirstFreeSmr         = UKE_SMMU_INVALID_IDX;
    Report->FirstFreeCb          = UKE_SMMU_INVALID_IDX;

    if (!Ctx->SmmuRes.Found) {
        return;
    }

    {
        UINT64 pa = (UINT64)Ctx->SmmuRes.Start.QuadPart;
        ULONG mapLen = (Ctx->SmmuRes.Length > UKE_WPSS_SMMU_RO_MAP_SPAN) ? UKE_WPSS_SMMU_RO_MAP_SPAN : Ctx->SmmuRes.Length;

        Report->SmmuPhysAddr  = pa;
        Report->SmmuResLength = (UINT32)Ctx->SmmuRes.Length;
        Report->Flags |= UKE_SMMU_RO_FLAG_RES_FOUND;

        if (mapLen >= 0x1000U &&
            UkeWpssIsForbiddenPhysRange(pa, (UINT32)mapLen) == 0 &&
            UkeWpssIsValidSmmuRoMapRange(pa, (UINT32)mapLen) != 0) {
            PVOID va = MmMapIoSpaceEx(Ctx->SmmuRes.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
            if (va != NULL) {
                Report->SmmuMappedLength = (UINT32)mapLen;
                Report->Flags |= UKE_SMMU_RO_FLAG_MAPPED;
                UkeSmmuReadRo((const volatile UINT8 *)va, (UINT32)mapLen, Report);
                MmUnmapIoSpace(va, mapLen);
            }
        }
    }
}

/* =========================================================================
 * Gate F2b Passive-Level IOCTL Handlers (0x805..0x809)
 * ========================================================================= */

static VOID UkeWpssExecuteF2bPowerOnLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_POWER_REPORT *Report
)
{
    UKE_POWER_OPS ops;
    UINT32 err;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version    = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize = (UINT32)sizeof(*Report);

    if (!UkeWpssEnsureF2bPowerMmioLocked(Ctx)) {
        Report->ErrorCode = UKE_PWR_ERR_RSC_NOT_MAPPED;
        return;
    }

    UkeWpssConfigureIpccF2bLocked(Ctx, TRUE);

    RtlZeroMemory(&ops, sizeof(ops));
    ops.DelayUs   = UkeKernelDelayUs;
    ops.GetTimeUs = UkeKernelGetTimeUs;
    ops.IpccKick  = NULL; /* writes directly to Ctx->IpccVa + 0x0C */
    ops.UserCtx   = Ctx;

    UkePowerCtxInit(
        &Ctx->PowerCtx,
        (const volatile UINT8 *)Ctx->CmdDbVa, Ctx->CmdDbSpan,
        (volatile UINT8 *)Ctx->RscVa,         Ctx->RscSpan,
        (volatile UINT8 *)Ctx->QmpVa,         Ctx->QmpSpan,
        (volatile UINT8 *)Ctx->IpccVa,        Ctx->IpccSpan,
        &ops
    );
    Ctx->PowerCtx.ArbSession = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    err = UkePowerWpssOn(&Ctx->PowerCtx);
    if (err == UKE_PWR_OK) {
        Ctx->PowerActive = TRUE;
    }

    Report->ErrorCode        = err;
    Report->LastStep         = Ctx->PowerCtx.Diag.LastStep;
    Report->RscId            = Ctx->PowerCtx.Diag.RscId;
    Report->RscTcsUsed       = Ctx->PowerCtx.Diag.RscTcsUsed;
    Report->RscCmdCount      = Ctx->PowerCtx.Diag.RscCmdCount;
    Report->RscIrqStatusRead = Ctx->PowerCtx.Diag.RscIrqStatusRead;
    Report->RscTcsStatusRead = Ctx->PowerCtx.Diag.RscTcsStatusRead;
    RtlCopyMemory(Report->RscCmdStatus, Ctx->PowerCtx.Diag.RscCmdStatus, sizeof(Report->RscCmdStatus));

    Report->CxAddr           = Ctx->PowerCtx.CxAddr;
    Report->MxAddr           = Ctx->PowerCtx.MxAddr;
    Report->XoAddr           = Ctx->PowerCtx.XoAddr;
    Report->CxTurboHlvl      = Ctx->PowerCtx.CxTurboHlvl;
    Report->MxTurboHlvl      = Ctx->PowerCtx.MxTurboHlvl;
    Report->XoOnHlvl         = Ctx->PowerCtx.XoOnHlvl;
    Report->Smpb1Addr        = Ctx->PowerCtx.Smpb1Addr;
    Report->Smpb2Addr        = Ctx->PowerCtx.Smpb2Addr;
    Report->Smpb3Addr        = Ctx->PowerCtx.Smpb3Addr;
    Report->VrmVotedMask     = Ctx->PowerCtx.Diag.VrmVotedMask;
    Report->ProxyVotedMask   = Ctx->PowerCtx.Diag.ProxyVotedMask;
    Report->QmpOpened        = Ctx->PowerCtx.QmpOpened;
    Report->QmpLoadStateOn   = Ctx->PowerCtx.QmpLoadStateOn;
    Report->QmpMboxOffset    = Ctx->PowerCtx.Diag.QmpMboxOffset;
    Report->QmpMboxSize      = Ctx->PowerCtx.Diag.QmpMboxSize;
    Report->QmpUcoreLink     = Ctx->PowerCtx.Diag.QmpUcoreLink;
    Report->QmpUcoreLinkAck  = Ctx->PowerCtx.Diag.QmpUcoreLinkAck;
    Report->QmpUcoreCh       = Ctx->PowerCtx.Diag.QmpUcoreCh;
    Report->QmpUcoreChAck    = Ctx->PowerCtx.Diag.QmpUcoreChAck;
    Report->IpccIrqCount     = (UINT32)InterlockedCompareExchange(&Ctx->IrqCount, 0L, 0L);
    Report->IpccAopIrqCount  = (UINT32)InterlockedCompareExchange(&Ctx->IpccAopIrqCount, 0L, 0L);

    if (Ctx->PowerCtx.CmdDbResolved != 0U)  { Report->Flags |= UKE_F2B_PWR_FLAG_CMDDB_OK; }
    if (Report->RscId != 0U)                { Report->Flags |= UKE_F2B_PWR_FLAG_RSC_OK; }
    if (Report->VrmVotedMask == 0x7U)       { Report->Flags |= UKE_F2B_PWR_FLAG_VRM_ON; }
    if (Report->QmpOpened != 0U)            { Report->Flags |= UKE_F2B_PWR_FLAG_QMP_OPEN; }
    if (Report->QmpLoadStateOn != 0U)       { Report->Flags |= UKE_F2B_PWR_FLAG_LOAD_STATE_ON; }
    if (Report->ProxyVotedMask == 0x7U)     { Report->Flags |= UKE_F2B_PWR_FLAG_PROXY_ARC_ON; }
}

/*
 * Clean-room SM7675 PMK8550 GPIO3 32.768 kHz Sleep Clock enable (via uke-spmi bus, H7).
 * On Xiaomi Pad 7 (uke), PMK8550 GPIO3 (SPMI EE 0, SID 0, PPID 0x0BA, base 0xB800)
 * feeds the 32.768 kHz sleep clock into WCN6750.
 */
static BOOLEAN UkeSleepClkIsConfigured(_In_ const UINT8 *Regs)
{
    /* Regs: [0]=0x04 type, [1]=0x05 subtype, [2]=0x40 mode, [3]=0x41 vin, [4]=0x42 pull, [5]=0x44 src, [6]=0x46 en */
    return ((Regs[2] & 0x03U) == 0x01U &&
            (Regs[3] & 0x07U) == 0x00U &&
            (Regs[4] & 0x07U) == 0x05U &&
            Regs[5] == 0x02U &&
            (Regs[6] & 0x80U) != 0U) ? TRUE : FALSE;
}

static VOID UkeWpssPrepareSleepClockLocked(_Inout_ PUKE_WPSS_CTX Ctx)
{
    static const UINT8 kReadRegs[7] = { 0x04U, 0x05U, 0x40U, 0x41U, 0x42U, 0x44U, 0x46U };
    static const UINT8 kCfgRegs[5][2] = {
        { 0x42U, 0x05U }, /* DIG_PULL_CTL: no pull */
        { 0x41U, 0x00U }, /* DIG_VIN_CTL: VIN0 */
        { 0x44U, 0x02U }, /* DIG_OUT_SRC_CTL: FUNC_1 (32.768 kHz sleep clock) */
        { 0x40U, 0x01U }, /* MODE_CTL: digital output */
        { 0x46U, 0x80U }  /* EN_CTL: enable */
    };
    const UINT8 kSleepClkSid = 0x00U;
    const UINT8 kSleepClkPeriph = 0xBAU; /* PMK8550 SID 0, GPIO3 (0xB800 + 2*0x100) */
    UKE_SPMI_CLIENT_SESSION spmi;
    ULONG status = 100U;
    ULONG apidFound = 0xFFFFFFFFU;
    UINT8 ownerByte = 0xFFU;
    ULONG ownerFound = 0xFFFFFFFFU;
    UINT8 before[7] = { 0 };
    UINT8 after[7]  = { 0 };
    ULONG i;

    UNREFERENCED_PARAMETER(Ctx);
    RtlZeroMemory(&spmi, sizeof(spmi));

    /* H7: Route PMK8550 GPIO3 SPMI access through uke-spmi (serialized under BusLock). */
    if (!NT_SUCCESS(UkeSpmiClientConnect(&spmi, 5000U))) {
        status = 2U; /* uke-spmi bus unavailable */
        goto done;
    }

    if (!NT_SUCCESS(spmi.If.FindApid(spmi.If.InterfaceHeader.Context, kSleepClkSid, kSleepClkPeriph, &apidFound, &ownerByte))) {
        status = 4U; /* PPID 0x0BA not found */
        goto done;
    }
    ownerFound = (ULONG)ownerByte;

    for (i = 0U; i < 7U; ++i) {
        if (!NT_SUCCESS(UkeSpmiClientRead8(&spmi, kSleepClkSid, kSleepClkPeriph, kReadRegs[i], &before[i]))) {
            status = 6U; /* pre-read failed */
            goto done;
        }
    }
    RtlCopyMemory(after, before, sizeof(after));

    if (before[0] != 0x10U || before[1] < 0x10U || before[1] > 0x13U) {
        status = 7U; /* unexpected PMIC GPIO type/subtype */
        goto done;
    }

    if (UkeSleepClkIsConfigured(before)) {
        status = 0U; /* already configured */
        goto done;
    }

    if (ownerFound != 0U) {
        status = 8U; /* APID not owned by EE 0 */
        goto done;
    }

    for (i = 0U; i < 5U; ++i) {
        if (!NT_SUCCESS(UkeSpmiClientWrite8(&spmi, kSleepClkSid, kSleepClkPeriph, kCfgRegs[i][0], kCfgRegs[i][1]))) {
            status = 9U; /* write failed */
            goto done;
        }
    }

    for (i = 0U; i < 7U; ++i) {
        if (!NT_SUCCESS(UkeSpmiClientRead8(&spmi, kSleepClkSid, kSleepClkPeriph, kReadRegs[i], &after[i]))) {
            status = 10U; /* post-read failed */
            goto done;
        }
    }

    status = UkeSleepClkIsConfigured(after) ? 1U : 11U; /* 1=programmed OK, 11=verify mismatch */

done:
    UkeSpmiClientDisconnect(&spmi);

    {
        const UKE_WPSS_DIAG_DWORD entries[] = {
            { L"SleepClkStatus",   status },
            { L"SleepClkApid",     apidFound },
            { L"SleepClkOwner",    ownerFound },
            { L"SleepClkTypeSub",  (((ULONG)before[0]) << 8U) | (ULONG)before[1] },
            { L"SleepClkBefore",   (ULONG)before[2] | (((ULONG)before[3]) << 8U) |
                                   (((ULONG)before[4]) << 16U) | (((ULONG)before[5]) << 24U) },
            { L"SleepClkBeforeEn", (ULONG)before[6] },
            { L"SleepClkAfter",    (ULONG)after[2] | (((ULONG)after[3]) << 8U) |
                                   (((ULONG)after[4]) << 16U) | (((ULONG)after[5]) << 24U) },
            { L"SleepClkAfterEn",  (ULONG)after[6] }
        };
        UkeWpssWriteDiagDwords(entries, ARRAYSIZE(entries));
    }
}

/*
 * NOTE (known, deliberately unchanged in this pass): this PIL boot sequence,
 * including the synchronous PAS_INIT_IMAGE / PAS_MEM_SETUP /
 * PAS_AUTH_AND_RESET SMCs, runs while ctx->Lock is held. A cooperative-but-
 * stuck EL3 can therefore stall the BootStack/PIL-boot caller with the lock
 * held. Moving PIL boot outside ctx->Lock (like PAS_SHUTDOWN already is) is
 * the next hardening step and is NOT attempted in this revision.
 */
static VOID UkeWpssExecuteF2bPilBootLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_PIL_REPORT *Report
)
{
    UKE_PIL_OPS pilOps;
    PUCHAR mdtBuf = NULL;
    ULONG mdtSize = 0U;
    NTSTATUS fileSt;
    UINT32 err;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version        = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize     = (UINT32)sizeof(*Report);
    Report->FailedSegIndex = 0xFFFFFFFFU;

    Ctx->LastFwNtStatus       = STATUS_SUCCESS;
    Ctx->LastFwFailedSeg      = 0xFFFFFFFFU;
    Ctx->HandoverProxyDropped = 0U;
    Ctx->Smp2pActive          = FALSE;
    Ctx->Smp2pWlanSeq         = 0U;
    Ctx->Smp2pEpPsSeq         = 0U;
    /* Do NOT clear WdogIrqCount here. Merely entering PIL (or a fast-path boot)
     * is not a completed firmware reset; the latch is cleared only by a full
     * BootStack that actually ran PIL successfully (BootWasReal). */

    (VOID)UkeWpssEnsureF2bPowerMmioLocked(Ctx);
    if (Ctx->SmemVa == NULL || Ctx->IpccVa == NULL || Ctx->TcsrLock3Va == NULL) {
        Report->ErrorCode = (Ctx->TcsrLock3Va == NULL) ? UKE_PIL_ERR_TCSR_NOT_MAPPED : UKE_PIL_ERR_SMEM_INVALID;
        return;
    }

    UkeWpssPrepareSleepClockLocked(Ctx);

    UkeWpssConfigureIpccF2bLocked(Ctx, TRUE);

    fileSt = UkeReadWholeFirmwareFile(L"wpss.mdt", &mdtBuf, &mdtSize);
    if (!NT_SUCCESS(fileSt) || mdtBuf == NULL || mdtSize == 0U) {
        Report->ErrorCode      = UKE_PIL_ERR_SEG_READ_FAILED;
        Report->NtFileStatus   = (UINT32)fileSt;
        Report->FailedSegIndex = 0xFFFFFFFEU;
        return;
    }

    Report->MdtFileSize = mdtSize;
    Report->Flags |= UKE_F2B_PIL_FLAG_MDT_LOADED;

    RtlZeroMemory(&pilOps, sizeof(pilOps));
    pilOps.DelayUs        = UkeKernelDelayUs;
    pilOps.GetTimeUs      = UkeKernelGetTimeUs;
    pilOps.IpccKick       = NULL; /* direct write to IpccVa + 0x0C */
#if defined(_M_ARM64)
    pilOps.SmcInvoke      = UkeArmSmcccSmc;
#else
    pilOps.SmcInvoke      = NULL;
#endif
    pilOps.DcCivacRange   = UkeKernelDcCivacRange;
    pilOps.AllocMetaBuf   = UkeKernelAllocMetaBuf;
    pilOps.FreeMetaBuf    = UkeKernelFreeMetaBuf;
    pilOps.MapPilRam      = UkeKernelMapPilRam;
    pilOps.UnmapPilRam    = UkeKernelUnmapPilRam;
    pilOps.ReadSegment    = UkeKernelReadPilSegment;
    pilOps.OnHandover     = UkeKernelOnPilHandover;
    pilOps.CheckWdogFired = UkeKernelCheckWdogFired;
    pilOps.UserCtx        = Ctx;
    pilOps.ArbSession     = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    UkePilCtxInit(
        &Ctx->PilCtx,
        (volatile UINT8 *)Ctx->SmemVa,      Ctx->SmemSpan,
        (volatile UINT8 *)Ctx->TcsrLock3Va, Ctx->TcsrLock3Span,
        (volatile UINT8 *)Ctx->IpccVa,      Ctx->IpccSpan,
        &pilOps
    );

    err = UkePilBoot(&Ctx->PilCtx, mdtBuf, mdtSize);
    ExFreePoolWithTag(mdtBuf, UKE_WPSS_FW_POOL_TAG);

    if (err == UKE_PIL_OK) {
        Ctx->PilBooted = TRUE;
    } else {
        /*
         * The PIL boot failed. NEVER issue PAS_SHUTDOWN from this path: it is
         * an SMC and this function runs with ctx->Lock held, where a stalled
         * EL3 would wedge every other caller for the whole lock timeout. Drop
         * the cached boot state so the shutdown path skips UkePilStop /
         * PAS_SHUTDOWN, and power WPSS off through the QMP/VRM path (plain
         * MMIO, no SMC) when auth/reset failed.
         */
        Ctx->PilBooted = FALSE;
        UkeWpssWifiWriteDiag(L"WifiPilBootErr", err);
        if (err == UKE_PIL_ERR_SMC_AUTH_RESET && Ctx->PowerActive) {
            Report->Flags |= UKE_F2B_PIL_FLAG_POWER_OFF_ON_FAIL;
            Report->PowerOffError = UkePowerWpssOff(&Ctx->PowerCtx);
            Ctx->PowerActive = FALSE;
            UkeWpssWifiWriteDiag(L"WifiPilPwrOffErr", Report->PowerOffError);
        }
    }

    Report->ErrorCode            = err;
    Report->LastStep             = Ctx->PilCtx.Diag.LastStep;
    Report->NtFileStatus         = (UINT32)Ctx->LastFwNtStatus;
    Report->FailedSegIndex       = Ctx->LastFwFailedSeg;
    Report->SegmentsLoaded       = Ctx->PilCtx.Diag.SegmentsLoaded;
    Report->TotalBytesCopied     = Ctx->PilCtx.Diag.TotalBytesCopied;
    Report->TotalBytesZeroed     = Ctx->PilCtx.Diag.TotalBytesZeroed;
    Report->Smp2pOutOffset       = Ctx->PilCtx.Diag.Smp2pOutOffset;
    Report->Smp2pOutExisted      = Ctx->PilCtx.Diag.Smp2pOutExisted;
    Report->Smp2pInOffset        = Ctx->PilCtx.Diag.Smp2pInOffset;
    Report->ReadyReceived        = Ctx->PilCtx.Diag.ReadyReceived;
    Report->HandoverReceived     = Ctx->PilCtx.Diag.HandoverReceived;
    Report->HandoverProxyDropped = Ctx->HandoverProxyDropped;
    Report->WdogIrqCount         = (UINT32)InterlockedCompareExchange(&Ctx->WdogIrqCount, 0L, 0L);
    Report->IpccWpssIrqCount     = (UINT32)InterlockedCompareExchange(&Ctx->IpccWpssIrqCount, 0L, 0L);
    Report->SmcEbusyRetries      = Ctx->PilCtx.Diag.SmcEbusyRetries;
    Report->LastSmcResult        = Ctx->PilCtx.Diag.LastSmcResult;
    Report->CrashReasonLen       = Ctx->PilCtx.Diag.CrashReasonLen;
    RtlCopyMemory(Report->CrashReason, Ctx->PilCtx.Diag.CrashReason, sizeof(Report->CrashReason));

    if (Report->Smp2pOutOffset != 0U)       { Report->Flags |= UKE_F2B_PIL_FLAG_SMP2P_OUT_OK; }
    if (err == UKE_PIL_OK)                  { Report->Flags |= UKE_F2B_PIL_FLAG_BOOT_OK; }
    if (Report->ReadyReceived != 0U)        { Report->Flags |= UKE_F2B_PIL_FLAG_READY; }
    if (Report->HandoverReceived != 0U)     { Report->Flags |= UKE_F2B_PIL_FLAG_HANDOVER; }
    if (Report->HandoverProxyDropped != 0U) { Report->Flags |= UKE_F2B_PIL_FLAG_PROXY_DROPPED; }
    if (Report->CrashReasonLen != 0U)       { Report->Flags |= UKE_F2B_PIL_FLAG_CRASH_READ; }
}

static UINT32 UkeWpssEnsureDpDmaPoolMappedLocked(_Inout_ PUKE_WPSS_CTX Ctx)
{
    UINT32 smmuRc;

    if (Ctx == NULL || Ctx->SmmuState.Initialized == 0U) {
        return UKE_SMMU_ERR_INVALID_ARG;
    }

    if (Ctx->DpDmaPoolVa == NULL) {
        UINT64 pa = 0ULL;
        PUCHAR va = (PUCHAR)UkeAllocContigSpecify(
            UKE_WPSS_DP_DMA_POOL_BYTES,
            MmCached,
            TRUE,
            &pa
        );
        if (va == NULL || pa == 0ULL) {
            return UKE_SMMU_ERR_PT_OOM;
        }
        if (UkeWpssIsForbiddenPhysRange(pa, UKE_WPSS_DP_DMA_POOL_BYTES) != 0) {
            MmFreeContiguousMemorySpecifyCache(va, UKE_WPSS_DP_DMA_POOL_BYTES, MmCached);
            return UKE_SMMU_ERR_BAD_PA;
        }
        Ctx->DpDmaPoolVa    = va;
        Ctx->DpDmaPoolPa    = pa;
        Ctx->DpDmaPoolBytes = UKE_WPSS_DP_DMA_POOL_BYTES;
    }

    RtlZeroMemory(Ctx->DpDmaPoolVa, Ctx->DpDmaPoolBytes);
    UkeKernelDcCivacRange(Ctx, Ctx->DpDmaPoolVa, (UINT64)Ctx->DpDmaPoolBytes);

    if (!Ctx->DpDmaPoolMapped) {
        smmuRc = UkeSmmuMapDynamicRegion(
            &Ctx->SmmuState,
            UKE_WPSS_DP_DMA_POOL_IOVA_BASE,
            Ctx->DpDmaPoolPa,
            Ctx->DpDmaPoolBytes,
            UKE_SMMU_PTE_ATTR_NORMAL_WBWA
        );
        if (smmuRc != UKE_SMMU_OK) {
            return smmuRc;
        }
        if (Ctx->SmmuPtPoolVa != NULL && Ctx->SmmuPtPoolBytes > 0U) {
            UkeKernelDcCivacRange(Ctx, Ctx->SmmuPtPoolVa, (UINT64)Ctx->SmmuPtPoolBytes);
        }
        Ctx->DpDmaPoolMapped = TRUE;
    }

    return UKE_SMMU_OK;
}

static VOID UkeWpssExecuteF2bSmmuInitLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_SMMU_REPORT *Report
)
{
    UINT32 err;
    UKE_SMMU_FAULT_INFO fault;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version    = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize = (UINT32)sizeof(*Report);
    Report->SmrIdx     = UKE_SMMU_INVALID_IDX;
    Report->CbIdx      = UKE_SMMU_INVALID_IDX;

    /* Cleanly tear down any previous WMI/DP/CE/SMMU state on re-init */
    if (Ctx->WmiCtx != NULL && Ctx->WmiCtx->ScanActive != 0U && Ctx->CeState.Initialized != 0U) {
        (VOID)UkeWmiStopScan(Ctx->WmiCtx, 1U);
    }
    UkeWpssTeardownDpSynchronized(Ctx);
    if (Ctx->CeState.Initialized != 0U) {
        UkeCeTeardown(&Ctx->CeState);
    }
    if (Ctx->SmmuState.Initialized != 0U) {
        UkeSmmuTeardown(&Ctx->SmmuState);
    }
    Ctx->DpDmaPoolMapped = FALSE;
    UkeWpssFreeWmiAndHostChunksLocked(Ctx);
    if (Ctx->SmmuCbVa != NULL) {
        MmUnmapIoSpace(Ctx->SmmuCbVa, Ctx->SmmuCbSpan);
        Ctx->SmmuCbVa = NULL;
        Ctx->SmmuCbSpan = 0U;
    }
    if (Ctx->SmmuGrVa != NULL) {
        MmUnmapIoSpace(Ctx->SmmuGrVa, Ctx->SmmuGrSpan);
        Ctx->SmmuGrVa = NULL;
        Ctx->SmmuGrSpan = 0U;
    }

    if (!Ctx->SmmuRes.Found || Ctx->SmmuRes.Length < UKE_WPSS_SMMU_RO_MAP_SPAN) {
        Report->ErrorCode = UKE_SMMU_ERR_INVALID_ARG;
        return;
    }

    /* 1. Map GR0+GR1 (0x2000) and discover live IDR0/IDR1/free SMR & free CB */
    Ctx->SmmuGrVa = (PUCHAR)MmMapIoSpaceEx(Ctx->SmmuRes.Start, UKE_WPSS_SMMU_RO_MAP_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->SmmuGrVa == NULL) {
        Report->ErrorCode = UKE_SMMU_ERR_INVALID_ARG;
        return;
    }
    Ctx->SmmuGrSpan = UKE_WPSS_SMMU_RO_MAP_SPAN;

    /* Acquire exclusive Stage-1 LPAE CB/SMR from uke-soc-arb.sys (atomic GR1/GR0 programming) */
    {
        UKE_ARB_SMMU_REQ arbReq;
        UKE_ARB_SMMU_GRANT arbGrant;
        NTSTATUS arbSt;

        err = UkeSmmuDiscover(
            (volatile UINT8 *)Ctx->SmmuGrVa,
            Ctx->SmmuGrSpan,
            (UINT64)Ctx->SmmuRes.Start.QuadPart,
            Ctx->SmmuRes.Length,
            &Ctx->SmmuState
        );
        if (err != UKE_SMMU_OK) {
            Report->ErrorCode = err;
            return;
        }

        RtlZeroMemory(&arbReq, sizeof(arbReq));
        arbReq.Sid = (UINT16)(UKE_SMMU_WCN6750_SMR_VAL & 0x7FFFU);
        arbReq.SidMask = (UINT16)((UKE_SMMU_WCN6750_SMR_VAL >> 16U) & 0x7FFFU);
        arbReq.TransMode = UKE_SMMU_MODE_STAGE1_LPAE;
        arbReq.IovaBase = UKE_SMMU_IOVA_DMA_BASE;
        arbReq.IovaSize = 0x20000000ULL;
        arbReq.CbarAttr = UKE_SMMU_CBAR_TYPE_S1;
        arbReq.MairAttr = UKE_SMMU_MAIR0_DEFAULT;
        arbReq.TlbDomain = 1U;
        arbReq.AllowShare = 0U;
        arbReq.PreferCbHint = 0xFFU;
        arbReq.AllowReuseExisting = 0U;

        arbSt = UkeArbSmmuAcquire(&Ctx->Arb, &arbReq, &arbGrant);
        if (!NT_SUCCESS(arbSt)) {
            Report->ErrorCode = UKE_SMMU_ERR_NO_FREE_CB;
            return;
        }

        Ctx->SmmuState.SmrIdx      = arbGrant.SmrIdx;
        Ctx->SmmuState.CbIdx       = arbGrant.CbIdx;
        Ctx->SmmuState.CbPhysAddr  = arbGrant.CbPhysBase;
        Ctx->SmmuState.ArbSession  = (void *)&Ctx->Arb;
        Ctx->SmmuState.ArbHandle   = arbGrant.Handle;

        Report->NumSmrg       = Ctx->SmmuState.NumSmrg;
        Report->NumCb         = Ctx->SmmuState.NumCb;
        Report->PageSizeBytes = Ctx->SmmuState.PageSizeBytes;
        Report->NumPageNdxb   = Ctx->SmmuState.NumPageNdxb;
        Report->CbBaseOffset  = Ctx->SmmuState.CbBaseOffset;
        Report->SmrIdx        = Ctx->SmmuState.SmrIdx;
        Report->CbIdx         = Ctx->SmmuState.CbIdx;
        Report->CbPhysAddr    = Ctx->SmmuState.CbPhysAddr;
        Report->Flags |= UKE_F2B_SMMU_FLAG_DISCOVERED;

        /* 2. Map ONLY our exclusively-granted Context Bank page (4 KiB MmNonCached) */
        {
            PHYSICAL_ADDRESS cbPa;
            cbPa.QuadPart = (LONGLONG)Ctx->SmmuState.CbPhysAddr;
            Ctx->SmmuCbVa = (PUCHAR)MmMapIoSpaceEx(cbPa, UKE_SMMU_PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
            if (Ctx->SmmuCbVa == NULL) {
                (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
                Ctx->SmmuState.ArbHandle = 0U;
                Report->ErrorCode = UKE_SMMU_ERR_CB_OUT_OF_WINDOW;
                return;
            }
            Ctx->SmmuCbSpan = UKE_SMMU_PAGE_SIZE;
        }
        Report->Flags |= UKE_F2B_SMMU_FLAG_CB_MAPPED;

        /* 3. Allocate contiguous 3-level LPAE page-table pool (64 KiB) and CE DMA pool (1 MiB) */
        if (Ctx->SmmuPtPoolVa == NULL) {
            Ctx->SmmuPtPoolVa = (PUCHAR)UkeAllocContigSpecify(
                UKE_SMMU_PT_POOL_DEFAULT_BYTES,
                MmNonCached,
                TRUE,
                &Ctx->SmmuPtPoolPa
            );
            if (Ctx->SmmuPtPoolVa == NULL) {
                (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
                Ctx->SmmuState.ArbHandle = 0U;
                Report->ErrorCode = UKE_SMMU_ERR_PT_OOM;
                return;
            }
            Ctx->SmmuPtPoolBytes = UKE_SMMU_PT_POOL_DEFAULT_BYTES;
        }

        if (Ctx->DmaPoolVa == NULL) {
            Ctx->DmaPoolVa = (PUCHAR)UkeAllocContigSpecify(
                UKE_CE_DMA_POOL_MIN_SIZE,
                MmCached,
                TRUE,
                &Ctx->DmaPoolPa
            );
            if (Ctx->DmaPoolVa == NULL) {
                (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
                Ctx->SmmuState.ArbHandle = 0U;
                Report->ErrorCode = UKE_SMMU_ERR_PT_OOM;
                return;
            }
            Ctx->DmaPoolBytes = UKE_CE_DMA_POOL_MIN_SIZE;
        }

        /* 4. Build 3-level LPAE tables & program exclusively-owned CB[cb] */
        err = UkeSmmuProgram(
            &Ctx->SmmuState,
            (volatile UINT8 *)Ctx->SmmuCbVa,
            Ctx->SmmuCbSpan,
            Ctx->SmmuPtPoolVa,
            Ctx->SmmuPtPoolPa,
            Ctx->SmmuPtPoolBytes,
            Ctx->DmaPoolPa,
            Ctx->DmaPoolBytes,
            UKE_SMMU_MSI_DOORBELL_PA
        );
    }

    /* Belt-and-suspenders PoC flush on ARM64 in addition to dma-coherent */
    UkeKernelDcCivacRange(Ctx, Ctx->SmmuPtPoolVa, Ctx->SmmuPtPoolBytes);

    /* 5. Allocate, zero, PoC-clean, and SMMU-map contiguous 4 MiB DP DMA pool at 0xB0400000 */
    if (err == UKE_SMMU_OK) {
        err = UkeWpssEnsureDpDmaPoolMappedLocked(Ctx);
    }

    Report->ErrorCode       = err;
    Report->ProgrammedSmr   = Ctx->SmmuState.ProgrammedSmr;
    Report->ProgrammedS2cr  = Ctx->SmmuState.ProgrammedS2cr;
    Report->ProgrammedCbar  = Ctx->SmmuState.ProgrammedCbar;
    Report->ProgrammedCba2r = Ctx->SmmuState.ProgrammedCba2r;
    Report->ReadbackSmr     = Ctx->SmmuState.ReadbackSmr;
    Report->ReadbackS2cr    = Ctx->SmmuState.ReadbackS2cr;
    Report->ReadbackCbar    = Ctx->SmmuState.ReadbackCbar;
    Report->ReadbackCba2r   = Ctx->SmmuState.ReadbackCba2r;
    Report->ProgrammedTcr   = Ctx->SmmuState.ProgrammedTcr;
    Report->ProgrammedTcr2  = Ctx->SmmuState.ProgrammedTcr2;
    Report->ProgrammedMair0 = Ctx->SmmuState.ProgrammedMair0;
    Report->ProgrammedSctlr = Ctx->SmmuState.ProgrammedSctlr;
    Report->ReadbackSctlr   = Ctx->SmmuState.ReadbackSctlr;
    Report->TlbSyncTimedOut = Ctx->SmmuState.TlbSyncTimedOut;
    Report->ProgrammedTtbr0 = Ctx->SmmuState.ProgrammedTtbr0;
    Report->MsiDoorbellPa   = Ctx->SmmuState.MsiDoorbellPa;
    Report->MsiDoorbellIova = Ctx->SmmuState.MsiDoorbellIova;
    Report->DmaPoolPa       = Ctx->SmmuState.DmaPoolPa;
    Report->DmaPoolIova     = Ctx->SmmuState.DmaPoolIova;
    Report->DmaPoolSize     = Ctx->SmmuState.DmaPoolSize;
    Report->PtUsedPages     = Ctx->SmmuState.PtPool.UsedPages;
    Report->PtMappedPages   = Ctx->SmmuState.PtPool.MappedPages;

    if (Ctx->SmmuState.PtPool.MappedPages > 0U) {
        Report->Flags |= UKE_F2B_SMMU_FLAG_PT_BUILT;
    }
    if (Ctx->SmmuState.Initialized != 0U) {
        Report->Flags |= UKE_F2B_SMMU_FLAG_PROGRAMMED;
        RtlZeroMemory(&fault, sizeof(fault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &fault) == UKE_SMMU_OK) {
            Report->Fsr    = fault.Fsr;
            Report->Far    = fault.Far;
            Report->Fsynr0 = fault.Fsynr0;
            Report->Fsynr1 = fault.Fsynr1;
            if ((fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) == 0U) {
                Report->Flags |= UKE_F2B_SMMU_FLAG_FSR_CLEAN;
            }
        }
    }
}

static UINT32 UkeWpssQmiHookOnCap(_In_opt_ void *HookCtx, _In_ const UKE_QMI_CAP_INFO *CapInfo)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)HookCtx;
    UINT32 effMv = 0U;

    if (ctx == NULL || CapInfo == NULL) {
        return 0U;
    }

    if (ctx->PowerActive) {
        UINT32 rc = UkePowerApplyCprAndUnvoteSmpb3(&ctx->PowerCtx, CapInfo->CprVoltageMv, &effMv);
        ctx->LastCprEffectiveMv = effMv;
        ctx->LastSmpb3Unvoted   = (ctx->PowerCtx.Smpb3Voted == 0U) ? 1U : 0U;
        if (rc != UKE_PWR_OK) {
            return rc;
        }
    }
    return 0U;
}

static UINT32 UkeWpssQmiHookOnDeviceInfo(_In_opt_ void *HookCtx, _In_ const UKE_QMI_DEVICE_INFO *DevInfo)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)HookCtx;
    PHYSICAL_ADDRESS barPa;
    ULONG mapLen;

    if (ctx == NULL || DevInfo == NULL) {
        return 1U;
    }
    if (DevInfo->BarAddr == 0ULL || DevInfo->BarSize < UKE_CE_BAR_MIN_SIZE) {
        return 1U;
    }
    if (UkeWpssIsForbiddenPhysRange(DevInfo->BarAddr, DevInfo->BarSize) != 0) {
        return 1U;
    }

    if (ctx->BarVa != NULL) {
        MmUnmapIoSpace(ctx->BarVa, ctx->BarSpan);
        ctx->BarVa = NULL;
        ctx->BarSpan = 0U;
        ctx->BarPhysAddr = 0ULL;
    }

    /* Map 2 MiB static window span (bar_size >= 0x200000 verified) */
    mapLen = (DevInfo->BarSize > 0x00400000U) ? 0x00400000U : DevInfo->BarSize;
    barPa.QuadPart = (LONGLONG)DevInfo->BarAddr;
    ctx->BarVa = (PUCHAR)MmMapIoSpaceEx(barPa, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
    if (ctx->BarVa == NULL) {
        return 1U;
    }
    ctx->BarSpan     = mapLen;
    ctx->BarPhysAddr = DevInfo->BarAddr;
    return 0U;
}

static VOID UkeWpssExecuteF2bQmiMissionLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_MISSION_REPORT *Report
)
{
    UKE_GLINK_OPS glinkOps;
    UKE_QMI_MISSION_PARAMS params;
    UKE_QMI_MISSION_HOOKS hooks;
    UKE_SMMU_FAULT_INFO fault;
    PUCHAR regdbBuf = NULL;
    ULONG regdbSize = 0U;
    PUCHAR bdfBuf = NULL;
    ULONG bdfSize = 0U;
    NTSTATUS fileSt;
    UINT32 err;
    ULONG i;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version           = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize        = (UINT32)sizeof(*Report);
    Report->IrqConnectedCount = Ctx->IrqConnectedCount;

    Ctx->LastCprEffectiveMv = 0U;
    Ctx->LastSmpb3Unvoted   = 0U;

    (VOID)UkeWpssEnsureF2bPowerMmioLocked(Ctx);
    if (Ctx->SmemVa == NULL || Ctx->IpccVa == NULL || Ctx->TcsrLock3Va == NULL) {
        Report->ErrorCode = UKE_QMI_ERR_SMEM_INIT;
        return;
    }

    if (Ctx->QmiCtx == NULL) {
        Ctx->QmiCtx = (UKE_QMI_CTX *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            sizeof(UKE_QMI_CTX),
            UKE_WPSS_QMI_POOL_TAG
        );
        if (Ctx->QmiCtx == NULL) {
            Report->ErrorCode = UKE_QMI_ERR_INVALID_PARAM;
            return;
        }
    }

    /* Reset CE MSI counters before entering MISSION mode */
    InterlockedExchange(&Ctx->TotalCeIrqCount, 0L);
    for (i = 0U; i < UKE_WPSS_F2B_CE_IRQ_SLOTS; ++i) {
        InterlockedExchange(&Ctx->CeIrqCount[i], 0L);
    }

    /* Load regdb_xiaomi.bin & bd_o82.elf from firmware directory */
    fileSt = UkeReadWholeFirmwareFile(L"regdb_xiaomi.bin", &regdbBuf, &regdbSize);
    if (!NT_SUCCESS(fileSt) || regdbBuf == NULL) {
        Report->ErrorCode    = UKE_QMI_ERR_INVALID_PARAM;
        Report->NtFileStatus = (UINT32)fileSt;
        return;
    }
    fileSt = UkeReadWholeFirmwareFile(L"bd_o82.elf", &bdfBuf, &bdfSize);
    if (!NT_SUCCESS(fileSt) || bdfBuf == NULL) {
        ExFreePoolWithTag(regdbBuf, UKE_WPSS_FW_POOL_TAG);
        Report->ErrorCode    = UKE_QMI_ERR_INVALID_PARAM;
        Report->NtFileStatus = (UINT32)fileSt;
        return;
    }

    Report->RegdbSize = regdbSize;
    Report->BdfSize   = bdfSize;

    UkeWpssConfigureIpccF2bLocked(Ctx, TRUE);

    RtlZeroMemory(&glinkOps, sizeof(glinkOps));
    glinkOps.DelayUs    = UkeKernelDelayUs;
    glinkOps.GetTimeUs  = UkeKernelGetTimeUs;
    glinkOps.IpccKick   = NULL;
    glinkOps.UserCtx    = Ctx;
    glinkOps.ArbSession = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    err = UkeQmiInit(
        Ctx->QmiCtx,
        (volatile UINT8 *)Ctx->SmemVa,      Ctx->SmemSpan,
        (volatile UINT8 *)Ctx->TcsrLock3Va, Ctx->TcsrLock3Span,
        (volatile UINT8 *)Ctx->IpccVa,      Ctx->IpccSpan,
        &glinkOps
    );
    if (err != UKE_QMI_OK) {
        ExFreePoolWithTag(regdbBuf, UKE_WPSS_FW_POOL_TAG);
        ExFreePoolWithTag(bdfBuf, UKE_WPSS_FW_POOL_TAG);
        Report->ErrorCode = err;
        return;
    }

    RtlZeroMemory(&params, sizeof(params));
    params.HostIovaStart = UKE_QMI_DEFAULT_IOVA_START;
    params.HostIovaSize  = UKE_QMI_DEFAULT_IOVA_SIZE;
    params.MsaStart      = UKE_QMI_DEFAULT_MSA_START;
    params.MsaSize       = UKE_QMI_DEFAULT_MSA_SIZE;
    params.RegdbData     = regdbBuf;
    params.RegdbSize     = regdbSize;
    params.BdfData       = bdfBuf;
    params.BdfSize       = bdfSize;

    RtlZeroMemory(&hooks, sizeof(hooks));
    hooks.OnCapReceived    = UkeWpssQmiHookOnCap;
    hooks.OnDeviceInfo     = UkeWpssQmiHookOnDeviceInfo;
    hooks.OnFwReady        = NULL;
    hooks.OnPreMissionMode = NULL; /* CE init runs strictly AFTER WLFW_WLAN_MODE(MISSION) (hif_ipci_bus_configure parity) */
    hooks.HookCtx          = Ctx;

    err = UkeQmiRunMissionBringup(Ctx->QmiCtx, &params, &hooks);

    ExFreePoolWithTag(regdbBuf, UKE_WPSS_FW_POOL_TAG);
    ExFreePoolWithTag(bdfBuf, UKE_WPSS_FW_POOL_TAG);

    /* Populate QMI telemetry regardless of later CE status */
    Report->ErrorCode          = err;
    Report->LastStep           = Ctx->QmiCtx->Diag.LastStep;
    Report->GlinkOpen          = (Ctx->QmiCtx->Glink.RemoteIpcrtrOpen != 0U && Ctx->QmiCtx->Glink.LocalIpcrtrAcked != 0U) ? 1U : 0U;
    Report->QrtrRemoteNode     = Ctx->QmiCtx->Qrtr.RemoteNodeId;
    Report->WlfwNode           = Ctx->QmiCtx->Qrtr.WlfwNode;
    Report->WlfwPort           = Ctx->QmiCtx->Qrtr.WlfwPort;
    Report->LastQmiMsgId       = Ctx->QmiCtx->Diag.LastMsgId;
    Report->LastQmiResult      = Ctx->QmiCtx->Diag.LastQmiResult;
    Report->LastQmiError       = Ctx->QmiCtx->Diag.LastQmiError;
    Report->ChipId             = Ctx->QmiCtx->CapInfo.ChipId;
    Report->ChipFamily         = Ctx->QmiCtx->CapInfo.ChipFamily;
    Report->BoardId            = Ctx->QmiCtx->CapInfo.BoardId;
    Report->SocId              = Ctx->QmiCtx->CapInfo.SocId;
    Report->FwVersion          = Ctx->QmiCtx->CapInfo.FwVersion;
    Report->CprVoltageMv       = Ctx->QmiCtx->CapInfo.CprVoltageMv;
    Report->CprEffectiveMv     = Ctx->LastCprEffectiveMv;
    Report->Smpb3Unvoted       = Ctx->LastSmpb3Unvoted;
    Report->BarAddr            = Ctx->QmiCtx->DeviceInfo.BarAddr;
    Report->BarSize            = Ctx->QmiCtx->DeviceInfo.BarSize;
    Report->BarMapped          = (Ctx->BarVa != NULL) ? 1U : 0U;
    Report->MhiStateInfoAddr   = Ctx->QmiCtx->DeviceInfo.MhiStateInfoAddr;
    Report->MhiStateInfoSize   = Ctx->QmiCtx->DeviceInfo.MhiStateInfoSize;
    Report->RegdbChunksSent    = Ctx->QmiCtx->Diag.RegdbChunksSent;
    Report->BdfChunksSent      = Ctx->QmiCtx->Diag.BdfChunksSent;
    Report->FwInitDoneReceived = Ctx->QmiCtx->Diag.FwInitDoneReceived;
    Report->FwReadyReceived    = Ctx->QmiCtx->Diag.FwReadyReceived;
    Report->MissionModeActive  = Ctx->QmiCtx->Diag.MissionModeActive;
    RtlCopyMemory(Report->FwBuildId, Ctx->QmiCtx->CapInfo.FwBuildId, sizeof(Report->FwBuildId) - 1U);
    Report->FwBuildId[sizeof(Report->FwBuildId) - 1U] = '\0';

    if (Report->GlinkOpen != 0U)            { Report->Flags |= UKE_F2B_MIS_FLAG_GLINK_OPEN; }
    if (Ctx->QmiCtx->Qrtr.WlfwFound != 0U)  { Report->Flags |= UKE_F2B_MIS_FLAG_WLFW_FOUND; }
    if (Report->ChipId != 0U)               { Report->Flags |= UKE_F2B_MIS_FLAG_CAP_OK; }
    if (Report->CprEffectiveMv != 0U)       { Report->Flags |= UKE_F2B_MIS_FLAG_CPR_APPLIED; }
    if (Report->BarMapped != 0U)            { Report->Flags |= UKE_F2B_MIS_FLAG_BAR_MAPPED; }
    if (Report->BdfChunksSent != 0U)        { Report->Flags |= UKE_F2B_MIS_FLAG_BDF_DONE; }
    if (Report->FwReadyReceived != 0U || Report->FwInitDoneReceived != 0U) {
        Report->Flags |= UKE_F2B_MIS_FLAG_FW_READY;
    }
    if (Ctx->QmiCtx->Diag.CalDoneReceived != 0U) {
        Report->Flags |= UKE_F2B_MIS_FLAG_CAL_DONE;
    }
    if (Report->MissionModeActive != 0U)    { Report->Flags |= UKE_F2B_MIS_FLAG_MISSION_ACTIVE; }

    /*
     * Post-MISSION SMP2P active votes (exit power save + prevent L1) &
     * CE0..CE3 SRNG initialization & CE2 HTC_MSG_READY(_EXT) wait
     * (exact hif_ipci_bus_configure order: hif_wlan_enable -> smp2p wake -> hif_config_ce).
     */
    if (err == UKE_QMI_OK &&
        Ctx->BarVa != NULL &&
        Ctx->SmmuState.Initialized != 0U &&
        Ctx->DmaPoolVa != NULL) {
        UINT32 ceErr = UkeCeInit(
            &Ctx->CeState,
            (volatile UINT8 *)Ctx->BarVa,
            Ctx->BarSpan,
            Ctx->DmaPoolVa,
            Ctx->SmmuState.DmaPoolIova,
            Ctx->DmaPoolBytes,
            Ctx->SmmuState.MsiDoorbellIova
        );
        Report->CeErrorCode   = ceErr;
        Report->CeInitialized = Ctx->CeState.Initialized;

        if (ceErr == UKE_CE_OK) {
            UKE_HTC_READY_INFO htcInfo;
            UINT8 rawBuf[64];
            UINT32 rawLen = 0U;
            UINT64 deadlineUs = UkeKernelGetTimeUs(Ctx) + ((UINT64)UKE_WPSS_HTC_READY_TIMEOUT_MS * 1000ULL);
            UINT32 pollRc = UKE_CE_ERR_EMPTY;

            Report->Flags |= UKE_F2B_MIS_FLAG_CE_INIT;
            RtlZeroMemory(&htcInfo, sizeof(htcInfo));
            RtlZeroMemory(rawBuf, sizeof(rawBuf));

            for (;;) {
                pollRc = UkeCePollCe2ForHtcReady(&Ctx->CeState, &htcInfo, rawBuf, (UINT32)sizeof(rawBuf), &rawLen);
                if (pollRc == UKE_CE_OK) {
                    /* Brief 10 ms grace so edge MSI GSI 802 ISR counter settles */
                    UkeKernelDelayUs(Ctx, 10000U);
                    break;
                }
                if (UkeKernelGetTimeUs(Ctx) >= deadlineUs) {
                    break;
                }
                UkeKernelDelayUs(Ctx, 1000U);
            }

            Report->CeErrorCode        = pollRc;
            Report->HtcReadyReceived   = Ctx->CeState.HtcReadyReceived;
            Report->HtcReadyIsExtended = htcInfo.IsExtended;
            Report->HtcMessageId       = htcInfo.MessageId;
            Report->HtcCreditCount     = htcInfo.CreditCount;
            Report->HtcCreditSize      = htcInfo.CreditSize;
            Report->HtcMaxEndpoints    = htcInfo.MaxEndpoints;
            Report->HtcVersion         = htcInfo.HtcVersion;
            Report->HtcMaxMsgsPerBundle= htcInfo.MaxMsgsPerBundle;
            Report->Ce2RxPackets       = Ctx->CeState.Ce2RxCount;
            Report->Ce2RawBytes        = rawLen;

            if (Report->HtcReadyReceived != 0U) {
                Report->Flags |= UKE_F2B_MIS_FLAG_HTC_READY;
            }
        }
    } else if (err == UKE_QMI_OK) {
        Report->CeErrorCode = UKE_CE_ERR_NOT_INIT;
    }

    /* Snapshot CE MSI IRQ counters, wdog IRQ counter, and SMMU FSR */
    Report->TotalCeIrqCount = (UINT32)InterlockedCompareExchange(&Ctx->TotalCeIrqCount, 0L, 0L);
    for (i = 0U; i < UKE_WPSS_F2B_CE_IRQ_SLOTS; ++i) {
        Report->CeIrqCount[i] = (UINT32)InterlockedCompareExchange(&Ctx->CeIrqCount[i], 0L, 0L);
    }
    if (Report->CeIrqCount[2] > 0U) {
        Report->Flags |= UKE_F2B_MIS_FLAG_CE2_MSI_FIRED;
    }
    Report->WdogIrqCount = (UINT32)InterlockedCompareExchange(&Ctx->WdogIrqCount, 0L, 0L);

    if (Ctx->SmmuState.Initialized != 0U) {
        RtlZeroMemory(&fault, sizeof(fault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &fault) == UKE_SMMU_OK) {
            Report->SmmuFsr    = fault.Fsr;
            Report->SmmuFar    = fault.Far;
            Report->SmmuFsynr0 = fault.Fsynr0;
            Report->SmmuFsynr1 = fault.Fsynr1;
            if ((fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) == 0U) {
                Report->Flags |= UKE_F2B_MIS_FLAG_SMMU_FSR_CLEAN;
            }
        }
    }
}

/* =========================================================================
 * Gate F3 Passive-Level IOCTL Handlers (0x80A WMI_INIT, 0x80B WIFI_SCAN)
 * ========================================================================= */

static UINT32 UkeWpssAllocMapHostChunk(
    _In_opt_ void *UserCtx,
    _In_ UINT32 ReqId,
    _In_ UINT32 AllocBytes,
    _Out_ UINT64 *OutIova,
    _Out_ UINT64 *OutPa
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    PVOID va;
    UINT64 pa = 0ULL;
    UINT64 iova;
    UINT32 smmuRc;
    UINT32 slot;

    if (OutIova != NULL) {
        *OutIova = 0ULL;
    }
    if (OutPa != NULL) {
        *OutPa = 0ULL;
    }
    if (ctx == NULL || ctx->SmmuState.Initialized == 0U) {
        return 1U;
    }
    if (AllocBytes == 0U || (AllocBytes & (UKE_SMMU_PAGE_SIZE - 1U)) != 0U) {
        return 1U;
    }
    if (ctx->HostChunkCount >= UKE_WPSS_MAX_HOST_CHUNKS) {
        return 1U;
    }
    if ((ctx->HostChunkTotalBytes + (UINT64)AllocBytes) > (UINT64)UKE_WPSS_MAX_HOST_CHUNK_TOTAL_BYTES) {
        return 1U;
    }

    if (ctx->HostChunkNextIova < UKE_SMMU_IOVA_DYNAMIC_BASE) {
        ctx->HostChunkNextIova = UKE_SMMU_IOVA_DYNAMIC_BASE;
    }
    iova = ctx->HostChunkNextIova;
    if (UkeWpssRangesOverlap64(
            iova,
            (UINT64)AllocBytes,
            UKE_WPSS_DP_DMA_POOL_IOVA_BASE,
            (UINT64)UKE_WPSS_DP_DMA_POOL_BYTES) != 0) {
        iova = UKE_WPSS_DP_DMA_POOL_IOVA_BASE + (UINT64)UKE_WPSS_DP_DMA_POOL_BYTES;
    }
    if (iova >= UKE_SMMU_IOVA_DMA_END ||
        (UINT64)AllocBytes > (UKE_SMMU_IOVA_DMA_END - iova)) {
        return 1U;
    }

    va = UkeAllocContigSpecify((ULONG)AllocBytes, MmCached, TRUE, &pa);
    if (va == NULL || pa == 0ULL) {
        return 1U;
    }
    if (UkeWpssIsForbiddenPhysRange(pa, AllocBytes) != 0) {
        MmFreeContiguousMemorySpecifyCache(va, (ULONG)AllocBytes, MmCached);
        return 1U;
    }

    RtlZeroMemory(va, AllocBytes);
    UkeKernelDcCivacRange(ctx, va, (UINT64)AllocBytes);

    smmuRc = UkeSmmuMapDynamicRegion(
        &ctx->SmmuState,
        iova,
        pa,
        AllocBytes,
        UKE_SMMU_PTE_ATTR_NORMAL_WBWA
    );
    if (smmuRc != UKE_SMMU_OK) {
        MmFreeContiguousMemorySpecifyCache(va, (ULONG)AllocBytes, MmCached);
        return smmuRc;
    }

    /* Belt-and-suspenders ARM64 PoC flush on active SMMU LPAE page-table pages */
    if (ctx->SmmuPtPoolVa != NULL && ctx->SmmuState.PtPool.UsedPages > 0U) {
        UINT64 ptFlushBytes = (UINT64)ctx->SmmuState.PtPool.UsedPages * (UINT64)UKE_SMMU_PAGE_SIZE;
        if (ptFlushBytes > (UINT64)ctx->SmmuPtPoolBytes) {
            ptFlushBytes = (UINT64)ctx->SmmuPtPoolBytes;
        }
        UkeKernelDcCivacRange(ctx, ctx->SmmuPtPoolVa, ptFlushBytes);
    }

    slot = ctx->HostChunkCount++;
    ctx->HostChunks[slot].Va         = (PUCHAR)va;
    ctx->HostChunks[slot].Pa         = pa;
    ctx->HostChunks[slot].Iova       = iova;
    ctx->HostChunks[slot].AllocBytes = (ULONG)AllocBytes;
    ctx->HostChunks[slot].ReqId      = ReqId;

    ctx->HostChunkTotalBytes += (UINT64)AllocBytes;
    ctx->HostChunkNextIova    = iova + (UINT64)AllocBytes;

    if (OutIova != NULL) {
        *OutIova = iova;
    }
    if (OutPa != NULL) {
        *OutPa = pa;
    }
    return 0U;
}

static VOID UkeWpssCaptureCrashReasonIfWdogLocked(
    _In_ const PUKE_WPSS_CTX Ctx,
    _In_ UINT32 WdogIrqCount,
    _Out_writes_(BufCap) char *OutBuf,
    _In_ UINT32 BufCap,
    _Out_ UINT32 *OutLen
)
{
    if (OutLen != NULL) {
        *OutLen = 0U;
    }
    if (OutBuf != NULL && BufCap > 0U) {
        OutBuf[0] = '\0';
    }
    if (WdogIrqCount != 0U && Ctx->SmemVa != NULL && OutBuf != NULL && BufCap > 0U && OutLen != NULL) {
        UkeKernelDelayUs(Ctx, 250000U);
        (VOID)UkePilReadCrashReason(
            (const volatile UINT8 *)Ctx->SmemVa,
            Ctx->SmemSpan,
            OutBuf,
            BufCap,
            OutLen
        );
    }
}

static VOID UkeWpssPopulateF3InitReportLocked(
    _In_ const PUKE_WPSS_CTX Ctx,
    _In_ UINT32 ErrorCode,
    _Out_ UKE_WPSS_F3_WMI_INIT_REPORT *Report
)
{
    UKE_SMMU_FAULT_INFO fault;
    ULONG i;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version    = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize = (UINT32)sizeof(*Report);
    Report->ErrorCode  = ErrorCode;

    if (Ctx->CeState.HtcReadyReceived != 0U) {
        Report->Flags |= UKE_F3_INIT_FLAG_HTC_READY;
    }

    if (Ctx->WmiCtx != NULL) {
        const UKE_WMI_CTX *w = Ctx->WmiCtx;
        Report->LastStep             = w->LastStep;
        Report->WmiEpId              = w->WmiEpId;
        Report->WmiMaxMsgSize        = w->WmiMaxMsgSize;
        Report->HttEpId              = w->HttEpId;
        Report->WmacEpId             = w->WmacEpId;
        Report->HtcCreditSize        = w->CreditSize;
        Report->HtcInitialCredits    = w->InitialWmiCredits;
        Report->HtcCurrentCredits    = w->WmiTxCredits;
        Report->HtcCreditReqCount    = w->HtcCreditReqCount;
        Report->HtcCreditsReturned   = w->HtcCreditsReturned;
        Report->HtcCreditOnlyRxCount = w->HtcCreditOnlyRxCount;
        Report->SvcExtRequired       = w->SvcExtRequired;
        Report->SvcExt2Required      = w->SvcExt2Required;
        Report->SvcPtrHiEnabled      = w->SvcPtrHiEnabled;
        Report->SvcRegdbOffload      = w->SvcRegdbOffload;
        Report->RegdomainSent        = w->RegdomainSent;
        Report->RegChanListEvents    = w->RegChanListEvents;
        Report->FwSwVersion          = w->FwSwVersion;
        Report->FwSwVersion1         = w->FwSwVersion1;
        Report->FwReadyStatus        = w->FwReadyStatus;
        RtlCopyMemory(Report->FwAbiVersion, w->FwAbiVersion, sizeof(Report->FwAbiVersion));
        Report->NumHwModes           = w->NumHwModes;
        Report->SelectedHwModeId     = w->SelectedHwModeId;
        Report->HostMemReqCount      = w->HostMemReqCount;
        Report->HostMemChunkCount    = w->HostMemChunkCount;
        Report->HostMemTotalBytes    = w->HostMemTotalBytes;
        Report->WmiTxCmdCount        = w->WmiTxCmdCount;
        Report->WmiRxEvtCount        = w->WmiRxEvtCount;
        Report->LastWmiEventId       = w->LastWmiEventId;
        RtlCopyMemory(Report->MacAddr, w->MacAddr, sizeof(Report->MacAddr));
        Report->Low2GhzChan          = w->Low2GhzChan;
        Report->High5GhzChan         = w->High5GhzChan;
        Report->VdevCreated          = w->VdevCreated;
        Report->ScanChanListSent     = w->ScanChanListSent;
        Report->RecentEventCount     = (w->RecentEventCount > 8U) ? 8U : w->RecentEventCount;
        RtlCopyMemory(Report->RecentEventIds, w->RecentEventIds, sizeof(Report->RecentEventIds));

        if (w->WmiEpId != 0U)                  { Report->Flags |= UKE_F3_INIT_FLAG_WMI_CONNECTED; }
        if (w->HttEpId != 0U)                  { Report->Flags |= UKE_F3_INIT_FLAG_HTT_CONNECTED; }
        if (w->WmacEpId != 0U)                 { Report->Flags |= UKE_F3_INIT_FLAG_WMAC_CONNECTED; }
        if (w->SetupCompleteSent != 0U)        { Report->Flags |= UKE_F3_INIT_FLAG_SETUP_COMPLETE; }
        if (w->ServiceReadyReceived != 0U)     { Report->Flags |= UKE_F3_INIT_FLAG_SVC_READY_RX; }
        if (w->ServiceReadyExtReceived != 0U)  { Report->Flags |= UKE_F3_INIT_FLAG_SVC_EXT_RX; }
        if (w->ServiceReadyExt2Received != 0U) { Report->Flags |= UKE_F3_INIT_FLAG_SVC_EXT2_RX; }
        if (w->HostMemReqCount == 0U || w->HostMemChunkCount > 0U) {
            Report->Flags |= UKE_F3_INIT_FLAG_HOST_MEM_OK;
        }
        if (w->WmiInitSent != 0U)              { Report->Flags |= UKE_F3_INIT_FLAG_WMI_INIT_SENT; }
        if (w->WmiReadyReceived != 0U && w->FwReadyStatus == 0U) {
            Report->Flags |= UKE_F3_INIT_FLAG_WMI_READY_RX;
        }
        if (w->SvcRegdbOffload != 0U || w->RegChanListEvents != 0U || w->RegdomainSent != 0U) {
            Report->Flags |= UKE_F3_INIT_FLAG_REGDOMAIN_OK;
        }
        if (w->VdevCreated != 0U)              { Report->Flags |= UKE_F3_INIT_FLAG_VDEV_CREATED; }
    }

    Report->HostMemNextIova   = Ctx->HostChunkNextIova;
    Report->SmmuPtUsedPages   = Ctx->SmmuState.PtPool.UsedPages;
    Report->SmmuPtMappedPages = Ctx->SmmuState.PtPool.MappedPages;
    Report->Ce2RxPackets      = Ctx->CeState.Ce2RxCount;
    Report->Ce1RxPackets      = Ctx->CeState.Ce1RxCount;
    Report->Ce7RxPackets      = Ctx->CeState.Ce7RxCount;
    Report->TotalCeIrqCount   = (UINT32)InterlockedCompareExchange(&Ctx->TotalCeIrqCount, 0L, 0L);
    Report->WdogIrqCount      = (UINT32)InterlockedCompareExchange(&Ctx->WdogIrqCount, 0L, 0L);
    for (i = 0U; i < UKE_WPSS_F2B_CE_IRQ_SLOTS; ++i) {
        Report->CeIrqCount[i] = (UINT32)InterlockedCompareExchange(&Ctx->CeIrqCount[i], 0L, 0L);
    }

    if (Ctx->SmmuState.Initialized != 0U) {
        RtlZeroMemory(&fault, sizeof(fault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &fault) == UKE_SMMU_OK) {
            Report->SmmuFsr    = fault.Fsr;
            Report->SmmuFar    = fault.Far;
            Report->SmmuFsynr0 = fault.Fsynr0;
            Report->SmmuFsynr1 = fault.Fsynr1;
            if ((fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) == 0U) {
                Report->Flags |= UKE_F3_INIT_FLAG_SMMU_FSR_CLEAN;
            }
        }
    }

    UkeWpssCaptureCrashReasonIfWdogLocked(
        Ctx,
        Report->WdogIrqCount,
        Report->CrashReason,
        (UINT32)sizeof(Report->CrashReason),
        &Report->CrashReasonLen
    );
}

static void UkeWpssOnDpRxFrame(
    _In_opt_ void *UserCtx,
    _In_reads_bytes_(EthLen) const UINT8 *EthFrame,
    _In_ UINT32 EthLen,
    _In_ const UKE_DP_RX_META *Meta
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->WifiOnRxEth != NULL) {
        ctx->WifiOnRxEth(ctx->WifiCbCtx, EthFrame, EthLen, Meta);
    }
}

static void UkeWpssOnDpTxComplete(
    _In_opt_ void *UserCtx,
    _In_ const UKE_DP_TX_COMP_INFO *Comp
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->WifiOnTxComp != NULL && Comp != NULL) {
        ctx->WifiOnTxComp(ctx->WifiCbCtx, Comp->SwCookie, (UINT32)Comp->RelReason);
    }
}

static void UkeWpssOnWmiMgmtRx(
    _In_opt_ void *UserCtx,
    _In_reads_bytes_(FrameLen) const UINT8 *Frame,
    _In_ UINT32 FrameLen,
    _In_ UINT32 ChanFreqMhz,
    _In_ INT32 RssiDbm
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->WifiOnMgmtRx != NULL && Frame != NULL && FrameLen >= 2U) {
        UINT16 fc = (UINT16)((UINT16)Frame[0] | ((UINT16)Frame[1] << 8U));
        ctx->WifiOnMgmtRx(ctx->WifiCbCtx, fc, ChanFreqMhz, RssiDbm, Frame, FrameLen);
    }
}

static void UkeWpssOnWmiLinkLost(
    _In_opt_ void *UserCtx,
    _In_ UINT32 VdevId,
    _In_ UINT32 Reason
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->WifiOnLinkLost != NULL) {
        ctx->WifiOnLinkLost(ctx->WifiCbCtx, VdevId, Reason);
    }
}

static UINT32 UkeWpssAllocMgmtTxDma(
    _In_opt_ void *UserCtx,
    _In_reads_bytes_(FrameLen) const UINT8 *Frame,
    _In_ UINT32 FrameLen,
    _Out_ UINT64 *OutIova,
    _Out_ UINT32 *OutDescId
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    KIRQL oldIrql;
    UINT32 rc;

    if (OutIova != NULL) {
        *OutIova = 0ULL;
    }
    if (OutDescId != NULL) {
        *OutDescId = 0U;
    }
    if (ctx == NULL || ctx->DpState == NULL || ctx->DpState->TxPoolsReady == 0U) {
        return UKE_WMI_ERR_MGMT_TX_DMA;
    }

    KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
    rc = UkeDpAllocMgmtTxSlot(ctx->DpState, Frame, FrameLen, OutIova, OutDescId);
    KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
    if (rc == UKE_DP_OK) {
        UkeWifiSignalPoll(ctx->Device);
    }
    return (rc == UKE_DP_OK) ? UKE_WMI_OK : UKE_WMI_ERR_MGMT_TX_DMA;
}

static void UkeWpssFreeMgmtTxDma(
    _In_opt_ void *UserCtx,
    _In_ UINT32 DescId,
    _In_ UINT32 Status
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    KIRQL oldIrql;
    UNREFERENCED_PARAMETER(Status);

    if (ctx == NULL || ctx->DpState == NULL) {
        return;
    }
    KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
    UkeDpFreeMgmtTxSlot(ctx->DpState, DescId);
    KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
}

static UINT32 UkeWpssOnWmiBeforeSetupComplete(
    _In_opt_ void *UserCtx,
    _Inout_ UKE_WMI_CTX *WmiCtx
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    UKE_DP_OPS dpOps;
    UINT32 dpRc;

    UNREFERENCED_PARAMETER(WmiCtx);
    if (ctx == NULL || ctx->BarVa == NULL || ctx->SmmuState.Initialized == 0U) {
        return UKE_WMI_ERR_DP_UMAC_INIT;
    }

    if (ctx->DpDmaPoolVa == NULL || !ctx->DpDmaPoolMapped) {
        if (UkeWpssEnsureDpDmaPoolMappedLocked(ctx) != UKE_SMMU_OK) {
            return UKE_WMI_ERR_DP_UMAC_INIT;
        }
    }

    if (ctx->DpState == NULL) {
        ctx->DpState = (UKE_DP_STATE *)ExAllocatePool2(
            POOL_FLAG_NON_PAGED,
            sizeof(UKE_DP_STATE),
            UKE_WPSS_DP_POOL_TAG
        );
        if (ctx->DpState == NULL) {
            return UKE_WMI_ERR_HOST_MEM_ALLOC;
        }
        RtlZeroMemory(ctx->DpState, sizeof(UKE_DP_STATE));
    }

    RtlZeroMemory(&dpOps, sizeof(dpOps));
    dpOps.GetTimeUs      = UkeKernelGetTimeUs;
    dpOps.DelayUs        = UkeKernelDelayUs;
    dpOps.CheckWdogFired = UkeKernelCheckWdogFired;
    dpOps.DcCivacRange   = UkeKernelDcCivacRange;
    dpOps.UserCtx        = ctx;
    dpOps.OnRxFrame      = UkeWpssOnDpRxFrame;
    dpOps.OnTxComplete   = UkeWpssOnDpTxComplete;

    dpRc = UkeDpInitUmacSrngs(
        ctx->DpState,
        (volatile UINT8 *)ctx->BarVa,
        ctx->BarSpan,
        ctx->DpDmaPoolVa,
        UKE_WPSS_DP_DMA_POOL_IOVA_BASE,
        ctx->DpDmaPoolBytes,
        &dpOps
    );
    return (dpRc == UKE_DP_OK) ? UKE_WMI_OK : UKE_WMI_ERR_DP_UMAC_INIT;
}

static UINT32 UkeWpssOnWmiReady(
    _In_opt_ void *UserCtx,
    _Inout_ UKE_WMI_CTX *WmiCtx
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    UINT32 dpRc;

    if (ctx == NULL || WmiCtx == NULL || WmiCtx->HttEpId == 0U) {
        return UKE_WMI_ERR_DP_HTT_ATTACH;
    }

    if (ctx->DpState == NULL || ctx->DpState->UmacInitialized == 0U) {
        dpRc = UkeWpssOnWmiBeforeSetupComplete(UserCtx, WmiCtx);
        if (dpRc != UKE_WMI_OK) {
            return dpRc;
        }
    }

    if (ctx->DpState == NULL) {
        return UKE_WMI_ERR_DP_HTT_ATTACH;
    }

    dpRc = UkeDpAttachTargetHtt(ctx->DpState, &ctx->CeState, WmiCtx->HttEpId);
    if (dpRc == UKE_DP_ERR_WDOG_FIRED) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }
    if (dpRc != UKE_DP_OK) {
        return UKE_WMI_ERR_DP_HTT_ATTACH;
    }
    dpRc = UkeDpInitTxPools(ctx->DpState);
    return (dpRc == UKE_DP_OK) ? UKE_WMI_OK : UKE_WMI_ERR_DP_HTT_ATTACH;
}

static void UkeWpssOnWmiPollTick(_In_opt_ void *UserCtx)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->DpState != NULL && ctx->DpState->HttAttached != 0U) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
        (VOID)UkeDpPollAndReplenish(ctx->DpState);
        KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
    }
}

static void UkeWpssOnWmiHttT2h(
    _In_opt_ void *UserCtx,
    _In_reads_bytes_(HttLen) const UINT8 *HttBody,
    _In_ UINT32 HttLen
)
{
    PUKE_WPSS_CTX ctx = (PUKE_WPSS_CTX)UserCtx;
    if (ctx != NULL && ctx->DpState != NULL && HttBody != NULL && HttLen >= 4U) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
        UkeDpProcessHttT2hMsg(ctx->DpState, HttBody, HttLen);
        KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
    }
}

static VOID UkeWpssSnapshotDpDiagLocked(
    _In_ const PUKE_WPSS_CTX Ctx,
    _Out_ UKE_DP_DIAG_SNAP *OutSnap
)
{
    RtlZeroMemory(OutSnap, sizeof(*OutSnap));
    OutSnap->Ce4TxCount = Ctx->CeState.Ce4TxCount;
    if (Ctx->WmiCtx != NULL) {
        OutSnap->PdevParamsSent = Ctx->WmiCtx->PdevParamsSent;
    }
    if (Ctx->DpState != NULL) {
        OutSnap->LastError       = Ctx->DpState->LastError;
        OutSnap->LastStep        = Ctx->DpState->LastStep;
        OutSnap->UmacInit        = Ctx->DpState->UmacInitialized;
        OutSnap->HttAttached     = Ctx->DpState->HttAttached;
        OutSnap->HttVerMajor     = Ctx->DpState->HttVerMajor;
        OutSnap->HttVerMinor     = Ctx->DpState->HttVerMinor;
        OutSnap->SringSetupCount = Ctx->DpState->HttSringSetupCount;
        OutSnap->RxRingCfgSent   = Ctx->DpState->HttRxRingCfgSent;
        OutSnap->PoolUsed        = Ctx->DpState->PoolUsed;
        UkeDpReadRingDiag(Ctx->DpState, &OutSnap->RingDiag);
    }
}

static VOID UkeWpssDumpDbglogToFileLocked(
    _In_opt_ const UKE_WMI_CTX *WmiCtx,
    _In_ PCWSTR NtPath
)
{
    /* Kernel-mode diagnostic file writes to user-creatable drive paths are disabled (S3). */
    UNREFERENCED_PARAMETER(WmiCtx);
    UNREFERENCED_PARAMETER(NtPath);
}

static VOID UkeWpssExecuteF3WmiInitLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F3_WMI_INIT_REPORT *Report
)
{
    UKE_WMI_OPS wmiOps;
    UINT32 err;

    if (Ctx->CeState.Initialized == 0U ||
        Ctx->CeState.HtcReadyReceived == 0U ||
        Ctx->SmmuState.Initialized == 0U) {
        UkeWpssPopulateF3InitReportLocked(Ctx, UKE_WMI_ERR_NOT_READY, Report);
        return;
    }

    /* Idempotent if WMI boot already succeeded */
    if (Ctx->WmiCtx != NULL && Ctx->WmiCtx->WmiReadyReceived != 0U && Ctx->WmiCtx->FwReadyStatus == 0U) {
        if (Ctx->WmiCtx->VdevCreated == 0U) {
            err = UkeWmiCreateStaVdev(Ctx->WmiCtx);
        } else {
            err = UKE_WMI_OK;
        }
        UkeWpssPopulateF3InitReportLocked(Ctx, err, Report);
        return;
    }

    /* Clean any stale failed attempt before retrying */
    UkeWpssTeardownDpSynchronized(Ctx);
    UkeWpssFreeWmiAndHostChunksLocked(Ctx);

    Ctx->WmiCtx = (UKE_WMI_CTX *)ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(UKE_WMI_CTX),
        UKE_WPSS_WMI_POOL_TAG
    );
    if (Ctx->WmiCtx == NULL) {
        UkeWpssPopulateF3InitReportLocked(Ctx, UKE_WMI_ERR_HOST_MEM_ALLOC, Report);
        return;
    }

    /* DP/HTT hooks and OnPollTick enabled (1U) for full Gate F3 stack */
    static volatile UINT32 g_EnableDpHooks    = 1U;
    static volatile UINT32 g_EnableDpPollTick = 1U;

    RtlZeroMemory(&wmiOps, sizeof(wmiOps));
    wmiOps.GetTimeUs               = UkeKernelGetTimeUs;
    wmiOps.DelayUs                 = UkeKernelDelayUs;
    wmiOps.AllocMapHostChunk       = UkeWpssAllocMapHostChunk;
    wmiOps.CheckWdogFired          = UkeKernelCheckWdogFired;
    wmiOps.ScanQuiescing           = UkeKernelScanQuiescing;
    if (g_EnableDpHooks != 0U) {
        wmiOps.BeforeSetupComplete = UkeWpssOnWmiBeforeSetupComplete;
        wmiOps.OnWmiReady          = UkeWpssOnWmiReady;
        if (g_EnableDpPollTick != 0U) {
            wmiOps.OnPollTick      = UkeWpssOnWmiPollTick;
        }
        wmiOps.OnHttT2h            = UkeWpssOnWmiHttT2h;
        wmiOps.ConnectHttService   = 1U; /* Gate F3b: connect HTT_DATA_MSG_SVC (0x0300) on CE4 TX / CE1 RX */
    }
    wmiOps.UserCtx                 = Ctx;
    wmiOps.ConnectOptionalServices = 1U;
    wmiOps.OnMgmtRxFrame           = UkeWpssOnWmiMgmtRx;
    wmiOps.AllocMgmtTxDma          = UkeWpssAllocMgmtTxDma;
    wmiOps.FreeMgmtTxDma           = UkeWpssFreeMgmtTxDma;
    wmiOps.OnLinkLost              = UkeWpssOnWmiLinkLost;

    /* Pass pre-captured HTC_READY from Gate F2b 0x808 (NEVER wait for HTC_READY twice!) */
    err = UkeWmiInit(Ctx->WmiCtx, &Ctx->CeState, &Ctx->CeState.LastHtcReady, &wmiOps);
    {
        static volatile UINT32 g_EnableFwDbglog = 0U;
        if (err == UKE_WMI_OK && g_EnableFwDbglog != 0U) {
            UINT32 drainIdx;
            (VOID)UkeWmiEnableFwDbglog(Ctx->WmiCtx, 1U, 0U, 0U);
            for (drainIdx = 0U; drainIdx < 32U; ++drainIdx) {
                if (UkeWmiPumpRxOnce(Ctx->WmiCtx) != UKE_CE_OK) {
                    break;
                }
            }
        }
        UkeWpssDumpDbglogToFileLocked(Ctx->WmiCtx, L"\\??\\X:\\UKE-DIAG\\wpss-dbglog-init.bin");
    }
    UkeWpssPopulateF3InitReportLocked(Ctx, err, Report);
}

static VOID UkeWpssExecuteF3WifiScanLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F3_SCAN_REPORT *Report
)
{
    UKE_SMMU_FAULT_INFO fault;
    UINT32 err;
    ULONG i;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version         = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize      = (UINT32)sizeof(*Report);
    Report->XiaomiF29fIndex = 0xFFFFFFFFU;

    if (Ctx->WmiCtx == NULL ||
        Ctx->CeState.Initialized == 0U ||
        Ctx->WmiCtx->WmiReadyReceived == 0U ||
        Ctx->WmiCtx->FwReadyStatus != 0U) {
        Report->ErrorCode = UKE_WMI_ERR_NOT_READY;
        return;
    }

    UkeWmiResetDbglogCapture(Ctx->WmiCtx);
    err = UkeWmiRunScan(
        Ctx->WmiCtx,
        NULL,
        0U,
        0U,   /* Active scan across all 29 channels (65ms active / 70ms DFS passive) */
        UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS
    );
    UkeWpssDumpDbglogToFileLocked(Ctx->WmiCtx, L"\\??\\X:\\UKE-DIAG\\wpss-dbglog-scan.bin");

    {
        const UKE_WMI_CTX *w = Ctx->WmiCtx;
        UINT32 copyAps = (w->ApCount > UKE_WPSS_MAX_SCAN_APS) ? UKE_WPSS_MAX_SCAN_APS : w->ApCount;

        Report->ErrorCode            = err;
        Report->LastStep             = w->LastStep;
        Report->ScanId               = w->ActiveScanId;
        Report->ChannelsRequested    = w->ChannelsRequested;
        Report->ScanDurationMs       = w->ScanDurationMs;
        Report->ScanEventsCount      = w->ScanEventsCount;
        Report->ScanEventMask        = w->ScanEventMask;
        Report->ScanCompletedReason  = w->ScanCompletedReason;
        Report->LastScanChannelFreq  = w->LastScanChannelFreq;
        Report->MgmtRxCount          = w->MgmtRxCount;
        Report->BeaconRxCount        = w->BeaconRxCount;
        Report->ProbeRespRxCount     = w->ProbeRespRxCount;
        Report->ApCount              = copyAps;
        Report->XiaomiF29fFound      = w->XiaomiF29fFound;
        Report->XiaomiF29fIndex      = w->XiaomiF29fIndex;
        Report->HtcCurrentCredits    = w->WmiTxCredits;
        Report->HtcCreditReqCount    = w->HtcCreditReqCount;
        Report->HtcCreditsReturned   = w->HtcCreditsReturned;
        Report->HtcCreditOnlyRxCount = w->HtcCreditOnlyRxCount;
        Report->WmiTxCmdCount        = w->WmiTxCmdCount;
        Report->WmiRxEvtCount        = w->WmiRxEvtCount;
        Report->LastWmiEventId       = w->LastWmiEventId;
        Report->HostMemChunkCount    = w->HostMemChunkCount;
        Report->HostMemTotalBytes    = w->HostMemTotalBytes;
        Report->ScanChanListSent     = w->ScanChanListSent;
        Report->MgmtRxDropCount      = w->MgmtRxDropCount;
        Report->RecentEventCount     = (w->RecentEventCount > 8U) ? 8U : w->RecentEventCount;
        RtlCopyMemory(Report->RecentEventIds, w->RecentEventIds, sizeof(Report->RecentEventIds));

        if (copyAps > 0U) {
            RtlCopyMemory(Report->Aps, w->Aps, (SIZE_T)copyAps * sizeof(UKE_WPSS_WIFI_AP_INFO));
        }

        if (w->VdevCreated != 0U)     { Report->Flags |= UKE_F3_SCAN_FLAG_VDEV_READY; }
        if (w->ScanSent != 0U)        { Report->Flags |= UKE_F3_SCAN_FLAG_SCAN_SENT; }
        if (w->ScanStarted != 0U)     { Report->Flags |= UKE_F3_SCAN_FLAG_SCAN_STARTED; }
        if (w->ScanCompleted != 0U)   { Report->Flags |= UKE_F3_SCAN_FLAG_SCAN_COMPLETED; }
        if (w->ScanTimedOut != 0U)    { Report->Flags |= UKE_F3_SCAN_FLAG_SCAN_TIMED_OUT; }
        if (w->ScanStopped != 0U)     { Report->Flags |= UKE_F3_SCAN_FLAG_SCAN_STOPPED; }
        if (copyAps > 0U)             { Report->Flags |= UKE_F3_SCAN_FLAG_APS_FOUND; }
        if (w->XiaomiF29fFound != 0U) { Report->Flags |= UKE_F3_SCAN_FLAG_XIAOMI_F29F; }
    }

    Report->Ce2RxPackets    = Ctx->CeState.Ce2RxCount;
    Report->Ce1RxPackets    = Ctx->CeState.Ce1RxCount;
    Report->Ce7RxPackets    = Ctx->CeState.Ce7RxCount;
    Report->TotalCeIrqCount = (UINT32)InterlockedCompareExchange(&Ctx->TotalCeIrqCount, 0L, 0L);
    Report->WdogIrqCount    = (UINT32)InterlockedCompareExchange(&Ctx->WdogIrqCount, 0L, 0L);
    for (i = 0U; i < UKE_WPSS_F2B_CE_IRQ_SLOTS; ++i) {
        Report->CeIrqCount[i] = (UINT32)InterlockedCompareExchange(&Ctx->CeIrqCount[i], 0L, 0L);
    }

    if (Ctx->SmmuState.Initialized != 0U) {
        RtlZeroMemory(&fault, sizeof(fault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &fault) == UKE_SMMU_OK) {
            Report->SmmuFsr    = fault.Fsr;
            Report->SmmuFar    = fault.Far;
            Report->SmmuFsynr0 = fault.Fsynr0;
            Report->SmmuFsynr1 = fault.Fsynr1;
            if ((fault.Fsr & UKE_SMMU_CB_FSR_FAULT_MASK) == 0U) {
                Report->Flags |= UKE_F3_SCAN_FLAG_SMMU_FSR_CLEAN;
            }
        }
    }

    UkeWpssCaptureCrashReasonIfWdogLocked(
        Ctx,
        Report->WdogIrqCount,
        Report->CrashReason,
        (UINT32)sizeof(Report->CrashReason),
        &Report->CrashReasonLen
    );
}

/* Steps 0..3 of F2B shutdown, executed with ctx->Lock held. */
static VOID UkeWpssExecuteF2bShutdownPreLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_SHUTDOWN_REPORT *Report,
    _In_ UINT64 Deadline
)
{
    UKE_SMMU_FAULT_INFO fault;

    /* 0. Stop any active WMI scan prior to DP/CE teardown */
    if (Ctx->WmiCtx != NULL && Ctx->WmiCtx->ScanActive != 0U && Ctx->CeState.Initialized != 0U) {
        (VOID)UkeWmiStopScan(Ctx->WmiCtx, 1U);
    }

    /* 0b. Cleanly stop/zero BAR Slot 1 UMAC SRNGs & LMAC shadows BEFORE UkeCeTeardown / QMI_OFF */
    UkeWpssTeardownDpSynchronized(Ctx);

    /* 1. Stop CE0..CE4 + CE7 SRNG rings & MSI1 */
    if (Ctx->CeState.Initialized != 0U) {
        UkeCeTeardown(&Ctx->CeState);
        Report->CeTornDown = 1U;
    }

    /* 2. QMI WLFW_WLAN_MODE(OFF=4) if in mission mode, clamped to the F2B budget */
    if (Ctx->QmiCtx != NULL && Ctx->QmiCtx->Diag.MissionModeActive != 0U) {
        ULONG remainingMs = UkeWpssF2bPhaseMs(Deadline);

        if (remainingMs == 0U) {
            Report->QmiOffError = UKE_WPSS_ERR_F2B_DEADLINE;
            Report->Flags |= UKE_F2B_SD_FLAG_DEADLINE;
        } else {
            if (Ctx->QmiCtx->TimeoutMs == 0U || Ctx->QmiCtx->TimeoutMs > remainingMs) {
                Ctx->QmiCtx->TimeoutMs = remainingMs;
            }
            Report->QmiOffError = UkeQmiShutdownMission(Ctx->QmiCtx);
        }
    }

    /* 3. Snapshot final SMMU FSR before PAS_SHUTDOWN; defer SMMU teardown until after
     * PAS_SHUTDOWN + UkePowerWpssOff so a live WPSS cannot DMA-fault on torn-down SMR/CB. */
    if (Ctx->SmmuState.Initialized != 0U) {
        RtlZeroMemory(&fault, sizeof(fault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &fault) == UKE_SMMU_OK) {
            Report->SmmuFinalFsr = fault.Fsr;
        }
    }
}

/* Steps 5..6 of F2B shutdown, executed with ctx->Lock held after the PIL SMC. */
static VOID UkeWpssExecuteF2bShutdownPostLocked(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Inout_ UKE_WPSS_F2B_SHUTDOWN_REPORT *Report
)
{
    /* LPASS notifications stop before power/MMIO teardown. WPSS/AOP still own their signals. */
    WdfWaitLockAcquire(Ctx->LpassLock, NULL);
    Ctx->LpassQuiescing = TRUE;
    UkeWpssUpdateLpassLocked(Ctx, FALSE);
    WdfWaitLockRelease(Ctx->LpassLock);
    KeFlushQueuedDpcs();

    /* 5. Power off WPSS (AOSS QMP load_state=off, drop proxy ARC if needed, VRM off en=0 FIRST) */
    if (Ctx->PowerActive) {
        Report->PowerOffError = UkePowerWpssOff(&Ctx->PowerCtx);
        Ctx->PowerActive = FALSE;
    }

    /* 5b. Tear down ONLY our SMR/S2CR/CB now that WPSS is shut down and powered off. */
    if (Ctx->SmmuState.Initialized != 0U) {
        UKE_SMMU_FAULT_INFO postFault;
        RtlZeroMemory(&postFault, sizeof(postFault));
        if (UkeSmmuReadFsr(&Ctx->SmmuState, &postFault) == UKE_SMMU_OK && postFault.Fsr != 0U) {
            Report->SmmuFinalFsr = postFault.Fsr;
        }
        UkeSmmuTeardown(&Ctx->SmmuState);
        Report->SmmuTornDown = 1U;
    }

    /* 6. Disable F2b IPCC ISR mode & unmap persistent F2b MMIO/DMA allocations.
     * S6 / ADR-005: if PIL shutdown or WPSS power-off failed, quarantine DMA pools
     * instead of freeing memory that a live WPSS could still touch. */
    if (InterlockedCompareExchange(&Ctx->F2bIpccActive, 0L, 0L) != 0L) {
        UkeWpssConfigureIpccF2bLocked(Ctx, FALSE);
    }
    {
        BOOLEAN quarantineDma = (Report->PilShutdownError != 0U || Report->PowerOffError != 0U) ? TRUE : FALSE;
        UkeWpssFreeF2bMappingsAndDmaEx(Ctx, quarantineDma);
    }
}

/*
 * F2B shutdown orchestrator.
 *
 * - Owns ctx->Lock (callers must NOT hold it) and acquires it with the
 *   remaining F2B budget, never indefinitely.
 * - Runs SMP2P stop / stop-ack under the lock (bounded), then RELEASES the
 *   lock across PAS_SHUTDOWN because a synchronous SMC can block inside EL3.
 * - Skips PAS_SHUTDOWN entirely when no stop-ack was received and proceeds
 *   straight to the QMP/VRM power-off path.
 * - The whole sequence is bounded by Deadline (~30 s from ShutdownStack).
 */
static VOID UkeWpssExecuteF2bShutdown(
    _Inout_ PUKE_WPSS_CTX Ctx,
    _Out_ UKE_WPSS_F2B_SHUTDOWN_REPORT *Report,
    _In_ UINT64 Deadline
)
{
    LONGLONG timeout;
    NTSTATUS lockStatus;
    BOOLEAN doPasShutdown = FALSE;
    ULONG remainingMs;

    RtlZeroMemory(Report, sizeof(*Report));
    Report->Version    = UKE_WPSS_IOCTL_VERSION;
    Report->StructSize = (UINT32)sizeof(*Report);

    /* Serialize concurrent shutdown requests (WDI close vs. release vs. IOCTL).
     * This pre-lock flag is only a hint: BootStack/UkeWpssWifiLock re-check it
     * AFTER acquiring ctx->Lock, which is what actually excludes a boot. */
    if (InterlockedCompareExchange(&Ctx->ShutdownInProgress, 1L, 0L) != 0L) {
        Report->ErrorCode = (UINT32)STATUS_DEVICE_BUSY;
        Report->Flags |= UKE_F2B_SD_FLAG_LOCK_TIMEOUT;
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN_BUSY);
        return;
    }

    timeout = UkeWpssMakeRelativeTimeout(UkeWpssDeadlineLockTimeoutMs(Deadline));
    lockStatus = WdfWaitLockAcquire(Ctx->Lock, &timeout);
    if (lockStatus != STATUS_SUCCESS) {
        InterlockedExchange(&Ctx->ShutdownInProgress, 0L);
        Report->ErrorCode = UKE_WPSS_ERR_F2B_LOCK_TIMEOUT;
        Report->Flags |= UKE_F2B_SD_FLAG_LOCK_TIMEOUT;
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_SHUTDOWN_LOCK_TIMEOUT);
        return;
    }

    UkeWpssExecuteF2bShutdownPreLocked(Ctx, Report, Deadline);

    /* 4a. SMP2P stop request + stop-ack rising-edge wait (bounded by the F2B budget). */
    if (Ctx->PilBooted) {
        remainingMs = UkeWpssF2bPhaseMs(Deadline);
        Ctx->PilBooted = FALSE;
        if (remainingMs == 0U) {
            Ctx->PilCtx.Diag.StopAckReceived = 0U;
            Report->PilShutdownError = UKE_WPSS_ERR_F2B_DEADLINE;
            Report->Flags |= UKE_F2B_SD_FLAG_DEADLINE;
        } else {
            Ctx->PilCtx.StopTimeoutMs = (remainingMs > UKE_PIL_STOP_TIMEOUT_MS)
                ? UKE_PIL_STOP_TIMEOUT_MS
                : remainingMs;
            Report->PilShutdownError = UkePilStop(&Ctx->PilCtx);
            Report->StopAckReceived  = Ctx->PilCtx.Diag.StopAckReceived;
            doPasShutdown = (Report->PilShutdownError == UKE_PIL_OK) ? TRUE : FALSE;
        }
    }

    WdfWaitLockRelease(Ctx->Lock);

    /* 4b. PAS_SHUTDOWN(6) only after a validated 0->1 stop-ack edge, and never
     * while holding ctx->Lock: the SMC can stall indefinitely inside EL3. */
    if (doPasShutdown) {
        Report->PilShutdownError = UkePilPasShutdown(&Ctx->PilCtx);
    } else if (Report->PilShutdownError == UKE_PIL_ERR_STOP_ACK_STALE) {
        /* The stop-ack bit was already 1 before the request: a latched bit is
         * not an acknowledgement. Never issue PAS_SHUTDOWN on a stale ack. */
        Report->Flags |= UKE_F2B_SD_FLAG_STALE_ACK;
        UkeWpssWifiWriteDiag(L"WifiPilStopAck", 0U);
        UkeWpssWifiWriteDiag(L"WifiPilStopErr", Report->PilShutdownError);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_F2B_STALE_ACK);
    } else if (Report->PilShutdownError == UKE_PIL_ERR_STOP_ACK_UNKNOWN) {
        /* The inbound 0x269 item was not visible before the request, so an
         * unknown pre-state was NOT treated as a 0. Without a visible 0 there
         * is no provable 0->1 edge; never issue PAS_SHUTDOWN. */
        Report->Flags |= UKE_F2B_SD_FLAG_ACK_UNKNOWN;
        UkeWpssWifiWriteDiag(L"WifiPilStopAck", 0U);
        UkeWpssWifiWriteDiag(L"WifiPilStopErr", Report->PilShutdownError);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_F2B_ACK_UNKNOWN);
    } else if (Report->PilShutdownError != 0U && Ctx->PilCtx.Diag.StopAckReceived == 0U) {
        Report->Flags |= UKE_F2B_SD_FLAG_STOP_TIMEOUT;
        UkeWpssWifiWriteDiag(L"WifiPilStopAck", 0U);
        UkeWpssWifiWriteDiag(L"WifiPilStopErr", Report->PilShutdownError);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_F2B_NO_STOP_ACK);
    }

    /* Reacquire with the remaining budget to power off and unmap. */
    timeout = UkeWpssMakeRelativeTimeout(UkeWpssDeadlineLockTimeoutMs(Deadline));
    lockStatus = WdfWaitLockAcquire(Ctx->Lock, &timeout);
    if (lockStatus != STATUS_SUCCESS) {
        /* The stack is partially torn down (QMI off, SMMU/CE down, SMC done).
         * Clear the transient ShutdownInProgress hint on this path too, but
         * latch StackInvalid so BootStack/IsStackReady keep rejecting the
         * half-torn stack until a fresh EvtPrepareHardware. */
        InterlockedExchange(&Ctx->StackInvalid, 1L);
        InterlockedExchange(&Ctx->ShutdownInProgress, 0L);
        Report->ErrorCode = UKE_WPSS_ERR_F2B_LOCK_TIMEOUT;
        Report->Flags |= UKE_F2B_SD_FLAG_LOCK_TIMEOUT;
        UkeWpssWifiWriteDiag(L"WifiStackInvalid", 1U);
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_SHUTDOWN_LOCK_TIMEOUT);
        return;
    }

    UkeWpssExecuteF2bShutdownPostLocked(Ctx, Report);

    if (Report->QmiOffError != 0U) {
        Report->ErrorCode = Report->QmiOffError;
    } else if (Report->PilShutdownError != 0U) {
        Report->ErrorCode = Report->PilShutdownError;
    } else if (Report->PowerOffError != 0U) {
        Report->ErrorCode = Report->PowerOffError;
    } else {
        Report->ErrorCode = 0U;
    }

    InterlockedExchange(&Ctx->ShutdownInProgress, 0L);
    WdfWaitLockRelease(Ctx->Lock);

    if ((Report->Flags & UKE_F2B_SD_FLAG_DEADLINE) != 0U) {
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_F2B_DEADLINE);
    }
}

/* =========================================================================
 * Interrupt Service Routines (IPCC 0x105 Shared Level + 11 Edge Exclusive)
 * ========================================================================= */

static BOOLEAN UkeWpssEvtIpccIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(WdfInterruptGetDevice(Interrupt));
    UNREFERENCED_PARAMETER(MessageID);

    if (ctx == NULL) {
        return FALSE;
    }

    InterlockedIncrement(&ctx->IrqCount);

    /*
     * Before Gate F2b is activated (Gate F1 / F2a RO mode), NEVER read or write
     * IPCC hardware registers inside the shared level-high ISR.
     */
    if (InterlockedCompareExchange(&ctx->F2bIpccActive, 0L, 0L) == 0L || ctx->IpccVa == NULL) {
        return FALSE;
    }

    {
        BOOLEAN handled = FALSE;
        ULONG iter;

        for (iter = 0U; iter < UKE_IPCC_DRAIN_BUDGET; ++iter) {
            ULONG id = READ_REGISTER_ULONG((volatile ULONG *)(ctx->IpccVa + UKE_IPCC_REG_RECV_ID));
            USHORT client;

            if (id == 0xFFFFFFFFUL) {
                break;
            }

            WRITE_REGISTER_ULONG((volatile ULONG *)(ctx->IpccVa + UKE_IPCC_REG_RECV_SIGNAL_CLEAR), id);
            client = (USHORT)((id >> 16U) & 0xFFFFU);
            if (client == UKE_QMP_IPCC_CLIENT_AOP) {
                InterlockedIncrement(&ctx->IpccAopIrqCount);
            } else if (client == UKE_IPCC_CLIENT_WPSS) {
                InterlockedIncrement(&ctx->IpccWpssIrqCount);
            }
            if (ctx->LpassArmed != 0) {
                ULONG signal = UkeIpccLpassPending(id);
                if (signal != 0U) {
                    InterlockedIncrement(&ctx->LpassIrqCount);
                    (void)InterlockedOr(&ctx->LpassPending, (LONG)signal);
                }
            }
            handled = TRUE;
        }

        if (handled) {
            (void)WdfInterruptQueueDpcForIsr(Interrupt);
        }
        return handled;
    }
}

static BOOLEAN UkeWpssEvtEdgeIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(WdfInterruptGetDevice(Interrupt));
    PUKE_IRQ_CTX irqCtx = UkeWpssGetIrqCtx(Interrupt);
    UNREFERENCED_PARAMETER(MessageID);

    if (ctx == NULL || irqCtx == NULL) {
        return FALSE;
    }

    if (irqCtx->Kind == UKE_IRQ_KIND_WDOG) {
        InterlockedIncrement(&ctx->WdogIrqCount);
        (void)WdfInterruptQueueDpcForIsr(Interrupt);
        return TRUE;
    }
    if (irqCtx->Kind == UKE_IRQ_KIND_CE && irqCtx->CeId < UKE_WPSS_F2B_CE_IRQ_SLOTS) {
        InterlockedIncrement(&ctx->CeIrqCount[irqCtx->CeId]);
        InterlockedIncrement(&ctx->TotalCeIrqCount);
        (void)WdfInterruptQueueDpcForIsr(Interrupt);
        return TRUE;
    }
    return FALSE;
}

static VOID UkeWpssEvtInterruptDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
    WDFDEVICE device = WdfInterruptGetDevice(Interrupt);
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(device);
    PUKE_IRQ_CTX irq = UkeWpssGetIrqCtx(Interrupt);
    UNREFERENCED_PARAMETER(AssociatedObject);

    if (irq->Kind == UKE_IRQ_KIND_IPCC) {
        LONG pending = InterlockedExchange(&ctx->LpassPending, 0);
        if (pending != 0 && ctx->LpassArmed != 0 && ctx->LpassNotify != NULL) {
            LONG64 now = (LONG64)KeQueryInterruptTime();
            LONG64 next = InterlockedCompareExchange64(&ctx->LpassNextPublish, 0, 0);
            if (now >= next && InterlockedCompareExchange64(&ctx->LpassNextPublish, now + 10000000LL, next) == next) {
                WdfWorkItemEnqueue(ctx->LpassTelemetry);
            }
            ExNotifyCallback(ctx->LpassNotify, (PVOID)(ULONG_PTR)UKE_IPCC_LPASS_ACTIVITY,
                             (PVOID)(ULONG_PTR)(ULONG)pending);
        }
    }
    UkeWifiSignalPoll(device);
}

/* =========================================================================
 * PnP / Power Callbacks
 * ========================================================================= */

/*
 * EvtPrepareHardware:
 *   - Maps ONLY Res[0] (IPCC 0x00406000) and Res[1] (SMEM 0x81D00000) MmNonCached.
 *   - Stores PA/len ONLY for Res[2..6] (CmdDb, APPS RSC drv-2, AOSS QMP, TCSR lock 3,
 *     apps-smmu up to 0x100000); NEVER maps or accesses Res[2..6] here!
 *   - Connects all 12 WCN0 interrupts (IPCC 0x105 Level Shared + wdog 0xE8 + CE0..CE9 800..809 Edge Exclusive).
 *   - Rejects forbidden WPSS (0x9BB00000) and MSA (0xA6400000) ranges.
 *   - ZERO smc #0 calls, ZERO hardware register writes, ZERO ZwFlushKey.
 */
static NTSTATUS UkeWpssEvtPrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    ULONG rawCount = WdfCmResourceListGetCount(ResourcesRaw);
    ULONG i;
    ULONG irqOrdinal = 0U;
    /* KMDF deletes interrupts created here after EvtDeviceReleaseHardware.
     * Remember occupied roles only for this translated resource assignment. */
    BOOLEAN irqCreated[UKE_WPSS_F2B_TOTAL_IRQS] = { FALSE };
    UKE_WPSS_INFO diagCopy;
    UKE_WPSS_RES_SUMMARY resSummary;
    NTSTATUS lockStatus;

    /* Recovery path: acquire raw (not the checked variant) so a stale
     * ShutdownInProgress/StackInvalid marker cannot block the reset that is
     * supposed to clear it. */
    lockStatus = UkeWpssAcquireLockTimed(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (lockStatus != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_PREPARE_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }

    /* A fresh PrepareHardware is the recovery point after a lost-lock shutdown. */
    InterlockedExchange(&ctx->ShutdownInProgress, 0L);
    InterlockedExchange(&ctx->StackInvalid, 0L);
    InterlockedExchange(&ctx->PollLockTimeouts, 0L);

    UkeWpssUnmapCoreResources(ctx);

    RtlZeroMemory(&ctx->CmdDbRes, sizeof(ctx->CmdDbRes));
    RtlZeroMemory(&ctx->RscRes, sizeof(ctx->RscRes));
    RtlZeroMemory(&ctx->QmpRes, sizeof(ctx->QmpRes));
    RtlZeroMemory(&ctx->TcsrLock3Res, sizeof(ctx->TcsrLock3Res));
    RtlZeroMemory(&ctx->SmmuRes, sizeof(ctx->SmmuRes));
    ctx->MemResourceCount  = 0U;
    ctx->IrqConnectedCount = 0U;
    ctx->IpccInterrupt = NULL;
    ctx->CeControlInterrupt = FALSE;
    ctx->WdogInterrupt = FALSE;

    RtlZeroMemory(&ctx->Info, sizeof(ctx->Info));
    ctx->Info.Version    = UKE_WPSS_IOCTL_VERSION;
    ctx->Info.StructSize = (UINT32)sizeof(UKE_WPSS_INFO);
    ctx->Info.DiagStep   = UKE_WPSS_DIAG_STEP_DEVICE_ADD;
    InterlockedExchange(&ctx->F2bIpccActive, 0L);
    InterlockedExchange(&ctx->IrqCount, 0L);
    InterlockedExchange(&ctx->IpccAopIrqCount, 0L);
    InterlockedExchange(&ctx->IpccWpssIrqCount, 0L);
    /* WdogIrqCount is deliberately NOT cleared here. A resource re-balance is
     * not a completed firmware reset; the watchdog latch may only be cleared
     * by a full BootStack that actually re-ran PIL (BootWasReal). */
    InterlockedExchange(&ctx->TotalCeIrqCount, 0L);
    for (i = 0U; i < UKE_WPSS_F2B_CE_IRQ_SLOTS; ++i) {
        InterlockedExchange(&ctx->CeIrqCount[i], 0L);
    }

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR rawDesc = (i < rawCount)
            ? WdfCmResourceListGetDescriptor(ResourcesRaw, i)
            : NULL;

        if (desc == NULL) {
            continue;
        }

        if (desc->Type == CmResourceTypeMemory) {
            UINT64 pa = (UINT64)desc->u.Memory.Start.QuadPart;
            ULONG len = desc->u.Memory.Length;

            ctx->MemResourceCount++;

            /* Hard safety barrier: NEVER accept WPSS (0x9BB00000) or MSA (0xA6400000) RAM as ACPI resource */
            if (UkeWpssIsForbiddenPhysRange(pa, (UINT32)len) != 0) {
                continue;
            }

            if (pa == UKE_WPSS_IPCC_PHYS_BASE) {
                /* Res[0]: IPCC MPROC APPS slice 0x00406000 (0x1000, MmNonCached) */
                ULONG mapLen = (len > UKE_WPSS_IPCC_SPAN) ? UKE_WPSS_IPCC_SPAN : len;
                if (mapLen >= sizeof(ULONG) && ctx->IpccVa == NULL) {
                    PVOID va = MmMapIoSpaceEx(desc->u.Memory.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
                    if (va != NULL) {
                        ctx->IpccVa = (PUCHAR)va;
                        ctx->IpccSpan = mapLen;
                        ctx->Info.IpccPhysAddr = pa;
                        ctx->Info.IpccLength = (UINT32)mapLen;
                        ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_IPCC_MAPPED;
                    }
                }
            } else if (pa == UKE_WPSS_SMEM_PHYS_BASE) {
                /* Res[1]: SMEM 0x81D00000 (2 MiB, MmNonCached) */
                ULONG mapLen = (len > UKE_WPSS_SMEM_SPAN) ? UKE_WPSS_SMEM_SPAN : len;
                if (mapLen >= (2U * UKE_SMEM_TOC_SIZE) && ctx->SmemVa == NULL) {
                    PVOID va = MmMapIoSpaceEx(desc->u.Memory.Start, mapLen, PAGE_READWRITE | PAGE_NOCACHE);
                    if (va != NULL) {
                        ctx->SmemVa = (PUCHAR)va;
                        ctx->SmemSpan = mapLen;
                        ctx->Info.SmemPhysAddr = pa;
                        ctx->Info.SmemLength = (UINT32)mapLen;
                        ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_SMEM_MAPPED;
                    }
                }
            } else if (pa == UKE_WPSS_CMDDB_PHYS_BASE) {
                ctx->CmdDbRes.Start  = desc->u.Memory.Start;
                ctx->CmdDbRes.Length = len;
                ctx->CmdDbRes.Found  = TRUE;
                ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_CMDDB_RES_FOUND;
            } else if (pa == UKE_WPSS_RSC_PHYS_BASE) {
                ctx->RscRes.Start  = desc->u.Memory.Start;
                ctx->RscRes.Length = len;
                ctx->RscRes.Found  = TRUE;
                ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_RSC_RES_FOUND;
            } else if (pa == UKE_WPSS_QMP_PHYS_BASE) {
                ctx->QmpRes.Start  = desc->u.Memory.Start;
                ctx->QmpRes.Length = len;
                ctx->QmpRes.Found  = TRUE;
                ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_QMP_RES_FOUND;
            } else if (pa == UKE_WPSS_TCSR_LOCK3_PHYS_BASE) {
                ctx->TcsrLock3Res.Start  = desc->u.Memory.Start;
                ctx->TcsrLock3Res.Length = len;
                ctx->TcsrLock3Res.Found  = TRUE;
                ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_TCSR_RES_FOUND;
            } else if (pa == UKE_WPSS_SMMU_PHYS_BASE) {
                /* Res[6]: apps-smmu 0x15000000 (rev46: 0x80000, rev47: 0x100000) -- store PA/len ONLY */
                ULONG clampedLen = (len > UKE_WPSS_SMMU_FULL_SPAN) ? UKE_WPSS_SMMU_FULL_SPAN : len;
                ctx->SmmuRes.Start  = desc->u.Memory.Start;
                ctx->SmmuRes.Length = clampedLen;
                ctx->SmmuRes.Found  = TRUE;
                ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_SMMU_RES_FOUND;
            }
        } else if (desc->Type == CmResourceTypeInterrupt && irqOrdinal < UKE_WPSS_F2B_TOTAL_IRQS) {
            ULONG rawGsi = (rawDesc != NULL && rawDesc->Type == CmResourceTypeInterrupt)
                ? rawDesc->u.Interrupt.Vector
                : desc->u.Interrupt.Vector;
            UINT32 slot;
            UINT32 kind;
            UINT32 ceId = 0U;
            PFN_WDF_INTERRUPT_ISR isrFn;

            if (rawGsi == UKE_WPSS_IPCC_GSI || (irqOrdinal == 0U && rawGsi != UKE_WPSS_WDOG_GSI &&
                (rawGsi < UKE_WPSS_CE0_GSI || rawGsi > UKE_WPSS_CE9_GSI))) {
                slot  = 0U;
                kind  = UKE_IRQ_KIND_IPCC;
                isrFn = UkeWpssEvtIpccIsr;
            } else if (rawGsi == UKE_WPSS_WDOG_GSI) {
                slot  = 1U;
                kind  = UKE_IRQ_KIND_WDOG;
                isrFn = UkeWpssEvtEdgeIsr;
            } else if (rawGsi >= UKE_WPSS_CE0_GSI && rawGsi <= UKE_WPSS_CE9_GSI) {
                ceId  = rawGsi - UKE_WPSS_CE0_GSI;
                slot  = 2U + ceId;
                kind  = UKE_IRQ_KIND_CE;
                isrFn = UkeWpssEvtEdgeIsr;
            } else {
                slot  = irqOrdinal;
                kind  = (irqOrdinal == 0U) ? UKE_IRQ_KIND_IPCC
                      : (irqOrdinal == 1U) ? UKE_IRQ_KIND_WDOG
                      : UKE_IRQ_KIND_CE;
                ceId  = (irqOrdinal >= 2U) ? (irqOrdinal - 2U) : 0U;
                isrFn = (kind == UKE_IRQ_KIND_IPCC) ? UkeWpssEvtIpccIsr : UkeWpssEvtEdgeIsr;
            }

            if (slot < UKE_WPSS_F2B_TOTAL_IRQS && !irqCreated[slot] &&
                rawDesc != NULL && rawDesc->Type == CmResourceTypeInterrupt) {
                WDF_INTERRUPT_CONFIG irqCfg;
                WDF_OBJECT_ATTRIBUTES irqAttrs;
                WDFINTERRUPT interrupt;
                NTSTATUS irqStatus;

                WDF_INTERRUPT_CONFIG_INIT(&irqCfg, isrFn, UkeWpssEvtInterruptDpc);
                irqCfg.InterruptRaw = rawDesc;
                irqCfg.InterruptTranslated = desc;
                WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&irqAttrs, UKE_IRQ_CTX);
                irqStatus = WdfInterruptCreate(Device, &irqCfg, &irqAttrs, &interrupt);
                if (NT_SUCCESS(irqStatus)) {
                    PUKE_IRQ_CTX irqCtx = UkeWpssGetIrqCtx(interrupt);
                    irqCtx->Kind = kind;
                    irqCtx->CeId = ceId;
                    irqCtx->RawGsi = rawGsi;
                    irqCtx->Vector = desc->u.Interrupt.Vector;
                    irqCreated[slot] = TRUE;
                    ctx->IrqConnectedCount++;
                    if (kind == UKE_IRQ_KIND_CE && ceId == 2U) {
                        ctx->CeControlInterrupt = TRUE;
                    } else if (kind == UKE_IRQ_KIND_WDOG) {
                        ctx->WdogInterrupt = TRUE;
                    }
                    if (kind == UKE_IRQ_KIND_IPCC) {
                        ctx->IpccInterrupt = interrupt;
                        ctx->Info.IrqConnected = 1U;
                        ctx->Info.IrqVector = desc->u.Interrupt.Vector;
                        ctx->Info.IrqRawVector = rawGsi;
                        ctx->Info.Flags |= UKE_WPSS_INFO_FLAG_IRQ_CONNECTED;
                    }
                }
            }
            irqOrdinal++;
        }
    }

    /* Read-only IPCC_REG_VERSION + SMEM TOC/WPSS partition scan (NO SMC, NO HW writes, NO Res[2..6]!) */
    UkeWpssRefreshHardwareInfoLocked(ctx);
    ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_PREPARE_HW_OK;
    diagCopy = ctx->Info;

    resSummary.MemResourceCount   = ctx->MemResourceCount;
    resSummary.CmdDbResLength     = ctx->CmdDbRes.Found ? ctx->CmdDbRes.Length : 0U;
    resSummary.RscResLength       = ctx->RscRes.Found ? ctx->RscRes.Length : 0U;
    resSummary.QmpResLength       = ctx->QmpRes.Found ? ctx->QmpRes.Length : 0U;
    resSummary.TcsrLock3ResLength = ctx->TcsrLock3Res.Found ? ctx->TcsrLock3Res.Length : 0U;
    resSummary.SmmuResLength      = ctx->SmmuRes.Found ? ctx->SmmuRes.Length : 0U;
    resSummary.IrqConnectedCount  = ctx->IrqConnectedCount;

    WdfWaitLockRelease(ctx->Lock);

    {
        NTSTATUS arbSt = UkeArbClientConnectWithRetry(&ctx->Arb, &GUID_UKE_ARB_CLIENT_WPSS, "uke-wpss", 5000U);
        if (!NT_SUCCESS(arbSt)) {
            return arbSt;
        }
    }

    UkeWpssPublishInfoDiag(&diagCopy, &resSummary);
    return UkeWifiOnPrepareHardware(Device);
}

static NTSTATUS UkeWpssEvtReleaseHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UKE_WPSS_INFO diagCopy;
    UKE_WPSS_F2B_SHUTDOWN_REPORT sdRep;
    BOOLEAN hadActiveF2b = FALSE;
    UINT64 deadline;
    LONGLONG timeout;
    NTSTATUS lockStatus;
    NTSTATUS releaseStatus;

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_ENTER);

    /* WDI teardown ordering: quiesce the command work item (bounded), then stop
     * the poll thread, then shut the stack down. The work item is quiesced
     * first so an in-flight BootStack cannot restart polling after the stop. */
    releaseStatus = UkeWifiOnReleaseHardware(Device);
    if (releaseStatus != STATUS_SUCCESS) {
        /*
         * Fail-safe removal: the poll thread could not be proven stopped.
         * WDF destroys its contexts/locks at removal even while a WDM device
         * reference is held, so the only safe response is to fail this
         * callback and touch NOTHING the thread may still use: no
         * ShutdownStack, no unmap, no WmiCtx/QmiCtx/DpState/host-chunk free,
         * no MMIO unmap. UkeWifiStopPollThread already logged
         * DiagStep=0x109 / WifiStopPollStatus; do not overwrite that marker.
         */
        UkeWpssWifiWriteDiag(L"WifiReleaseFailSafe", (ULONG)releaseStatus);
        return STATUS_DEVICE_BUSY;
    }

    /* Start the release budget AFTER the WDI stop/flush/shutdown above: those
     * phases have their own bounds (poll stop 25 s, stack shutdown 30 s) and
     * must not consume the budget for the release-path lock/F2B/unmap work
     * below, which would otherwise degrade to a 1 ms reacquire. */
    deadline = UkeWpssF2bDeadlineFromNow();

    /* Bounded peek: decide whether the F2B stack still needs teardown. */
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_PRE_LOCK);
    timeout = UkeWpssMakeRelativeTimeout(UkeWpssDeadlineLockTimeoutMs(deadline));
    lockStatus = WdfWaitLockAcquire(ctx->Lock, &timeout);
    if (lockStatus != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }

    if (ctx->CeState.Initialized != 0U ||
        ctx->SmmuState.Initialized != 0U ||
        ctx->PilBooted ||
        ctx->PowerActive ||
        ctx->QmiCtx != NULL ||
        ctx->WmiCtx != NULL ||
        ctx->DpState != NULL ||
        ctx->HostChunkCount != 0U ||
        ctx->DpDmaPoolVa != NULL ||
        ctx->DmaPoolVa != NULL ||
        ctx->SmmuPtPoolVa != NULL ||
        ctx->BarVa != NULL ||
        ctx->SmmuGrVa != NULL ||
        ctx->CmdDbVa != NULL ||
        ctx->RscVa != NULL ||
        ctx->QmpVa != NULL ||
        ctx->TcsrLock3Va != NULL) {
        hadActiveF2b = TRUE;
    }
    WdfWaitLockRelease(ctx->Lock);
    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_POST_LOCK);

    if (hadActiveF2b) {
        UkeWpssExecuteF2bShutdown(ctx, &sdRep, deadline);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_POST_F2B);
    }

    timeout = UkeWpssMakeRelativeTimeout(UkeWpssDeadlineLockTimeoutMs(deadline));
    lockStatus = WdfWaitLockAcquire(ctx->Lock, &timeout);
    if (lockStatus != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_LOCK_TIMEOUT);
        if (hadActiveF2b) {
            UkeWpssPublishF2bShutdownDiag(UKE_WPSS_DIAG_STEP_RELEASE_HW, &sdRep);
        }
        return STATUS_DEVICE_BUSY;
    }

    UkeWpssUnmapCoreResources(ctx);
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    ctx->Info.Flags &= ~(UKE_WPSS_INFO_FLAG_IPCC_MAPPED | UKE_WPSS_INFO_FLAG_SMEM_MAPPED);
    ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_RELEASE_HW;
    ctx->Info.IrqCount = (UINT32)InterlockedCompareExchange(&ctx->IrqCount, 0L, 0L);
    diagCopy = ctx->Info;
    WdfWaitLockRelease(ctx->Lock);

    UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_RELEASE_POST_UNMAP);

    if (hadActiveF2b) {
        UkeWpssPublishF2bShutdownDiag(UKE_WPSS_DIAG_STEP_RELEASE_HW, &sdRep);
    }
    UkeWpssPublishInfoDiag(&diagCopy, NULL);
    UKE_TRACE_LIFECYCLE(g_UkeWpssTrace, "ReleaseHardware", STATUS_SUCCESS, hadActiveF2b ? 1U : 0U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWpssEvtD0Entry(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UKE_WPSS_INFO diagCopy;
    NTSTATUS lockStatus;

    UNREFERENCED_PARAMETER(PreviousState);

    /* A PnP restart does not run PrepareHardware: clear the release gate
     * here so the WDI stack can reopen after the restart. */
    UkeWifiOnD0Entry(Device);

    /* PnP power-up path: a raw bounded acquire (telemetry snapshot only, no
     * stack access). Do not fail resume merely because a diagnostic shutdown
     * hint is momentarily set. */
    lockStatus = UkeWpssAcquireLockTimed(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (lockStatus != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_D0_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }
    ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_D0_ENTRY;
    ctx->Info.IrqCount = (UINT32)InterlockedCompareExchange(&ctx->IrqCount, 0L, 0L);
    diagCopy = ctx->Info;
    WdfWaitLockRelease(ctx->Lock);

    UkeWpssPublishInfoDiag(&diagCopy, NULL);
    UKE_TRACE_POWER(g_UkeWpssTrace, "D0Entry", (ULONG)PreviousState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWpssEvtD0PostInterruptsEnabled(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    WdfWaitLockAcquire(ctx->LpassLock, NULL);
    ctx->LpassD0 = TRUE;
    UkeWpssUpdateLpassLocked(ctx, FALSE);
    WdfWaitLockRelease(ctx->LpassLock);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWpssEvtD0PreInterruptsDisabled(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UNREFERENCED_PARAMETER(TargetState);
    WdfWaitLockAcquire(ctx->LpassLock, NULL);
    ctx->LpassD0 = FALSE;
    UkeWpssUpdateLpassLocked(ctx, FALSE);
    WdfWaitLockRelease(ctx->LpassLock);
    KeFlushQueuedDpcs();
    return STATUS_SUCCESS;
}

static NTSTATUS UkeWpssEvtD0Exit(
    _In_ WDFDEVICE Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
)
{
    NTSTATUS wifiSt;

    /* S6: Quiesce WDI command work item, stop poll thread, and shut down WPSS stack on D3/S0ix. */
    wifiSt = UkeWifiOnReleaseHardware(Device);
    UKE_TRACE_POWER(g_UkeWpssTrace, "D0Exit", (ULONG)TargetState, wifiSt);
    return NT_SUCCESS(wifiSt) ? STATUS_SUCCESS : wifiSt;
}

/* =========================================================================
 * Passive-Level IOCTL Dispatcher (0x801..0x809)
 * ========================================================================= */

static VOID UkeWpssEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    NTSTATUS lockStatus;
    ULONG_PTR bytesReturned = 0U;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    /* Enforce SYSTEM / elevated Administrator access on all privileged WPSS diagnostic IOCTLs (S2). */
    if (WdfRequestGetRequestorMode(Request) != KernelMode &&
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_LOAD_DRIVER_PRIVILEGE), UserMode)) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }

    if (IoControlCode == IOCTL_UKE_WPSS_GET_INFO) {
        UKE_WPSS_INFO *outInfo = NULL;
        UKE_WPSS_INFO snap;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_INFO), (PVOID *)&outInfo, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                UkeWpssRefreshHardwareInfoLocked(ctx);
                snap = ctx->Info;
                WdfWaitLockRelease(ctx->Lock);

                *outInfo = snap;
                UkeWpssPublishInfoDiag(&snap, NULL);
                bytesReturned = sizeof(UKE_WPSS_INFO);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_PROBE_SMC) {
        UKE_WPSS_SMC_REPORT *outReport = NULL;
        ULONG diagStep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_SMC_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                ctx->SmcProbeCount++;
#if defined(_M_ARM64)
                UkeSmcExecuteProbeSet(UkeArmSmcccSmc, ctx->SmcProbeCount, &ctx->LastSmcReport);
#else
                UkeSmcExecuteProbeSet(NULL, ctx->SmcProbeCount, &ctx->LastSmcReport);
#endif
                ctx->HasSmcReport = TRUE;
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_SMC_PROBED;
                diagStep = ctx->Info.DiagStep;
                *outReport = ctx->LastSmcReport;
                WdfWaitLockRelease(ctx->Lock);

                UkeWpssPublishSmcDiag(diagStep, outReport);
                bytesReturned = sizeof(UKE_WPSS_SMC_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_PROBE_F2A) {
        UKE_WPSS_F2A_REPORT *outReport = NULL;
        ULONG diagStep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2A_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                ctx->F2aProbeCount++;
                UkeWpssExecuteF2aProbeLocked(ctx, &ctx->LastF2aReport);
                ctx->HasF2aReport = TRUE;
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2A_PROBED;
                diagStep = ctx->Info.DiagStep;
                *outReport = ctx->LastF2aReport;
                WdfWaitLockRelease(ctx->Lock);

                UkeWpssPublishF2aDiag(diagStep, outReport);
                bytesReturned = sizeof(UKE_WPSS_F2A_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_PROBE_SMMU_RO) {
        UKE_WPSS_SMMU_RO_REPORT *outReport = NULL;
        ULONG diagStep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_SMMU_RO_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                ctx->SmmuRoProbeCount++;
                UkeWpssExecuteSmmuRoProbeLocked(ctx, &ctx->LastSmmuRoReport);
                ctx->HasSmmuRoReport = TRUE;
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_SMMU_RO_PROBED;
                diagStep = ctx->Info.DiagStep;
                *outReport = ctx->LastSmmuRoReport;
                WdfWaitLockRelease(ctx->Lock);

                UkeWpssPublishSmmuRoDiag(diagStep, outReport);
                bytesReturned = sizeof(UKE_WPSS_SMMU_RO_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F2B_POWER_ON) {
        UKE_WPSS_F2B_POWER_REPORT *outReport = NULL;
        UKE_WPSS_F2B_POWER_REPORT rep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2B_POWER_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                UkeWpssExecuteF2bPowerOnLocked(ctx, &rep);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2B_POWER_ON;
                WdfWaitLockRelease(ctx->Lock);

                *outReport = rep;
                UkeWpssPublishF2bPowerDiag(UKE_WPSS_DIAG_STEP_F2B_POWER_ON, &rep);
                bytesReturned = sizeof(UKE_WPSS_F2B_POWER_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F2B_PIL_BOOT) {
        UKE_WPSS_F2B_PIL_REPORT *outReport = NULL;
        UKE_WPSS_F2B_PIL_REPORT rep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2B_PIL_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                UkeWpssExecuteF2bPilBootLocked(ctx, &rep);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2B_PIL_BOOT;
                WdfWaitLockRelease(ctx->Lock);

                *outReport = rep;
                UkeWpssPublishF2bPilDiag(UKE_WPSS_DIAG_STEP_F2B_PIL_BOOT, &rep);
                bytesReturned = sizeof(UKE_WPSS_F2B_PIL_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F2B_SMMU_INIT) {
        UKE_WPSS_F2B_SMMU_REPORT *outReport = NULL;
        UKE_WPSS_F2B_SMMU_REPORT rep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2B_SMMU_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                UkeWpssExecuteF2bSmmuInitLocked(ctx, &rep);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2B_SMMU_INIT;
                WdfWaitLockRelease(ctx->Lock);

                *outReport = rep;
                UkeWpssPublishF2bSmmuDiag(UKE_WPSS_DIAG_STEP_F2B_SMMU_INIT, &rep);
                bytesReturned = sizeof(UKE_WPSS_F2B_SMMU_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F2B_QMI_MISSION) {
        UKE_WPSS_F2B_MISSION_REPORT *outReport = NULL;
        UKE_WPSS_F2B_MISSION_REPORT rep;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2B_MISSION_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                UkeWpssExecuteF2bQmiMissionLocked(ctx, &rep);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2B_QMI_MISSION;
                WdfWaitLockRelease(ctx->Lock);

                *outReport = rep;
                UkeWpssPublishF2bMissionDiag(UKE_WPSS_DIAG_STEP_F2B_QMI_MISSION, &rep);
                bytesReturned = sizeof(UKE_WPSS_F2B_MISSION_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F2B_SHUTDOWN) {
        UKE_WPSS_F2B_SHUTDOWN_REPORT *outReport = NULL;
        UKE_WPSS_F2B_SHUTDOWN_REPORT rep;
        UINT64 shutdownDeadline;
        ULONG quiesceMs;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F2B_SHUTDOWN_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            /* Self-locking, deadline-bounded teardown; never holds ctx->Lock across
             * PAS_SHUTDOWN and skips the SMC when the stop-ack timed out. */
            shutdownDeadline = UkeWpssF2bDeadlineFromNow();

            /* Serialize with the WDI command work item: gate new BootStack
             * attempts, then wait (bounded) for the current work item to go
             * idle so a queued boot cannot run during the shutdown. */
            quiesceMs = UkeWpssF2bPhaseMs(shutdownDeadline);
            if (quiesceMs > UKE_WPSS_CMD_QUIESCE_TIMEOUT_MS) {
                quiesceMs = UKE_WPSS_CMD_QUIESCE_TIMEOUT_MS;
            }
            if (quiesceMs < 1000U) {
                quiesceMs = 1000U;
            }
            status = UkeWifiQuiesceCmdWorkItem(ctx->Device, quiesceMs);
            if (status == STATUS_SUCCESS) {
                UkeWpssExecuteF2bShutdown(ctx, &rep, shutdownDeadline);
            } else {
                RtlZeroMemory(&rep, sizeof(rep));
                rep.Version = UKE_WPSS_IOCTL_VERSION;
                rep.StructSize = sizeof(rep);
                rep.ErrorCode = (UINT32)status;
                rep.Flags = UKE_F2B_SD_FLAG_LOCK_TIMEOUT;
            }

            UkeWifiResumeCmdWorkItem(ctx->Device);

            lockStatus = UkeWpssAcquireLockChecked(ctx, UkeWpssDeadlineLockTimeoutMs(shutdownDeadline));
            if (lockStatus == STATUS_SUCCESS) {
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN;
                WdfWaitLockRelease(ctx->Lock);
            }

            *outReport = rep;
            UkeWpssPublishF2bShutdownDiag(UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN, &rep);
            bytesReturned = sizeof(UKE_WPSS_F2B_SHUTDOWN_REPORT);
            status = STATUS_SUCCESS;
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F3_WMI_INIT) {
        UKE_WPSS_F3_WMI_INIT_REPORT *outReport = NULL;
        UKE_DP_DIAG_SNAP dpSnap;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F3_WMI_INIT_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                /* Write directly into non-paged KMDF SystemBuffer (zero stack bloat!) */
                UkeWpssExecuteF3WmiInitLocked(ctx, outReport);
                UkeWpssSnapshotDpDiagLocked(ctx, &dpSnap);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F3_WMI_INIT;
                WdfWaitLockRelease(ctx->Lock);

                UkeWpssPublishF3WmiInitDiag(UKE_WPSS_DIAG_STEP_F3_WMI_INIT, outReport);
                UkeWpssPublishF3DpDiag(&dpSnap);
                bytesReturned = sizeof(UKE_WPSS_F3_WMI_INIT_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    } else if (IoControlCode == IOCTL_UKE_WPSS_F3_WIFI_SCAN) {
        UKE_WPSS_F3_SCAN_REPORT *outReport = NULL;
        UKE_DP_DIAG_SNAP dpSnap;

        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(UKE_WPSS_F3_SCAN_REPORT), (PVOID *)&outReport, NULL);
        if (NT_SUCCESS(status)) {
            lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
            if (lockStatus != STATUS_SUCCESS) {
                UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_IOCTL_LOCK_TIMEOUT);
                status = STATUS_DEVICE_BUSY;
            } else {
                /* Write 4288 B report directly into non-paged SystemBuffer (NEVER on 12 KiB ARM64 stack!) */
                UkeWpssExecuteF3WifiScanLocked(ctx, outReport);
                UkeWpssSnapshotDpDiagLocked(ctx, &dpSnap);
                ctx->Info.DiagStep = UKE_WPSS_DIAG_STEP_F3_WIFI_SCAN;
                WdfWaitLockRelease(ctx->Lock);

                UkeWpssPublishF3ScanDiag(UKE_WPSS_DIAG_STEP_F3_WIFI_SCAN, outReport);
                UkeWpssPublishF3DpDiag(&dpSnap);
                bytesReturned = sizeof(UKE_WPSS_F3_SCAN_REPORT);
                status = STATUS_SUCCESS;
            }
        }
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}

static VOID UkeWpssEvtDeviceCleanup(_In_ WDFOBJECT DeviceObject)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx((WDFDEVICE)DeviceObject);
    if (ctx != NULL && ctx->LpassRegistration != NULL) {
        ExUnregisterCallback(ctx->LpassRegistration);
        ctx->LpassRegistration = NULL;
    }
    KeFlushQueuedDpcs();
    if (ctx != NULL && ctx->LpassRequests != NULL) {
        ObDereferenceObject(ctx->LpassRequests);
        ctx->LpassRequests = NULL;
    }
    if (ctx != NULL && ctx->LpassNotify != NULL) {
        ObDereferenceObject(ctx->LpassNotify);
        ctx->LpassNotify = NULL;
    }

    if (ctx != NULL) {
        /*
         * LAST-RESORT GUARD ONLY. The primary defence is the fail-safe
         * EvtDeviceReleaseHardware: when the poll thread cannot be proven
         * stopped it returns failure and performs none of these frees.
         * If this callback still runs with PollLeaked set, WDF has already
         * decided to destroy the device object (WDF tears down its contexts
         * and ctx->Lock at removal even while a WDM device reference is held),
         * so skipping the driver-owned frees below does NOT make this path
         * use-after-free-safe; it only avoids adding a second, gratuitous
         * reuse of memory the still-running thread may touch.
         */
        if (UkeWifiIsPollThreadLeaked((WDFDEVICE)DeviceObject)) {
            UkeWpssWifiWriteDiag(L"WifiCleanupSkipped", 1U);
            UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_CLEANUP_LEAKED);
            return;
        }
        UkeWpssFreeF2bMappingsAndDma(ctx);
        UkeWpssUnmapCoreResources(ctx);
    }
}

static NTSTATUS UkeWpssEvtDeviceAdd(
    _In_ WDFDRIVER Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG queueCfg;
    WDFDEVICE device;
    PUKE_WPSS_CTX ctx;
    NTSTATUS status;
    UNICODE_STRING uSymLink;

    UNREFERENCED_PARAMETER(Driver);

    RtlInitUnicodeString(&uSymLink, UKE_WPSS_DOS_DEVICE_NAME_W);

    /* Configure NetAdapterCx 2.5 + WiFiCx 1.2 device init BEFORE WdfDeviceCreate */
    status = UkeWifiOnDeviceInit(DeviceInit);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = UkeWpssEvtPrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = UkeWpssEvtReleaseHardware;
    pnpCfg.EvtDeviceD0Entry         = UkeWpssEvtD0Entry;
    pnpCfg.EvtDeviceD0Exit          = UkeWpssEvtD0Exit;
    pnpCfg.EvtDeviceD0EntryPostInterruptsEnabled = UkeWpssEvtD0PostInterruptsEnabled;
    pnpCfg.EvtDeviceD0ExitPreInterruptsDisabled = UkeWpssEvtD0PreInterruptsDisabled;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_WPSS_CTX);
    attrs.EvtCleanupCallback = UkeWpssEvtDeviceCleanup;
    status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeWpssGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    KeInitializeSpinLock(&ctx->DpTxLock);
    UkeDmaQuarantineInit(&ctx->DmaQuarantine, UKE_DMA_QUARANTINE_DEFAULT_CAP);
    ctx->Device            = device;
    ctx->HostChunkNextIova = UKE_SMMU_IOVA_DYNAMIC_BASE;
    ctx->Info.Version      = UKE_WPSS_IOCTL_VERSION;
    ctx->Info.StructSize   = (UINT32)sizeof(UKE_WPSS_INFO);
    ctx->Info.DiagStep     = UKE_WPSS_DIAG_STEP_DEVICE_ADD;

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    status = WdfWaitLockCreate(&attrs, &ctx->Lock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = WdfWaitLockCreate(&attrs, &ctx->LpassLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    {
        WDF_WORKITEM_CONFIG config;
        WDF_WORKITEM_CONFIG_INIT(&config, UkeWpssLpassTelemetry);
        config.AutomaticSerialization = FALSE;
        status = WdfWorkItemCreate(&config, &attrs, &ctx->LpassTelemetry);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    status = UkeWpssCreateLpassCallbacks(ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    WdfWorkItemEnqueue(ctx->LpassTelemetry);

    /* Initialize WiFiCx 1.2 device callbacks & context */
    status = UkeWifiOnDeviceCreated(device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Passive-level sequential IOCTL queue (METHOD_BUFFERED) for Gate F1/F2/F3 diagnostics */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueCfg, WdfIoQueueDispatchSequential);
    queueCfg.EvtIoDeviceControl = UkeWpssEvtIoDeviceControl;
    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfIoQueueCreate(device, &queueCfg, &attrs, NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    (VOID)WdfDeviceCreateDeviceInterface(device, &GUID_DEVINTERFACE_UKE_WPSS, NULL);
    (VOID)WdfDeviceCreateSymbolicLink(device, &uSymLink);

    UkeWpssPublishInfoDiag(&ctx->Info, NULL);
    return STATUS_SUCCESS;
}

/* =========================================================================
 * Internal WiFiCx 1.2 / NetAdapterCx 2.5 Hardware Bridge API
 * ========================================================================= */

VOID UkeWpssWifiRegisterCallbacks(
    _In_ WDFDEVICE Device,
    _In_opt_ PFN_UKE_WIFI_ON_MGMT_RX OnMgmtRx,
    _In_opt_ PFN_UKE_WIFI_ON_RX_ETH OnRxEth,
    _In_opt_ PFN_UKE_WIFI_ON_TX_COMP OnTxComp,
    _In_opt_ void *CbCtx
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    KIRQL oldIrql;

    if (ctx == NULL) {
        return;
    }
    KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
    ctx->WifiOnMgmtRx = OnMgmtRx;
    ctx->WifiOnRxEth  = OnRxEth;
    ctx->WifiOnTxComp = OnTxComp;
    if (OnMgmtRx == NULL && OnRxEth == NULL && OnTxComp == NULL) {
        ctx->WifiOnLinkLost = NULL;
    }
    ctx->WifiCbCtx    = CbCtx;
    KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
}

VOID UkeWpssWifiRegisterLinkLostCallback(
    _In_ WDFDEVICE Device,
    _In_opt_ PFN_UKE_WIFI_ON_LINK_LOST OnLinkLost
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    KIRQL oldIrql;

    if (ctx == NULL) {
        return;
    }
    KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
    ctx->WifiOnLinkLost = OnLinkLost;
    KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
}

NTSTATUS UkeWpssWifiBootStack(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UKE_WPSS_F2B_POWER_REPORT   *pwrRep = NULL;
    UKE_WPSS_F2B_PIL_REPORT     *pilRep = NULL;
    UKE_WPSS_F2B_SMMU_REPORT    *smmuRep = NULL;
    UKE_WPSS_F2B_MISSION_REPORT *misRep = NULL;
    UKE_WPSS_F3_WMI_INIT_REPORT *wmiRep = NULL;
    NTSTATUS status = STATUS_SUCCESS;
    NTSTATUS lockStatus;
    BOOLEAN bootWasReal = FALSE;
    LONG wdogLatched;

    if (ctx == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    /* Hint only: the authoritative check is repeated after ctx->Lock is held. */
    if (InterlockedCompareExchange(&ctx->ShutdownInProgress, 0L, 0L) != 0L ||
        InterlockedCompareExchange(&ctx->StackInvalid, 0L, 0L) != 0L) {
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_BOOT_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }

    lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (lockStatus != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep",
            (lockStatus == STATUS_DEVICE_BUSY) ? UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN_BUSY
                                               : UKE_WPSS_DIAG_STEP_BOOT_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }

    wdogLatched = InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L);

    /* Idempotent fast path: already booted and ready AND no watchdog latch.
     * This is NOT a firmware boot: it must never clear WdogIrqCount or the
     * WiFiCx WdogDumped latch. A latched watchdog forces the full path below
     * (which can only clear the latch if it really re-runs PIL). */
    if (wdogLatched == 0L &&
        ctx->WmiCtx != NULL &&
        ctx->WmiCtx->WmiReadyReceived != 0U &&
        ctx->WmiCtx->FwReadyStatus == 0U &&
        ctx->WmiCtx->VdevCreated != 0U &&
        ctx->DpState != NULL &&
        ctx->DpState->HttAttached != 0U &&
        ctx->DpState->TxPoolsReady != 0U) {
        WdfWaitLockRelease(ctx->Lock);
        return STATUS_SUCCESS;
    }

    /* A latched watchdog means the firmware tripped its own watchdog: the
     * cached PilBooted state is not trustworthy. Force a real
     * PAS_AUTH_AND_RESET below so the latch can only be cleared by an actual
     * firmware reset (and not by a WMI-ready-looking stale stack). */
    if (wdogLatched != 0L && ctx->PilBooted) {
        ctx->PilBooted = FALSE;
        UkeWpssWifiWriteDiag(L"WifiBootWdogReset", 1U);
    }

    /* Clear stale boot telemetry from prior boots before attempting fresh WPSS boot */
    UkeWpssWifiWriteDiag(L"WifiDriverVer", 0x02001000U);
    UkeWpssWifiWriteDiag(L"WifiBootOk", 0U);
    UkeWpssWifiWriteDiag(L"WifiBootPowerErr", 0U);
    UkeWpssWifiWriteDiag(L"WifiBootPilErr", 0U);
    UkeWpssWifiWriteDiag(L"WifiBootSmmuErr", 0U);
    UkeWpssWifiWriteDiag(L"WifiBootQmiErr", 0U);
    UkeWpssWifiWriteDiag(L"WifiBootWmiErr", 0U);

    /* Allocate reports from NonPagedPool so we NEVER bloat the 12 KiB ARM64 kernel stack */
    pwrRep  = (UKE_WPSS_F2B_POWER_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pwrRep), UKE_WPSS_POOL_TAG);
    pilRep  = (UKE_WPSS_F2B_PIL_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pilRep), UKE_WPSS_POOL_TAG);
    smmuRep = (UKE_WPSS_F2B_SMMU_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*smmuRep), UKE_WPSS_POOL_TAG);
    misRep  = (UKE_WPSS_F2B_MISSION_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*misRep), UKE_WPSS_POOL_TAG);
    wmiRep  = (UKE_WPSS_F3_WMI_INIT_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*wmiRep), UKE_WPSS_POOL_TAG);
    if (pwrRep == NULL || pilRep == NULL || smmuRep == NULL || misRep == NULL || wmiRep == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto out;
    }

    /* 1. Power On */
    if (!ctx->PowerActive) {
        UkeWpssExecuteF2bPowerOnLocked(ctx, pwrRep);
        if (pwrRep->ErrorCode != 0U) {
            UkeWpssWifiWriteDiag(L"WifiBootPowerErr", pwrRep->ErrorCode);
            status = STATUS_DEVICE_POWER_FAILURE;
            goto out;
        }
    }

    /* 2. PIL Boot */
    if (!ctx->PilBooted) {
        UkeWpssExecuteF2bPilBootLocked(ctx, pilRep);
        if (pilRep->ErrorCode != 0U) {
            UkeWpssWifiWriteDiag(L"WifiBootPilErr", pilRep->ErrorCode);
            status = STATUS_DEVICE_NOT_READY;
            goto out;
        }
        /* PIL (PAS_AUTH_AND_RESET + firmware load) actually ran: this is the
         * only kind of boot allowed to clear the watchdog latch. */
        bootWasReal = TRUE;
    }

    /* 3. SMMU Init */
    if (ctx->SmmuState.Initialized == 0U) {
        UkeWpssExecuteF2bSmmuInitLocked(ctx, smmuRep);
        if (smmuRep->ErrorCode != 0U) {
            UkeWpssWifiWriteDiag(L"WifiBootSmmuErr", smmuRep->ErrorCode);
            status = STATUS_DEVICE_HARDWARE_ERROR;
            goto out;
        }
    }

    /* 4. QMI Mission Mode + CE0..CE4/CE7 + HTC_READY */
    if (ctx->CeState.Initialized == 0U || ctx->CeState.HtcReadyReceived == 0U) {
        UkeWpssExecuteF2bQmiMissionLocked(ctx, misRep);
        if (misRep->ErrorCode != 0U) {
            UkeWpssWifiWriteDiag(L"WifiBootQmiErr", misRep->ErrorCode);
            status = STATUS_DEVICE_HARDWARE_ERROR;
            goto out;
        }
    }

    /* 5. WMI Init + DP UMAC/HTT + TxPools + STA VDEV 0 */
    UkeWpssExecuteF3WmiInitLocked(ctx, wmiRep);
    if (wmiRep->ErrorCode != 0U ||
        ctx->WmiCtx == NULL ||
        ctx->WmiCtx->WmiReadyReceived == 0U ||
        ctx->WmiCtx->VdevCreated == 0U ||
        ctx->DpState == NULL ||
        ctx->DpState->TxPoolsReady == 0U) {
        UkeWpssWifiWriteDiag(L"WifiBootWmiErr", wmiRep->ErrorCode);
        status = STATUS_DEVICE_HARDWARE_ERROR;
        goto out;
    }

    /*
     * Only a boot that actually re-ran PIL (real firmware reset) may clear the
     * watchdog latch and the WiFiCx one-shot dump latch. A stack that merely
     * looks WMI-ready on top of a latched watchdog is NOT healthy: keep the
     * latch, keep WdogDumped armed, and report not-ready so the caller does
     * not mark the stack opened.
     */
    if (bootWasReal) {
        /* Clear the latch atomically only if no NEW watchdog interrupted the
         * reset: CAS from the entry snapshot to 0. If the firmware tripped its
         * watchdog while PIL was running, the CAS fails, the latch stays set
         * and the stack is reported not-ready. */
        if (InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, wdogLatched) != wdogLatched) {
            UkeWpssWifiWriteDiag(L"WifiBootWasReal", 1U);
            UkeWpssWifiWriteDiag(L"WifiBootOk", 0U);
            UkeWpssWifiWriteDiag(L"WifiBootWdogDuringBoot", 1U);
            UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_BOOT_NOT_REAL);
            status = STATUS_DEVICE_NOT_READY;
        } else {
            UkeWifiOnStackBooted(Device);
            UkeWpssWifiWriteDiag(L"WifiBootWasReal", 1U);
            UkeWpssWifiWriteDiag(L"WifiBootOk", 1U);
            status = STATUS_SUCCESS;
        }
    } else if (InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L) != 0L) {
        UkeWpssWifiWriteDiag(L"WifiBootWasReal", 0U);
        UkeWpssWifiWriteDiag(L"WifiBootOk", 0U);
        UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_BOOT_NOT_REAL);
        status = STATUS_DEVICE_NOT_READY;
    } else {
        /* No watchdog latch and no PIL needed (stack was already booted by an
         * earlier path): nothing to clear, the WMI/DP state is ready. */
        UkeWpssWifiWriteDiag(L"WifiBootWasReal", 0U);
        UkeWpssWifiWriteDiag(L"WifiBootOk", 1U);
        status = STATUS_SUCCESS;
    }

out:
    WdfWaitLockRelease(ctx->Lock);
    if (pwrRep  != NULL) { ExFreePoolWithTag(pwrRep, UKE_WPSS_POOL_TAG); }
    if (pilRep  != NULL) { ExFreePoolWithTag(pilRep, UKE_WPSS_POOL_TAG); }
    if (smmuRep != NULL) { ExFreePoolWithTag(smmuRep, UKE_WPSS_POOL_TAG); }
    if (misRep  != NULL) { ExFreePoolWithTag(misRep, UKE_WPSS_POOL_TAG); }
    if (wmiRep  != NULL) { ExFreePoolWithTag(wmiRep, UKE_WPSS_POOL_TAG); }
    return status;
}

VOID UkeWpssWifiShutdownStack(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UKE_WPSS_F2B_SHUTDOWN_REPORT *sdRep;
    UINT64 deadline;

    if (ctx == NULL) {
        return;
    }
    sdRep = (UKE_WPSS_F2B_SHUTDOWN_REPORT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*sdRep), UKE_WPSS_POOL_TAG);
    if (sdRep == NULL) {
        return;
    }
    /* Hard 30 s budget for the whole F2B teardown (lock + QMI + stop-ack + SMC
     * + power-off/unmap), with a 5 s post-SMC reserve and a 2 s floor for the
     * final reacquire. A healthy 15 s WMI scan can no longer cause a timeout. */
    deadline = UkeWpssF2bDeadlineFromNow();
    UkeWpssExecuteF2bShutdown(ctx, sdRep, deadline);
    ExFreePoolWithTag(sdRep, UKE_WPSS_POOL_TAG);
}

NTSTATUS UkeWpssWifiLock(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    NTSTATUS status;

    if (ctx == NULL || ctx->Lock == NULL) {
        return STATUS_SUCCESS;
    }
    /* Re-checks ShutdownInProgress while holding the lock: a WDI operation
     * must never run against a stack the F2B orchestrator is tearing down
     * (it drops ctx->Lock across the PAS_SHUTDOWN SMC). */
    status = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (status != STATUS_SUCCESS) {
        UkeWpssWifiWriteDiag(L"WifiLockTimeout", 1U);
        UkeWpssWifiWriteDiag(L"DiagStep",
            (status == STATUS_DEVICE_BUSY) ? UKE_WPSS_DIAG_STEP_F2B_SHUTDOWN_BUSY
                                           : UKE_WPSS_DIAG_STEP_WDI_LOCK_TIMEOUT);
        return STATUS_DEVICE_BUSY;
    }
    return STATUS_SUCCESS;
}

VOID UkeWpssWifiUnlock(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    if (ctx != NULL && ctx->Lock != NULL) {
        WdfWaitLockRelease(ctx->Lock);
    }
}

UKE_WMI_CTX *UkeWpssWifiGetWmiCtx(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    return (ctx != NULL) ? ctx->WmiCtx : NULL;
}

UKE_DP_STATE *UkeWpssWifiGetDpState(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    return (ctx != NULL) ? ctx->DpState : NULL;
}

/* WMI and DP are replaced or freed under ctx->Lock during boot/teardown. */
static BOOLEAN UkeWpssStackReadyLocked(_In_ PUKE_WPSS_CTX ctx)
{
    return (InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L) == 0L &&
            ctx->WmiCtx != NULL && ctx->DpState != NULL &&
            ctx->WmiCtx->WmiReadyReceived != 0U &&
            ctx->WmiCtx->FwReadyStatus == 0U &&
            ctx->WmiCtx->VdevCreated != 0U &&
            ctx->DpState->HttAttached != 0U &&
            ctx->DpState->TxPoolsReady != 0U) ? TRUE : FALSE;
}

BOOLEAN UkeWpssWifiIsStackReady(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    BOOLEAN ready;
    if (ctx == NULL || ctx->Lock == NULL ||
        UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS) != STATUS_SUCCESS) {
        return FALSE;
    }
    ready = UkeWpssStackReadyLocked(ctx);
    WdfWaitLockRelease(ctx->Lock);
    return ready;
}

BOOLEAN UkeWpssWifiIsShutdownInProgress(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    if (ctx == NULL) {
        return FALSE;
    }
    return (InterlockedCompareExchange(&ctx->ShutdownInProgress, 0L, 0L) != 0L) ? TRUE : FALSE;
}

VOID UkeWpssWifiGetPermanentMac(_In_ WDFDEVICE Device, _Out_writes_bytes_(6) UINT8 OutMac[6])
{
    static const UINT8 kFallbackMac[6] = { 0x02U, 0x00U, 0x67U, 0x50U, 0x00U, 0x01U };
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UINT32 i;

    if (OutMac == NULL) {
        return;
    }
    RtlCopyMemory(OutMac, kFallbackMac, 6U);
    if (ctx == NULL || ctx->Lock == NULL ||
        UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS) != STATUS_SUCCESS) {
        return;
    }
    if (ctx->WmiCtx != NULL && ctx->WmiCtx->WmiReadyReceived != 0U) {
        for (i = 0U; i < 6U; ++i) {
            if (ctx->WmiCtx->MacAddr[i] != 0U) {
                RtlCopyMemory(OutMac, ctx->WmiCtx->MacAddr, 6U);
                break;
            }
        }
    }
    WdfWaitLockRelease(ctx->Lock);
}

UINT64 UkeWpssWifiGetTimeUs(_In_ WDFDEVICE Device)
{
    UNREFERENCED_PARAMETER(Device);
    return UkeKernelGetTimeUs(NULL);
}

UINT32 UkeWpssWifiPollOnce(_In_ WDFDEVICE Device, _Out_ BOOLEAN *TxOutstanding)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UINT32 work = 0U;
    UINT32 i;
    NTSTATUS lockStatus;
    UINT64 iterationDeadline;

    *TxOutstanding = FALSE;
    if (ctx == NULL) {
        return 0U;
    }

    /* ShutdownInProgress/StackInvalid are re-checked while ctx->Lock is held. */
    lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (lockStatus != STATUS_SUCCESS) {
        /* The poll thread must never block on a wedged control lock: skip this
         * iteration and let the next timer tick retry. STATUS_TIMEOUT (0x102)
         * is success-severity but means the lock was NOT acquired, so this
         * comparison must be against STATUS_SUCCESS exactly. */
        if (InterlockedIncrement(&ctx->PollLockTimeouts) == 1L) {
            UkeWpssWifiWriteDiag(L"WifiPollLockTo", 1U);
            UkeWpssWifiWriteDiag(L"DiagStep", UKE_WPSS_DIAG_STEP_POLL_LOCK_TIMEOUT);
        }
        return 0U;
    }
    InterlockedExchange(&ctx->PollLockTimeouts, 0L);
    if (!UkeWpssStackReadyLocked(ctx)) {
        WdfWaitLockRelease(ctx->Lock);
        return 0U;
    }

    /* Bound one iteration: 16 WMI pumps are individually non-blocking, but a
     * pathological CE/DP state must never keep the poll thread inside one
     * iteration beyond this budget. Removing is checked between work items so
     * a stop request is honoured promptly. */
    iterationDeadline = (UINT64)KeQueryInterruptTime()
        + ((UINT64)UKE_WPSS_POLL_ITERATION_BUDGET_MS * 10000ULL);
    if (ctx->WmiCtx != NULL && ctx->WmiCtx->WmiReadyReceived != 0U && ctx->CeState.Initialized != 0U) {
        for (i = 0U; i < 16U; ++i) {
            if (UkeWpssWifiPollAbortRequested(Device) ||
                (UINT64)KeQueryInterruptTime() >= iterationDeadline) {
                break;
            }
            if (UkeWmiPumpRxOnce(ctx->WmiCtx) != UKE_CE_OK) {
                break;
            }
            work++;
        }
    }
    if (!UkeWpssWifiPollAbortRequested(Device) &&
        ctx->DpState != NULL && ctx->DpState->HttAttached != 0U) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
        work += UkeDpPollAndReplenish(ctx->DpState);
        *TxOutstanding = ctx->DpState->TxOutstanding != 0U || ctx->DpState->MgmtTxOutstanding != 0U;
        KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
    }
    WdfWaitLockRelease(ctx->Lock);
    return work;
}

BOOLEAN UkeWpssWifiNeedsPollRetry(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    return ctx == NULL || ctx->IpccInterrupt == NULL ||
           !ctx->CeControlInterrupt || !ctx->WdogInterrupt ||
           InterlockedCompareExchange(&ctx->PollLockTimeouts, 0, 0) != 0;
}

NTSTATUS UkeWpssWifiTransmitEthFrame(
    _In_ WDFDEVICE Device,
    _In_reads_bytes_(FrameLen) const UINT8 *EthFrame,
    _In_ UINT32 FrameLen,
    _In_reads_bytes_(6) const UINT8 PeerBssid[6],
    _In_ UINT8 VdevId,
    _In_ UINT8 EncryptType,
    _In_ UINT8 Tid,
    _Out_opt_ UINT32 *OutTxCookie
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    KIRQL oldIrql;
    UINT32 dpRc;
    UKE_DP_PEER_ENTRY peer;
    UINT16 astIdx = 0U;
    UINT8 cacheSetNum = 0U;
    UINT8 searchType = UKE_DP_TX_SEARCH_NORMAL;

    if (OutTxCookie != NULL) {
        *OutTxCookie = 0U;
    }
    if (ctx == NULL || EthFrame == NULL || FrameLen < 14U) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
    if (ctx->DpState == NULL || ctx->DpState->HttAttached == 0U || ctx->DpState->TxPoolsReady == 0U) {
        KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
        return STATUS_DEVICE_NOT_READY;
    }

    /*
     * Verified verbatim from stock qca_cld3_qca6750.ko dp_soc_init (0x39a4a8),
     * dp_tx_vdev_attach (0x4de0c..0x4de20), dp_rx_peer_map_handler (0x208b8..0x208bc),
     * and dp_tx_hw_enqueue_li (0x395218..0x395330):
     *   - STA uses search_type = 0 (HAL_TX_ADDR_SEARCH_DEFAULT, soc[0x3821] == 0)
     *   - hal_desc_addr_search_flags = 2 (AddrxEn=0, AddryEn=1)
     *   - search_index = vdev->bss_ast_idx (peer.AstIdx), cache_set_num = peer.AstHash & 0xF
     * Using SEARCH_INDEX (1) with AddryEn=1 caused QCA6750 TCL to compare SA against
     * AST[peer.AstIdx] (AP BSSID) -> MEC_NOTIFY (0xA03) on every post-key frame!
     */
    if (PeerBssid != NULL && UkeDpLookupPeerByMac(ctx->DpState, PeerBssid, &peer) != 0) {
        searchType  = UKE_DP_TX_SEARCH_NORMAL;
        astIdx      = peer.AstIdx;
        cacheSetNum = (UINT8)(peer.AstHash & 0x0FU);
    }

    dpRc = UkeDpTransmitEthFrameEx(
        ctx->DpState,
        VdevId,
        EthFrame,
        FrameLen,
        EncryptType,
        searchType,
        astIdx,
        cacheSetNum,
        Tid,
        OutTxCookie
    );
    KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);

    if (dpRc == UKE_DP_OK || dpRc == UKE_DP_ERR_TX_RING_FULL || dpRc == UKE_DP_ERR_NO_TX_SLOTS) {
        UkeWifiSignalPoll(Device);
    }
    if (dpRc == UKE_DP_OK) {
        return STATUS_SUCCESS;
    }
    if (dpRc == UKE_DP_ERR_TX_RING_FULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_UNSUCCESSFUL;
}

VOID UkeWpssWifiWriteDiag(_In_ PCWSTR Name, _In_ ULONG Value)
{
    UKE_WPSS_DIAG_DWORD d;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Name == NULL) {
        return;
    }
    d.Name  = Name;
    d.Value = Value;
    UkeWpssWriteDiagDwords(&d, 1U);
}

BOOLEAN UkeWpssWifiIsWdogFired(_In_ WDFDEVICE Device)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    if (ctx == NULL) {
        return FALSE;
    }
    return (InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L) != 0L) ? TRUE : FALSE;
}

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
)
{
    PUKE_WPSS_CTX ctx = UkeWpssGetCtx(Device);
    UINT32 wdogCnt;
    UKE_DP_RING_DIAG rdiag;
    UINT32 peerMap = 0U, rxDeliv = 0U, rxDrop = 0U;
    UINT32 txSub = 0U, txComp = 0U;
    NTSTATUS lockStatus;

    UNREFERENCED_PARAMETER(Tag);
    UNREFERENCED_PARAMETER(Param1);
    UNREFERENCED_PARAMETER(Param2);
    UNREFERENCED_PARAMETER(CmdHist);
    UNREFERENCED_PARAMETER(CmdHistCount);

    if (ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(&rdiag, sizeof(rdiag));
    wdogCnt = (UINT32)InterlockedCompareExchange(&ctx->WdogIrqCount, 0L, 0L);

    lockStatus = UkeWpssAcquireLockChecked(ctx, UKE_WPSS_LOCK_TIMEOUT_MS);
    if (lockStatus != STATUS_SUCCESS) {
        const UKE_WPSS_DIAG_DWORD toEntries[] = {
            { L"WifiDiagLockTo", 1U },
            { L"DiagStep", UKE_WPSS_DIAG_STEP_DIAG_LOCK_TIMEOUT }
        };
        UkeWpssWriteDiagDwords(toEntries, ARRAYSIZE(toEntries));
        return STATUS_DEVICE_BUSY;
    }
    if (ctx->DpState != NULL) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->DpTxLock, &oldIrql);
        UkeDpReadRingDiag(ctx->DpState, &rdiag);
        peerMap = ctx->DpState->PeerMapCount;
        rxDeliv = ctx->DpState->RxDeliveredCount;
        rxDrop  = ctx->DpState->RxDroppedErrCount;
        txSub   = ctx->DpState->TxSubmittedCount;
        txComp  = ctx->DpState->TxCompletedCount;
        KeReleaseSpinLock(&ctx->DpTxLock, oldIrql);
    }
    WdfWaitLockRelease(ctx->Lock);

    /* Batch-mirror key counters to volatile Parameters\Diag in a single registry open/close.
     * Raw kernel ZwCreateFile text dumps are disabled (S3), so skip dead string formatting. */
    {
        const UKE_WPSS_DIAG_DWORD diagEntries[] = {
            { L"WifiWdogIrq",     wdogCnt },
            { L"WifiPeerMap",     peerMap },
            { L"WifiReoDrn",      rdiag.ReoDrainedCount },
            { L"WifiWbmDrn",      rdiag.WbmRelDrainedCount },
            { L"WifiTxSub",       txSub },
            { L"WifiTxComp",      txComp },
            { L"WifiRxDeliv",     rxDeliv },
            { L"WifiRxDrop",      rxDrop },
            { L"WifiTxOk",        TxOk },
            { L"WifiTxDrop",      TxDrop },
            { L"WifiRxQueued",    RxQueued },
            { L"WifiRxDelivered", RxDelivered },
            { L"WifiQueueFlags",  QueueFlags }
        };
        UkeWpssWriteDiagDwords(diagEntries, ARRAYSIZE(diagEntries));
    }
    return STATUS_SUCCESS;
}

static VOID UkeWpssEvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeWpssTrace);
}

NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeWpssTrace);
    WDF_DRIVER_CONFIG_INIT(&config, UkeWpssEvtDeviceAdd);
    config.EvtDriverUnload = UkeWpssEvtDriverUnload;
    status = WdfDriverCreate(
        DriverObject,
        RegistryPath,
        WDF_NO_OBJECT_ATTRIBUTES,
        &config,
        WDF_NO_HANDLE
    );
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeWpssTrace);
    }
    return status;
}
