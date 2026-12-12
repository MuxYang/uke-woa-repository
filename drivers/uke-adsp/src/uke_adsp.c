// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntifs.h>
#include <wdf.h>
#include <wdmsec.h>
#pragma warning(pop)

#include "../../common/include/uke/ipcc_lpass.h"
#include "uke_adsp_proto.h"
#include "uke_adsp_idle.h"
#include "uke_adsp_fastrpc.h"
#include "uke_adsp_recovery.h"
#include "uke_wpss_hw.h"
#include "uke_wpss_power.h"
#include "uke_wpss_smmu.h"
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeAdspTrace, "UkeWoA.Adsp", UKE_ETW_GUID_ADSP);

/* {554B4502-4144-5350-0000-000000000009} */
static const GUID GUID_UKE_ARB_CLIENT_ADSP = {
    0x554B4502U, 0x4144U, 0x5350U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x09U }
};

#define UKE_ADSP_POOL_TAG           'psDA'
#define UKE_ADSP_FW_DIR_W           L"\\SystemRoot\\System32\\drivers\\uke_adsp\\"
#define UKE_ADSP_APM_SRC_PORT       0x2000U
#define UKE_ADSP_RX_RING_DEPTH      32U
#define UKE_ADSP_QRTR_RING_DEPTH    64U
#define UKE_ADSP_MAX_IOCTL_TMO_MS   30000U

#define UKE_FASTRPC_APPS_SMMU_PHYS  0x15000000ULL
#define UKE_FASTRPC_SMMU_SMR_VAL0   0x80801004U /* VALID=1 | MASK=0x0080 | SID=0x1004 (cb11 sensorspd) */
#define UKE_FASTRPC_SMMU_SMR_VAL1   0x80201044U /* VALID=1 | MASK=0x0020 | SID=0x1044 (cb11 sensorspd) */
#define UKE_FASTRPC_SMMU_SID_PREFIX (4ULL << 32)
#define UKE_FASTRPC_IOVA_BASE       0x10000000ULL
#define UKE_FASTRPC_SMMU_PT_BYTES   (16U * UKE_SMMU_PAGE_SIZE)

extern VOID UkeArmSmcccSmc(
    UINT64 X0,
    UINT64 X1,
    UINT64 X2,
    UINT64 X3,
    UINT64 X4,
    UINT64 X5,
    UKE_SMC_RESULT *Out
);

extern VOID UkeArmDcCivacRange(
    PVOID Va,
    SIZE_T Len
);

typedef struct _UKE_ADSP_RX_SLOT {
    UINT32 ChannelIdx;
    UINT32 Length;
    UINT8  Data[UKE_ADSP_MAX_IOCTL_PAYLOAD];
} UKE_ADSP_RX_SLOT;

typedef struct _UKE_ADSP_QRTR_RX_SLOT {
    UINT32 LocalPort;
    UINT32 RemoteNode;
    UINT32 RemotePort;
    UINT32 Length;
    UINT8  Data[UKE_ADSP_MAX_IOCTL_PAYLOAD];
} UKE_ADSP_QRTR_RX_SLOT;

typedef struct _UKE_ADSP_FILE_CTX {
    UINT32  ClientHandleId;
    UINT32  AttachedPdMask;
    UINT32  AttachedClientId;
    BOOLEAN FastRpcAttached;
} UKE_ADSP_FILE_CTX, *PUKE_ADSP_FILE_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_ADSP_FILE_CTX, UkeAdspGetFileCtx);

typedef struct _UKE_ADSP_CTX {
    WDFDEVICE        Device;
    WDFWAITLOCK      GlinkLock;
    WDFWAITLOCK      FastRpcLock;
    EX_RUNDOWN_REF   FastRpcRundown;
    BOOLEAN          FastRpcDrained;
    UKE_FASTRPC_SLOT FastRpcSlots[UKE_FASTRPC_SLOT_COUNT];
    UKE_FASTRPC_ALLOC_STATS FastRpcStats;
    UKE_ADSP_RECOVERY_CTX   Recovery;
    volatile LONG    NextClientHandleId;
    KEVENT           FastRpcDone[UKE_FASTRPC_SLOT_COUNT];
    UINT32           FastRpcListenerMask; /* sent next2 requests with a live caller, under RingLock */
    UINT32           FastRpcListenerTid;
    UINT32           FastRpcPeerTraceCount;
    UINT32           FastRpcRxCount, FastRpcRxUnmatched;
    UINT64           FastRpcLastRxCtx;
    UINT32           FastRpcLastRxLen, FastRpcLastRxFlags;
    volatile LONG    FastRpcSawListener;
    volatile LONG    FastRpcSawPeer;
    KSPIN_LOCK       RingLock;
    KEVENT           GlinkRxEvent[UKE_ADSP_MAX_CHANNELS];
    KEVENT           QrtrRxEvent;
    KEVENT           SscRxEvent;
    KEVENT           TftpRxEvent;
    KEVENT           StopEvent;
    KEVENT           FatalEvent;
    KEVENT           WakeEvent;
    PVOID            DisplayRegistration;
    volatile LONG    DisplayOff;
    PCALLBACK_OBJECT PmicNotification;
    volatile LONG    IpccProvider;
    volatile LONG    IpccWakeCount;
    volatile LONG    IpccActiveCalls;
    PKTHREAD         WorkerThread;
    volatile LONG    Stopping;

    /* Mapped hardware windows */
    volatile UINT8  *SmemBase;
    volatile UINT8  *TcsrBase;
    volatile UINT8  *QmpBase;
    volatile UINT8  *RscBase;
    volatile UINT8  *CmdDbBase;
    volatile UINT8  *IpccBase;

    /* Power / RPMh / AOSS QMP */
    UKE_POWER_CTX    PwrCtx;
    UINT32           LcxAddr;
    UINT32           LcxTurboHlvl;
    UINT32           LmxAddr;
    UINT32           LmxTurboHlvl;
    UINT32           XoAddr;
    UINT32           XoOnHlvl;
    UINT32           ProxyVoted;
    UINT32           LoadStateOn;

    /* Protocol contexts */
    UKE_ADSP_SMP2P_CTX Smp2p;
    UKE_ADSP_GLINK_CTX Glink;
    UKE_ADSP_QRTR_CTX  Qrtr;
    UINT32             GlinkStarted;

    /* Local GLINK intent pools */
    UINT8           *PoolIpcrtr;
    UINT8           *PoolAdspApps;
    UINT8           *PoolPmicRtr;
    UINT8           *PoolFastRpc;

    /* Queued RX rings for IOCTL clients (per-channel GLINK isolation + QRTR) */
    UKE_ADSP_RX_SLOT      *GlinkRing;
    UINT32                 GlinkRingHead[UKE_ADSP_MAX_CHANNELS];
    UINT32                 GlinkRingCount[UKE_ADSP_MAX_CHANNELS];
    UKE_ADSP_QRTR_RX_SLOT *QrtrRing;
    UINT32                 QrtrRingHead;
    UINT32                 QrtrRingCount;

    /* APM SPF probe state */
    UINT32           ApmQuerySent;
    UINT32           ApmToken;
    UINT32           ApmRetries;
    ULONGLONG        ApmLastQueryTickMs;
    UINT32           ApmSpfReady;
    UINT32           ApmSpfStatus;

    /* FastRPC cb11 SMMU + contiguous DMA transport */
    UKE_ARB_CLIENT_SESSION Arb;
    UKE_ARB_SMMU_HANDLE    FastRpcSmmuHandle;
    UINT32           FastRpcSmmuOk;
    UINT32           FastRpcSmrIdx0;
    UINT32           FastRpcSmrIdx1;
    UINT32           FastRpcCbIdx;
    UINT32           FastRpcNumSmrg;
    UINT32           FastRpcNumCb;
    UINT32           FastRpcSeq;
    volatile LONG    FastRpcInvokes;
    volatile UINT8  *FastRpcSmmuGrBase;
    volatile UINT8  *FastRpcSmmuCbBase;
    UINT8           *FastRpcSmmuPtVa;
    PHYSICAL_ADDRESS FastRpcSmmuPtPa;
    UINT8           *FastRpcDmaVa;
    PHYSICAL_ADDRESS FastRpcDmaPa;

    /* Telemetry / Status */
    UINT32           Stage;
    UINT32           LastError;
    INT64            LastSmcR0;
    UINT64           LastSmcR1;
    UINT32           SlaveKernelVal;
    UINT32           HandoverDone;
    UINT32           BootTimeMs;
    UINT32           AlreadyRunning;
    UINT32           UserPdFatalSeen;
    UINT32           LastFlushedStage;
    UINT32           LastFlushedUpMask;
    UINT32           LastFlushedSvcCnt;
    UINT32           LastFlushedApm;
    UINT32           LastFlushedUserPdFatal;
    char             CrashReason[96];
} UKE_ADSP_CTX, *PUKE_ADSP_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_ADSP_CTX, UkeAdspGetCtx);

static WCHAR g_UkeAdspSvcPathBuf[260];
static UNICODE_STRING g_UkeAdspSvcPath = { 0, 0, NULL };
static const PCWSTR g_FastRpcPeerTraces[] = { L"AdspFastRpcPeerTrace1", L"AdspFastRpcPeerTrace2",
    L"AdspFastRpcPeerTrace3", L"AdspFastRpcPeerTrace4" };

static VOID UkeAdspSleepMs(_In_ ULONG Ms)
{
    LARGE_INTEGER li;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        KeStallExecutionProcessor(Ms * 1000U);
        return;
    }
    li.QuadPart = -((LONGLONG)Ms * 10000LL);
    (void)KeDelayExecutionThread(KernelMode, FALSE, &li);
}

static ULONGLONG UkeAdspNowMs(VOID)
{
    LARGE_INTEGER freq;
    LARGE_INTEGER cnt = KeQueryPerformanceCounter(&freq);
    if (freq.QuadPart <= 0) {
        return 0ULL;
    }
    return ((ULONGLONG)cnt.QuadPart * 1000ULL) / (ULONGLONG)freq.QuadPart;
}

static UINT64 UkeAdspGlinkNowMs(_In_opt_ void *UserCtx)
{
    UNREFERENCED_PARAMETER(UserCtx);
    return UkeAdspNowMs();
}

static BOOLEAN UkeAdspTransportRunning(_In_ PUKE_ADSP_CTX Ctx)
{
    return InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0 &&
        KeReadStateEvent(&Ctx->FatalEvent) == 0;
}

static VOID UkeAdspWaitTransport(_In_ PUKE_ADSP_CTX Ctx, _In_opt_ PKEVENT Completion, _In_ ULONG Ms)
{
    PVOID events[3] = { &Ctx->StopEvent, &Ctx->FatalEvent, Completion };
    LARGE_INTEGER timeout;

    timeout.QuadPart = -((LONGLONG)Ms * 10000LL);
    (void)KeWaitForMultipleObjects(Completion != NULL ? 3U : 2U, events, WaitAny,
                                   Executive, KernelMode, FALSE, &timeout, NULL);
}

typedef struct _UKE_ADSP_RX_WAIT {
    KEVENT Cancelled;
} UKE_ADSP_RX_WAIT, *PUKE_ADSP_RX_WAIT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_ADSP_RX_WAIT, UkeAdspGetRxWait);

static EVT_WDF_REQUEST_CANCEL UkeAdspCancelRxWait;
static VOID UkeAdspCancelRxWait(WDFREQUEST Request)
{
    WdfObjectReference(Request);
    KeSetEvent(&UkeAdspGetRxWait(Request)->Cancelled, IO_NO_INCREMENT, FALSE);
    WdfObjectDereference(Request);
}

static NTSTATUS UkeAdspMarkRxWait(WDFREQUEST Request, PUKE_ADSP_RX_WAIT *Wait)
{
    WDF_OBJECT_ATTRIBUTES attrs;
    NTSTATUS status;

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_ADSP_RX_WAIT);
    status = WdfObjectAllocateContext(Request, &attrs, (PVOID *)Wait);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    KeInitializeEvent(&(*Wait)->Cancelled, NotificationEvent, FALSE);
    return WdfRequestMarkCancelableEx(Request, UkeAdspCancelRxWait);
}

static NTSTATUS UkeAdspUnmarkRxWait(WDFREQUEST Request, PUKE_ADSP_RX_WAIT Wait, NTSTATUS Status)
{
    if (WdfRequestUnmarkCancelable(Request) == STATUS_CANCELLED) {
        (void)KeWaitForSingleObject(&Wait->Cancelled, Executive, KernelMode, FALSE, NULL);
        return STATUS_CANCELLED;
    }
    return Status;
}

static VOID UkeAdspWaitForRx(PUKE_ADSP_CTX Ctx, PKEVENT Ready, PUKE_ADSP_RX_WAIT Wait,
                            PLARGE_INTEGER Timeout)
{
    PVOID events[] = {&Ctx->StopEvent, &Ctx->FatalEvent, &Wait->Cancelled, Ready};
    KWAIT_BLOCK waitBlocks[ARRAYSIZE(events)];
    (void)KeWaitForMultipleObjects(ARRAYSIZE(events), events, WaitAny, Executive, KernelMode,
                                   FALSE, Timeout, waitBlocks);
}

static UINT64 UkeAdspNowUs(_In_opt_ void *UserCtx)
{
    LARGE_INTEGER freq;
    LARGE_INTEGER cnt = KeQueryPerformanceCounter(&freq);
    UNREFERENCED_PARAMETER(UserCtx);
    if (freq.QuadPart <= 0) {
        return 0ULL;
    }
    return ((UINT64)cnt.QuadPart * 1000000ULL) / (UINT64)freq.QuadPart;
}

static VOID UkeAdspDelayUs(_In_opt_ void *UserCtx, _In_ UINT32 Microseconds)
{
    UNREFERENCED_PARAMETER(UserCtx);
    if (Microseconds >= 1000U && KeGetCurrentIrql() == PASSIVE_LEVEL) {
        UkeAdspSleepMs(Microseconds / 1000U);
        Microseconds %= 1000U;
    }
    if (Microseconds > 0U) {
        KeStallExecutionProcessor(Microseconds);
    }
}

static VOID UkeAdspInitRegPath(_In_opt_ PUNICODE_STRING RegPath)
{
    ULONG chars;
    if (RegPath == NULL || RegPath->Buffer == NULL || RegPath->Length == 0U) {
        return;
    }
    chars = RegPath->Length / (ULONG)sizeof(WCHAR);
    if (chars == 0U || chars >= 259U) {
        return;
    }
    RtlCopyMemory(g_UkeAdspSvcPathBuf, RegPath->Buffer, chars * sizeof(WCHAR));
    g_UkeAdspSvcPathBuf[chars] = L'\0';
    g_UkeAdspSvcPath.Buffer = g_UkeAdspSvcPathBuf;
    g_UkeAdspSvcPath.Length = (USHORT)(chars * sizeof(WCHAR));
    g_UkeAdspSvcPath.MaximumLength = (USHORT)((chars + 1U) * sizeof(WCHAR));
}

static VOID UkeAdspWriteRegValue(_In_ PCWSTR Name, ULONG Type, _In_reads_bytes_(Bytes) PVOID Data, ULONG Bytes)
{
    OBJECT_ATTRIBUTES oaSvc, oaPrm;
    HANDLE hSvc = NULL, hPrm = NULL;
    UNICODE_STRING uPrm, uName;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeAdspSvcPath.Length == 0U) {
        return;
    }
    InitializeObjectAttributes(&oaSvc, &g_UkeAdspSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hSvc, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc))) {
        return;
    }
    RtlInitUnicodeString(&uPrm, L"Parameters");
    InitializeObjectAttributes(&oaPrm, &uPrm, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, hSvc, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hPrm, KEY_SET_VALUE, &oaPrm, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&uName, Name);
        (void)ZwSetValueKey(hPrm, &uName, 0, Type, Data, Bytes);
        ZwClose(hPrm);
    }
    ZwClose(hSvc);
}

static VOID UkeAdspWriteRegDword(_In_ PCWSTR Name, _In_ ULONG Val)
{
    UkeAdspWriteRegValue(Name, REG_DWORD, &Val, sizeof(Val));
}

static VOID UkeAdspWriteRegAnsi(_In_ PCWSTR Name, _In_ const char *Ascii)
{
    WCHAR wbuf[128];
    ULONG i = 0U;
    OBJECT_ATTRIBUTES oaSvc, oaPrm;
    HANDLE hSvc = NULL, hPrm = NULL;
    UNICODE_STRING uPrm, uName;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || g_UkeAdspSvcPath.Length == 0U || Ascii == NULL) {
        return;
    }
    while (i < 127U && Ascii[i] != '\0') {
        wbuf[i] = (WCHAR)(UCHAR)Ascii[i];
        i++;
    }
    wbuf[i] = L'\0';

    InitializeObjectAttributes(&oaSvc, &g_UkeAdspSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&hSvc, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc))) {
        return;
    }
    RtlInitUnicodeString(&uPrm, L"Parameters");
    InitializeObjectAttributes(&oaPrm, &uPrm, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, hSvc, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hPrm, KEY_SET_VALUE, &oaPrm, 0, NULL, REG_OPTION_NON_VOLATILE, NULL))) {
        RtlInitUnicodeString(&uName, Name);
        (void)ZwSetValueKey(hPrm, &uName, 0, REG_SZ, wbuf, (i + 1U) * (ULONG)sizeof(WCHAR));
        ZwClose(hPrm);
    }
    ZwClose(hSvc);
}

static VOID UkeAdspFlushTelemetry(_In_ PUKE_ADSP_CTX Ctx)
{
    UkeAdspWriteRegDword(L"AdspStage", Ctx->Stage);
    UkeAdspWriteRegDword(L"AdspLastError", Ctx->LastError);
    UkeAdspWriteRegDword(L"AdspLastSmcR0", (ULONG)Ctx->LastSmcR0);
    UkeAdspWriteRegDword(L"AdspLastSmcR1", (ULONG)Ctx->LastSmcR1);
    UkeAdspWriteRegDword(L"AdspSlaveKernel", Ctx->SlaveKernelVal);
    UkeAdspWriteRegDword(L"AdspHandoverDone", Ctx->HandoverDone);
    UkeAdspWriteRegDword(L"AdspBootTimeMs", Ctx->BootTimeMs);
    UkeAdspWriteRegDword(L"AdspAlreadyRunning", Ctx->AlreadyRunning);
    UkeAdspWriteRegDword(L"AdspUserPdFatal", Ctx->UserPdFatalSeen);
    UkeAdspWriteRegDword(L"AdspGlinkVerAgreed", Ctx->Glink.VersionAgreed);
    UkeAdspWriteRegDword(L"AdspGlinkRxMsgs", Ctx->Glink.RxMsgs);
    UkeAdspWriteRegDword(L"AdspGlinkTxMsgs", Ctx->Glink.TxMsgs);
    UkeAdspWriteRegDword(L"AdspChannelUpMask", UkeAdspGlinkGetUpMask(&Ctx->Glink));
    UkeAdspWriteRegDword(L"AdspApmSpfReady", Ctx->ApmSpfReady);
    UkeAdspWriteRegDword(L"AdspApmSpfStatus", Ctx->ApmSpfStatus);
    UkeAdspWriteRegDword(L"AdspQrtrHelloRx", Ctx->Qrtr.HelloReceived);
    UkeAdspWriteRegDword(L"AdspQrtrRemoteNode", Ctx->Qrtr.RemoteNode);
    UkeAdspWriteRegDword(L"AdspQrtrServlocReqs", Ctx->Qrtr.ServlocReqs);
    UkeAdspWriteRegDword(L"AdspQrtrServlocAns", Ctx->Qrtr.ServlocAnswers);
    UkeAdspWriteRegDword(L"AdspQrtrRemoteSvcs", Ctx->Qrtr.RemoteSvcCount);
    UkeAdspWriteRegDword(L"AdspUnknownOpens", Ctx->Glink.UnknownOpenCount);
    if (Ctx->CrashReason[0] != '\0') {
        UkeAdspWriteRegAnsi(L"AdspCrashReason", Ctx->CrashReason);
    }
    if (Ctx->Glink.UnknownNames[0] != '\0') {
        UkeAdspWriteRegAnsi(L"AdspUnknownNames", Ctx->Glink.UnknownNames);
    }
    Ctx->LastFlushedStage       = Ctx->Stage;
    Ctx->LastFlushedUpMask      = UkeAdspGlinkGetUpMask(&Ctx->Glink);
    Ctx->LastFlushedSvcCnt      = Ctx->Qrtr.RemoteSvcCount;
    Ctx->LastFlushedApm         = Ctx->ApmSpfReady;
    Ctx->LastFlushedUserPdFatal = Ctx->UserPdFatalSeen;
}

/* Called under GlinkLock. The caller publishes registry telemetry after releasing it. */
static BOOLEAN UkeAdspLatchFatalLocked(_Inout_ PUKE_ADSP_CTX Ctx, _In_ UINT32 SlaveVal)
{
    KIRQL irql;
    UINT32 i;
    char reasonBuf[sizeof(Ctx->CrashReason)] = { 0 };

    if (Ctx->Glink.Fatal != 0U || (SlaveVal & UKE_ADSP_SMP2P_BIT_FATAL) == 0U) {
        return FALSE;
    }
    /*
     * On SM7675 handover boots, the ADSP Sensor Hub user PD (qsh_process /
     * sns_registry) can assert SMP2P FATAL (e.g. slaveVal=0x107) while the
     * ADSP root kernel, AudioReach APM SPF, and PMIC GLINK remain alive
     * (SMP2P READY still set). Preserve GLINK channels so Audio and Battery
     * are not taken down by a Sensor user-PD fault.
     */
    (void)UkeAdspReadCrashReason(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN, reasonBuf, sizeof(reasonBuf));
    if (UkeAdspIsNonFatalUserPdCrash(SlaveVal, reasonBuf) != 0U) {
        Ctx->SlaveKernelVal = SlaveVal;
        Ctx->UserPdFatalSeen = 1U;
        RtlCopyMemory(Ctx->CrashReason, reasonBuf, sizeof(Ctx->CrashReason));
        return FALSE;
    }
    if (UkeAdspGlinkObserveFatal(&Ctx->Glink, SlaveVal) == 0U) {
        return FALSE;
    }
    Ctx->SlaveKernelVal = SlaveVal;
    Ctx->LastError = 0x4001U;
    if (reasonBuf[0] != '\0') {
        RtlCopyMemory(Ctx->CrashReason, reasonBuf, sizeof(Ctx->CrashReason));
    } else {
        static const char reason[] = "ADSP signaled SMP2P FATAL without a crash reason";
        RtlCopyMemory(Ctx->CrashReason, reason, sizeof(reason));
    }
    Ctx->GlinkStarted = 0U;
    Ctx->ApmSpfReady = 0U;

    KeAcquireSpinLock(&Ctx->RingLock, &irql);
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        Ctx->GlinkRingHead[i] = 0U;
        Ctx->GlinkRingCount[i] = 0U;
    }
    Ctx->QrtrRingHead = 0U;
    Ctx->QrtrRingCount = 0U;
    /* Submitted DMA remains reserved until completion or verified isolation. */
    UkeAdspRecoveryOnGlinkDisconnect(&Ctx->Recovery, 0U);
    KeReleaseSpinLock(&Ctx->RingLock, irql);
    KeSetEvent(&Ctx->FatalEvent, IO_NO_INCREMENT, FALSE);
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        KeSetEvent(&Ctx->GlinkRxEvent[i], IO_NO_INCREMENT, FALSE);
    }
    for (i = 0U; i < UKE_FASTRPC_SLOT_COUNT; ++i) {
        KeSetEvent(&Ctx->FastRpcDone[i], IO_NO_INCREMENT, FALSE);
    }
    KeSetEvent(&Ctx->QrtrRxEvent, IO_NO_INCREMENT, FALSE);
    return TRUE;
}

/* =========================================================================
 * TZ PAS SMC64 Helper (with -12 EBUSY retry 21 x 30 ms)
 * ========================================================================= */

static UINT32 UkeAdspSmcPas(
    _In_ PUKE_ADSP_CTX Ctx,
    _In_ UINT32 CmdId,
    _In_ UINT64 ParamId,
    _In_ UINT64 Arg0,
    _In_ UINT64 Arg1,
    _In_ UINT64 Arg2
)
{
    UINT64 fn64 = UkeSmcMakeFnId64(UKE_SCM_SVC_PIL, CmdId);
    UKE_SMC_RESULT res;
    UINT32 attempt;

    for (attempt = 0U; attempt <= 21U; ++attempt) {
        RtlZeroMemory(&res, sizeof(res));
        res.R0 = UKE_SMC_NOT_SUPPORTED;
        UkeArmSmcccSmc(fn64, ParamId, Arg0, Arg1, Arg2, 0ULL, &res);
        Ctx->LastSmcR0 = (INT64)res.R0;
        Ctx->LastSmcR1 = res.R1;
        if ((INT64)res.R0 != -12LL) {
            return (res.R0 == 0ULL && res.R1 == 0ULL) ? UKE_ADSP_OK : (UINT32)(0x8000U + CmdId);
        }
        if (attempt < 21U) {
            UkeAdspSleepMs(30U);
        }
    }
    return 0x80FFU;
}

/* =========================================================================
 * Firmware File Reader (\SystemRoot\System32\drivers\uke_adsp\<name>)
 * ========================================================================= */

static NTSTATUS UkeAdspReadFileAlloc(
    _In_ PCWSTR FileName,
    _Outptr_result_bytebuffer_(*OutBytes) UINT8 **OutBuf,
    _Out_ UINT32 *OutBytes
)
{
    WCHAR fullPath[256];
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    HANDLE hFile = NULL;
    UINT8 *buf = NULL;
    ULONG size;
    NTSTATUS st;
    ULONG dirLen = 0U, fnLen = 0U;

    *OutBuf = NULL;
    *OutBytes = 0U;

    while (UKE_ADSP_FW_DIR_W[dirLen] != L'\0') { dirLen++; }
    while (FileName[fnLen] != L'\0') { fnLen++; }
    if ((dirLen + fnLen + 1U) > 255U) {
        return STATUS_NAME_TOO_LONG;
    }
    RtlCopyMemory(fullPath, UKE_ADSP_FW_DIR_W, dirLen * sizeof(WCHAR));
    RtlCopyMemory(fullPath + dirLen, FileName, (fnLen + 1U) * sizeof(WCHAR));
    RtlInitUnicodeString(&uPath, fullPath);

    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = ZwQueryInformationFile(hFile, &iosb, &fsi, sizeof(fsi), FileStandardInformation);
    if (!NT_SUCCESS(st) || fsi.EndOfFile.QuadPart <= 0 || fsi.EndOfFile.QuadPart > (16LL * 1024LL * 1024LL)) {
        ZwClose(hFile);
        return NT_SUCCESS(st) ? STATUS_FILE_INVALID : st;
    }

    size = (ULONG)fsi.EndOfFile.QuadPart;
    buf = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, size, UKE_ADSP_POOL_TAG);
    if (buf == NULL) {
        ZwClose(hFile);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, buf, size, NULL, NULL);
    ZwClose(hFile);
    if (!NT_SUCCESS(st) || iosb.Information != size) {
        ExFreePoolWithTag(buf, UKE_ADSP_POOL_TAG);
        return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
    }

    *OutBuf = buf;
    *OutBytes = size;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeAdspLoadSegFileToMmio(
    _In_ PCWSTR Prefix,
    _In_ UINT32 SegIndex,
    _In_ volatile UINT8 *DstMmio,
    _In_ UINT32 ExpectedBytes,
    _In_ UINT8 *BounceBuf,
    _In_ UINT32 BounceCap
)
{
    WCHAR fullPath[256];
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    ULONG pos = 0U, i = 0U;
    UINT32 done = 0U;
    NTSTATUS st;

    while (UKE_ADSP_FW_DIR_W[pos] != L'\0') { fullPath[pos] = UKE_ADSP_FW_DIR_W[pos]; pos++; }
    while (Prefix[i] != L'\0' && pos < 245U) { fullPath[pos++] = Prefix[i++]; }
    fullPath[pos++] = L'.';
    fullPath[pos++] = L'b';
    fullPath[pos++] = (WCHAR)(L'0' + ((SegIndex / 10U) % 10U));
    fullPath[pos++] = (WCHAR)(L'0' + (SegIndex % 10U));
    fullPath[pos]   = L'\0';

    RtlInitUnicodeString(&uPath, fullPath);
    InitializeObjectAttributes(&oa, &uPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    st = ZwCreateFile(&hFile, FILE_GENERIC_READ, &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                      FILE_SHARE_READ, FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    while (done < ExpectedBytes) {
        UINT32 chunk = ((ExpectedBytes - done) > BounceCap) ? BounceCap : (ExpectedBytes - done);
        st = ZwReadFile(hFile, NULL, NULL, NULL, &iosb, BounceBuf, chunk, NULL, NULL);
        if (!NT_SUCCESS(st) || iosb.Information != chunk) {
            ZwClose(hFile);
            return NT_SUCCESS(st) ? STATUS_END_OF_FILE : st;
        }
        RtlCopyMemory((void *)(DstMmio + done), BounceBuf, chunk);
        done += chunk;
    }

    ZwClose(hFile);
    return STATUS_SUCCESS;
}

/* Authenticate & load one PIL image (adsp_dtb PAS=36 or adsp PAS=1) */
static UINT32 UkeAdspLoadAndAuthImage(
    _In_ PUKE_ADSP_CTX Ctx,
    _In_ PCWSTR Prefix,
    _In_ PCWSTR MdtFile,
    _In_ UINT32 PasId,
    _In_ UINT64 CarveoutBase,
    _In_ UINT32 CarveoutSize
)
{
    UINT8 *mdtBuf = NULL;
    UINT32 mdtLen = 0U;
    UKE_ADSP_ELF_PLAN plan;
    PVOID metaVa = NULL;
    UINT64 metaPa = 0ULL;
    UINT32 metaAllocSz = 0U;
    volatile UINT8 *ramVa = NULL;
    UINT8 *bounce = NULL;
    PHYSICAL_ADDRESS lowAddr, highAddr, alignAddr, carvePa;
    UINT32 err = UKE_ADSP_OK;
    UINT32 i;
    NTSTATUS st;
    BOOLEAN pasInitDone = FALSE;

    st = UkeAdspReadFileAlloc(MdtFile, &mdtBuf, &mdtLen);
    if (!NT_SUCCESS(st)) {
        return 0x1000U + PasId;
    }

    err = UkeAdspParseMdt(mdtBuf, mdtLen, CarveoutBase, CarveoutSize, &plan);
    if (err != UKE_ADSP_OK) {
        ExFreePoolWithTag(mdtBuf, UKE_ADSP_POOL_TAG);
        return 0x1100U + err;
    }

    /* Page-aligned physically contiguous cached metadata buffer (< 4 GiB), cleaned to PoC before SMC */
    metaAllocSz = (mdtLen + 0xFFFU) & ~0xFFFU;
    lowAddr.QuadPart   = 0LL;
    highAddr.QuadPart  = 0xFFFFFFFFLL;
    alignAddr.QuadPart = 0LL;
    metaVa = MmAllocateContiguousMemorySpecifyCache(metaAllocSz, lowAddr, highAddr, alignAddr, MmCached);
    if (metaVa == NULL) {
        ExFreePoolWithTag(mdtBuf, UKE_ADSP_POOL_TAG);
        return 0x1200U;
    }
    RtlZeroMemory(metaVa, metaAllocSz);
    RtlCopyMemory(metaVa, mdtBuf, mdtLen);
    ExFreePoolWithTag(mdtBuf, UKE_ADSP_POOL_TAG);
    mdtBuf = NULL;

    UkeArmDcCivacRange(metaVa, metaAllocSz);
    KeMemoryBarrier();
    metaPa = (UINT64)MmGetPhysicalAddress(metaVa).QuadPart;
    if (metaPa == 0ULL || (metaPa & 0xFFFULL) != 0ULL) {
        MmFreeContiguousMemorySpecifyCache(metaVa, metaAllocSz, MmCached);
        return 0x1201U;
    }

    /* 1. PAS_INIT_IMAGE(pasId, metaPa) */
    err = UkeAdspSmcPas(Ctx, UKE_SCM_PIL_PAS_INIT_IMAGE,
                        UkeSmcMakeParamId(2U, UKE_SCM_ARG_VAL, UKE_SCM_ARG_RW, 0U, 0U),
                        (UINT64)PasId, metaPa, 0ULL);
    pasInitDone = TRUE;
    if (err != UKE_ADSP_OK) {
        goto fail_cleanup;
    }

    /* 2. PAS_MEM_SETUP(pasId, carveoutBase, CarveoutSize) with full DTS carveout span */
    err = UkeAdspSmcPas(Ctx, 0x02U /* PAS_MEM_SETUP */,
                        UkeSmcMakeParamId(3U, UKE_SCM_ARG_VAL, UKE_SCM_ARG_VAL, UKE_SCM_ARG_VAL, 0U),
                        (UINT64)PasId, CarveoutBase, (UINT64)CarveoutSize);
    if (err != UKE_ADSP_OK) {
        goto fail_cleanup;
    }

    /* 3. Map carveout MmCached (proven safe for RtlZeroMemory/DC ZVA on ARM64), clean+invalidate PoC & UNMAP BEFORE AUTH_AND_RESET */
    carvePa.QuadPart = (LONGLONG)CarveoutBase;
    ramVa = (volatile UINT8 *)MmMapIoSpace(carvePa, CarveoutSize, MmCached);
    if (ramVa == NULL) {
        err = 0x1300U;
        goto fail_cleanup;
    }

    bounce = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 256U * 1024U, UKE_ADSP_POOL_TAG);
    if (bounce == NULL) {
        MmUnmapIoSpace((PVOID)ramVa, CarveoutSize);
        err = 0x1301U;
        goto fail_cleanup;
    }

    RtlZeroMemory((PVOID)ramVa, CarveoutSize);
    for (i = 0U; i < plan.LoadableCount; ++i) {
        const UKE_ADSP_ELF_SEG *s = &plan.Segments[i];
        if (s->NeedsFile != 0U && s->Filesz > 0U) {
            st = UkeAdspLoadSegFileToMmio(Prefix, s->Index, ramVa + s->LoadOffset, s->Filesz, bounce, 256U * 1024U);
            if (!NT_SUCCESS(st)) {
                err = 0x1400U + s->Index;
                break;
            }
        }
    }
    ExFreePoolWithTag(bounce, UKE_ADSP_POOL_TAG);
    bounce = NULL;

    UkeArmDcCivacRange((PVOID)ramVa, CarveoutSize);
    KeMemoryBarrier();
    MmUnmapIoSpace((PVOID)ramVa, CarveoutSize);
    ramVa = NULL;

    if (err != UKE_ADSP_OK) {
        goto fail_cleanup;
    }

    /* 4. PAS_AUTH_AND_RESET(pasId) */
    err = UkeAdspSmcPas(Ctx, 0x05U /* PAS_AUTH_AND_RESET */,
                        UkeSmcMakeParamId(1U, UKE_SCM_ARG_VAL, 0U, 0U, 0U),
                        (UINT64)PasId, 0ULL, 0ULL);
    if (err != UKE_ADSP_OK) {
        goto fail_cleanup;
    }

    MmFreeContiguousMemorySpecifyCache(metaVa, metaAllocSz, MmCached);
    return UKE_ADSP_OK;

fail_cleanup:
    if (pasInitDone) {
        /* Per OEM contract: only free TZ metadata if PAS_SHUTDOWN succeeds */
        if (UkeAdspSmcPas(Ctx, 0x06U /* PAS_SHUTDOWN */,
                          UkeSmcMakeParamId(1U, UKE_SCM_ARG_VAL, 0U, 0U, 0U),
                          (UINT64)PasId, 0ULL, 0ULL) == UKE_ADSP_OK) {
            MmFreeContiguousMemorySpecifyCache(metaVa, metaAllocSz, MmCached);
        }
    } else if (metaVa != NULL) {
        MmFreeContiguousMemorySpecifyCache(metaVa, metaAllocSz, MmCached);
    }
    return err;
}

/* =========================================================================
 * GLINK & QRTR Callbacks
 * ========================================================================= */

static UINT32 UkeAdspClampTimeoutMs(_In_ UINT32 RequestedMs, _In_ UINT32 DefaultMs)
{
    UINT32 tmo = (RequestedMs != 0U) ? RequestedMs : DefaultMs;
    return (tmo > UKE_ADSP_MAX_IOCTL_TMO_MS) ? UKE_ADSP_MAX_IOCTL_TMO_MS : tmo;
}

static UINT32 UkeAdspQrtrTxCb(_In_opt_ void *UserCtx, _In_ const UINT8 *Wire, _In_ UINT32 WireLen)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)UserCtx;

    if (ctx == NULL || ctx->GlinkStarted == 0U || !UkeAdspTransportRunning(ctx)) {
        return UKE_ADSP_ERR_NOT_OPEN;
    }
    /* QRTR uses shared TX storage and can be called from RX under GlinkLock.
     * Retry user sends outside the callback so FastRPC can drain in between. */
    return UkeAdspGlinkTrySend(&ctx->Glink, UKE_ADSP_CH_IPCRTR, Wire, WireLen);
}

static PKEVENT UkeAdspQrtrEvent(PUKE_ADSP_CTX Ctx, UINT32 Port)
{
    if (Port == 0x3100U) { /* SensorsCx SSC client */
        return &Ctx->SscRxEvent;
    }
    if (UkeAdspIsTftpPort(Port)) { /* server and per-transfer ports */
        return &Ctx->TftpRxEvent;
    }
    return &Ctx->QrtrRxEvent;
}

static VOID UkeAdspOnQrtrData(
    _In_opt_ void *UserCtx,
    _In_ const UKE_ADSP_QRTR_HDR *Hdr,
    _In_ const UINT8 *Data,
    _In_ UINT32 Len
)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)UserCtx;
    KIRQL oldIrql;

    if (ctx == NULL || ctx->QrtrRing == NULL || Len == 0U || Len > UKE_ADSP_MAX_IOCTL_PAYLOAD) {
        return;
    }

    KeAcquireSpinLock(&ctx->RingLock, &oldIrql);
    if (ctx->QrtrRingCount >= UKE_ADSP_QRTR_RING_DEPTH) {
        /* Evict oldest packet so fresh responses are never dropped */
        ctx->QrtrRingHead = (ctx->QrtrRingHead + 1U) % UKE_ADSP_QRTR_RING_DEPTH;
        ctx->QrtrRingCount--;
    }
    {
        UINT32 tail = (ctx->QrtrRingHead + ctx->QrtrRingCount) % UKE_ADSP_QRTR_RING_DEPTH;
        UKE_ADSP_QRTR_RX_SLOT *s = &ctx->QrtrRing[tail];
        s->LocalPort  = Hdr->DstPort;
        s->RemoteNode = Hdr->SrcNode;
        s->RemotePort = Hdr->SrcPort;
        s->Length     = Len;
        RtlCopyMemory(s->Data, Data, Len);
        ctx->QrtrRingCount++;
    }
    KeReleaseSpinLock(&ctx->RingLock, oldIrql);
    KeSetEvent(UkeAdspQrtrEvent(ctx, Hdr->DstPort), IO_NO_INCREMENT, FALSE);
}

static VOID UkeAdspOnGlinkState(_In_opt_ void *ClientCtx, _In_ UINT32 ChIdx, _In_ UINT32 IsUp)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)ClientCtx;
    if (ctx == NULL) {
        return;
    }
    if (ChIdx == UKE_ADSP_CH_IPCRTR && IsUp != 0U) {
        UkeAdspQrtrInit(&ctx->Qrtr, UkeAdspQrtrTxCb, UkeAdspOnQrtrData, ctx);
        (void)UkeAdspQrtrStart(&ctx->Qrtr);
    }
    if (ChIdx == UKE_ADSP_CH_ADSP_APPS && IsUp != 0U) {
        ctx->ApmQuerySent = 0U;
        ctx->ApmRetries   = 0U;
    }
}

static VOID UkeAdspOnGlinkRx(_In_opt_ void *ClientCtx, _In_ UINT32 ChIdx, _In_ const UINT8 *Data, _In_ UINT32 Len)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)ClientCtx;
    KIRQL oldIrql;

    if (ctx == NULL || Len == 0U) {
        return;
    }

    if (ChIdx == UKE_ADSP_CH_IPCRTR) {
        (void)UkeAdspQrtrReceive(&ctx->Qrtr, Data, Len);
        return;
    }

    if (ChIdx == UKE_ADSP_CH_FASTRPC) {
        UKE_FASTRPC_SMQ_RSP rsp;
        int parsed = UkeFastRpcParseRsp(Data, Len, &rsp);
        int slot = -1;
        int wasAbandoned = 0;
        KeAcquireSpinLock(&ctx->RingLock, &oldIrql);
        ctx->FastRpcRxCount++;
        ctx->FastRpcLastRxLen = Len;
        ctx->FastRpcLastRxCtx = parsed ? rsp.Ctx : 0ULL;
        ctx->FastRpcLastRxFlags = parsed ? rsp.Flags : MAXULONG;
        if (parsed) {
            if (rsp.IsPdNotify != 0U) {
                UkeAdspRecoveryOnGlinkDisconnect(&ctx->Recovery, 1U);
            } else {
                slot = UkeFastRpcDeliverEx(ctx->FastRpcSlots, &rsp, ctx->Recovery.DspEpoch,
                                           &ctx->FastRpcStats, &wasAbandoned);
                if (slot >= 0) {
                    if (wasAbandoned != 0) {
                        UkeAdspRecoveryOnLateReplyReclaimed(&ctx->Recovery, ctx->FastRpcSlots, UkeAdspNowMs());
                    }
                    if (ctx->FastRpcSlots[slot].Done != 0U) {
                        KeSetEvent(&ctx->FastRpcDone[slot], IO_NO_INCREMENT, FALSE);
                    }
                }
            }
        }
        if (slot < 0) {
            ctx->FastRpcRxUnmatched++;
            ctx->Recovery.UnmatchedReplies++;
        }
        KeReleaseSpinLock(&ctx->RingLock, oldIrql);
        if (slot >= 0) return;
    }

    /* Check internal APM SPF probe response on adsp_apps */
    if (ChIdx == UKE_ADSP_CH_ADSP_APPS && Len >= UKE_GPR_HEADER_BYTES) {
        UKE_GPR_PACKET gpr;
        if (UkeGprDecode(Data, Len, &gpr) == UKE_ADSP_OK &&
            gpr.DstPort == UKE_ADSP_APM_SRC_PORT &&
            gpr.SrcDomain == UKE_GPR_DOMAIN_ADSP) {
            if (gpr.Opcode == UKE_GPR_OP_APM_SPF_STATE && gpr.PayloadBytes >= 4U) {
                UINT32 spfSt = ((UINT32)gpr.Payload[0]) | (((UINT32)gpr.Payload[1]) << 8U) |
                               (((UINT32)gpr.Payload[2]) << 16U) | (((UINT32)gpr.Payload[3]) << 24U);
                ctx->ApmSpfStatus = spfSt;
                if (spfSt == 1U) {
                    ctx->ApmSpfReady = 1U;
                    if (ctx->Stage < 12U) {
                        ctx->Stage = 12U;
                    }
                }
                return;
            }
        }
    }

    if (ctx->GlinkRing == NULL || ChIdx >= UKE_ADSP_MAX_CHANNELS || Len > UKE_ADSP_MAX_IOCTL_PAYLOAD) {
        return;
    }
    KeAcquireSpinLock(&ctx->RingLock, &oldIrql);
    if (ctx->GlinkRingCount[ChIdx] >= UKE_ADSP_RX_RING_DEPTH) {
        /* Evict oldest unread packet on this channel only; never starve other channels */
        ctx->GlinkRingHead[ChIdx] = (ctx->GlinkRingHead[ChIdx] + 1U) % UKE_ADSP_RX_RING_DEPTH;
        ctx->GlinkRingCount[ChIdx]--;
    }
    {
        UINT32 slot = (ctx->GlinkRingHead[ChIdx] + ctx->GlinkRingCount[ChIdx]) % UKE_ADSP_RX_RING_DEPTH;
        UKE_ADSP_RX_SLOT *s = &ctx->GlinkRing[(ChIdx * UKE_ADSP_RX_RING_DEPTH) + slot];
        s->ChannelIdx = ChIdx;
        s->Length     = Len;
        RtlCopyMemory(s->Data, Data, Len);
        ctx->GlinkRingCount[ChIdx]++;
    }
    KeReleaseSpinLock(&ctx->RingLock, oldIrql);
    KeSetEvent(&ctx->GlinkRxEvent[ChIdx], IO_NO_INCREMENT, FALSE);
    if (ChIdx == UKE_ADSP_CH_PMIC_RTR && ctx->PmicNotification != NULL) {
        UINT32 owner = UkeAdspPmicUnsolicited(Data, Len);
        if (owner != 0U) {
            ULONG cci = owner == UKE_ADSP_PMIC_UCSI_OWNER && Len >= 16U
                ? UkeAdspPmicReadLe32(Data + 12U) : 0U;
            ExNotifyCallback(ctx->PmicNotification, (PVOID)(ULONG_PTR)owner, (PVOID)(ULONG_PTR)cci);
        }
    }
}

/* =========================================================================
 * ADSP Bring-up & Background Service Thread
 * ========================================================================= */

static UINT32 UkeAdspResolveAndVoteRails(_In_ PUKE_ADSP_CTX Ctx)
{
    UKE_CMDDB_ENTRY ent;
    UINT32 err;

    if (UkeCmdDbLookup(Ctx->CmdDbBase, UKE_ADSP_CMDDB_SPAN, "lcx.lvl", &ent) != UKE_CMDDB_ERR_NONE || !ent.Found) {
        return 0x2001U;
    }
    if (UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_TURBO, &Ctx->LcxTurboHlvl) != UKE_PWR_OK) {
        return 0x2002U;
    }
    Ctx->LcxAddr = ent.Addr;

    if (UkeCmdDbLookup(Ctx->CmdDbBase, UKE_ADSP_CMDDB_SPAN, "lmx.lvl", &ent) != UKE_CMDDB_ERR_NONE || !ent.Found) {
        return 0x2003U;
    }
    if (UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_TURBO, &Ctx->LmxTurboHlvl) != UKE_PWR_OK) {
        return 0x2004U;
    }
    Ctx->LmxAddr = ent.Addr;

    if (UkeCmdDbLookup(Ctx->CmdDbBase, UKE_ADSP_CMDDB_SPAN, "xo.lvl", &ent) != UKE_CMDDB_ERR_NONE || !ent.Found) {
        return 0x2005U;
    }
    if (UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_XO_ON, &Ctx->XoOnHlvl) != UKE_PWR_OK) {
        return 0x2006U;
    }
    Ctx->XoAddr = ent.Addr;

    err = UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->XoAddr, Ctx->XoOnHlvl);
    if (err != UKE_PWR_OK) { return 0x2010U + err; }
    err = UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->LcxAddr, Ctx->LcxTurboHlvl);
    if (err != UKE_PWR_OK) { return 0x2020U + err; }
    err = UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->LmxAddr, Ctx->LmxTurboHlvl);
    if (err != UKE_PWR_OK) {
        (void)UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->LcxAddr, 0U);
        return 0x2030U + err;
    }
    Ctx->ProxyVoted = 1U;
    return UKE_ADSP_OK;
}

static VOID UkeAdspDropProxyRailsOnHandover(_In_ PUKE_ADSP_CTX Ctx)
{
    /*
     * Drop ONLY LPASS-dedicated lcx.lvl & lmx.lvl on handover.
     * NEVER zero shared xo.lvl because uke-wpss (Wi-Fi) and APPS share drv-2 xo.lvl!
     */
    if (Ctx->ProxyVoted == 0U) {
        return;
    }
    if (Ctx->LcxAddr != 0U) {
        (void)UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->LcxAddr, 0U);
    }
    if (Ctx->LmxAddr != 0U) {
        (void)UkePowerRscVoteArc(&Ctx->PwrCtx, Ctx->LmxAddr, 0U);
    }
    Ctx->ProxyVoted = 0U;
}

static VOID UkeAdspStartGlink(_In_ PUKE_ADSP_CTX Ctx)
{
    UKE_ADSP_PROTO_OPS pOps;
    UINT32 err;

    RtlZeroMemory(&pOps, sizeof(pOps));
    pOps.DelayUs = UkeAdspDelayUs;
    pOps.NowMs = UkeAdspGlinkNowMs;
    pOps.ArbSession = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    WdfWaitLockAcquire(Ctx->GlinkLock, NULL);
    if (UkeAdspLatchFatalLocked(Ctx, Ctx->SlaveKernelVal)) {
        WdfWaitLockRelease(Ctx->GlinkLock);
        return;
    }
    err = UkeAdspGlinkInit(&Ctx->Glink, Ctx->SmemBase, UKE_ADSP_SMEM_SPAN,
                           Ctx->TcsrBase, UKE_ADSP_TCSR_LOCK3_SPAN,
                           Ctx->IpccBase, UKE_ADSP_IPCC_SPAN, &pOps);
    if (err == UKE_ADSP_OK) {
        (void)UkeAdspGlinkRegisterChannel(&Ctx->Glink, UKE_ADSP_CH_IPCRTR, "IPCRTR", 0U,
                                          0x4400U, 6U, Ctx->PoolIpcrtr, UkeAdspOnGlinkState, UkeAdspOnGlinkRx, Ctx);
        (void)UkeAdspGlinkRegisterChannel(&Ctx->Glink, UKE_ADSP_CH_ADSP_APPS, "adsp_apps", 1U,
                                          0x1000U, 8U, Ctx->PoolAdspApps, UkeAdspOnGlinkState, UkeAdspOnGlinkRx, Ctx);
        (void)UkeAdspGlinkRegisterChannel(&Ctx->Glink, UKE_ADSP_CH_PMIC_RTR, "PMIC_RTR_ADSP_APPS", 1U,
                                          0x1000U, 8U, Ctx->PoolPmicRtr, UkeAdspOnGlinkState, UkeAdspOnGlinkRx, Ctx);
        (void)UkeAdspGlinkRegisterChannel(&Ctx->Glink, UKE_ADSP_CH_FASTRPC, "fastrpcglink-apps-dsp", 0U,
                                          0x1000U, 8U, Ctx->PoolFastRpc, UkeAdspOnGlinkState, UkeAdspOnGlinkRx, Ctx);
        Ctx->GlinkStarted = 1U;
        (void)UkeAdspGlinkPollRx(&Ctx->Glink);
    } else {
        Ctx->LastError = 0x5000U + err;
    }
    WdfWaitLockRelease(Ctx->GlinkLock);
}

static VOID UkeAdspTrySendApmSpfQuery(_In_ PUKE_ADSP_CTX Ctx)
{
    UKE_GPR_PACKET pkt;
    UINT8 raw[UKE_GPR_HEADER_BYTES];
    UINT32 n;
    ULONGLONG nowMs;

    if (Ctx->ApmSpfReady != 0U || Ctx->ApmRetries >= 20U) {
        return;
    }
    if ((UkeAdspGlinkGetUpMask(&Ctx->Glink) & (1U << UKE_ADSP_CH_ADSP_APPS)) == 0U) {
        return;
    }
    nowMs = UkeAdspNowMs();
    if (Ctx->ApmQuerySent != 0U && (nowMs - Ctx->ApmLastQueryTickMs) < 250ULL) {
        return;
    }

    RtlZeroMemory(&pkt, sizeof(pkt));
    pkt.DstDomain = UKE_GPR_DOMAIN_ADSP;
    pkt.SrcDomain = UKE_GPR_DOMAIN_APPS;
    pkt.SrcPort   = UKE_ADSP_APM_SRC_PORT;
    pkt.DstPort   = UKE_GPR_PORT_APM;
    pkt.Token     = ++Ctx->ApmToken;
    pkt.Opcode    = UKE_GPR_OP_APM_GET_SPF_STATE;
    n = UkeGprEncode(raw, sizeof(raw), &pkt, NULL, 0U);
    if (n == UKE_GPR_HEADER_BYTES) {
        if (UkeAdspGlinkTrySend(&Ctx->Glink, UKE_ADSP_CH_ADSP_APPS, raw, n) == UKE_ADSP_OK) {
            Ctx->ApmQuerySent       = 1U;
            Ctx->ApmRetries++;
            Ctx->ApmLastQueryTickMs = nowMs;
        }
    }
}

static VOID UkeAdspBootSequence(_In_ PUKE_ADSP_CTX Ctx)
{
    UKE_POWER_OPS pwrOps;
    UKE_ADSP_PROTO_OPS protoOps;
    UINT32 found = 0U, slaveVal = 0U, err;
    ULONGLONG tStart, tDeadline;

    Ctx->Stage = 1U; /* Mapped */
    UkeAdspFlushTelemetry(Ctx);

    RtlZeroMemory(&pwrOps, sizeof(pwrOps));
    pwrOps.DelayUs   = UkeAdspDelayUs;
    pwrOps.GetTimeUs = UkeAdspNowUs;
    UkePowerCtxInit(&Ctx->PwrCtx, Ctx->CmdDbBase, UKE_ADSP_CMDDB_SPAN,
                    Ctx->RscBase, UKE_ADSP_APPS_RSC_SPAN,
                    Ctx->QmpBase, UKE_ADSP_AOSS_QMP_SPAN,
                    Ctx->IpccBase, UKE_ADSP_IPCC_SPAN, &pwrOps);
    /* Strictly use ACTIVE TCS 4 on APPS RSC drv-2 so disjoint from uke-wpss TCS 3! */
    Ctx->PwrCtx.PreferredTcsIdx = UKE_RSC_ACTIVE_TCS_SECOND;
    Ctx->PwrCtx.ArbSession = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    RtlZeroMemory(&protoOps, sizeof(protoOps));
    protoOps.DelayUs = UkeAdspDelayUs;
    protoOps.ArbSession = Ctx->Arb.Connected ? (void *)&Ctx->Arb : NULL;

    /* Survey SMEM (APPS=0, ADSP=2) READ-ONLY first -- UEFI UkeUsbHostDxe already boots ADSP (DTB=0, ADSP=0)! */
    {
        UKE_ADSP_SMEM_PART part;
        UINT32 partOk = (UkeAdspSmemFindPartition(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN,
                                                  UKE_ADSP_SMEM_HOST_APPS, UKE_ADSP_SMEM_HOST_ADSP, &part) == UKE_ADSP_OK) ? 1U : 0U;
        UINT32 off478 = 0U, sz478 = 0U, off479 = 0U, sz479 = 0U, off480 = 0U, sz480 = 0U;
        UINT32 found478 = (UkeAdspSmemGetItem(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN, UKE_ADSP_SMEM_HOST_ADSP,
                                              UKE_ADSP_SMEM_ITEM_GLINK_DESC, &off478, &sz478) == UKE_ADSP_OK) ? 1U : 0U;
        UINT32 found479 = (UkeAdspSmemGetItem(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN, UKE_ADSP_SMEM_HOST_ADSP,
                                              UKE_ADSP_SMEM_ITEM_GLINK_TX, &off479, &sz479) == UKE_ADSP_OK) ? 1U : 0U;
        UINT32 found480 = (UkeAdspSmemGetItem(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN, UKE_ADSP_SMEM_HOST_ADSP,
                                              UKE_ADSP_SMEM_ITEM_GLINK_RX, &off480, &sz480) == UKE_ADSP_OK) ? 1U : 0U;

        Ctx->Smp2p.SmemBase = Ctx->SmemBase;
        Ctx->Smp2p.SmemSize = UKE_ADSP_SMEM_SPAN;
        (void)UkeAdspSmp2pPollIn(&Ctx->Smp2p, &found, &slaveVal);
        Ctx->SlaveKernelVal = slaveVal;
        Ctx->Stage = 2U; /* Surveyed */

        UkeAdspWriteRegDword(L"AdspSurveyPartOk", partOk);
        UkeAdspWriteRegDword(L"AdspSurveyFound443", found);
        UkeAdspWriteRegDword(L"AdspSurveyFound478", found478);
        UkeAdspWriteRegDword(L"AdspSurveyFound479", found479);
        UkeAdspWriteRegDword(L"AdspSurveyFound480", found480);
        if (found478 != 0U && sz478 >= 16U) {
            UkeAdspWriteRegDword(L"AdspDescTxTail", READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmemBase + off478 + 0U)));
            UkeAdspWriteRegDword(L"AdspDescTxHead", READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmemBase + off478 + 4U)));
            UkeAdspWriteRegDword(L"AdspDescRxTail", READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmemBase + off478 + 8U)));
            UkeAdspWriteRegDword(L"AdspDescRxHead", READ_REGISTER_ULONG((volatile ULONG *)(Ctx->SmemBase + off478 + 12U)));
        }
        UkeAdspFlushTelemetry(Ctx);

        /*
         * Safe Attach-First: UEFI Mu-uke-rev57 already loads & boots FULL_ADSP_DTB + FULL_ADSP
         * (leaving 0x9D400000 and 0xA1900000 TZ XPU-locked). NEVER touch those carveouts when
         * ADSP is already live in SMEM (443, 478, or 480 present) -- attach directly to SMEM GLINK!
         */
        if (found != 0U || found478 != 0U || found480 != 0U) {
            Ctx->AlreadyRunning = 1U;
            (void)UkeAdspSmp2pInit(&Ctx->Smp2p, Ctx->SmemBase, UKE_ADSP_SMEM_SPAN,
                                   Ctx->TcsrBase, UKE_ADSP_TCSR_LOCK3_SPAN,
                                   Ctx->IpccBase, UKE_ADSP_IPCC_SPAN, &protoOps);
            (void)UkeAdspSmp2pPollIn(&Ctx->Smp2p, &found, &slaveVal);
            Ctx->SlaveKernelVal = slaveVal;
            Ctx->Stage = 10U;
            UkeAdspStartGlink(Ctx);
            UkeAdspFlushTelemetry(Ctx);
            return;
        }
    }

    /* If SMEM shows no live ADSP yet, initialize SMP2P + probe GLINK without touching XPU carveouts first */
    err = UkeAdspSmp2pInit(&Ctx->Smp2p, Ctx->SmemBase, UKE_ADSP_SMEM_SPAN,
                           Ctx->TcsrBase, UKE_ADSP_TCSR_LOCK3_SPAN,
                           Ctx->IpccBase, UKE_ADSP_IPCC_SPAN, &protoOps);
    if (err != UKE_ADSP_OK) {
        Ctx->LastError = 0x3000U + err;
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    Ctx->Stage = 4U;
    UkeAdspSleepMs(50U);
    (void)UkeAdspSmp2pPollIn(&Ctx->Smp2p, &found, &slaveVal);
    Ctx->SlaveKernelVal = slaveVal;
    if (found != 0U) {
        Ctx->AlreadyRunning = 1U;
        Ctx->Stage = 10U;
        UkeAdspStartGlink(Ctx);
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    /* Never blindly write XPU-locked carveouts unless cold PIL is explicitly needed */
    {
        volatile UINT32 allowColdPil = 0U;
        if (allowColdPil == 0U) {
            Ctx->AlreadyRunning = 2U;
            Ctx->Stage = 10U;
            UkeAdspStartGlink(Ctx);
            UkeAdspFlushTelemetry(Ctx);
            return;
        }
    }

    /* Step 4: AOSS QMP load_state=on for adsp */
    err = UkePowerQmpOpen(&Ctx->PwrCtx);
    if (err == UKE_PWR_OK) {
        err = UkePowerQmpSendJson(&Ctx->PwrCtx, "{class: image, res: load_state, name: adsp, val: on}");
    }
    if (err != UKE_PWR_OK) {
        Ctx->LastError = 0x3100U + err;
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    Ctx->LoadStateOn = 1U;
    Ctx->Stage = 5U;

    /* Step 5: Vote LPASS proxy ARC rails (xo.lvl, lcx.lvl, lmx.lvl) via TCS 4 */
    err = UkeAdspResolveAndVoteRails(Ctx);
    if (err != UKE_ADSP_OK) {
        Ctx->LastError = err;
        (void)UkePowerQmpSendJson(&Ctx->PwrCtx, "{class: image, res: load_state, name: adsp, val: off}");
        Ctx->LoadStateOn = 0U;
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    Ctx->Stage = 6U;
    UkeAdspFlushTelemetry(Ctx);

    /* Step 6: Load & authenticate adsp_dtb (PAS=36 @ 0xA1900000, 512 KiB) */
    err = UkeAdspLoadAndAuthImage(Ctx, L"adsp_dtb", L"adsp_dtb.mdt",
                                  UKE_ADSP_PAS_ID_DTB, UKE_ADSP_DTB_CARVEOUT_BASE, UKE_ADSP_DTB_CARVEOUT_SIZE);
    if (err != UKE_ADSP_OK) {
        Ctx->LastError = err;
        UkeAdspDropProxyRailsOnHandover(Ctx);
        (void)UkePowerQmpSendJson(&Ctx->PwrCtx, "{class: image, res: load_state, name: adsp, val: off}");
        Ctx->LoadStateOn = 0U;
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    Ctx->Stage = 7U;
    UkeAdspFlushTelemetry(Ctx);

    /* Step 7: Load & authenticate adsp (PAS=1 @ 0x9D400000, 69 MiB) */
    tStart = UkeAdspNowMs();
    err = UkeAdspLoadAndAuthImage(Ctx, L"adsp", L"adsp.mdt",
                                  UKE_ADSP_PAS_ID_ADSP, UKE_ADSP_CARVEOUT_BASE, UKE_ADSP_CARVEOUT_SIZE);
    if (err != UKE_ADSP_OK) {
        Ctx->LastError = err;
        (void)UkeAdspSmcPas(Ctx, 0x06U, UkeSmcMakeParamId(1U, UKE_SCM_ARG_VAL, 0U, 0U, 0U), UKE_ADSP_PAS_ID_DTB, 0ULL, 0ULL);
        UkeAdspDropProxyRailsOnHandover(Ctx);
        (void)UkePowerQmpSendJson(&Ctx->PwrCtx, "{class: image, res: load_state, name: adsp, val: off}");
        Ctx->LoadStateOn = 0U;
        UkeAdspFlushTelemetry(Ctx);
        return;
    }
    Ctx->Stage = 9U;

    /* Step 8: Wait up to 5000 ms for SMP2P 443 "slave-kernel" READY (bit 1) */
    tDeadline = UkeAdspNowMs() + 5000ULL;
    while (InterlockedCompareExchange(&Ctx->Stopping, 0, 0) == 0) {
        (void)UkeAdspSmp2pPollIn(&Ctx->Smp2p, &found, &slaveVal);
        Ctx->SlaveKernelVal = slaveVal;

        if ((slaveVal & UKE_ADSP_SMP2P_BIT_HANDOVER) != 0U && Ctx->HandoverDone == 0U) {
            Ctx->HandoverDone = 1U;
            UkeAdspDropProxyRailsOnHandover(Ctx);
        }
        if ((slaveVal & UKE_ADSP_SMP2P_BIT_FATAL) != 0U) {
            WdfWaitLockAcquire(Ctx->GlinkLock, NULL);
            (void)UkeAdspLatchFatalLocked(Ctx, slaveVal);
            WdfWaitLockRelease(Ctx->GlinkLock);
            UkeAdspFlushTelemetry(Ctx);
            return;
        }
        if ((slaveVal & UKE_ADSP_SMP2P_BIT_READY) != 0U) {
            Ctx->BootTimeMs = (UINT32)(UkeAdspNowMs() - tStart);
            Ctx->Stage = 10U; /* Ready */
            break;
        }
        if (UkeAdspNowMs() >= tDeadline) {
            (void)UkeAdspReadCrashReason(Ctx->SmemBase, UKE_ADSP_SMEM_SPAN, Ctx->CrashReason, sizeof(Ctx->CrashReason));
            Ctx->LastError = 0x4002U;
            UkeAdspFlushTelemetry(Ctx);
            return;
        }
        UkeAdspSleepMs(2U);
    }

    if (Ctx->Stage == 10U) {
        UkeAdspStartGlink(Ctx);
        UkeAdspFlushTelemetry(Ctx);
    }
}

static VOID UkeAdspIpccNotify(PVOID Context, PVOID State, PVOID Signals)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)Context;
    ULONG_PTR state = (ULONG_PTR)State;
    BOOLEAN wake = FALSE;

    if (state == UKE_IPCC_LPASS_ONLINE || state == UKE_IPCC_LPASS_OFFLINE) {
        LONG ready = state == UKE_IPCC_LPASS_ONLINE ? 1 : 0;
        wake = InterlockedExchange(&ctx->IpccProvider, ready) != ready;
    } else if (state == UKE_IPCC_LPASS_ACTIVITY && (ULONG_PTR)Signals != 0) {
        InterlockedIncrement(&ctx->IpccWakeCount);
        wake = TRUE;
    }
    if (wake) {
        KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

static NTSTATUS UkeAdspOpenIpccCallback(PCWSTR Path, PCALLBACK_OBJECT *Object)
{
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attrs;
    RtlInitUnicodeString(&name, Path);
    InitializeObjectAttributes(&attrs, &name, OBJ_CASE_INSENSITIVE | OBJ_PERMANENT, NULL, NULL);
    return ExCreateCallback(Object, &attrs, TRUE, TRUE);
}

static const GUID kConsoleDisplayState = {
    0x6fe69556u, 0x704au, 0x47a0u, {0x8fu, 0x24u, 0xc2u, 0x8du, 0x93u, 0x6fu, 0xdau, 0x47u}
};

static NTSTATUS UkeAdspDisplayChanged(LPCGUID Guid, PVOID Value, ULONG Length, PVOID Context)
{
    PUKE_ADSP_CTX ctx = Context;

    UNREFERENCED_PARAMETER(Guid);
    if (Value == NULL || Length < sizeof(ULONG)) {
        return STATUS_INVALID_PARAMETER;
    }
    InterlockedExchange(&ctx->DisplayOff, *(const ULONG *)Value == 0U);
    KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static VOID UkeAdspWriteArbDiag(_In_ ULONG Step, _In_ NTSTATUS St)
{
    UkeAdspWriteRegDword(L"AdspArbFailStep", Step);
    UkeAdspWriteRegDword(L"AdspArbStatus", (ULONG)St);
}

/*
 * Same handshake as UkeArbClientConnect(), but records which step failed so a
 * boot-time STATUS_DEVICE_NOT_READY is diagnosable from telemetry alone.
 * Step: 0 = connected, 1 = IoGetDeviceInterfaces, 2 = IoGetDeviceObjectPointer,
 *       3 = IRP_MN_QUERY_INTERFACE, 4 = RegisterClient.
 */
static NTSTATUS UkeAdspArbConnectDiag(_Inout_ PUKE_ARB_CLIENT_SESSION Session)
{
    PZZWSTR symList = NULL;
    UNICODE_STRING symName;
    NTSTATUS status;

    if (Session == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        UkeAdspWriteArbDiag(0U, STATUS_INVALID_DEVICE_STATE);
        return STATUS_INVALID_DEVICE_STATE;
    }

    RtlZeroMemory(Session, sizeof(*Session));

    status = IoGetDeviceInterfaces(&UKE_KM_DEVINTERFACE_SOC_ARB_GUID, NULL, 0U, &symList);
    if (!NT_SUCCESS(status) || symList == NULL || symList[0] == L'\0') {
        if (symList != NULL) {
            ExFreePool(symList);
        }
        UkeAdspWriteArbDiag(1U, status);
        return STATUS_DEVICE_NOT_READY;
    }

    RtlInitUnicodeString(&symName, symList);
    status = IoGetDeviceObjectPointer(&symName, FILE_READ_DATA | FILE_WRITE_DATA,
                                      &Session->FileObj, &Session->TargetDevObj);
    ExFreePool(symList);
    if (!NT_SUCCESS(status)) {
        RtlZeroMemory(Session, sizeof(*Session));
        UkeAdspWriteArbDiag(2U, status);
        return STATUS_DEVICE_NOT_READY;
    }

    status = UkeArbClientQueryInterface(Session->TargetDevObj, &Session->If);
    if (!NT_SUCCESS(status) || Session->If.RegisterClient == NULL) {
        if (NT_SUCCESS(status) && Session->If.InterfaceHeader.InterfaceDereference != NULL) {
            Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
        }
        ObDereferenceObject(Session->FileObj);
        RtlZeroMemory(Session, sizeof(*Session));
        UkeAdspWriteArbDiag(3U, status);
        return STATUS_DEVICE_NOT_READY;
    }

    status = Session->If.RegisterClient(Session->If.InterfaceHeader.Context,
                                        &GUID_UKE_ARB_CLIENT_ADSP, "uke-adsp",
                                        UKE_SOC_ARB_INTERFACE_VERSION, &Session->ClientHandle);
    if (!NT_SUCCESS(status)) {
        if (Session->If.InterfaceHeader.InterfaceDereference != NULL) {
            Session->If.InterfaceHeader.InterfaceDereference(Session->If.InterfaceHeader.Context);
        }
        ObDereferenceObject(Session->FileObj);
        RtlZeroMemory(Session, sizeof(*Session));
        UkeAdspWriteArbDiag(4U, status);
        return status;
    }

    Session->Connected = TRUE;
    UkeAdspWriteArbDiag(0U, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static KSTART_ROUTINE UkeAdspWorkerThread;
static VOID UkeAdspWorkerThread(_In_ PVOID StartContext)
{
    PUKE_ADSP_CTX ctx = (PUKE_ADSP_CTX)StartContext;
    PVOID waitObjs[2];
    LARGE_INTEGER timeout;
    PCALLBACK_OBJECT notify = NULL;
    PCALLBACK_OBJECT requests = NULL;
    PVOID subscription = NULL;
    ULONGLONG nextSubscription = 0;
    ULONG lastWakeCount = 0;
    LONG lastOnline = -1;
    ULONGLONG nextIpccTelemetry = 0;
    ULONGLONG lastActivity = UkeAdspNowMs();
    LONG activityWakeCount = ctx->IpccWakeCount;
    LONG activityProvider = 0;
    UINT32 txMsgs = 0U, rxMsgs = 0U, lastSlaveVal = 0U;
    BOOLEAN eventSeen = FALSE;
    ULONG lastPollMs = 0U;

    while (!ctx->Arb.Connected) {
        NTSTATUS arbSt = UkeAdspArbConnectDiag(&ctx->Arb);
        if (NT_SUCCESS(arbSt)) {
            break;
        }
        ctx->LastError = (UINT32)arbSt;
        UkeAdspFlushTelemetry(ctx);
        if (InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
            PsTerminateSystemThread(STATUS_CANCELLED);
            return;
        }
        timeout.QuadPart = -500LL * 10000LL; /* 500 ms */
        if (KeWaitForSingleObject(&ctx->StopEvent, Executive, KernelMode, FALSE, &timeout) == STATUS_WAIT_0) {
            PsTerminateSystemThread(STATUS_CANCELLED);
            return;
        }
    }

    InterlockedExchange(&ctx->IpccProvider, 0);
    if (NT_SUCCESS(UkeAdspOpenIpccCallback(UKE_IPCC_LPASS_NOTIFICATIONS, &notify)) &&
        NT_SUCCESS(UkeAdspOpenIpccCallback(UKE_IPCC_LPASS_REQUESTS, &requests))) {
        subscription = ExRegisterCallback(notify, UkeAdspIpccNotify, ctx);
    }
    UkeAdspBootSequence(ctx);

    waitObjs[0] = &ctx->StopEvent;
    waitObjs[1] = &ctx->WakeEvent;

    while (UkeAdspTransportRunning(ctx)) {
        ULONG waitMs;
        ULONGLONG now = UkeAdspNowMs();
        LONG provider = InterlockedCompareExchange(&ctx->IpccProvider, 0, 0);
        LONG wakes = InterlockedCompareExchange(&ctx->IpccWakeCount, 0, 0);

        if (provider != activityProvider) {
            activityProvider = provider;
            eventSeen = FALSE;
            lastActivity = now;
        }
        if (wakes != activityWakeCount) {
            activityWakeCount = wakes;
            eventSeen = provider != 0;
            lastActivity = now;
        }
        if (subscription != NULL && ctx->IpccProvider == 0 && now >= nextSubscription) {
            nextSubscription = now + 50U;
            ExNotifyCallback(requests, (PVOID)(ULONG_PTR)UKE_IPCC_LPASS_SUBSCRIBE, NULL);
        }
        {
            LONG online = InterlockedCompareExchange(&ctx->IpccProvider, 0, 0);
            ULONG wakeTotal = (ULONG)wakes;
            if (online != lastOnline || (wakeTotal != lastWakeCount && now >= nextIpccTelemetry)) {
                UkeAdspWriteRegDword(L"AdspIpccProviderOnline", (ULONG)online);
                UkeAdspWriteRegDword(L"AdspIpccWakeCount", wakeTotal);
                lastOnline = online;
                lastWakeCount = wakeTotal;
                nextIpccTelemetry = now + 1000U;
            }
        }
        /* Initial subscription and a provider arrival both cause a full state scan. */
        if (ctx->GlinkStarted != 0U) {
            UINT32 found = 0U, slaveVal = 0U, upMask;
            BOOLEAN moreRx;

            WdfWaitLockAcquire(ctx->GlinkLock, NULL);
            (void)UkeAdspSmp2pPollIn(&ctx->Smp2p, &found, &slaveVal);
            ctx->SlaveKernelVal = slaveVal;
            if (UkeAdspLatchFatalLocked(ctx, slaveVal)) {
                WdfWaitLockRelease(ctx->GlinkLock);
                UkeAdspFlushTelemetry(ctx);
                UKE_TRACE_ERROR(g_UkeAdspTrace, "AdspFatal", STATUS_IO_DEVICE_ERROR, slaveVal, 0U);
                break;
            }
            if ((slaveVal & UKE_ADSP_SMP2P_BIT_HANDOVER) != 0U && ctx->HandoverDone == 0U) {
                ctx->HandoverDone = 1U;
                UkeAdspDropProxyRailsOnHandover(ctx);
            }
            (void)UkeAdspGlinkPollRx(&ctx->Glink);
            moreRx = ctx->Glink.MoreRxPending != 0U;
            if ((UkeAdspGlinkGetUpMask(&ctx->Glink) & (1U << UKE_ADSP_CH_IPCRTR)) != 0U &&
                ctx->Qrtr.HelloSent == 0U) {
                (void)UkeAdspQrtrStart(&ctx->Qrtr);
            }
            if (ctx->Glink.VersionAgreed != 0U && ctx->Stage < 11U) {
                ctx->Stage = 11U;
            }
            UkeAdspTrySendApmSpfQuery(ctx);
            if (txMsgs != ctx->Glink.TxMsgs || rxMsgs != ctx->Glink.RxMsgs ||
                (found != 0U && slaveVal != lastSlaveVal)) {
                txMsgs = ctx->Glink.TxMsgs;
                rxMsgs = ctx->Glink.RxMsgs;
                lastSlaveVal = slaveVal;
                lastActivity = now;
            }
            upMask = UkeAdspGlinkGetUpMask(&ctx->Glink);
            WdfWaitLockRelease(ctx->GlinkLock);

            if (ctx->Stage != ctx->LastFlushedStage ||
                upMask != ctx->LastFlushedUpMask ||
                ctx->Qrtr.RemoteSvcCount != ctx->LastFlushedSvcCnt ||
                ctx->ApmSpfReady != ctx->LastFlushedApm ||
                ctx->UserPdFatalSeen != ctx->LastFlushedUserPdFatal) {
                UkeAdspFlushTelemetry(ctx);
            }
            if (moreRx) {
                continue;
            }
        }

        if (ctx->IpccActiveCalls != 0) {
            lastActivity = now;
        }
        waitMs = UkeAdspIdleWaitMs(
            UkeIpccLpassWaitMs(ctx->ApmSpfReady != 0U, ctx->IpccActiveCalls != 0, provider != 0),
            now - lastActivity, ctx->DisplayOff, eventSeen);
        if (lastPollMs != waitMs && (waitMs >= 250U || lastPollMs >= 250U)) {
            UkeAdspWriteRegDword(L"AdspIdlePollMs", waitMs);
        }
        lastPollMs = waitMs;
        timeout.QuadPart = -(LONGLONG)waitMs * 10000LL;
        if (KeWaitForMultipleObjects(2U, waitObjs, WaitAny, Executive, KernelMode, FALSE,
                                     &timeout, NULL) == STATUS_WAIT_0) {
            break;
        }
    }

    UkeAdspWriteRegDword(L"AdspIpccProviderOnline", 0U);
    UkeAdspWriteRegDword(L"AdspIpccWakeCount", (ULONG)ctx->IpccWakeCount);
    if (subscription != NULL) {
        ExNotifyCallback(requests, (PVOID)(ULONG_PTR)UKE_IPCC_LPASS_UNSUBSCRIBE, NULL);
        ExUnregisterCallback(subscription);
    }
    if (requests != NULL) {
        ObDereferenceObject(requests);
    }
    if (notify != NULL) {
        ObDereferenceObject(notify);
    }

    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* =========================================================================
 * IOCTL Dispatch (\\Device\\UkeAdsp)
 * ========================================================================= */

static BOOLEAN UkeAdspPopGlinkMsg(_In_ PUKE_ADSP_CTX Ctx, _In_ UINT32 ChIdx, _Out_ UKE_ADSP_GLINK_MSG *OutMsg)
{
    KIRQL oldIrql;
    BOOLEAN found = FALSE;

    if (Ctx->GlinkRing == NULL || ChIdx >= UKE_ADSP_MAX_CHANNELS) {
        return FALSE;
    }
    KeAcquireSpinLock(&Ctx->RingLock, &oldIrql);
    if (Ctx->GlinkRingCount[ChIdx] > 0U) {
        UINT32 slot = Ctx->GlinkRingHead[ChIdx];
        UKE_ADSP_RX_SLOT *s = &Ctx->GlinkRing[(ChIdx * UKE_ADSP_RX_RING_DEPTH) + slot];
        RtlZeroMemory(OutMsg, sizeof(*OutMsg));
        OutMsg->ChannelIndex = ChIdx;
        OutMsg->Length       = s->Length;
        RtlCopyMemory(OutMsg->Data, s->Data, OutMsg->Length);
        Ctx->GlinkRingHead[ChIdx] = (slot + 1U) % UKE_ADSP_RX_RING_DEPTH;
        Ctx->GlinkRingCount[ChIdx]--;
        found = TRUE;
    }
    KeReleaseSpinLock(&Ctx->RingLock, oldIrql);
    return found;
}

static BOOLEAN UkeAdspPopGprMatch(
    _In_ PUKE_ADSP_CTX Ctx,
    _In_ UINT32 ExpectDstPort,
    _In_ UINT32 ExpectToken,
    _Out_ UKE_ADSP_GPR_XCHG_RSP *OutRsp
)
{
    KIRQL oldIrql;
    UINT32 i;
    BOOLEAN found = FALSE;
    const UINT32 ch = UKE_ADSP_CH_ADSP_APPS;
    UKE_ADSP_RX_SLOT *base;

    if (Ctx->GlinkRing == NULL) {
        return FALSE;
    }
    base = &Ctx->GlinkRing[ch * UKE_ADSP_RX_RING_DEPTH];
    KeAcquireSpinLock(&Ctx->RingLock, &oldIrql);
    for (i = 0U; i < Ctx->GlinkRingCount[ch]; ++i) {
        UINT32 idx = (Ctx->GlinkRingHead[ch] + i) % UKE_ADSP_RX_RING_DEPTH;
        UKE_ADSP_RX_SLOT *s = &base[idx];
        UKE_GPR_PACKET gpr;
        if (UkeGprDecode(s->Data, s->Length, &gpr) == UKE_ADSP_OK &&
            gpr.DstPort == ExpectDstPort &&
            gpr.Token == ExpectToken) {
            UINT32 j;
            RtlZeroMemory(OutRsp, sizeof(*OutRsp));
            OutRsp->SrcPort      = gpr.SrcPort;
            OutRsp->DstPort      = gpr.DstPort;
            OutRsp->SrcDomain    = gpr.SrcDomain;
            OutRsp->Opcode       = gpr.Opcode;
            OutRsp->Token        = gpr.Token;
            OutRsp->RxPayloadLen = (gpr.PayloadBytes <= UKE_ADSP_MAX_IOCTL_PAYLOAD) ? gpr.PayloadBytes : UKE_ADSP_MAX_IOCTL_PAYLOAD;
            if (OutRsp->RxPayloadLen > 0U) {
                RtlCopyMemory(OutRsp->RxPayload, gpr.Payload, OutRsp->RxPayloadLen);
            }
            for (j = i; (j + 1U) < Ctx->GlinkRingCount[ch]; ++j) {
                UINT32 cur = (Ctx->GlinkRingHead[ch] + j) % UKE_ADSP_RX_RING_DEPTH;
                UINT32 nxt = (Ctx->GlinkRingHead[ch] + j + 1U) % UKE_ADSP_RX_RING_DEPTH;
                base[cur] = base[nxt];
            }
            Ctx->GlinkRingCount[ch]--;
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&Ctx->RingLock, oldIrql);
    return found;
}

static BOOLEAN UkeAdspPopQrtrMsg(_In_ PUKE_ADSP_CTX Ctx, _In_ UINT32 LocalPort, _Out_ UKE_ADSP_QRTR_PACKET_IO *OutIo)
{
    KIRQL oldIrql;
    UINT32 i;
    BOOLEAN found = FALSE;

    if (Ctx->QrtrRing == NULL) {
        return FALSE;
    }
    KeAcquireSpinLock(&Ctx->RingLock, &oldIrql);
    for (i = 0U; i < Ctx->QrtrRingCount; ++i) {
        UINT32 idx = (Ctx->QrtrRingHead + i) % UKE_ADSP_QRTR_RING_DEPTH;
        UKE_ADSP_QRTR_RX_SLOT *s = &Ctx->QrtrRing[idx];
        BOOLEAN portMatch = (LocalPort == 0U) || (s->LocalPort == LocalPort) ||
                            (LocalPort == UKE_ADSP_QRTR_TFTP_PORT && UkeAdspIsTftpPort(s->LocalPort));
        if (portMatch) {
            UINT32 j;
            RtlZeroMemory(OutIo, sizeof(*OutIo));
            OutIo->LocalPort  = s->LocalPort;
            OutIo->RemoteNode = s->RemoteNode;
            OutIo->RemotePort = s->RemotePort;
            OutIo->Length     = s->Length;
            RtlCopyMemory(OutIo->Data, s->Data, s->Length);
            for (j = i; (j + 1U) < Ctx->QrtrRingCount; ++j) {
                UINT32 cur = (Ctx->QrtrRingHead + j) % UKE_ADSP_QRTR_RING_DEPTH;
                UINT32 nxt = (Ctx->QrtrRingHead + j + 1U) % UKE_ADSP_QRTR_RING_DEPTH;
                Ctx->QrtrRing[cur] = Ctx->QrtrRing[nxt];
            }
            Ctx->QrtrRingCount--;
            found = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&Ctx->RingLock, oldIrql);
    return found;
}

/* =========================================================================
 * FastRPC cb11 (SID 0x1004/0x1044) EL2-Safe QSMMUv500 & SMQ Transport
 * ========================================================================= */

static VOID UkeAdspFastRpcPollTlbSync(_In_ volatile UINT8 *CbVa)
{
    UINT32 i;
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(CbVa + UKE_SMMU_CB_TLBSYNC), 0U);
    for (i = 0U; i < UKE_SMMU_TLBSYNC_MAX_POLLS; ++i) {
        if ((READ_REGISTER_ULONG((volatile ULONG *)(CbVa + UKE_SMMU_CB_TLBSTATUS)) & UKE_SMMU_TLBSTATUS_SACTIVE) == 0U) {
            break;
        }
    }
    KeMemoryBarrier();
}

static VOID UkeAdspFastRpcTeardownSmmu(_Inout_ PUKE_ADSP_CTX Ctx)
{
    if (Ctx->FastRpcSmmuOk != 0U) {
        if (Ctx->FastRpcSmmuCbBase != NULL) {
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_SCTLR), 0U);
            KeMemoryBarrier();
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
            UkeAdspFastRpcPollTlbSync(Ctx->FastRpcSmmuCbBase);
            WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_FSR), UKE_SMMU_CB_FSR_FAULT_MASK);
            KeMemoryBarrier();
        }
        if (Ctx->FastRpcSmmuHandle != UKE_ARB_INVALID_SMMU) {
            (VOID)UkeArbSmmuRelease(&Ctx->Arb, Ctx->FastRpcSmmuHandle, TRUE, 0ULL);
            Ctx->FastRpcSmmuHandle = UKE_ARB_INVALID_SMMU;
        }
        Ctx->FastRpcSmmuOk = 0U;
    }

    if (Ctx->FastRpcSmmuCbBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->FastRpcSmmuCbBase, UKE_SMMU_PAGE_SIZE);
        Ctx->FastRpcSmmuCbBase = NULL;
    }
    if (Ctx->FastRpcSmmuGrBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->FastRpcSmmuGrBase, UKE_WPSS_SMMU_RO_MAP_SPAN);
        Ctx->FastRpcSmmuGrBase = NULL;
    }
    if (Ctx->FastRpcDmaVa != NULL) {
        MmFreeContiguousMemory(Ctx->FastRpcDmaVa);
        Ctx->FastRpcDmaVa = NULL;
    }
    if (Ctx->FastRpcSmmuPtVa != NULL) {
        MmFreeContiguousMemory(Ctx->FastRpcSmmuPtVa);
        Ctx->FastRpcSmmuPtVa = NULL;
    }
}

static NTSTATUS UkeAdspFastRpcEnsureSmmu(_Inout_ PUKE_ADSP_CTX Ctx)
{
    PHYSICAL_ADDRESS lo, hi, bd, pa;
    UKE_WPSS_SMMU_RO_REPORT ro;
    UKE_SMMU_PT_POOL ptPool;
    UKE_ARB_SMMU_REQ arbReq;
    UKE_ARB_SMMU_GRANT arbGrant;
    UINT32 smr0 = UKE_SMMU_INVALID_IDX, smr1 = UKE_SMMU_INVALID_IDX, cbIdx;
    UINT32 tcr2Val, rc;
    NTSTATUS arbSt;

    if (Ctx->FastRpcSmmuOk != 0U && Ctx->FastRpcDmaVa != NULL) {
        return STATUS_SUCCESS;
    }

    Ctx->FastRpcSmrIdx0 = UKE_SMMU_INVALID_IDX;
    Ctx->FastRpcSmrIdx1 = UKE_SMMU_INVALID_IDX;
    Ctx->FastRpcCbIdx   = UKE_SMMU_INVALID_IDX;

    lo.QuadPart = 0LL;
    hi.QuadPart = 0xFFFFFFFFLL;
    bd.QuadPart = 0LL;

    if (Ctx->FastRpcSmmuPtVa == NULL) {
        Ctx->FastRpcSmmuPtVa = (UINT8 *)MmAllocateContiguousMemorySpecifyCache(UKE_FASTRPC_SMMU_PT_BYTES, lo, hi, bd, MmCached);
    }
    if (Ctx->FastRpcDmaVa == NULL) {
        Ctx->FastRpcDmaVa = (UINT8 *)MmAllocateContiguousMemorySpecifyCache(UKE_FASTRPC_DMA_BYTES, lo, hi, bd, MmCached);
    }
    if (Ctx->FastRpcSmmuPtVa == NULL || Ctx->FastRpcDmaVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Ctx->FastRpcSmmuPtVa, UKE_FASTRPC_SMMU_PT_BYTES);
    RtlZeroMemory(Ctx->FastRpcDmaVa, UKE_FASTRPC_DMA_BYTES);
    UkeArmDcCivacRange(Ctx->FastRpcDmaVa, UKE_FASTRPC_DMA_BYTES);

    Ctx->FastRpcSmmuPtPa = MmGetPhysicalAddress(Ctx->FastRpcSmmuPtVa);
    Ctx->FastRpcDmaPa    = MmGetPhysicalAddress(Ctx->FastRpcDmaVa);

    if (Ctx->FastRpcSmmuGrBase == NULL) {
        pa.QuadPart = (LONGLONG)UKE_FASTRPC_APPS_SMMU_PHYS;
        Ctx->FastRpcSmmuGrBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_WPSS_SMMU_RO_MAP_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
        if (Ctx->FastRpcSmmuGrBase == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    RtlZeroMemory(&ro, sizeof(ro));
    UkeSmmuReadRo((const volatile UINT8 *)Ctx->FastRpcSmmuGrBase, UKE_WPSS_SMMU_RO_MAP_SPAN, &ro);
    if (ro.SmmuValid == 0U || ro.PageSizeBytes != UKE_SMMU_PAGE_SIZE) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    /* Acquire exclusive Stage-1 LPAE CB + primary/secondary SIDs via uke-soc-arb.sys */
    RtlZeroMemory(&arbReq, sizeof(arbReq));
    arbReq.Sid = (UINT16)(UKE_FASTRPC_SMMU_SMR_VAL0 & 0x7FFFU);
    arbReq.SidMask = (UINT16)((UKE_FASTRPC_SMMU_SMR_VAL0 >> 16U) & 0x7FFFU);
    arbReq.TransMode = UKE_SMMU_MODE_STAGE1_LPAE;
    arbReq.IovaBase = UKE_FASTRPC_IOVA_BASE;
    arbReq.IovaSize = UKE_FASTRPC_DMA_BYTES;
    arbReq.CbarAttr = UKE_SMMU_CBAR_TYPE_S1;
    arbReq.MairAttr = UKE_SMMU_MAIR0_DEFAULT;
    arbReq.TlbDomain = 2U;
    arbReq.AllowShare = 0U;
    arbReq.PreferCbHint = 0xFFU;
    arbReq.AllowReuseExisting = 0U;

    arbSt = UkeArbSmmuAcquire(&Ctx->Arb, &arbReq, &arbGrant);
    if (!NT_SUCCESS(arbSt)) {
        return arbSt;
    }

    arbSt = UkeArbSmmuBindExtraSid(
        &Ctx->Arb,
        arbGrant.Handle,
        (UINT16)(UKE_FASTRPC_SMMU_SMR_VAL1 & 0x7FFFU),
        (UINT16)((UKE_FASTRPC_SMMU_SMR_VAL1 >> 16U) & 0x7FFFU),
        &smr1
    );
    if (!NT_SUCCESS(arbSt)) {
        (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
        return arbSt;
    }

    smr0  = arbGrant.SmrIdx;
    cbIdx = arbGrant.CbIdx;
    Ctx->FastRpcSmmuHandle = arbGrant.Handle;

    if (Ctx->FastRpcSmmuCbBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->FastRpcSmmuCbBase, UKE_SMMU_PAGE_SIZE);
        Ctx->FastRpcSmmuCbBase = NULL;
    }
    pa.QuadPart = (LONGLONG)arbGrant.CbPhysBase;
    Ctx->FastRpcSmmuCbBase = (volatile UINT8 *)MmMapIoSpaceEx(pa, UKE_SMMU_PAGE_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (Ctx->FastRpcSmmuCbBase == NULL) {
        (VOID)UkeArbSmmuRelease(&Ctx->Arb, arbGrant.Handle, TRUE, 0ULL);
        Ctx->FastRpcSmmuHandle = UKE_ARB_INVALID_SMMU;
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    rc = UkeSmmuPtInit(&ptPool, Ctx->FastRpcSmmuPtVa, (UINT64)Ctx->FastRpcSmmuPtPa.QuadPart, UKE_FASTRPC_SMMU_PT_BYTES);
    if (rc != UKE_SMMU_OK) { goto fail_cb_unmap; }

    /* Map 32-bit IOVA, SID-prefixed 36-bit IOVA (0x4_10000000), and PA identity */
    rc = UkeSmmuPtMapRange(&ptPool, UKE_FASTRPC_IOVA_BASE, (UINT64)Ctx->FastRpcDmaPa.QuadPart,
                           UKE_FASTRPC_DMA_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
    if (rc != UKE_SMMU_OK) { goto fail_cb_unmap; }
    rc = UkeSmmuPtMapRange(&ptPool, UKE_FASTRPC_SMMU_SID_PREFIX | UKE_FASTRPC_IOVA_BASE, (UINT64)Ctx->FastRpcDmaPa.QuadPart,
                           UKE_FASTRPC_DMA_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);
    if (rc != UKE_SMMU_OK) { goto fail_cb_unmap; }
    (void)UkeSmmuPtMapRange(&ptPool, (UINT64)Ctx->FastRpcDmaPa.QuadPart, (UINT64)Ctx->FastRpcDmaPa.QuadPart,
                            UKE_FASTRPC_DMA_BYTES, UKE_SMMU_PTE_ATTR_NORMAL_WBWA);

    UkeArmDcCivacRange(Ctx->FastRpcSmmuPtVa, UKE_FASTRPC_SMMU_PT_BYTES);
    KeMemoryBarrier();

    tcr2Val = (ro.Oas & 0x7U) | UKE_SMMU_TCR2_SEP_UPSTREAM;

    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_SCTLR), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_FSR), UKE_SMMU_CB_FSR_FAULT_MASK);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TTBR0_LO), (UINT32)(ptPool.L1Pa & 0xFFFFFFFFULL));
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TTBR0_HI), (UINT32)(ptPool.L1Pa >> 32U));
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TTBR1_LO), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TTBR1_HI), 0U);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TCR2), tcr2Val);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TCR), UKE_SMMU_TCR_36BIT_4K);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_MAIR0), UKE_SMMU_MAIR0_DEFAULT);
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_MAIR1), 0U);
    KeMemoryBarrier();

    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
    UkeAdspFastRpcPollTlbSync(Ctx->FastRpcSmmuCbBase);

    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_SCTLR), UKE_SMMU_SCTLR_ENABLE);
    KeMemoryBarrier();
    WRITE_REGISTER_ULONG((volatile ULONG *)(Ctx->FastRpcSmmuCbBase + UKE_SMMU_CB_TLBIALL), 0U);
    UkeAdspFastRpcPollTlbSync(Ctx->FastRpcSmmuCbBase);

    Ctx->FastRpcSmrIdx0 = smr0;
    Ctx->FastRpcSmrIdx1 = smr1;
    Ctx->FastRpcCbIdx   = cbIdx;
    Ctx->FastRpcNumSmrg = ro.NumSmrg;
    Ctx->FastRpcNumCb   = ro.NumCb;
    Ctx->FastRpcSmmuOk  = 1U;
    return STATUS_SUCCESS;

fail_cb_unmap:
    if (Ctx->FastRpcSmmuCbBase != NULL) {
        MmUnmapIoSpace((PVOID)Ctx->FastRpcSmmuCbBase, UKE_SMMU_PAGE_SIZE);
        Ctx->FastRpcSmmuCbBase = NULL;
    }
    if (Ctx->FastRpcSmmuHandle != UKE_ARB_INVALID_SMMU) {
        (VOID)UkeArbSmmuRelease(&Ctx->Arb, Ctx->FastRpcSmmuHandle, TRUE, 0ULL);
        Ctx->FastRpcSmmuHandle = UKE_ARB_INVALID_SMMU;
    }
    return STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS UkeAdspFastRpcDoInvoke(
    _Inout_ PUKE_ADSP_CTX Ctx,
    _In_opt_ WDFREQUEST Request,
    _In_ INT32 WireClientId,
    _In_ UINT32 PdType,
    _In_ UINT32 Handle,
    _In_ UINT32 Sc,
    _In_ UINT32 TimeoutMs,
    _In_ const UINT32 BufLen[UKE_FASTRPC_MAX_BUFS],
    _In_ const UINT32 BufOff[UKE_FASTRPC_MAX_BUFS],
    _In_opt_ const UINT8 *InData,
    _In_ UINT32 InDataLen,
    _Out_opt_ UINT8 *OutData,
    _In_ UINT32 OutDataCap,
    _Out_ INT32 *OutDspRetval
)
{
    UINT8 msgWire[UKE_FASTRPC_SMQ_MSG_BYTES];
    UKE_FASTRPC_PACK_PLAN plan;
    UINT32 packetBytes = UkeFastRpcPacketBytes(Sc, BufLen);
    KIRQL irql;
    int slotIndex;
    UKE_FASTRPC_SLOT *slot;
    UINT8 *dmaVa;
    BOOLEAN submitted = FALSE;
    BOOLEAN peerCompletedWithListener = FALSE;
    UINT32 peerTrace = 0U;
    UINT32 rxBefore = 0U, unmatchedBefore = 0U, listenerTid = 0U;
    UINT32 rxDelta, unmatchedDelta, rxLen, rxFlags;
    UINT64 rxCtx, requestCtx;
    PIRP irp = Request ? WdfRequestWdmGetIrp(Request) : NULL;
    INT32 wireTid = HandleToLong(irp && irp->Tail.Overlay.Thread ?
        PsGetThreadId(irp->Tail.Overlay.Thread) : PsGetCurrentThreadId());
    BOOLEAN isListener = PdType == UKE_FASTRPC_PD_SENSORS &&
        Handle == UKE_FASTRPC_STATIC_HANDLE_LISTENER && Sc == UKE_FASTRPC_SCALARS(4U, 2U, 2U);
    UINT64 dmaBaseIova = UKE_FASTRPC_SMMU_SID_PREFIX | UKE_FASTRPC_IOVA_BASE;
    BOOLEAN infiniteWait = (isListener && TimeoutMs == 0xFFFFFFFFU) ? TRUE : FALSE;
    UINT32 clampedTmoMs = UkeAdspClampTimeoutMs(TimeoutMs, 5000U);
    ULONGLONG sendDeadline;
    ULONGLONG deadline;
    UINT32 err = UKE_ADSP_ERR_AGAIN;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    *OutDspRetval = -1;
    if (PdType > UKE_FASTRPC_PD_SENSORS || packetBytes == 0U) {
        return STATUS_INVALID_PARAMETER;
    }
    if (!UkeFastRpcValidateOutbufs(Sc, BufLen, BufOff, OutDataCap)) {
        return STATUS_INVALID_PARAMETER;
    }
    if (UKE_FASTRPC_SC_OUTBUFS(Sc) > 0U && OutData == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    {
        UINT32 inBufs = UKE_FASTRPC_SC_INBUFS(Sc);
        UINT32 bi;
        for (bi = 0U; bi < inBufs; ++bi) {
            UINT32 len = BufLen[bi];
            if (len != 0U && (InData == NULL || BufOff[bi] > InDataLen || len > InDataLen - BufOff[bi])) {
                return STATUS_INVALID_PARAMETER;
            }
        }
    }
    if (Ctx->GlinkStarted == 0U || !UkeAdspRecoveryAllowsNewIoctl(&Ctx->Recovery)) {
        return STATUS_DEVICE_NOT_READY;
    }
    WdfWaitLockAcquire(Ctx->FastRpcLock, NULL);
    status = UkeAdspFastRpcEnsureSmmu(Ctx);
    WdfWaitLockRelease(Ctx->FastRpcLock);
    if (!NT_SUCCESS(status)) return status;
    WdfWaitLockAcquire(Ctx->GlinkLock, NULL);
    err = UkeAdspGlinkGetUpMask(&Ctx->Glink) & (1U << UKE_ADSP_CH_FASTRPC);
    WdfWaitLockRelease(Ctx->GlinkLock);
    if (!err) {
        return STATUS_DEVICE_NOT_READY;
    }
    err = UKE_ADSP_ERR_AGAIN;

    sendDeadline = UkeAdspNowMs() + (infiniteWait ? 5000ULL : (ULONGLONG)clampedTmoMs);
    deadline = infiniteWait ? 0xFFFFFFFFFFFFFFFFULL : sendDeadline;
    for (;;) {
        if (!UkeAdspTransportRunning(Ctx) || (Request && WdfRequestIsCanceled(Request))) {
            return KeReadStateEvent(&Ctx->FatalEvent) != 0 ? STATUS_IO_DEVICE_ERROR : STATUS_CANCELLED;
        }
        KeAcquireSpinLock(&Ctx->RingLock, &irql);
        {
            UINT32 fileClientId = 0U;
            if (Request != NULL) {
                WDFFILEOBJECT fobj = WdfRequestGetFileObject(Request);
                if (fobj != NULL) {
                    PUKE_ADSP_FILE_CTX fctx = UkeAdspGetFileCtx(fobj);
                    if (fctx != NULL) {
                        fileClientId = fctx->ClientHandleId;
                    }
                }
            }
            slotIndex = UkeFastRpcReserveEx(
                Ctx->FastRpcSlots,
                packetBytes,
                Ctx->FastRpcSeq + 1U,
                PdType,
                Ctx->Recovery.DspEpoch,
                fileClientId,
                UKE_FASTRPC_DEFAULT_CLIENT_MAX_SLOTS,
                UKE_FASTRPC_DEFAULT_CLIENT_MAX_BYTES,
                &Ctx->FastRpcStats
            );
        }
        if (slotIndex >= 0) {
            Ctx->FastRpcSeq++;
            KeClearEvent(&Ctx->FastRpcDone[slotIndex]);
            rxBefore = Ctx->FastRpcRxCount;
            unmatchedBefore = Ctx->FastRpcRxUnmatched;
            listenerTid = Ctx->FastRpcListenerTid;
        }
        KeReleaseSpinLock(&Ctx->RingLock, irql);
        if (slotIndex == -2) return STATUS_INSUFFICIENT_RESOURCES;
        if (slotIndex >= 0) break;
        if (UkeAdspNowMs() >= sendDeadline) return STATUS_DEVICE_BUSY;
        UkeAdspWaitTransport(Ctx, NULL, 2U);
    }
    slot = &Ctx->FastRpcSlots[slotIndex];
    requestCtx = slot->Ctx;
    dmaVa = Ctx->FastRpcDmaVa + slot->Offset;

    if (!UkeFastRpcPackInvoke(
            dmaVa, dmaBaseIova + slot->Offset, packetBytes,
            WireClientId, wireTid, requestCtx, Handle, Sc,
            BufLen, BufOff, InData, InDataLen, msgWire, &plan)) {
        status = STATUS_INVALID_PARAMETER;
        goto done;
    }

    UkeArmDcCivacRange(dmaVa, plan.PktSize);
    KeMemoryBarrier();

    status = STATUS_IO_TIMEOUT;
    while (UkeAdspTransportRunning(Ctx)) {
        if (Request != NULL && WdfRequestIsCanceled(Request)) {
            status = STATUS_CANCELLED;
            goto done;
        }
        WdfWaitLockAcquire(Ctx->GlinkLock, NULL);
        err = UkeAdspGlinkTrySend(&Ctx->Glink, UKE_ADSP_CH_FASTRPC, msgWire, UKE_FASTRPC_SMQ_MSG_BYTES);
        if (err == UKE_ADSP_ERR_AGAIN) {
            (void)UkeAdspGlinkPollRx(&Ctx->Glink);
        }
        WdfWaitLockRelease(Ctx->GlinkLock);
        if (err != UKE_ADSP_ERR_AGAIN || UkeAdspNowMs() >= sendDeadline) {
            break;
        }
        UkeAdspWaitTransport(Ctx, NULL, 2U);
    }
    if (err != UKE_ADSP_OK) {
        goto done;
    }

    submitted = TRUE;
    if (Request == NULL) {
        InterlockedIncrement(&Ctx->IpccActiveCalls);
    }
    InterlockedIncrement(&Ctx->FastRpcInvokes);
    KeSetEvent(&Ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
    if (isListener) {
        KeAcquireSpinLock(&Ctx->RingLock, &irql);
        Ctx->FastRpcListenerMask |= 1U << slotIndex;
        Ctx->FastRpcListenerTid = (UINT32)wireTid;
        KeReleaseSpinLock(&Ctx->RingLock, irql);
        (void)InterlockedExchange(&Ctx->FastRpcSawListener, 1);
    }

    /* Fast-path sub-millisecond RX poll burst (max 800 us) so back-to-back FastRPC
     * calls (e.g. sensorspd registry loading) do not stall on the 15.6 ms system tick
     * and trip ADSP sns_watchdog.c:110. Falls back to WaitForMultipleObjects when idle. */
    {
        UINT32 burst;
        for (burst = 0U; burst < 16U && UkeAdspTransportRunning(Ctx); ++burst) {
            BOOLEAN readyNow;
            KeAcquireSpinLock(&Ctx->RingLock, &irql);
            readyNow = (slot->Done != 0U) ? TRUE : FALSE;
            KeReleaseSpinLock(&Ctx->RingLock, irql);
            if (readyNow) {
                break;
            }
            UkeAdspDelayUs(NULL, 50U);
            WdfWaitLockAcquire(Ctx->GlinkLock, NULL);
            (void)UkeAdspGlinkPollRx(&Ctx->Glink);
            WdfWaitLockRelease(Ctx->GlinkLock);
        }
    }

    PUKE_ADSP_RX_WAIT rxWait = NULL;
    BOOLEAN passiveListener = FALSE;
    if (isListener && infiniteWait && Request != NULL) {
        status = UkeAdspMarkRxWait(Request, &rxWait);
        if (!NT_SUCCESS(status)) {
            goto done;
        }
        passiveListener = TRUE;
        InterlockedDecrement(&Ctx->IpccActiveCalls);
        status = STATUS_IO_TIMEOUT;
    }

    while (UkeAdspTransportRunning(Ctx)) {
        if ((passiveListener && KeReadStateEvent(&rxWait->Cancelled) != 0) ||
            (!passiveListener && Request != NULL && WdfRequestIsCanceled(Request))) {
            status = STATUS_CANCELLED;
            break;
        }
        KeAcquireSpinLock(&Ctx->RingLock, &irql);
        if (slot->Done != 0U) {
            *OutDspRetval = slot->Retval;
            status = STATUS_SUCCESS;
            if (!isListener) {
                UINT32 i;
                for (i = 0U; i < UKE_FASTRPC_SLOT_COUNT; ++i) {
                    if ((Ctx->FastRpcListenerMask & (1U << i)) && !Ctx->FastRpcSlots[i].Done) {
                        peerCompletedWithListener = TRUE;
                        break;
                    }
                }
            }
        }
        KeReleaseSpinLock(&Ctx->RingLock, irql);
        if (status == STATUS_SUCCESS) {
            UkeArmDcCivacRange(dmaVa, plan.PktSize);
            KeMemoryBarrier();
            if (plan.OutBufs > 0U &&
                (OutData == NULL || !UkeFastRpcUnpackOutbufs(dmaVa, packetBytes, &plan, BufOff, OutData, OutDataCap))) {
                status = STATUS_INVALID_PARAMETER;
            }
            break;
        }
        if (!infiniteWait && UkeAdspNowMs() >= deadline) {
            break;
        }
        if (passiveListener) {
            UkeAdspWaitForRx(Ctx, &Ctx->FastRpcDone[slotIndex], rxWait, NULL);
        } else {
            UkeAdspWaitTransport(Ctx, &Ctx->FastRpcDone[slotIndex], 10U);
        }
    }
    if (passiveListener) {
        InterlockedIncrement(&Ctx->IpccActiveCalls);
        status = UkeAdspUnmarkRxWait(Request, rxWait, status);
    }
    if (status != STATUS_SUCCESS && InterlockedCompareExchange(&Ctx->Stopping, 0, 0) != 0) {
        status = STATUS_CANCELLED;
    }

done:
    if (KeReadStateEvent(&Ctx->FatalEvent) != 0) {
        status = STATUS_IO_DEVICE_ERROR;
    }
    if (submitted && Request == NULL) {
        InterlockedDecrement(&Ctx->IpccActiveCalls);
    }
    {
        BOOLEAN wasAbandonedNow = FALSE;
        ULONGLONG nowMs = UkeAdspNowMs();
        KeAcquireSpinLock(&Ctx->RingLock, &irql);
        rxDelta = Ctx->FastRpcRxCount - rxBefore;
        unmatchedDelta = Ctx->FastRpcRxUnmatched - unmatchedBefore;
        rxLen = Ctx->FastRpcLastRxLen;
        rxFlags = Ctx->FastRpcLastRxFlags;
        rxCtx = Ctx->FastRpcLastRxCtx;
        Ctx->FastRpcListenerMask &= ~(1U << slotIndex);
        UkeFastRpcReleaseEx(slot, submitted, nowMs);
        if (slot->Abandoned != 0U) {
            wasAbandonedNow = TRUE;
            UkeAdspRecoveryOnInvokeAbandoned(&Ctx->Recovery, Ctx->FastRpcSlots, nowMs);
        }
        KeReleaseSpinLock(&Ctx->RingLock, irql);
        if (wasAbandonedNow) {
            UKE_TRACE_ERROR(g_UkeAdspTrace, "FastRpcAbandoned", status, Ctx->Recovery.State, (UINT32)slotIndex);
        }
    }
    UNREFERENCED_PARAMETER(peerTrace);
    UNREFERENCED_PARAMETER(rxDelta);
    UNREFERENCED_PARAMETER(unmatchedDelta);
    UNREFERENCED_PARAMETER(rxLen);
    UNREFERENCED_PARAMETER(rxFlags);
    UNREFERENCED_PARAMETER(rxCtx);
    UNREFERENCED_PARAMETER(listenerTid);
    UNREFERENCED_PARAMETER(requestCtx);
    if (peerCompletedWithListener && NT_SUCCESS(status)) {
        (void)InterlockedExchange(&Ctx->FastRpcSawPeer, 1);
    }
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
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t info = 0U;
    BOOLEAN transport = IoControlCode != IOCTL_UKE_ADSP_GET_STATUS;
    BOOLEAN active = transport && IoControlCode != IOCTL_UKE_ADSP_QRTR_RECV;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    if (!ExAcquireRundownProtection(&ctx->FastRpcRundown)) {
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
        ExReleaseRundownProtection(&ctx->FastRpcRundown);
        WdfRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (transport) {
        if (KeReadStateEvent(&ctx->FatalEvent) != 0) {
            ExReleaseRundownProtection(&ctx->FastRpcRundown);
            WdfRequestComplete(Request, STATUS_DEVICE_NOT_CONNECTED);
            return;
        }
        if (active && InterlockedIncrement(&ctx->IpccActiveCalls) == 1) {
            KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
        }
    }
    switch (IoControlCode) {
    case IOCTL_UKE_ADSP_GET_STATUS: {
        UKE_ADSP_STATUS *outSt = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*outSt), (PVOID *)&outSt, NULL);
        if (NT_SUCCESS(status)) {
            WdfWaitLockAcquire(ctx->GlinkLock, NULL);
            RtlZeroMemory(outSt, sizeof(*outSt));
            outSt->Stage              = ctx->Stage;
            outSt->LastError          = ctx->LastError;
            outSt->LastSmcR0          = ctx->LastSmcR0;
            outSt->LastSmcR1          = ctx->LastSmcR1;
            outSt->SlaveKernelVal     = ctx->SlaveKernelVal;
            outSt->HandoverDone       = ctx->HandoverDone;
            outSt->BootTimeMs         = ctx->BootTimeMs;
            outSt->GlinkVersionAgreed = ctx->Glink.VersionAgreed;
            outSt->GlinkRxMsgs        = ctx->Glink.RxMsgs;
            outSt->GlinkTxMsgs        = ctx->Glink.TxMsgs;
            outSt->ChannelUpMask      = UkeAdspGlinkGetUpMask(&ctx->Glink);
            outSt->ApmSpfReady        = ctx->ApmSpfReady;
            outSt->ApmSpfStatus       = ctx->ApmSpfStatus;
            outSt->QrtrHelloRx        = ctx->Qrtr.HelloReceived;
            outSt->QrtrRemoteNode     = ctx->Qrtr.RemoteNode;
            outSt->QrtrServlocReqs    = ctx->Qrtr.ServlocReqs;
            outSt->QrtrServlocAns     = ctx->Qrtr.ServlocAnswers;
            outSt->QrtrRemoteSvcCount = ctx->Qrtr.RemoteSvcCount;
            outSt->UnknownOpenCount   = ctx->Glink.UnknownOpenCount;
            RtlCopyMemory(outSt->CrashReason, ctx->CrashReason, sizeof(outSt->CrashReason));
            RtlCopyMemory(outSt->UnknownNames, ctx->Glink.UnknownNames, sizeof(outSt->UnknownNames));
            RtlCopyMemory(outSt->RemoteSvcs, ctx->Qrtr.RemoteSvcs, sizeof(outSt->RemoteSvcs));
            WdfWaitLockRelease(ctx->GlinkLock);
            info = sizeof(*outSt);
        }
        break;
    }

    case IOCTL_UKE_ADSP_GLINK_SEND: {
        UKE_ADSP_GLINK_MSG *inMsg = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*inMsg), (PVOID *)&inMsg, NULL);
        if (NT_SUCCESS(status)) {
            if (inMsg->ChannelIndex >= UKE_ADSP_MAX_CHANNELS || inMsg->Length == 0U ||
                inMsg->Length > UKE_ADSP_MAX_IOCTL_PAYLOAD || ctx->GlinkStarted == 0U) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                ULONGLONG deadline = UkeAdspNowMs() + (ULONGLONG)UkeAdspClampTimeoutMs(inMsg->TimeoutMs, 1000U);
                UINT32 err = UKE_ADSP_ERR_AGAIN;
                while (UkeAdspTransportRunning(ctx)) {
                    if (WdfRequestIsCanceled(Request)) {
                        status = STATUS_CANCELLED;
                        err = UKE_ADSP_ERR_TIMEOUT;
                        break;
                    }
                    WdfWaitLockAcquire(ctx->GlinkLock, NULL);
                    err = UkeAdspGlinkTrySend(&ctx->Glink, inMsg->ChannelIndex, inMsg->Data, inMsg->Length);
                    if (err == UKE_ADSP_ERR_AGAIN) {
                        (void)UkeAdspGlinkPollRx(&ctx->Glink);
                    }
                    WdfWaitLockRelease(ctx->GlinkLock);
                    if (err != UKE_ADSP_ERR_AGAIN || UkeAdspNowMs() >= deadline) {
                        break;
                    }
                    UkeAdspWaitTransport(ctx, NULL, 2U);
                }
                if (status != STATUS_CANCELLED) {
                    status = (err == UKE_ADSP_OK) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
                }
                if (NT_SUCCESS(status)) {
                    KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
                }
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_GLINK_RECV: {
        UKE_ADSP_GLINK_MSG *inReq = NULL;
        UKE_ADSP_GLINK_MSG *outRsp = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*inReq), (PVOID *)&inReq, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*outRsp), (PVOID *)&outRsp, NULL);
        }
        if (NT_SUCCESS(status)) {
            UINT32 ch = inReq->ChannelIndex;
            if (ch >= UKE_ADSP_MAX_CHANNELS) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                ULONGLONG deadline = UkeAdspNowMs() + (ULONGLONG)UkeAdspClampTimeoutMs(inReq->TimeoutMs, 500U);
                status = STATUS_IO_TIMEOUT;
                while (UkeAdspTransportRunning(ctx)) {
                    if (WdfRequestIsCanceled(Request)) {
                        status = STATUS_CANCELLED;
                        break;
                    }
                    if (UkeAdspPopGlinkMsg(ctx, ch, outRsp)) {
                        status = STATUS_SUCCESS;
                        info = sizeof(*outRsp);
                        break;
                    }
                    if (UkeAdspNowMs() >= deadline) {
                        break;
                    }
                    UkeAdspWaitTransport(ctx, &ctx->GlinkRxEvent[ch], 5U);
                }
                if (status != STATUS_SUCCESS && InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
                    status = STATUS_CANCELLED;
                }
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_GPR_XCHG: {
        UKE_ADSP_GPR_XCHG_REQ *req = NULL;
        UKE_ADSP_GPR_XCHG_RSP *rsp = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*rsp), (PVOID *)&rsp, NULL);
        }
        if (NT_SUCCESS(status)) {
            if (req->TxPayloadLen > (UKE_ADSP_MAX_IOCTL_PAYLOAD - UKE_GPR_HEADER_BYTES) || ctx->GlinkStarted == 0U) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                UINT8 *wire = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, UKE_ADSP_MAX_IOCTL_PAYLOAD, UKE_ADSP_POOL_TAG);
                if (wire == NULL) {
                    status = STATUS_INSUFFICIENT_RESOURCES;
                } else {
                    UKE_GPR_PACKET pkt;
                    UINT32 wireLen, err = UKE_ADSP_ERR_AGAIN;
                    UINT32 matchPort  = req->SrcPort;
                    UINT32 matchToken = req->Token;
                    ULONGLONG deadline = UkeAdspNowMs() + (ULONGLONG)UkeAdspClampTimeoutMs(req->TimeoutMs, 2000U);

                    RtlZeroMemory(&pkt, sizeof(pkt));
                    pkt.DstDomain = req->DstDomain ? req->DstDomain : UKE_GPR_DOMAIN_ADSP;
                    pkt.SrcDomain = UKE_GPR_DOMAIN_APPS;
                    pkt.SrcPort   = matchPort;
                    pkt.DstPort   = req->DstPort;
                    pkt.Token     = matchToken;
                    pkt.Opcode    = req->Opcode;
                    wireLen = UkeGprEncode(wire, UKE_ADSP_MAX_IOCTL_PAYLOAD, &pkt, req->TxPayload, req->TxPayloadLen);

                    while (wireLen > 0U && UkeAdspTransportRunning(ctx)) {
                        if (WdfRequestIsCanceled(Request)) {
                            status = STATUS_CANCELLED;
                            err = UKE_ADSP_ERR_TIMEOUT;
                            break;
                        }
                        WdfWaitLockAcquire(ctx->GlinkLock, NULL);
                        err = UkeAdspGlinkTrySend(&ctx->Glink, UKE_ADSP_CH_ADSP_APPS, wire, wireLen);
                        if (err == UKE_ADSP_ERR_AGAIN) {
                            (void)UkeAdspGlinkPollRx(&ctx->Glink);
                        }
                        WdfWaitLockRelease(ctx->GlinkLock);
                        if (err != UKE_ADSP_ERR_AGAIN || UkeAdspNowMs() >= deadline) {
                            break;
                        }
                        UkeAdspWaitTransport(ctx, NULL, 2U);
                    }
                    ExFreePoolWithTag(wire, UKE_ADSP_POOL_TAG);

                    if (status == STATUS_CANCELLED) {
                        /* Request canceled while waiting to send. */
                    } else if (err != UKE_ADSP_OK) {
                        status = STATUS_IO_TIMEOUT;
                    } else {
                        KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
                        status = STATUS_IO_TIMEOUT;
                        while (UkeAdspTransportRunning(ctx)) {
                            if (WdfRequestIsCanceled(Request)) {
                                status = STATUS_CANCELLED;
                                break;
                            }
                            if (UkeAdspPopGprMatch(ctx, matchPort, matchToken, rsp)) {
                                status = STATUS_SUCCESS;
                                info = sizeof(*rsp);
                                break;
                            }
                            if (UkeAdspNowMs() >= deadline) {
                                break;
                            }
                            UkeAdspWaitTransport(ctx, &ctx->GlinkRxEvent[UKE_ADSP_CH_ADSP_APPS], 5U);
                        }
                        if (status != STATUS_SUCCESS && InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
                            status = STATUS_CANCELLED;
                        }
                    }
                }
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_QRTR_SEND: {
        UKE_ADSP_QRTR_PACKET_IO *inIo = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*inIo), (PVOID *)&inIo, NULL);
        if (NT_SUCCESS(status)) {
            if (inIo->Length == 0U || inIo->Length > UKE_ADSP_MAX_IOCTL_PAYLOAD || ctx->GlinkStarted == 0U) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                ULONGLONG deadline = UkeAdspNowMs() + UkeAdspClampTimeoutMs(inIo->TimeoutMs, 1000U);
                status = STATUS_IO_TIMEOUT;
                while (UkeAdspTransportRunning(ctx)) {
                    UINT32 err;

                    if (WdfRequestIsCanceled(Request)) {
                        status = STATUS_CANCELLED;
                        break;
                    }
                    WdfWaitLockAcquire(ctx->GlinkLock, NULL);
                    err = UkeAdspQrtrSendData(&ctx->Qrtr, inIo->LocalPort, inIo->RemoteNode, inIo->RemotePort,
                                             inIo->Data, inIo->Length);
                    if (err == UKE_ADSP_ERR_AGAIN) {
                        (void)UkeAdspGlinkPollRx(&ctx->Glink);
                    }
                    WdfWaitLockRelease(ctx->GlinkLock);
                    if (err == UKE_ADSP_OK) {
                        status = STATUS_SUCCESS;
                        KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
                        break;
                    }
                    if (err != UKE_ADSP_ERR_AGAIN || UkeAdspNowMs() >= deadline) {
                        break;
                    }
                    UkeAdspWaitTransport(ctx, NULL, 2U);
                }
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_QRTR_RECV: {
        UKE_ADSP_QRTR_PACKET_IO *inIo = NULL;
        UKE_ADSP_QRTR_PACKET_IO *outIo = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*inIo), (PVOID *)&inIo, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*outIo), (PVOID *)&outIo, NULL);
        }
        if (NT_SUCCESS(status)) {
            UINT32 port = inIo->LocalPort;
            PKEVENT ready = UkeAdspQrtrEvent(ctx, port);
            BOOLEAN infinite = port == UKE_ADSP_QRTR_TFTP_PORT && inIo->TimeoutMs == MAXULONG;
            ULONGLONG deadline = UkeAdspNowMs() + (ULONGLONG)UkeAdspClampTimeoutMs(inIo->TimeoutMs, 500U);
            PUKE_ADSP_RX_WAIT wait;
            status = UkeAdspMarkRxWait(Request, &wait);
            if (!NT_SUCCESS(status)) {
                break;
            }
            status = STATUS_IO_TIMEOUT;
            while (UkeAdspTransportRunning(ctx)) {
                if (KeReadStateEvent(&wait->Cancelled) != 0) {
                    status = STATUS_CANCELLED;
                    break;
                }
                if (UkeAdspPopQrtrMsg(ctx, port, outIo)) {
                    status = STATUS_SUCCESS;
                    info = sizeof(*outIo);
                    break;
                }
                if (infinite) {
                    UkeAdspWaitForRx(ctx, ready, wait, NULL);
                    continue;
                }
                ULONGLONG now = UkeAdspNowMs();
                if (now >= deadline) {
                    break;
                }
                LARGE_INTEGER remaining;
                /* The two system services have dedicated events. Keep a bounded
                 * sweep for other ports that still share the legacy event. */
                ULONG ms = (ULONG)(deadline - now);
                if (ready == &ctx->QrtrRxEvent && ms > 5U) {
                    ms = 5U;
                }
                remaining.QuadPart = -(LONGLONG)ms * 10000LL;
                UkeAdspWaitForRx(ctx, ready, wait, &remaining);
            }
            status = UkeAdspUnmarkRxWait(Request, wait, status);
            if (!NT_SUCCESS(status)) {
                info = 0U;
            }
            if (status != STATUS_SUCCESS && InterlockedCompareExchange(&ctx->Stopping, 0, 0) != 0) {
                status = STATUS_CANCELLED;
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_QRTR_LOOKUP: {
        UKE_ADSP_QRTR_LOOKUP_REQ *req = NULL;
        UKE_ADSP_QRTR_LOOKUP_RSP *rsp = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*rsp), (PVOID *)&rsp, NULL);
        }
        if (NT_SUCCESS(status)) {
            UKE_ADSP_QRTR_SVC_ENTRY ent;
            UINT32 qSvc  = req->Service;
            UINT32 qInst = req->Instance;
            UINT32 err;
            /* METHOD_BUFFERED aliases req & rsp to the same SystemBuffer: read inputs BEFORE zeroing rsp! */
            RtlZeroMemory(rsp, sizeof(*rsp));
            WdfWaitLockAcquire(ctx->GlinkLock, NULL);
            err = UkeAdspQrtrLookup(&ctx->Qrtr, qSvc, qInst, &ent);
            WdfWaitLockRelease(ctx->GlinkLock);
            if (err == UKE_ADSP_OK) {
                rsp->Found    = 1U;
                rsp->Service  = ent.Service;
                rsp->Instance = ent.Instance;
                rsp->Node     = ent.Node;
                rsp->Port     = ent.Port;
            }
            info = sizeof(*rsp);
        }
        break;
    }

    case IOCTL_UKE_ADSP_QRTR_ANNOUNCE_TFTP: {
        if (ctx->GlinkStarted == 0U) {
            status = STATUS_DEVICE_NOT_READY;
        } else {
            UINT32 dstNode, err;
            WdfWaitLockAcquire(ctx->GlinkLock, NULL);
            dstNode = (ctx->Qrtr.RemoteNode != 0xFFFFFFFFU) ? ctx->Qrtr.RemoteNode : UKE_ADSP_QRTR_NODE_BCAST;
            err = UkeAdspQrtrAnnounceTftp(&ctx->Qrtr, dstNode);
            WdfWaitLockRelease(ctx->GlinkLock);
            status = (err == UKE_ADSP_OK) ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
            if (NT_SUCCESS(status)) {
                KeSetEvent(&ctx->WakeEvent, IO_NO_INCREMENT, FALSE);
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_FASTRPC_ATTACH: {
        UKE_ADSP_FASTRPC_ATTACH_REQ *req = NULL;
        UKE_ADSP_FASTRPC_ATTACH_RSP *rsp = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*req), (PVOID *)&req, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*rsp), (PVOID *)&rsp, NULL);
        }
        if (NT_SUCCESS(status)) {
            UINT32 pdType = req->PdType;
            UINT32 tmoMs  = UkeAdspClampTimeoutMs(req->TimeoutMs, 5000U);
            UINT32 clientId = 1U;
            INT32  dspRet = -1;
            UINT32 bufLen[UKE_FASTRPC_MAX_BUFS];
            UINT32 bufOff[UKE_FASTRPC_MAX_BUFS];
            UINT8  cidWire[4];

            if (pdType > UKE_FASTRPC_PD_SENSORS) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                RtlZeroMemory(rsp, sizeof(*rsp));
                RtlZeroMemory(bufLen, sizeof(bufLen));
                RtlZeroMemory(bufOff, sizeof(bufOff));
                bufLen[0] = 4U;
                cidWire[0] = (UINT8)(clientId & 0xFFU);
                cidWire[1] = (UINT8)((clientId >> 8U) & 0xFFU);
                cidWire[2] = (UINT8)((clientId >> 16U) & 0xFFU);
                cidWire[3] = (UINT8)((clientId >> 24U) & 0xFFU);

                status = UkeAdspFastRpcDoInvoke(
                    ctx, Request, 0, pdType, UKE_FASTRPC_INIT_HANDLE,
                    UKE_FASTRPC_SCALARS(UKE_FASTRPC_RMID_INIT_ATTACH, 1U, 0U),
                    tmoMs, bufLen, bufOff, cidWire, sizeof(cidWire), NULL, 0U, &dspRet
                );

                rsp->DspRetval = dspRet;
                rsp->ClientId  = clientId;
                rsp->SmmuOk    = ctx->FastRpcSmmuOk;
                if (NT_SUCCESS(status)) {
                    WDFFILEOBJECT fobj = WdfRequestGetFileObject(Request);
                    if (fobj != NULL) {
                        PUKE_ADSP_FILE_CTX fctx = UkeAdspGetFileCtx(fobj);
                        if (fctx != NULL) {
                            fctx->FastRpcAttached = TRUE;
                            fctx->AttachedPdMask |= (1U << pdType);
                            fctx->AttachedClientId = clientId;
                        }
                    }
                }
                UKE_TRACE_LIFECYCLE(g_UkeAdspTrace, "FastRpcAttach", status, pdType);
                info = sizeof(*rsp);
            }
        }
        break;
    }

    case IOCTL_UKE_ADSP_FASTRPC_INVOKE: {
        UKE_ADSP_FASTRPC_INVOKE_IO *io = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(*io), (PVOID *)&io, NULL);
        if (NT_SUCCESS(status)) {
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(*io), (PVOID *)&io, NULL);
        }
        if (NT_SUCCESS(status)) {
            if (io->PdType > UKE_FASTRPC_PD_SENSORS || io->DataLen > UKE_FASTRPC_MAX_DATA_BYTES) {
                status = STATUS_INVALID_PARAMETER;
            } else {
                INT32 dspRet = -1;
                UINT32 inDataLen = io->DataLen ? io->DataLen : UKE_FASTRPC_MAX_DATA_BYTES;
                UINT32 tmoMs = io->TimeoutMs ? io->TimeoutMs : 5000U;
                status = UkeAdspFastRpcDoInvoke(
                    ctx, Request, (INT32)io->ClientId, io->PdType, io->Handle, io->Sc,
                    tmoMs, io->BufLen, io->BufOff, io->Data, inDataLen,
                    io->Data, UKE_FASTRPC_MAX_DATA_BYTES, &dspRet
                );
                io->DspRetval = dspRet;
                if (NT_SUCCESS(status)) {
                    info = sizeof(*io);
                }
            }
        }
        break;
    }

    default:
        break;
    }

    if (active) {
        InterlockedDecrement(&ctx->IpccActiveCalls);
    }
    if (transport) {
        if (KeReadStateEvent(&ctx->FatalEvent) != 0) {
            status = STATUS_IO_DEVICE_ERROR;
            info = 0U;
        }
    }
    ExReleaseRundownProtection(&ctx->FastRpcRundown);
    WdfRequestCompleteWithInformation(Request, status, info);
}

/* =========================================================================
 * KMDF PnP / Power Callbacks
 * ========================================================================= */

static volatile UINT8 *UkeAdspMapMmio(_In_ UINT64 PhysAddr, _In_ UINT32 Span)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)PhysAddr;
    return (volatile UINT8 *)MmMapIoSpaceEx(pa, Span, PAGE_READWRITE | PAGE_NOCACHE);
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesRaw);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    ctx->SmemBase  = UkeAdspMapMmio(UKE_ADSP_SMEM_PHYS_BASE, UKE_ADSP_SMEM_SPAN);
    ctx->TcsrBase  = UkeAdspMapMmio(UKE_ADSP_TCSR_LOCK3_PHYS_BASE, UKE_ADSP_TCSR_LOCK3_SPAN);
    ctx->QmpBase   = UkeAdspMapMmio(UKE_ADSP_AOSS_QMP_PHYS_BASE, UKE_ADSP_AOSS_QMP_SPAN);
    ctx->RscBase   = UkeAdspMapMmio(UKE_ADSP_APPS_RSC_PHYS_BASE, UKE_ADSP_APPS_RSC_SPAN);
    ctx->CmdDbBase = UkeAdspMapMmio(UKE_ADSP_CMDDB_PHYS_BASE, UKE_ADSP_CMDDB_SPAN);
    ctx->IpccBase  = UkeAdspMapMmio(UKE_ADSP_IPCC_PHYS_BASE, UKE_ADSP_IPCC_SPAN);

    ctx->PoolIpcrtr   = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 6U * 0x4400U, UKE_ADSP_POOL_TAG);
    ctx->PoolAdspApps = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 8U * 0x1000U, UKE_ADSP_POOL_TAG);
    ctx->PoolPmicRtr  = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 8U * 0x1000U, UKE_ADSP_POOL_TAG);
    ctx->PoolFastRpc  = (UINT8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, 8U * 0x1000U, UKE_ADSP_POOL_TAG);
    ctx->GlinkRing    = (UKE_ADSP_RX_SLOT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(UKE_ADSP_RX_SLOT) * UKE_ADSP_MAX_CHANNELS * UKE_ADSP_RX_RING_DEPTH, UKE_ADSP_POOL_TAG);
    ctx->QrtrRing     = (UKE_ADSP_QRTR_RX_SLOT *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(UKE_ADSP_QRTR_RX_SLOT) * UKE_ADSP_QRTR_RING_DEPTH, UKE_ADSP_POOL_TAG);

    if (ctx->SmemBase == NULL || ctx->TcsrBase == NULL || ctx->QmpBase == NULL ||
        ctx->RscBase == NULL || ctx->CmdDbBase == NULL || ctx->IpccBase == NULL ||
        ctx->PoolIpcrtr == NULL || ctx->PoolAdspApps == NULL || ctx->PoolPmicRtr == NULL ||
        ctx->PoolFastRpc == NULL || ctx->GlinkRing == NULL || ctx->QrtrRing == NULL) {
        ctx->LastError = 0x100U;
        UkeAdspFlushTelemetry(ctx);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Connect to uke-soc-arb asynchronously in UkeAdspWorkerThread (off PnP ROOT start thread). */
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(Device);
    HANDLE hThread = NULL;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(PreviousState);

    if (ctx->WorkerThread != NULL) {
        return STATUS_SUCCESS;
    }

    if (ctx->FastRpcDrained) {
        ExReInitializeRundownProtection(&ctx->FastRpcRundown);
        ctx->FastRpcDrained = FALSE;
    }
    InterlockedExchange(&ctx->FastRpcSawListener, 0);
    InterlockedExchange(&ctx->FastRpcSawPeer, 0);
    ctx->FastRpcPeerTraceCount = 0U;
    InterlockedExchange(&ctx->Stopping, 0);
    if (ctx->PmicNotification == NULL) {
        (void)UkeAdspOpenIpccCallback(UKE_ADSP_PMIC_NOTIFICATION_CALLBACK, &ctx->PmicNotification);
    }
    if (ctx->DisplayRegistration == NULL) {
        (void)PoRegisterPowerSettingCallback(WdfDeviceWdmGetDeviceObject(Device),
            &kConsoleDisplayState, UkeAdspDisplayChanged, ctx, &ctx->DisplayRegistration);
    }
    KeClearEvent(&ctx->StopEvent);
    KeClearEvent(&ctx->WakeEvent);
    UKE_TRACE_POWER(g_UkeAdspTrace, "D0Entry", (ULONG)PreviousState, STATUS_SUCCESS);

    if (KeReadStateEvent(&ctx->FatalEvent) != 0) {
        return STATUS_SUCCESS;
    }

    st = PsCreateSystemThread(&hThread, THREAD_ALL_ACCESS, NULL, NULL, NULL, UkeAdspWorkerThread, ctx);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = ObReferenceObjectByHandle(hThread, SYNCHRONIZE, *PsThreadType, KernelMode, (PVOID *)&ctx->WorkerThread, NULL);
    if (!NT_SUCCESS(st)) {
        ctx->WorkerThread = NULL;
        InterlockedExchange(&ctx->Stopping, 1);
        KeSetEvent(&ctx->StopEvent, IO_NO_INCREMENT, FALSE);
        /* Failed D0Entry can immediately release the mapped hardware. */
        (void)ZwWaitForSingleObject(hThread, FALSE, NULL);
    }
    ZwClose(hThread);
    return st;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(Device);
    UINT32 i;
    UNREFERENCED_PARAMETER(TargetState);

    InterlockedExchange(&ctx->Stopping, 1);
    KeSetEvent(&ctx->StopEvent, IO_NO_INCREMENT, FALSE);
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        KeSetEvent(&ctx->GlinkRxEvent[i], IO_NO_INCREMENT, FALSE);
    }
    for (i = 0U; i < UKE_FASTRPC_SLOT_COUNT; ++i) {
        KeSetEvent(&ctx->FastRpcDone[i], IO_NO_INCREMENT, FALSE);
    }
    KeSetEvent(&ctx->QrtrRxEvent, IO_NO_INCREMENT, FALSE);
    ExWaitForRundownProtectionRelease(&ctx->FastRpcRundown);
    ctx->FastRpcDrained = TRUE;

    if (ctx->WorkerThread != NULL) {
        (void)KeWaitForSingleObject(ctx->WorkerThread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(ctx->WorkerThread);
        ctx->WorkerThread = NULL;
    }

    /* ADSP-L1: Reset GLINK/rings on D0Exit so subsequent D0Entry re-negotiates cleanly. */
    WdfWaitLockAcquire(ctx->GlinkLock, NULL);
    ctx->GlinkStarted = 0U;
    ctx->ApmSpfReady  = 0U;
    WdfWaitLockRelease(ctx->GlinkLock);
    {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->RingLock, &oldIrql);
        for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
            ctx->GlinkRingHead[i]  = 0U;
            ctx->GlinkRingCount[i] = 0U;
        }
        ctx->QrtrRingHead  = 0U;
        ctx->QrtrRingCount = 0U;
        KeReleaseSpinLock(&ctx->RingLock, oldIrql);
    }
    UKE_TRACE_POWER(g_UkeAdspTrace, "D0Exit", (ULONG)TargetState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static VOID EvtDeviceFileCreate(
    _In_ WDFDEVICE Device,
    _In_ WDFREQUEST Request,
    _In_ WDFFILEOBJECT FileObject
)
{
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(Device);
    PUKE_ADSP_FILE_CTX fctx = UkeAdspGetFileCtx(FileObject);
    if (fctx != NULL) {
        RtlZeroMemory(fctx, sizeof(*fctx));
        fctx->ClientHandleId = (UINT32)InterlockedIncrement(&ctx->NextClientHandleId);
        if (fctx->ClientHandleId == 0U) {
            fctx->ClientHandleId = (UINT32)InterlockedIncrement(&ctx->NextClientHandleId);
        }
    }
    WdfRequestComplete(Request, STATUS_SUCCESS);
}

static VOID EvtFileCleanup(_In_ WDFFILEOBJECT FileObject)
{
    WDFDEVICE device = WdfFileObjectGetDevice(FileObject);
    PUKE_ADSP_CTX ctx = (device != NULL) ? UkeAdspGetCtx(device) : NULL;
    PUKE_ADSP_FILE_CTX fctx = UkeAdspGetFileCtx(FileObject);

    if (ctx == NULL || fctx == NULL || !fctx->FastRpcAttached) {
        return;
    }
    /* ADSP-F4 / Tier 2 Session Recovery: send RMID_INIT_RELEASE when an attached client closes. */
    if (ExAcquireRundownProtection(&ctx->FastRpcRundown)) {
        UINT32 pd;
        UkeAdspRecoveryOnSessionClosing(&ctx->Recovery);
        for (pd = 0U; pd <= UKE_FASTRPC_PD_SENSORS; ++pd) {
            if ((fctx->AttachedPdMask & (1U << pd)) != 0U && ctx->GlinkStarted != 0U) {
                UINT32 bufLen[UKE_FASTRPC_MAX_BUFS];
                UINT32 bufOff[UKE_FASTRPC_MAX_BUFS];
                INT32 dspRet = -1;
                RtlZeroMemory(bufLen, sizeof(bufLen));
                RtlZeroMemory(bufOff, sizeof(bufOff));
                (void)UkeAdspFastRpcDoInvoke(
                    ctx, NULL, (INT32)fctx->AttachedClientId, pd, UKE_FASTRPC_INIT_HANDLE,
                    UKE_FASTRPC_SCALARS(UKE_FASTRPC_RMID_INIT_RELEASE, 0U, 0U),
                    1000U, bufLen, bufOff, NULL, 0U, NULL, 0U, &dspRet
                );
            }
        }
        {
            KIRQL oldIrql;
            KeAcquireSpinLock(&ctx->RingLock, &oldIrql);
            UkeAdspRecoveryOnSessionDrained(&ctx->Recovery, ctx->FastRpcSlots, UkeAdspNowMs());
            KeReleaseSpinLock(&ctx->RingLock, oldIrql);
        }
        ExReleaseRundownProtection(&ctx->FastRpcRundown);
    }
    fctx->FastRpcAttached = FALSE;
    fctx->AttachedPdMask = 0U;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_ADSP_CTX ctx = UkeAdspGetCtx(Device);
    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->DisplayRegistration != NULL) {
        (void)PoUnregisterPowerSettingCallback(ctx->DisplayRegistration);
        ctx->DisplayRegistration = NULL;
    }
    if (ctx->PmicNotification != NULL) {
        ObDereferenceObject(ctx->PmicNotification);
        ctx->PmicNotification = NULL;
    }
    UkeAdspFastRpcTeardownSmmu(ctx);
    RtlZeroMemory(ctx->FastRpcSlots, sizeof(ctx->FastRpcSlots));

    if (ctx->QrtrRing != NULL)     { ExFreePoolWithTag(ctx->QrtrRing, UKE_ADSP_POOL_TAG);     ctx->QrtrRing = NULL; }
    if (ctx->GlinkRing != NULL)    { ExFreePoolWithTag(ctx->GlinkRing, UKE_ADSP_POOL_TAG);    ctx->GlinkRing = NULL; }
    if (ctx->PoolFastRpc != NULL)  { ExFreePoolWithTag(ctx->PoolFastRpc, UKE_ADSP_POOL_TAG);  ctx->PoolFastRpc = NULL; }
    if (ctx->PoolPmicRtr != NULL)  { ExFreePoolWithTag(ctx->PoolPmicRtr, UKE_ADSP_POOL_TAG);  ctx->PoolPmicRtr = NULL; }
    if (ctx->PoolAdspApps != NULL) { ExFreePoolWithTag(ctx->PoolAdspApps, UKE_ADSP_POOL_TAG); ctx->PoolAdspApps = NULL; }
    if (ctx->PoolIpcrtr != NULL)   { ExFreePoolWithTag(ctx->PoolIpcrtr, UKE_ADSP_POOL_TAG);   ctx->PoolIpcrtr = NULL; }

    if (ctx->IpccBase != NULL)  { MmUnmapIoSpace((PVOID)ctx->IpccBase, UKE_ADSP_IPCC_SPAN);           ctx->IpccBase = NULL; }
    if (ctx->CmdDbBase != NULL) { MmUnmapIoSpace((PVOID)ctx->CmdDbBase, UKE_ADSP_CMDDB_SPAN);         ctx->CmdDbBase = NULL; }
    if (ctx->RscBase != NULL)   { MmUnmapIoSpace((PVOID)ctx->RscBase, UKE_ADSP_APPS_RSC_SPAN);        ctx->RscBase = NULL; }
    if (ctx->QmpBase != NULL)   { MmUnmapIoSpace((PVOID)ctx->QmpBase, UKE_ADSP_AOSS_QMP_SPAN);        ctx->QmpBase = NULL; }
    if (ctx->TcsrBase != NULL)  { MmUnmapIoSpace((PVOID)ctx->TcsrBase, UKE_ADSP_TCSR_LOCK3_SPAN);     ctx->TcsrBase = NULL; }
    if (ctx->SmemBase != NULL)  { MmUnmapIoSpace((PVOID)ctx->SmemBase, UKE_ADSP_SMEM_SPAN);           ctx->SmemBase = NULL; }
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_OBJECT_ATTRIBUTES attrs;
    WDF_IO_QUEUE_CONFIG qCfg;
    DECLARE_CONST_UNICODE_STRING(devName, UKE_ADSP_DEVICE_NAME_W);
    DECLARE_CONST_UNICODE_STRING(symName, UKE_ADSP_SYMLINK_NAME_W);
    /* SYSTEM + Administrators full control; LocalService (S-1-5-19, WUDFHost for uke-sensors) RW; no WORLD access */
    DECLARE_CONST_UNICODE_STRING(sddlAdsp, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;LS)");
    WDFDEVICE device;
    PUKE_ADSP_CTX ctx;
    NTSTATUS st;

    UNREFERENCED_PARAMETER(Driver);

    st = WdfDeviceInitAssignName(DeviceInit, &devName);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = WdfDeviceInitAssignSDDLString(DeviceInit, &sddlAdsp);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnp.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnp.EvtDeviceD0Entry         = EvtDeviceD0Entry;
    pnp.EvtDeviceD0Exit          = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp);

    {
        WDF_FILEOBJECT_CONFIG fileCfg;
        WDF_OBJECT_ATTRIBUTES fileAttrs;
        WDF_FILEOBJECT_CONFIG_INIT(&fileCfg, EvtDeviceFileCreate, WDF_NO_EVENT_CALLBACK, EvtFileCleanup);
        fileCfg.FileObjectClass = WdfFileObjectWdfCanUseFsContext2;
        WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fileAttrs, UKE_ADSP_FILE_CTX);
        WdfDeviceInitSetFileObjectConfig(DeviceInit, &fileCfg, &fileAttrs);
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, UKE_ADSP_CTX);
    st = WdfDeviceCreate(&DeviceInit, &attrs, &device);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    ctx = UkeAdspGetCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ctx->Stopping = 1;
    UkeAdspRecoveryInit(&ctx->Recovery);
    ExInitializeRundownProtection(&ctx->FastRpcRundown);
    KeInitializeSpinLock(&ctx->RingLock);
    {
        UINT32 ch;
        for (ch = 0U; ch < UKE_ADSP_MAX_CHANNELS; ++ch) {
            KeInitializeEvent(&ctx->GlinkRxEvent[ch], SynchronizationEvent, FALSE);
        }
        for (ch = 0U; ch < UKE_FASTRPC_SLOT_COUNT; ++ch) {
            KeInitializeEvent(&ctx->FastRpcDone[ch], SynchronizationEvent, FALSE);
        }
    }
    KeInitializeEvent(&ctx->QrtrRxEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ctx->SscRxEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ctx->TftpRxEvent, SynchronizationEvent, FALSE);
    KeInitializeEvent(&ctx->StopEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ctx->FatalEvent, NotificationEvent, FALSE);
    KeInitializeEvent(&ctx->WakeEvent, SynchronizationEvent, FALSE);

    WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
    attrs.ParentObject = device;
    st = WdfWaitLockCreate(&attrs, &ctx->GlinkLock);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    st = WdfWaitLockCreate(&attrs, &ctx->FastRpcLock);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    st = WdfDeviceCreateSymbolicLink(device, &symName);
    if (!NT_SUCCESS(st)) {
        return st;
    }

    {
        WDF_OBJECT_ATTRIBUTES qAttrs;
        WDF_OBJECT_ATTRIBUTES_INIT(&qAttrs);
        qAttrs.ExecutionLevel = WdfExecutionLevelPassive;
        WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qCfg, WdfIoQueueDispatchParallel);
        qCfg.PowerManaged       = WdfFalse;
        qCfg.EvtIoDeviceControl = EvtIoDeviceControl;
        st = WdfIoQueueCreate(device, &qCfg, &qAttrs, WDF_NO_HANDLE);
    }
    return st;
}

static VOID EvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeAdspTrace);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG cfg;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeAdspTrace);
    UkeAdspInitRegPath(RegistryPath);
    WDF_DRIVER_CONFIG_INIT(&cfg, EvtDriverDeviceAdd);
    cfg.EvtDriverUnload = EvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeAdspTrace);
    }
    return status;
}
