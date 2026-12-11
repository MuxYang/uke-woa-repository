// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <spbcx.h>
#pragma warning(pop)
#include "uke_qup_spi_hw.h"
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeSpiTrace, "UkeWoA.QupSpi", UKE_ETW_GUID_QUP_SPI);

/* {554B4502-5350-4900-0000-000000000005} */
static const GUID GUID_UKE_ARB_CLIENT_SPI = {
    0x554B4502U, 0x5350U, 0x4900U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x05U }
};

_IRQL_requires_max_(PASSIVE_LEVEL)
NTSYSAPI
NTSTATUS
ZwFlushBuffersFile(
    _In_ HANDLE FileHandle,
    _Out_ PIO_STATUS_BLOCK IoStatusBlock
);

#define UKE_SPI_POOL_TAG        'ipSU'
#define UKE_SPI_MAX_SEGMENTS    16U
#define UKE_SPI_DEFAULT_BOUNCE  16384U
#define UKE_SPI_TIMEOUT_MS      500U
#define UKE_GSI_CMD_TIMEOUT_MS  250U
#define UKE_SPI_REG_MAX_CHARS   260U
#define UKE_SPI_TELEMETRY_INTERVAL_100NS 100000000ULL /* 10 s */

typedef struct _UKE_DMA_BUF {
    PVOID            Va;
    PHYSICAL_ADDRESS Pa;
    PMDL             Mdl;
    SIZE_T           Bytes;
} UKE_DMA_BUF;

static WCHAR g_UkeSpiSvcPathBuf[UKE_SPI_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeSpiSvcPath = { 0, 0, NULL };
static volatile LONG g_UkeSpiTargetConnectCount = 0;

static VOID UkeSpiInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    USHORT copyBytes;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    copyBytes = RegistryPath->Length;
    if ((ULONG)copyBytes > UKE_SPI_REG_MAX_CHARS * sizeof(WCHAR)) {
        return;
    }
    RtlCopyMemory(g_UkeSpiSvcPathBuf, RegistryPath->Buffer, copyBytes);
    g_UkeSpiSvcPathBuf[copyBytes / sizeof(WCHAR)] = L'\0';
    g_UkeSpiSvcPath.Length = copyBytes;
    g_UkeSpiSvcPath.MaximumLength = (USHORT)sizeof(g_UkeSpiSvcPathBuf);
    g_UkeSpiSvcPath.Buffer = g_UkeSpiSvcPathBuf;
}

static VOID UkeSpiWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeSpiSvcPath.Length == 0 ||
        g_UkeSpiSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeSpiSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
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

#define UKE_SPI_PREP_LOG_CAP    4096U
static CHAR g_UkeSpiPrepLog[UKE_SPI_PREP_LOG_CAP];
static ULONG g_UkeSpiPrepLogLen = 0U;

/* Append a step marker and flush write-through to FAT32 on sda35 so hardware resets pinpoint exact failure point. */
static VOID UkeSpiFlushStepFile(_In_ PCSTR StepTag)
{
    UNICODE_STRING uPath;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    HANDLE hFile = NULL;
    NTSTATUS st;
    SIZE_T tagLen = 0U;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || StepTag == NULL) {
        return;
    }

    while (tagLen < 120U && StepTag[tagLen] != '\0') {
        tagLen++;
    }
    if ((g_UkeSpiPrepLogLen + (ULONG)tagLen + 2U) <= UKE_SPI_PREP_LOG_CAP) {
        if (tagLen > 0U) {
            RtlCopyMemory(&g_UkeSpiPrepLog[g_UkeSpiPrepLogLen], StepTag, tagLen);
            g_UkeSpiPrepLogLen += (ULONG)tagLen;
        }
        g_UkeSpiPrepLog[g_UkeSpiPrepLogLen++] = '\r';
        g_UkeSpiPrepLog[g_UkeSpiPrepLogLen++] = '\n';
    }
    if (g_UkeSpiPrepLogLen == 0U) {
        return;
    }

    /* Raw kernel ZwCreateFile writes to C:\UKE-DIAG\ disabled to prevent symlink EoP (S3); keep in-memory ring. */
    st = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(uPath);
    UNREFERENCED_PARAMETER(oa);
    UNREFERENCED_PARAMETER(iosb);
    UNREFERENCED_PARAMETER(hFile);
    UNREFERENCED_PARAMETER(st);
}

static VOID UkeSpiFlushHex5(
    _In_ PCSTR Tag,
    _In_ ULONG V0,
    _In_ ULONG V1,
    _In_ ULONG V2,
    _In_ ULONG V3,
    _In_ ULONG V4
)
{
    static const CHAR hex[] = "0123456789ABCDEF";
    CHAR line[120];
    ULONG vals[5];
    ULONG pos = 0U;
    ULONG i;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Tag == NULL) {
        return;
    }
    vals[0] = V0;
    vals[1] = V1;
    vals[2] = V2;
    vals[3] = V3;
    vals[4] = V4;
    while (pos < 32U && Tag[pos] != '\0') {
        line[pos] = Tag[pos];
        pos++;
    }
    for (i = 0U; i < 5U; ++i) {
        ULONG shift;
        line[pos++] = ' ';
        for (shift = 28U; ; shift -= 4U) {
            line[pos++] = hex[(vals[i] >> shift) & 0xFU];
            if (shift == 0U) {
                break;
            }
        }
    }
    line[pos] = '\0';
    UkeSpiFlushStepFile(line);
}

static NTSTATUS UkeSpiFailTargetConnect(_In_ ULONG Step)
{
    UkeSpiWriteParamDword(L"TargetConnectStep", Step);
    UkeSpiWriteParamDword(L"TargetConnectStatus", (ULONG)STATUS_INVALID_PARAMETER);
    return STATUS_INVALID_PARAMETER;
}

typedef struct _UKE_SPI_SEGMENT {
    uke_u8  Mode;          /* UKE_SPI_M_CMD_TX_ONLY / RX_ONLY / TX_AND_RX */
    uke_u8  Fragmentation; /* Hold CS asserted after this segment */
    uke_u32 ByteLen;       /* Clocked byte length for this segment */
    uke_u32 DelayInUs;     /* Pre-transfer delay */
    uke_u32 TxOffset;      /* Offset into TxBounce */
    uke_u32 TxLen;         /* Bytes in TxBounce (0 for RX_ONLY) */
    uke_u32 RxOffset;      /* Offset into RxBounce */
    uke_u32 RxLen;         /* Bytes caller expects back into RxMdl */
    PMDL    RxMdl;         /* Destination MDL for FromDevice data */
} UKE_SPI_SEGMENT;

typedef struct _UKE_SPI_TARGET_CTX {
    UKE_SPI_TARGET_PARAMS Params;
} UKE_SPI_TARGET_CTX, *PUKE_SPI_TARGET_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_SPI_TARGET_CTX, UkeSpiGetTargetCtx);

typedef struct _UKE_SPI_DEV_CTX {
    WDFDEVICE       Device;
    WDFINTERRUPT    Interrupt;
    WDFSPINLOCK     ReqLock;
    WDFTIMER        WatchdogTimer;
    WDFWORKITEM     TelemetryWorkItem;
    EX_RUNDOWN_REF  IoRundown;
    volatile LONG   InD0;
    ULONGLONG       LastTelemetryTime;

    PHYSICAL_ADDRESS SePhysBase;
    ULONG           SeSpan;
    volatile ULONG *SeBase;

    uke_u32         TxFifoDepth;
    uke_u32         RxFifoDepth;
    uke_u32         HwProto;
    BOOLEAN         ClocksReady;
    BOOLEAN         EngineUsable;
    UKE_SPI_HW_CONFIG HwCfg;
    BOOLEAN         DfsEnabled;
    uke_u32         DfsCtrlVal;
    UKE_SPI_DFS_SLOT DfsSlots[UKE_RCG2_DFS_SLOTS];
    uke_u32         ActiveDfsSlot;
    uke_u32         ActiveCoreHz;
    uke_u32         ClkPllVoteBefore;
    uke_u32         ClkPllVoteAfter;

    uke_u8         *TxBounce;
    uke_u8         *RxBounce;
    uke_u32         BounceCapacity;
    uke_u8         *DynTxBuf;
    uke_u8         *DynRxBuf;

    /* Polled GENI SE_DMA + apps_smmu SID 0xA3 bypass state (used when GENI_DMA_IF_EN_RO & 1) */
    BOOLEAN         UseSeDma;
    BOOLEAN         SeDmaConfigValid;
    BOOLEAN         SeDmaLoopbackActive;
    UKE_SPI_TARGET_PARAMS SeDmaLastParams;
    BOOLEAN         SmmuBypassConfigured;
    BOOLEAN         SmmuOwnedSlot;
    UKE_ARB_SMMU_HANDLE SmmuHandle;
    uke_u32         SmmuSlot;
    uke_u32         SmmuBank;
    uke_u32         SmmuPageSize;
    uke_u32         SmmuGlobalSize;
    UKE_ARB_CLIENT_SESSION Arb;
    volatile ULONG  SeDmaXferCount;
    volatile ULONG  SeDmaErrCount;
    volatile ULONG  SeDmaTmoCount;
    volatile ULONG  SeDmaLastStatus;
    volatile ULONG  SeDmaLastTxIn;
    volatile ULONG  SeDmaLastRxIn;
    volatile ULONG  SeDmaLastDmaTxStat;
    volatile ULONG  SeDmaLastDmaRxStat;
    volatile ULONG  SeDmaLastMStat;
    volatile ULONG  SeDmaLoopRc;
    volatile ULONG  SeDmaLoopMatch;

    /* Legacy GSI / GPI DMA state (unused in SE_DMA mode) */
    BOOLEAN         UseGpiDma;
    BOOLEAN         GsiReady;
    BOOLEAN         GsiConfigValid;
    uke_u32         GsiGpii;
    PHYSICAL_ADDRESS GsiPhysBase;
    ULONG           GsiSpan;
    uke_u32         GsiMapOffset;
    volatile ULONG *GsiBase;

    UKE_DMA_BUF     GsiEvRingBuf; /* 4 KB EV ring */
    UKE_DMA_BUF     GsiTxRingBuf; /* 4 KB TX CH0 ring */
    UKE_DMA_BUF     GsiRxRingBuf; /* 4 KB RX CH1 ring */
    UKE_DMA_BUF     TxDmaBounce;
    UKE_DMA_BUF     RxDmaBounce;
    UKE_DMA_BUF     DynTxDma;
    UKE_DMA_BUF     DynRxDma;

    UKE_GSI_TRE    *GsiEvRingVa;
    UKE_GSI_TRE    *GsiTxRingVa;
    UKE_GSI_TRE    *GsiRxRingVa;
    uke_u64         GsiEvRingPa;
    uke_u64         GsiTxRingPa;
    uke_u64         GsiRxRingPa;
    uke_u32         GsiEvIdx;
    uke_u32         GsiCh0WpIdx;
    uke_u32         GsiCh1WpIdx;
    UKE_SPI_TARGET_PARAMS GsiLastParams;

    /* GPI initialization & transfer diagnostic snapshots */
    volatile ULONG  GpiInitStep;
    volatile ULONG  GpiInitStatus;
    volatile ULONG  GpiPreGsiStatus;
    volatile ULONG  GpiPreEvState;
    volatile ULONG  GpiPreCh0State;
    volatile ULONG  GpiPreCh1State;
    volatile ULONG  GpiPreCh0Scr1;
    volatile ULONG  GpiXferCount;
    volatile ULONG  GpiErrCount;
    volatile ULONG  GpiTmoCount;
    volatile ULONG  GpiEvCount;
    volatile ULONG  GpiLastMode;
    volatile ULONG  GpiLastLen;
    volatile ULONG  GpiLastStatus;
    volatile ULONG  GpiLastConfig0Dw0;
    volatile ULONG  GpiLastConfig0Dw2;
    volatile ULONG  GpiLastGoDw0;
    volatile ULONG  GpiLastGoDw2;
    volatile ULONG  GpiLastGoDw3;
    volatile ULONG  GpiLastEvDw[4];
    volatile ULONG  GpiLastFailTypeIrq;
    volatile ULONG  GpiLastFailGlobIrq;
    volatile ULONG  GpiLastFailGsiIrq;
    volatile ULONG  GpiLastFailSrcChIrq;
    volatile ULONG  GpiLastFailSrcEvIrq;
    volatile ULONG  GpiLastGsiStatus;
    volatile ULONG  RtTraceCount;
    volatile ULONG  RtStep;
    volatile ULONG  RtIrql;
    volatile ULONG  RtForceFd;
    volatile ULONG  RtXferCount;
    volatile ULONG  RtDfsSlot;
    volatile ULONG  RtDfsCoreHz;
    volatile ULONG  RtLastStatus;

    /* Active request state protected by ReqLock / Interrupt lock */
    SPBREQUEST      ActiveRequest;
    UKE_SPI_TARGET_PARAMS ActiveParams;
    UKE_SPI_SEGMENT Segments[UKE_SPI_MAX_SEGMENTS];
    uke_u32         NumSegments;
    uke_u32         CurSegment;
    uke_u32         CurTxPos;
    uke_u32         CurRxPos;
    NTSTATUS        CurStatus;
    BOOLEAN         SegmentFinished;
    BOOLEAN         Completing;
    uke_u32         TotalTransferred;
    uke_u32         ActiveSeq;
    uke_u32         Generation;

    /* Transfer & ISR diagnostic snapshots (flushed at PASSIVE_LEVEL by TelemetryWorkItem) */
    volatile ULONG  KickCount;
    volatile ULONG  IsrTotal;
    volatile ULONG  IsrFalseCount;
    volatile ULONG  DpcCount;
    volatile ULONG  TmoCount;
    volatile ULONG  LastMCmd0;
    volatile ULONG  LastSerClk;
    volatile ULONG  LastKickMStat;
    volatile ULONG  LastKickGeniStat;
    volatile ULONG  LastKickGeniIos;
    volatile ULONG  LastKickTxStat;
    volatile ULONG  LastIsrRawM;
    volatile ULONG  LastIsrEnM;
    volatile ULONG  LastIsrRawS;
    volatile ULONG  LastIsrDmaTx;
    volatile ULONG  LastIsrDmaRx;
    volatile ULONG  LastIsrGeniStat;
    volatile ULONG  LastTmoMStat;
    volatile ULONG  LastTmoSStat;
    volatile ULONG  LastTmoGeniStat;
    volatile ULONG  LastTmoGeniIos;
    volatile ULONG  LastTmoSeIrqEn;
    volatile ULONG  LastTmoDmaMode;
    volatile ULONG  LastTmoTxStat;
    volatile ULONG  LastTmoRxStat;
    volatile ULONG  LastTmoMCmdCtrl;
    volatile ULONG  LastFinalStatus;
} UKE_SPI_DEV_CTX, *PUKE_SPI_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_SPI_DEV_CTX, UkeSpiGetDevCtx);

static __inline BOOLEAN UkeSpiShouldPersistTrace(_In_ const UKE_SPI_DEV_CTX *Ctx, _In_ NTSTATUS StatusOrZero)
{
    return (KeGetCurrentIrql() == PASSIVE_LEVEL &&
            (Ctx->RtTraceCount < 4U || !NT_SUCCESS(StatusOrZero)))
           ? TRUE
           : FALSE;
}

static VOID UkeSpiTraceStep(_Inout_ PUKE_SPI_DEV_CTX Ctx, _In_ ULONG Step, _In_ NTSTATUS StatusOrZero)
{
    Ctx->RtStep = Step;
    Ctx->RtLastStatus = (ULONG)StatusOrZero;
    if (UkeSpiShouldPersistTrace(Ctx, StatusOrZero)) {
        UkeSpiWriteParamDword(L"SpiRtStep", Step);
        if (!NT_SUCCESS(StatusOrZero)) {
            UkeSpiWriteParamDword(L"SpiRtLastStatus", (ULONG)StatusOrZero);
        }
    }
}

static __inline ULONG UkeRead32(PUKE_SPI_DEV_CTX Ctx, uke_u32 Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset));
}

static __inline VOID UkeWrite32(PUKE_SPI_DEV_CTX Ctx, uke_u32 Offset, ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset), Val);
}

#if 0 /* Legacy GSI MMIO helpers (unused in GENI SE_DMA mode) */
static __inline ULONG UkeGsiRead32(PUKE_SPI_DEV_CTX Ctx, uke_u32 Offset)
{
    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosOffsetSafe(Offset) || Offset < Ctx->GsiMapOffset) {
        return 0xFFFFFFFFU;
    }
    return READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->GsiBase + (Offset - Ctx->GsiMapOffset)));
}

static __inline VOID UkeGsiWrite32(PUKE_SPI_DEV_CTX Ctx, uke_u32 Offset, ULONG Val)
{
    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosOffsetSafe(Offset) || Offset < Ctx->GsiMapOffset) {
        return;
    }
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->GsiBase + (Offset - Ctx->GsiMapOffset)), Val);
}
#endif

static __inline VOID UkeDmaBarrier(VOID)
{
#ifdef _M_ARM64
    __dsb(_ARM64_BARRIER_SY);
#else
    KeMemoryBarrier();
#endif
}

#if 0 /* Legacy GSI doorbell helper */
/* Per GpiDxe 0x489c..0x48f4 & 0x5980..0x59a0: write MSB before LSB */
static __inline VOID UkeGsiWriteDoorbell64(
    PUKE_SPI_DEV_CTX Ctx,
    uke_u32 MsbOffset,
    uke_u32 LsbOffset,
    uke_u64 PhysAddr
)
{
    UkeDmaBarrier();
    UkeGsiWrite32(Ctx, MsbOffset, (ULONG)((PhysAddr >> 32) & 0xFFFFFFFFULL));
    UkeDmaBarrier();
    UkeGsiWrite32(Ctx, LsbOffset, (ULONG)(PhysAddr & 0xFFFFFFFFULL));
    UkeDmaBarrier();
}
#endif

static __inline VOID UkeDmaFill(_Out_writes_bytes_(Bytes) PVOID Dst, _In_ SIZE_T Bytes, _In_ uke_u8 Val)
{
    volatile uke_u8 *p = (volatile uke_u8 *)Dst;
    SIZE_T i;

    for (i = 0U; i < Bytes; ++i) {
        p[i] = Val;
    }
}

static __inline VOID UkeDmaCopyIn(_Out_writes_bytes_(Bytes) PVOID Dst, _In_reads_bytes_(Bytes) const VOID *Src, _In_ SIZE_T Bytes)
{
    volatile uke_u8 *d = (volatile uke_u8 *)Dst;
    const uke_u8 *s = (const uke_u8 *)Src;
    SIZE_T i;

    for (i = 0U; i < Bytes; ++i) {
        d[i] = s[i];
    }
}

static __inline VOID UkeDmaCopyOut(_Out_writes_bytes_(Bytes) PVOID Dst, _In_reads_bytes_(Bytes) const VOID *Src, _In_ SIZE_T Bytes)
{
    uke_u8 *d = (uke_u8 *)Dst;
    const volatile uke_u8 *s = (const volatile uke_u8 *)Src;
    SIZE_T i;

    for (i = 0U; i < Bytes; ++i) {
        d[i] = s[i];
    }
}

static NTSTATUS UkeAllocDmaBuf(_Out_ UKE_DMA_BUF *Buf, _In_ SIZE_T Bytes)
{
    PHYSICAL_ADDRESS low = { 0 };
    PHYSICAL_ADDRESS high;
    PHYSICAL_ADDRESS boundary = { 0 };

    RtlZeroMemory(Buf, sizeof(*Buf));
    /* Non-coherent DMA (SPI4 has no _CCA) + strict <4GB PA with apps_smmu bypass.
     * On ARM64 Windows, KeFlushIoBuffers is a no-op for MmCached; use MmNonCached with volatile byte copies + DSB SY. */
    high.QuadPart = 0xFFFFFFFFLL;
    Buf->Va = MmAllocateContiguousMemorySpecifyCache(Bytes, low, high, boundary, MmNonCached);
    if (Buf->Va == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Buf->Pa = MmGetPhysicalAddress(Buf->Va);
    if ((uke_u64)Buf->Pa.QuadPart > 0xFFFFFFFFULL) {
        MmFreeContiguousMemorySpecifyCache(Buf->Va, Bytes, MmNonCached);
        RtlZeroMemory(Buf, sizeof(*Buf));
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    UkeDmaFill(Buf->Va, Bytes, 0U);
    UkeDmaBarrier();
    Buf->Bytes = Bytes;
    return STATUS_SUCCESS;
}

static VOID UkeFreeDmaBuf(_Inout_ UKE_DMA_BUF *Buf)
{
    SIZE_T bytes = Buf->Bytes;

    if (Buf->Mdl != NULL) {
        IoFreeMdl(Buf->Mdl);
        Buf->Mdl = NULL;
    }
    if (Buf->Va != NULL) {
        MmFreeContiguousMemorySpecifyCache(Buf->Va, bytes, MmNonCached);
        Buf->Va = NULL;
    }
    Buf->Pa.QuadPart = 0;
    Buf->Bytes = 0;
}

static __inline VOID UkeFlushDmaToDevice(_In_ const UKE_DMA_BUF *Buf)
{
    UNREFERENCED_PARAMETER(Buf);
    UkeDmaBarrier();
}

static __inline VOID UkeInvalidateDmaFromDevice(_In_ const UKE_DMA_BUF *Buf)
{
    UNREFERENCED_PARAMETER(Buf);
    UkeDmaBarrier();
}

#if 0 /* Legacy GSI / GPI DMA path replaced by GENI SE_DMA + apps_smmu SID 0xA3 bypass */
/* Exact boot.img geni_se_select_mode(se, GENI_GPI_DMA = 3) sequence (0x7fe530..0x7fe60c) */
static VOID UkeSpiSelectSeModeGpi(PUKE_SPI_DEV_CTX Ctx)
{
    uke_u32 mIrqEn;

    UkeWrite32(Ctx, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    KeMemoryBarrier();
    UkeWrite32(Ctx, UKE_GENI_SE_IRQ_EN, 0U);

    mIrqEn = UkeRead32(Ctx, UKE_GENI_M_IRQ_EN) & ~UKE_GENI_M_IRQ_FIFO_DONE_MASK;
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, mIrqEn);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);

    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) | 1U);
    KeMemoryBarrier();
    UkeWrite32(Ctx, UKE_GENI_GSI_EVENT_EN, UKE_GENI_GSI_EVENT_EN_ALL);
}

static VOID UkeSpiGpiClearIrqStatus(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii)
{
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_CH_IRQ_CLR), 0xFFFFFFFFU);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_EV_CH_IRQ_CLR), 0xFFFFFFFFU);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GLOB_IRQ_CLR), 0xFFFFFFFFU);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GSI_IRQ_CLR), 0xFFFFFFFFU);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_IEOB_IRQ_CLR), 0xFFFFFFFFU);
}

/* Switch GPII out of reset-default MSI mode (CNTXT_INTSET=0, MSI_BASE=0) to IRQ mode before touching IRQs/commands */
static VOID UkeSpiGpiForceIrqModeAndClear(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii)
{
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_INTSET), UKE_GSI_INTSET_IRQ);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_MSI_BASE_LSB), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_MSI_BASE_MSB), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_INT_VEC), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SCRATCH_0), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SCRATCH_1), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_ERROR_LOG), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_ERROR_LOG_CLR), 0xFFFFFFFFU);
    UkeSpiGpiClearIrqStatus(Ctx, Gpii);
    UkeDmaBarrier();
}

static VOID UkeSpiGpiMaskAndClearIrqs(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii)
{
    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosGpiiAllowed(Gpii)) {
        return;
    }

    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_TYPE_IRQ_MSK), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_CH_IRQ_MSK), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_EV_CH_IRQ_MSK), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GLOB_IRQ_EN), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GSI_IRQ_EN), 0U);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_IEOB_IRQ_MSK), 0U);
    UkeSpiGpiForceIrqModeAndClear(Ctx, Gpii);
}

/* Polling mode per GpiDxe 0x4fb0..0x5064 & msm_gpi.ko 0x8198: select IRQ mode (INTSET=1, zero MSI base) before enabling status masks */
static VOID UkeSpiGpiEnablePollingStatusMasks(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii)
{
    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosGpiiAllowed(Gpii)) {
        return;
    }

    UkeSpiGpiForceIrqModeAndClear(Ctx, Gpii);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_TYPE_IRQ_MSK), UKE_GSI_TYPE_IRQ_MSK_POLL);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GLOB_IRQ_EN), UKE_GSI_GLOB_IRQ_EN_POLL);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_CH_IRQ_MSK), UKE_GSI_SRC_CH_IRQ_MSK_POLL);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_EV_CH_IRQ_MSK), UKE_GSI_SRC_EV_IRQ_MSK_POLL);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GSI_IRQ_EN), UKE_GSI_GSI_IRQ_EN_POLL);
    UkeGsiWrite32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_SRC_IEOB_IRQ_MSK), UKE_GSI_SRC_IEOB_IRQ_MSK_POLL);
    UkeDmaBarrier();
}

static VOID UkeSpiGpiCaptureSnapshot(PUKE_SPI_DEV_CTX Ctx)
{
    uke_u32 gpii = Ctx->GsiGpii;

    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosGpiiAllowed(gpii)) {
        return;
    }

    Ctx->GpiLastGsiStatus = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GSI_STATUS));
    Ctx->GpiLastFailTypeIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_TYPE_IRQ));
    Ctx->GpiLastFailGlobIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GLOB_IRQ_STTS));
    Ctx->GpiLastFailGsiIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GSI_IRQ_STTS));
    Ctx->GpiLastFailSrcChIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_SRC_CH_IRQ));
    Ctx->GpiLastFailSrcEvIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_SRC_EV_CH_IRQ));

    if (Ctx->SeBase != NULL) {
        Ctx->LastTmoMStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
        Ctx->LastTmoSStat = UkeRead32(Ctx, UKE_GENI_S_IRQ_STATUS);
        Ctx->LastTmoGeniStat = UkeRead32(Ctx, UKE_GENI_STATUS);
        Ctx->LastTmoGeniIos = UkeRead32(Ctx, UKE_GENI_IOS);
        Ctx->LastTmoSeIrqEn = UkeRead32(Ctx, UKE_GENI_SE_IRQ_EN);
        Ctx->LastTmoDmaMode = UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN);
        Ctx->LastTmoTxStat = UkeRead32(Ctx, UKE_GENI_TX_FIFO_STATUS);
        Ctx->LastTmoRxStat = UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
        Ctx->LastTmoMCmdCtrl = UkeRead32(Ctx, UKE_GENI_M_CMD_CTRL_REG);
    }
}

static NTSTATUS UkeSpiGpiWaitState(
    PUKE_SPI_DEV_CTX Ctx,
    uke_u32 CfgRegOffset,
    uke_u32 TargetState,
    uke_u32 TimeoutMs
)
{
    LARGE_INTEGER freq, t0, now;
    LONGLONG deadlineTicks;
    uke_u32 gpii = Ctx->GsiGpii;

    t0 = KeQueryPerformanceCounter(&freq);
    deadlineTicks = (freq.QuadPart > 0) ? ((LONGLONG)TimeoutMs * freq.QuadPart) / 1000LL : 0LL;

    for (;;) {
        uke_u32 cfg = UkeGsiRead32(Ctx, CfgRegOffset);
        uke_u32 st = UkeGsiExtractState(cfg);
        uke_u32 typeIrq;

        if (st == TargetState) {
            UkeSpiGpiClearIrqStatus(Ctx, gpii);
            return STATUS_SUCCESS;
        }
        if (st == UKE_GSI_STATE_ERROR && TargetState != UKE_GSI_STATE_ERROR) {
            UkeSpiGpiCaptureSnapshot(Ctx);
            if (!Ctx->GsiReady) {
                UkeSpiFlushHex5("8x_ERR", Ctx->GpiLastGsiStatus, Ctx->GpiLastFailTypeIrq, Ctx->GpiLastFailGlobIrq, Ctx->GpiLastFailGsiIrq, UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_ERROR_LOG)));
            }
            return STATUS_IO_DEVICE_ERROR;
        }
        typeIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_TYPE_IRQ));
        if ((typeIrq & 0x4U) != 0U &&
            UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GSI_IRQ_STTS)) != 0U) {
            UkeSpiGpiCaptureSnapshot(Ctx);
            if (!Ctx->GsiReady) {
                UkeSpiFlushHex5("8x_GSIERR", Ctx->GpiLastGsiStatus, Ctx->GpiLastFailTypeIrq, Ctx->GpiLastFailGlobIrq, Ctx->GpiLastFailGsiIrq, UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_ERROR_LOG)));
            }
            return STATUS_IO_DEVICE_ERROR;
        }
        if ((typeIrq & 0x8U) != 0U &&
            (UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GLOB_IRQ_STTS)) & 1U) != 0U) {
            UkeSpiGpiCaptureSnapshot(Ctx);
            if (!Ctx->GsiReady) {
                UkeSpiFlushHex5("8x_GLOBERR", Ctx->GpiLastGsiStatus, Ctx->GpiLastFailTypeIrq, Ctx->GpiLastFailGlobIrq, UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_ERROR_LOG)), Ctx->GpiLastFailSrcEvIrq);
            }
            return STATUS_IO_DEVICE_ERROR;
        }

        now = KeQueryPerformanceCounter(NULL);
        if ((now.QuadPart - t0.QuadPart) >= deadlineTicks) {
            UkeSpiGpiCaptureSnapshot(Ctx);
            if (!Ctx->GsiReady) {
                UkeSpiFlushHex5("8x_TMO", cfg, Ctx->GpiLastFailTypeIrq, Ctx->GpiLastFailGlobIrq, Ctx->GpiLastFailGsiIrq, Ctx->GpiLastFailSrcEvIrq);
            }
            return STATUS_IO_TIMEOUT;
        }
        KeStallExecutionProcessor(25U);
    }
}

static NTSTATUS UkeSpiGpiIssueCmd(
    PUKE_SPI_DEV_CTX Ctx,
    uke_u32 Gpii,
    BOOLEAN IsEvCmd,
    uke_u8 Opcode,
    uke_u8 ChOrEvId,
    uke_u32 ExpectedState
)
{
    uke_u32 cmdReg = UkeGsiCmdRegOffset(Gpii, IsEvCmd ? UKE_GSI_EE_EV_CH_CMD : UKE_GSI_EE_CH_CMD);
    uke_u32 cfgReg = IsEvCmd
                     ? UkeGsiEvRegOffset(Gpii, UKE_GSI_EV_CONFIG)
                     : UkeGsiChRegOffset(Gpii, ChOrEvId, UKE_GSI_CH_CONFIG);
    uke_u32 cmdVal = UkeGsiBuildCmd(Opcode, ChOrEvId);

    UkeSpiGpiClearIrqStatus(Ctx, Gpii);
    KeMemoryBarrier();
    if (!Ctx->GsiReady) {
        UkeSpiFlushHex5("8x_PRE", Gpii, cmdReg, cmdVal, UkeGsiRead32(Ctx, cfgReg), UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_TYPE_IRQ)));
    }
    UkeGsiWrite32(Ctx, cmdReg, cmdVal);
    UkeDmaBarrier();
    KeStallExecutionProcessor(50U);
    if (!Ctx->GsiReady) {
        UkeSpiFlushHex5(
            "8x_POST",
            Gpii,
            UkeGsiRead32(Ctx, cfgReg),
            UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_TYPE_IRQ)),
            UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GSI_IRQ_STTS)),
            UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(Gpii, UKE_GSI_CNTXT_GLOB_IRQ_STTS))
        );
    }
    return UkeSpiGpiWaitState(Ctx, cfgReg, ExpectedState, UKE_GSI_CMD_TIMEOUT_MS);
}

static NTSTATUS UkeSpiGpiResetChannelToZero(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii, uke_u8 Ch)
{
    uke_u32 cfgReg = UkeGsiChRegOffset(Gpii, Ch, UKE_GSI_CH_CONFIG);
    uke_u32 st = UkeGsiExtractState(UkeGsiRead32(Ctx, cfgReg));
    NTSTATUS status;

    if (st == UKE_GSI_STATE_NOT_ALLOCATED) {
        return STATUS_SUCCESS;
    }

    if (st == UKE_GSI_STATE_STARTED) {
        status = UkeSpiGpiIssueCmd(Ctx, Gpii, FALSE, UKE_GSI_CMD_STOP, Ch, UKE_GSI_STATE_STOPPED);
        if (!NT_SUCCESS(status)) {
            st = UkeGsiExtractState(UkeGsiRead32(Ctx, cfgReg));
        } else {
            st = UKE_GSI_STATE_STOPPED;
        }
    }

    if (st > UKE_GSI_STATE_ALLOCATED) {
        status = UkeSpiGpiIssueCmd(Ctx, Gpii, FALSE, UKE_GSI_CMD_RESET, Ch, UKE_GSI_STATE_ALLOCATED);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        st = UKE_GSI_STATE_ALLOCATED;
    }

    if (st == UKE_GSI_STATE_ALLOCATED || st == UKE_GSI_STATE_STOPPED) {
        status = UkeSpiGpiIssueCmd(Ctx, Gpii, FALSE, UKE_GSI_CMD_DEALLOC, Ch, UKE_GSI_STATE_NOT_ALLOCATED);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    return (UkeGsiExtractState(UkeGsiRead32(Ctx, cfgReg)) == UKE_GSI_STATE_NOT_ALLOCATED)
           ? STATUS_SUCCESS
           : STATUS_UNSUCCESSFUL;
}

static NTSTATUS UkeSpiGpiResetEvToZero(PUKE_SPI_DEV_CTX Ctx, uke_u32 Gpii)
{
    uke_u32 cfgReg = UkeGsiEvRegOffset(Gpii, UKE_GSI_EV_CONFIG);
    uke_u32 st = UkeGsiExtractState(UkeGsiRead32(Ctx, cfgReg));
    NTSTATUS status;

    if (st == UKE_GSI_STATE_NOT_ALLOCATED) {
        return STATUS_SUCCESS;
    }

    status = UkeSpiGpiIssueCmd(Ctx, Gpii, TRUE, UKE_GSI_CMD_DEALLOC, UKE_GSI_EV_CH_0, UKE_GSI_STATE_NOT_ALLOCATED);
    if (NT_SUCCESS(status)) {
        return STATUS_SUCCESS;
    }

    status = UkeSpiGpiIssueCmd(Ctx, Gpii, TRUE, UKE_GSI_CMD_RESET, UKE_GSI_EV_CH_0, UKE_GSI_STATE_ALLOCATED);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    return UkeSpiGpiIssueCmd(Ctx, Gpii, TRUE, UKE_GSI_CMD_DEALLOC, UKE_GSI_EV_CH_0, UKE_GSI_STATE_NOT_ALLOCATED);
}

static uke_u32 UkeSpiGpiSelectGpii(PUKE_SPI_DEV_CTX Ctx)
{
    const uke_u32 candidates[4] = {
        UKE_GSI_DEFAULT_GPII, 1U, 2U, 3U
    };
    uke_u32 order[4];
    uke_u32 orderLen = 0U;
    uke_u32 idx;
    uke_u32 firstIdle = UKE_GSI_INVALID_GPII;

    /* Probe ONLY HLOS dynamic GPIIs (qcom,gpii-mask=<0x1e> -> GPII 1..4; never GPII 0 static or GPII 5+) */
    if (UkeGsiIsHlosGpiiAllowed(Ctx->HwCfg.DefaultGpii)) {
        order[orderLen++] = Ctx->HwCfg.DefaultGpii;
    }
    for (idx = 0U; idx < 4U; ++idx) {
        uke_u32 g = candidates[idx];
        uke_u32 j;
        BOOLEAN seen = FALSE;

        if (!UkeGsiIsHlosGpiiAllowed(g)) {
            continue;
        }
        for (j = 0U; j < orderLen; ++j) {
            if (order[j] == g) {
                seen = TRUE;
                break;
            }
        }
        if (!seen) {
            order[orderLen++] = g;
        }
    }

    for (idx = 0U; idx < orderLen; ++idx) {
        uke_u32 g = order[idx];
        uke_u32 gsiStatus = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(g, UKE_GSI_CNTXT_GSI_STATUS));
        uke_u32 evSt;
        uke_u32 c0St;
        uke_u32 c1St;
        uke_u32 scr1;

        /* Per uefi_7_GpiDxe 0x4f24..0x4f4c: require GSI_STATUS.GSI_ENABLED (bit 0) before touching GPII */
        if (gsiStatus == 0xFFFFFFFFU || (gsiStatus & UKE_GSI_STATUS_ENABLED_BIT) == 0U) {
            UkeSpiFlushHex5("6a_DIS", g, gsiStatus, 0U, 0U, 0U);
            continue;
        }

        evSt = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiEvRegOffset(g, UKE_GSI_EV_CONFIG)));
        c0St = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiChRegOffset(g, UKE_GSI_CH_TX, UKE_GSI_CH_CONFIG)));
        c1St = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiChRegOffset(g, UKE_GSI_CH_RX, UKE_GSI_CH_CONFIG)));
        scr1 = UkeGsiRead32(Ctx, UkeGsiChRegOffset(g, UKE_GSI_CH_TX, UKE_GSI_CH_SCRATCH_1));
        UkeSpiFlushHex5("6a_SCAN", g, gsiStatus, evSt, c0St, (c1St << 16) | (scr1 & 0xFFFFU));

        if ((evSt != 0U || c0St != 0U || c1St != 0U) &&
            (scr1 & 0xFU) == Ctx->HwCfg.SeIndex) {
            return g;
        }
        if (firstIdle == UKE_GSI_INVALID_GPII && evSt == 0U && c0St == 0U && c1St == 0U) {
            firstIdle = g;
        }
    }

    return firstIdle;
}

static NTSTATUS UkeSpiGpiConfigureAndStart(PUKE_SPI_DEV_CTX Ctx)
{
    uke_u32 gpii = Ctx->GsiGpii;
    uke_u32 ch;
    NTSTATUS status;
    uke_u64 initEvDbPa;

    if (Ctx->GsiBase == NULL || !UkeGsiIsHlosGpiiAllowed(gpii)) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    Ctx->GpiInitStep = 10U;
    UkeSpiGpiMaskAndClearIrqs(Ctx, gpii);

    status = UkeSpiGpiResetChannelToZero(Ctx, gpii, UKE_GSI_CH_TX);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStep = 11U;
        return status;
    }
    status = UkeSpiGpiResetChannelToZero(Ctx, gpii, UKE_GSI_CH_RX);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStep = 12U;
        return status;
    }
    status = UkeSpiGpiResetEvToZero(Ctx, gpii);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStep = 13U;
        return status;
    }

    UkeSpiGpiEnablePollingStatusMasks(Ctx, gpii);

    RtlZeroMemory(Ctx->GsiEvRingBuf.Va, Ctx->GsiEvRingBuf.Bytes);
    RtlZeroMemory(Ctx->GsiTxRingBuf.Va, Ctx->GsiTxRingBuf.Bytes);
    RtlZeroMemory(Ctx->GsiRxRingBuf.Va, Ctx->GsiRxRingBuf.Bytes);
    UkeFlushDmaToDevice(&Ctx->GsiEvRingBuf);
    UkeFlushDmaToDevice(&Ctx->GsiTxRingBuf);
    UkeFlushDmaToDevice(&Ctx->GsiRxRingBuf);
    UkeSpiFlushHex5(
        "8a_GPI_MASK_RST",
        gpii,
        UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_INTSET)),
        UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_TYPE_IRQ_MSK)),
        UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_MSI_BASE_LSB)),
        UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_ERROR_LOG))
    );

    /* Allocate Event Channel 0 (0 -> 1) BEFORE programming EV context registers (matches msm_gpi.ko gpi_alloc_ev_chan) */
    Ctx->GpiInitStep = 20U;
    status = UkeSpiGpiIssueCmd(Ctx, gpii, TRUE, UKE_GSI_CMD_ALLOC, UKE_GSI_EV_CH_0, UKE_GSI_STATE_ALLOCATED);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStep = 21U;
        return status;
    }
    UkeSpiFlushStepFile("8b_GPI_EV_ALLOC");

    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_CONFIG), UkeGsiBuildEvConfig());
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_R_LENGTH), UKE_GSI_RING_BYTES);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_BASE_LSB), (ULONG)(Ctx->GsiEvRingPa & 0xFFFFFFFFULL));
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_BASE_MSB), (ULONG)(Ctx->GsiEvRingPa >> 32));
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_INT_MOD), 0U);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_INTVEC), 0U);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_MSI_LSB), 0U);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_MSI_MSB), 0U);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_RP_UPDATE_LSB), 0U);
    UkeGsiWrite32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_RP_UPDATE_MSB), 0U);
    UkeDmaBarrier();
    UkeSpiFlushStepFile("8c_GPI_EV_CTX");

    initEvDbPa = Ctx->GsiEvRingPa + (uke_u64)(UKE_GSI_RING_BYTES - UKE_GSI_TRE_SIZE);
    UkeGsiWriteDoorbell64(
        Ctx,
        UkeGsiEvDoorbellOffset(gpii, 1U),
        UkeGsiEvDoorbellOffset(gpii, 0U),
        initEvDbPa
    );
    Ctx->GsiEvIdx = 0U;
    UkeSpiFlushStepFile("8d_GPI_EV_DB");

    /* Allocate & configure BOTH CH0/CH1 (0 -> 1) before switching SE to GPI mode and starting CH0/CH1 (msm_gpi.ko gpi_config + gpi_alloc_chan) */
    for (ch = 0U; ch < 2U; ++ch) {
        uke_u8 dirTx = (ch == UKE_GSI_CH_TX) ? 1U : 0U;
        uke_u64 ringPa = (ch == UKE_GSI_CH_TX) ? Ctx->GsiTxRingPa : Ctx->GsiRxRingPa;

        Ctx->GpiInitStep = 30U + ch;
        status = UkeSpiGpiIssueCmd(Ctx, gpii, FALSE, UKE_GSI_CMD_ALLOC, (uke_u8)ch, UKE_GSI_STATE_ALLOCATED);
        if (!NT_SUCCESS(status)) {
            Ctx->GpiInitStep = 32U + ch;
            return status;
        }
        UkeSpiFlushStepFile((ch == 0U) ? "8e_GPI_CH0_ALLOC" : "8f_GPI_CH1_ALLOC");

        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_CONFIG), UkeGsiBuildChConfig(dirTx, UKE_GSI_EV_CH_0));
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_R_LENGTH), UKE_GSI_RING_BYTES);
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_BASE_LSB), (ULONG)(ringPa & 0xFFFFFFFFULL));
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_BASE_MSB), (ULONG)(ringPa >> 32));
        UkeGsiWrite32(Ctx, UkeGsiChDoorbellOffset(gpii, ch, 1U), (ULONG)(ringPa >> 32));
        UkeGsiWrite32(
            Ctx,
            UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_SCRATCH_1),
            UkeGsiBuildChScratch1(dirTx, Ctx->HwCfg.SeIndex, Ctx->HwCfg.GsiProto, 0U)
        );
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_SCRATCH_2), 0U);
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_SCRATCH_3), 0U);
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_SCRATCH_4), 0U);
        UkeGsiWrite32(Ctx, UkeGsiChRegOffset(gpii, ch, UKE_GSI_CH_SCRATCH_0), 1U);
        UkeDmaBarrier();
    }

    UkeSpiSelectSeModeGpi(Ctx);
    UkeDmaBarrier();
    UkeSpiFlushStepFile("8g_SE_MODE_GPI");

    for (ch = 0U; ch < 2U; ++ch) {
        status = UkeSpiGpiIssueCmd(Ctx, gpii, FALSE, UKE_GSI_CMD_START, (uke_u8)ch, UKE_GSI_STATE_STARTED);
        if (!NT_SUCCESS(status)) {
            Ctx->GpiInitStep = 34U + ch;
            return status;
        }
        UkeSpiFlushStepFile((ch == 0U) ? "8h_GPI_CH0_START" : "8i_GPI_CH1_START");
    }

    Ctx->GsiCh0WpIdx = 0U;
    Ctx->GsiCh1WpIdx = 0U;
    Ctx->GsiConfigValid = FALSE;
    Ctx->GpiInitStep = 40U;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeSpiGpiInit(PUKE_SPI_DEV_CTX Ctx)
{
    NTSTATUS status;
    uke_u32 gpii;

    Ctx->GpiInitStep = 1U;
    Ctx->GsiGpii = UKE_GSI_INVALID_GPII;
    if (Ctx->GsiBase == NULL) {
        PHYSICAL_ADDRESS gsiPa;
        gsiPa.QuadPart = (LONGLONG)UKE_GSI_HLOS_PHYS_BASE;
        Ctx->GsiPhysBase = gsiPa;
        Ctx->GsiSpan = UKE_GSI_HLOS_SPAN;
        Ctx->GsiMapOffset = UKE_GSI_HLOS_MIN_OFF;
        Ctx->GsiBase = (volatile ULONG *)MmMapIoSpaceEx(gsiPa, UKE_GSI_HLOS_SPAN, PAGE_READWRITE | PAGE_NOCACHE);
        if (Ctx->GsiBase == NULL) {
            Ctx->GpiInitStep = 2U;
            Ctx->GpiInitStatus = (ULONG)STATUS_INSUFFICIENT_RESOURCES;
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    gpii = UkeSpiGpiSelectGpii(Ctx);
    Ctx->GsiGpii = gpii;
    UkeSpiFlushHex5("6b_GPI_SELECT", gpii, 0U, 0U, 0U, 0U);
    if (!UkeGsiIsHlosGpiiAllowed(gpii)) {
        Ctx->GpiInitStep = 5U;
        Ctx->GpiInitStatus = (ULONG)STATUS_DEVICE_NOT_READY;
        return STATUS_DEVICE_NOT_READY;
    }

    Ctx->GpiPreGsiStatus = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GSI_STATUS));
    Ctx->GpiPreEvState = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiEvRegOffset(gpii, UKE_GSI_EV_CONFIG)));
    Ctx->GpiPreCh0State = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiChRegOffset(gpii, UKE_GSI_CH_TX, UKE_GSI_CH_CONFIG)));
    Ctx->GpiPreCh1State = UkeGsiExtractState(UkeGsiRead32(Ctx, UkeGsiChRegOffset(gpii, UKE_GSI_CH_RX, UKE_GSI_CH_CONFIG)));
    Ctx->GpiPreCh0Scr1 = UkeGsiRead32(Ctx, UkeGsiChRegOffset(gpii, UKE_GSI_CH_TX, UKE_GSI_CH_SCRATCH_1));

    Ctx->GpiInitStep = 3U;
    status = UkeAllocDmaBuf(&Ctx->GsiEvRingBuf, (SIZE_T)PAGE_SIZE);
    if (NT_SUCCESS(status)) {
        status = UkeAllocDmaBuf(&Ctx->GsiTxRingBuf, (SIZE_T)PAGE_SIZE);
    }
    if (NT_SUCCESS(status)) {
        status = UkeAllocDmaBuf(&Ctx->GsiRxRingBuf, (SIZE_T)PAGE_SIZE);
    }
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStatus = (ULONG)status;
        return status;
    }
    Ctx->GsiEvRingVa = (UKE_GSI_TRE *)Ctx->GsiEvRingBuf.Va;
    Ctx->GsiTxRingVa = (UKE_GSI_TRE *)Ctx->GsiTxRingBuf.Va;
    Ctx->GsiRxRingVa = (UKE_GSI_TRE *)Ctx->GsiRxRingBuf.Va;
    Ctx->GsiEvRingPa = (uke_u64)Ctx->GsiEvRingBuf.Pa.QuadPart;
    Ctx->GsiTxRingPa = (uke_u64)Ctx->GsiTxRingBuf.Pa.QuadPart;
    Ctx->GsiRxRingPa = (uke_u64)Ctx->GsiRxRingBuf.Pa.QuadPart;

    Ctx->GpiInitStep = 4U;
    status = UkeAllocDmaBuf(&Ctx->TxDmaBounce, Ctx->BounceCapacity);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStatus = (ULONG)status;
        return status;
    }
    status = UkeAllocDmaBuf(&Ctx->RxDmaBounce, Ctx->BounceCapacity);
    if (!NT_SUCCESS(status)) {
        Ctx->GpiInitStatus = (ULONG)status;
        return status;
    }
    Ctx->TxBounce = (uke_u8 *)Ctx->TxDmaBounce.Va;
    Ctx->RxBounce = (uke_u8 *)Ctx->RxDmaBounce.Va;
    UkeSpiFlushStepFile("7_GPI_ALLOC_DMA");

    status = UkeSpiGpiConfigureAndStart(Ctx);
    Ctx->GpiInitStatus = (ULONG)status;
    if (!NT_SUCCESS(status)) {
        return status;
    }

    UkeSpiFlushStepFile("9_GPI_STARTED");
    Ctx->GsiReady = TRUE;
    return STATUS_SUCCESS;
}

static VOID UkeSpiGpiDeinit(PUKE_SPI_DEV_CTX Ctx)
{
    if (Ctx->GsiBase != NULL) {
        if (UkeGsiIsHlosGpiiAllowed(Ctx->GsiGpii)) {
            UkeSpiGpiMaskAndClearIrqs(Ctx, Ctx->GsiGpii);
            (void)UkeSpiGpiResetChannelToZero(Ctx, Ctx->GsiGpii, UKE_GSI_CH_TX);
            (void)UkeSpiGpiResetChannelToZero(Ctx, Ctx->GsiGpii, UKE_GSI_CH_RX);
            (void)UkeSpiGpiResetEvToZero(Ctx, Ctx->GsiGpii);
        }
        MmUnmapIoSpace((PVOID)Ctx->GsiBase, Ctx->GsiSpan);
        Ctx->GsiBase = NULL;
    }

    Ctx->GsiSpan = 0U;
    Ctx->GsiMapOffset = 0U;
    Ctx->GsiReady = FALSE;
    Ctx->GsiConfigValid = FALSE;
    Ctx->GsiEvRingVa = NULL;
    Ctx->GsiTxRingVa = NULL;
    Ctx->GsiRxRingVa = NULL;
    Ctx->GsiEvRingPa = 0ULL;
    Ctx->GsiTxRingPa = 0ULL;
    Ctx->GsiRxRingPa = 0ULL;
    UkeFreeDmaBuf(&Ctx->GsiEvRingBuf);
    UkeFreeDmaBuf(&Ctx->GsiTxRingBuf);
    UkeFreeDmaBuf(&Ctx->GsiRxRingBuf);
    UkeFreeDmaBuf(&Ctx->TxDmaBounce);
    UkeFreeDmaBuf(&Ctx->RxDmaBounce);
    Ctx->TxBounce = NULL;
    Ctx->RxBounce = NULL;
}

static NTSTATUS UkeSpiGpiRecover(PUKE_SPI_DEV_CTX Ctx)
{
    NTSTATUS status;

    Ctx->GsiReady = FALSE;
    Ctx->GsiConfigValid = FALSE;
    status = UkeSpiGpiConfigureAndStart(Ctx);
    if (NT_SUCCESS(status)) {
        Ctx->GsiReady = TRUE;
    }
    return status;
}

static BOOLEAN UkeSpiGpiParamsChanged(
    const UKE_SPI_TARGET_PARAMS *A,
    const UKE_SPI_TARGET_PARAMS *B
)
{
    return (A->ConnectionSpeed != B->ConnectionSpeed ||
            A->DataBitLength != B->DataBitLength ||
            A->ClockPhase != B->ClockPhase ||
            A->ClockPolarity != B->ClockPolarity ||
            A->CsActiveHigh != B->CsActiveHigh ||
            A->DeviceSelection != B->DeviceSelection)
           ? TRUE
           : FALSE;
}

static BOOLEAN UkeSpiGpiReadProducer(PUKE_SPI_DEV_CTX Ctx, uke_u32 *ProducerIndex)
{
    uke_u32 gpii = Ctx->GsiGpii;
    ULONG hiOffset = UkeGsiEvRegOffset(gpii, UKE_GSI_EV_RP_MSB);
    ULONG loOffset = UkeGsiEvRegOffset(gpii, UKE_GSI_EV_RP_LSB);
    ULONG hi = UkeGsiRead32(Ctx, hiOffset);
    ULONG lo = UkeGsiRead32(Ctx, loOffset);
    ULONG hiAfter = UkeGsiRead32(Ctx, hiOffset);

    if (hi != hiAfter) {
        hi = hiAfter;
        lo = UkeGsiRead32(Ctx, loOffset);
        if (hi != UkeGsiRead32(Ctx, hiOffset)) {
            return FALSE;
        }
    }
    return UkeGsiEventProducerIndex(Ctx->GsiEvRingPa, ((uke_u64)hi << 32) | lo, ProducerIndex) != 0;
}

static VOID UkeSpiGpiConsumeEvent(PUKE_SPI_DEV_CTX Ctx, UKE_GSI_TRE *Event)
{
    uke_u32 consumedIdx = Ctx->GsiEvIdx;
    uke_u32 gpii = Ctx->GsiGpii;

    UkeInvalidateDmaFromDevice(&Ctx->GsiEvRingBuf);
    *Event = Ctx->GsiEvRingVa[consumedIdx];
    for (ULONG word = 0; word < ARRAYSIZE(Event->Dw); ++word) {
        Ctx->GpiLastEvDw[word] = Event->Dw[word];
    }
    Ctx->GpiEvCount++;
    Ctx->GsiEvIdx = (consumedIdx + 1U) & (UKE_GSI_RING_ELEMS - 1U);
    UkeGsiWriteDoorbell64(Ctx, UkeGsiEvDoorbellOffset(gpii, 1U), UkeGsiEvDoorbellOffset(gpii, 0U),
                         Ctx->GsiEvRingPa + (uke_u64)consumedIdx * UKE_GSI_TRE_SIZE);
}

static NTSTATUS UkeSpiGpiDrainPendingEvSnapshot(PUKE_SPI_DEV_CTX Ctx, LONGLONG Deadline)
{
    uke_u32 producer;
    if (!UkeSpiGpiReadProducer(Ctx, &producer)) {
        return STATUS_IO_DEVICE_ERROR;
    }

    for (uke_u32 count = 0; Ctx->GsiEvIdx != producer; ++count) {
        UKE_GSI_TRE event;
        int action = UkeGsiEventBatchStep(Ctx->GsiEvIdx, producer, count,
                                          (uke_u64)KeQueryPerformanceCounter(NULL).QuadPart, (uke_u64)Deadline);
        if (action == UKE_GSI_BATCH_COMPLETE) {
            break;
        }
        if (action == UKE_GSI_BATCH_TIMEOUT) {
            return STATUS_IO_TIMEOUT;
        }
        UkeSpiGpiConsumeEvent(Ctx, &event);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeSpiGpiPollSegment(PUKE_SPI_DEV_CTX Ctx, BOOLEAN ExpectRx)
{
    uke_u32 gpii = Ctx->GsiGpii;
    LARGE_INTEGER freq, t0, now;
    LONGLONG deadline;
    LONGLONG spinLimit;
    BOOLEAN gotCh0 = FALSE;
    BOOLEAN gotCh1 = FALSE;

    t0 = KeQueryPerformanceCounter(&freq);
    deadline = t0.QuadPart + (freq.QuadPart * UKE_SPI_TIMEOUT_MS) / 1000LL;
    spinLimit = t0.QuadPart + freq.QuadPart / 2000LL; /* 500 us fast poll */

    for (;;) {
        uke_u32 producer;
        uke_u32 typeIrq;
        if (!UkeSpiGpiReadProducer(Ctx, &producer)) {
            break;
        }

        /* Consume one producer snapshot. A moving producer cannot extend this batch. */
        for (uke_u32 count = 0; Ctx->GsiEvIdx != producer; ++count) {
            UKE_GSI_TRE evRaw;
            UKE_GSI_EV_INFO ev;
            int action = UkeGsiEventBatchStep(Ctx->GsiEvIdx, producer, count,
                                              (uke_u64)KeQueryPerformanceCounter(NULL).QuadPart, (uke_u64)deadline);
            if (action == UKE_GSI_BATCH_COMPLETE) {
                break;
            }
            if (action == UKE_GSI_BATCH_TIMEOUT) {
                goto Timeout;
            }
            UkeSpiGpiConsumeEvent(Ctx, &evRaw);
            UkeGsiDecodeEv(&evRaw, &ev);

            if (ev.Code == UKE_GSI_EV_CODE_ERROR || ev.Code == UKE_GSI_EV_CODE_OVERFLOW) {
                goto Error;
            }
            if (ev.ChId == UKE_GSI_CH_TX) {
                gotCh0 = TRUE;
            } else if (ev.ChId == UKE_GSI_CH_RX) {
                gotCh1 = TRUE;
            }
        }

        if (gotCh0 && (!ExpectRx || gotCh1)) {
            UkeSpiGpiClearIrqStatus(Ctx, gpii);
            return STATUS_SUCCESS;
        }

        typeIrq = UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_TYPE_IRQ));
        if (typeIrq == 0xFFFFFFFFU ||
            ((typeIrq & 0x4U) != 0U &&
             UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_GSI_IRQ_STTS)) != 0U)) {
            break;
        }

        now = KeQueryPerformanceCounter(NULL);
        if (now.QuadPart >= deadline) {
            goto Timeout;
        }
        if (now.QuadPart >= spinLimit && KeGetCurrentIrql() < DISPATCH_LEVEL) {
            LARGE_INTEGER interval;
            interval.QuadPart = -10000LL; /* 1 ms yield at PASSIVE/APC */
            (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        } else {
            KeStallExecutionProcessor(10U);
        }
    }

Error:
    Ctx->GpiErrCount++;
    UkeSpiGpiCaptureSnapshot(Ctx);
    return STATUS_IO_DEVICE_ERROR;

Timeout:
    Ctx->GpiTmoCount++;
    /* Allow at most one short snapshot batch before the caller recovers the ring. */
    now = KeQueryPerformanceCounter(NULL);
    if (UkeSpiGpiDrainPendingEvSnapshot(Ctx, now.QuadPart + freq.QuadPart / 2000LL) ==
        STATUS_IO_DEVICE_ERROR) {
        goto Error;
    }
    UkeSpiGpiCaptureSnapshot(Ctx);
    return STATUS_IO_TIMEOUT;
}
#endif

static VOID UkeSpiResolveClockSelection(
    _In_ const UKE_SPI_DEV_CTX *Ctx,
    _In_ uke_u32 TargetHz,
    _Out_ uke_u32 *OutDfsSlot,
    _Out_ uke_u32 *OutClkDiv,
    _Out_ uke_u32 *OutCoreHz
)
{
    uke_u32 dfsIdx = 0U;
    uke_u32 clkDiv = 1U;
    uke_u32 coreHz = UKE_SM7675_XO_HZ;

    if (Ctx->DfsEnabled) {
        UKE_SPI_DFS_SELECTION dfsSel;
        if (UkeSpiSelectDfsSlot(Ctx->DfsSlots, UKE_RCG2_DFS_SLOTS, TargetHz, &dfsSel)) {
            dfsIdx = dfsSel.Slot;
            clkDiv = dfsSel.ClkDiv;
            coreHz = dfsSel.CoreHz;
        } else {
            (void)UkeSpiCalcClkCfg(UKE_SM7675_XO_HZ, TargetHz, 1U, &clkDiv);
        }
    } else {
        (void)UkeSpiCalcClkCfg(UKE_SM7675_XO_HZ, TargetHz, 1U, &clkDiv);
    }

    *OutDfsSlot = dfsIdx;
    *OutClkDiv = clkDiv;
    *OutCoreHz = coreHz;
}

#if 0 /* Legacy GSI / GPI segment runner */
static NTSTATUS UkeSpiGpiRunSegment(
    PUKE_SPI_DEV_CTX Ctx,
    const UKE_SPI_TARGET_PARAMS *Params,
    const UKE_SPI_SEGMENT *Seg,
    const UKE_DMA_BUF *TxDma,
    const UKE_DMA_BUF *RxDma
)
{
    uke_u32 gpii = Ctx->GsiGpii;
    BOOLEAN hasTx = ((Seg->Mode == UKE_SPI_M_CMD_TX_ONLY || Seg->Mode == UKE_SPI_M_CMD_TX_AND_RX) && Seg->ByteLen > 0U);
    BOOLEAN hasRx = ((Seg->Mode == UKE_SPI_M_CMD_RX_ONLY || Seg->Mode == UKE_SPI_M_CMD_TX_AND_RX) && Seg->ByteLen > 0U);
    BOOLEAN emitConfig0;
    uke_u32 txWp = Ctx->GsiCh0WpIdx;
    uke_u32 rxWp = Ctx->GsiCh1WpIdx;
    uke_u32 transLenWords;
    NTSTATUS status;

    if (Seg->ByteLen == 0U) {
        return STATUS_SUCCESS;
    }

    if (Seg->DelayInUs > 0U) {
        KeStallExecutionProcessor((Seg->DelayInUs > 500U) ? 500U : Seg->DelayInUs);
    }

    if (!Ctx->GsiReady) {
        status = UkeSpiGpiRecover(Ctx);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        txWp = Ctx->GsiCh0WpIdx;
        rxWp = Ctx->GsiCh1WpIdx;
    }

    UkeSpiTraceStep(Ctx, 30U, STATUS_SUCCESS);
    emitConfig0 = (!Ctx->GsiConfigValid || UkeSpiGpiParamsChanged(Params, &Ctx->GsiLastParams));

    if (hasTx && TxDma != NULL && TxDma->Va != NULL) {
        UkeFlushDmaToDevice(TxDma);
    }
    if (hasRx && RxDma != NULL && RxDma->Va != NULL) {
        RtlZeroMemory((uke_u8 *)RxDma->Va + Seg->RxOffset, Seg->ByteLen);
        UkeFlushDmaToDevice(RxDma);
    }

    if (hasRx) {
        uke_u64 rxPa = (uke_u64)RxDma->Pa.QuadPart + (uke_u64)Seg->RxOffset;
        UkeGsiBuildDmaTre(rxPa, Seg->ByteLen, 0U, &Ctx->GsiRxRingVa[rxWp]);
        rxWp = (rxWp + 1U) & (UKE_GSI_RING_ELEMS - 1U);
    }

    if (emitConfig0) {
        uke_u32 dfsIdx = 0U;
        uke_u32 clkDiv = 1U;
        uke_u32 coreHz = UKE_SM7675_XO_HZ;
        UKE_GSI_TRE cfgTre;

        UkeSpiResolveClockSelection(Ctx, Params->ConnectionSpeed, &dfsIdx, &clkDiv, &coreHz);
        Ctx->ActiveDfsSlot = dfsIdx;
        Ctx->ActiveCoreHz = coreHz;
        Ctx->RtDfsSlot = dfsIdx;
        Ctx->RtDfsCoreHz = coreHz;
        UkeGsiBuildConfig0Tre(
            Params->DataBitLength,
            Params->ClockPolarity,
            Params->ClockPhase,
            0U,
            0U,
            0U,
            (uke_u16)dfsIdx,
            (uke_u16)clkDiv,
            &cfgTre
        );
        Ctx->GpiLastConfig0Dw0 = cfgTre.Dw[0];
        Ctx->GpiLastConfig0Dw2 = cfgTre.Dw[2];
        Ctx->LastSerClk = cfgTre.Dw[2];
        Ctx->GsiTxRingVa[txWp] = cfgTre;
        txWp = (txWp + 1U) & (UKE_GSI_RING_ELEMS - 1U);
    }

    transLenWords = UkeSpiBytesToTransLen(Seg->ByteLen, Params->DataBitLength);
    {
        UKE_GSI_TRE goTre;
        UkeGsiBuildGoTre(
            Seg->Mode,
            Params->DeviceSelection,
            Seg->Fragmentation,
            transLenWords,
            hasTx ? 1U : 0U,
            hasRx ? 1U : 0U,
            &goTre
        );
        Ctx->GpiLastGoDw0 = goTre.Dw[0];
        Ctx->GpiLastGoDw2 = goTre.Dw[2];
        Ctx->GpiLastGoDw3 = goTre.Dw[3];
        Ctx->LastMCmd0 = goTre.Dw[0];
        Ctx->GsiTxRingVa[txWp] = goTre;
        txWp = (txWp + 1U) & (UKE_GSI_RING_ELEMS - 1U);
    }

    if (hasTx) {
        uke_u64 txPa = (uke_u64)TxDma->Pa.QuadPart + (uke_u64)Seg->TxOffset;
        UkeGsiBuildDmaTre(txPa, Seg->ByteLen, 1U, &Ctx->GsiTxRingVa[txWp]);
        txWp = (txWp + 1U) & (UKE_GSI_RING_ELEMS - 1U);
    }

    UkeFlushDmaToDevice(&Ctx->GsiTxRingBuf);
    if (hasRx) {
        UkeFlushDmaToDevice(&Ctx->GsiRxRingBuf);
    }

    Ctx->GpiXferCount++;
    Ctx->GpiLastMode = Seg->Mode;
    Ctx->GpiLastLen = Seg->ByteLen;
    if (UkeSpiShouldPersistTrace(Ctx, STATUS_SUCCESS)) {
        UkeSpiWriteParamDword(L"SpiRtDfsSlot", Ctx->ActiveDfsSlot);
        UkeSpiWriteParamDword(L"SpiRtDfsCoreHz", Ctx->ActiveCoreHz);
        UkeSpiWriteParamDword(L"SpiRtConfig0Dw0", Ctx->GpiLastConfig0Dw0);
        UkeSpiWriteParamDword(L"SpiRtConfig0Dw2", Ctx->GpiLastConfig0Dw2);
        UkeSpiWriteParamDword(L"SpiRtGoDw0", Ctx->GpiLastGoDw0);
        UkeSpiWriteParamDword(L"SpiRtGoDw2", Ctx->GpiLastGoDw2);
        UkeSpiWriteParamDword(L"SpiRtGoDw3", Ctx->GpiLastGoDw3);
    }
    UkeSpiTraceStep(Ctx, 31U, STATUS_SUCCESS);
    if (Ctx->GpiXferCount == 1U) {
        UkeSpiFlushHex5(
            "9a_XFER_PRE",
            gpii,
            (ULONG)(Ctx->GsiTxRingPa & 0xFFFFFFFFULL),
            (ULONG)(Ctx->GsiEvRingPa & 0xFFFFFFFFULL),
            (ULONG)((hasTx && TxDma != NULL) ? ((uke_u64)TxDma->Pa.QuadPart & 0xFFFFFFFFULL) : 0ULL),
            (ULONG)((hasRx && RxDma != NULL) ? ((uke_u64)RxDma->Pa.QuadPart & 0xFFFFFFFFULL) : 0ULL)
        );
    }

    /* Per spi-msm-geni.ko 0x3344..0x33e4: issue RX channel doorbell before TX channel doorbell */
    if (hasRx) {
        uke_u64 rxDbPa = Ctx->GsiRxRingPa + ((uke_u64)rxWp * UKE_GSI_TRE_SIZE);
        UkeGsiWriteDoorbell64(
            Ctx,
            UkeGsiChDoorbellOffset(gpii, UKE_GSI_CH_RX, 1U),
            UkeGsiChDoorbellOffset(gpii, UKE_GSI_CH_RX, 0U),
            rxDbPa
        );
        Ctx->GsiCh1WpIdx = rxWp;
    }

    {
        uke_u64 txDbPa = Ctx->GsiTxRingPa + ((uke_u64)txWp * UKE_GSI_TRE_SIZE);
        UkeGsiWriteDoorbell64(
            Ctx,
            UkeGsiChDoorbellOffset(gpii, UKE_GSI_CH_TX, 1U),
            UkeGsiChDoorbellOffset(gpii, UKE_GSI_CH_TX, 0U),
            txDbPa
        );
        Ctx->GsiCh0WpIdx = txWp;
    }

    UkeSpiTraceStep(Ctx, 32U, STATUS_SUCCESS);
    status = UkeSpiGpiPollSegment(Ctx, hasRx);
    Ctx->GpiLastStatus = (ULONG)status;
    UkeSpiTraceStep(Ctx, 40U, status);
    if (Ctx->GpiXferCount == 1U) {
        UkeSpiFlushHex5(
            "9b_XFER_POST",
            (ULONG)status,
            Ctx->GpiEvCount,
            Ctx->GpiLastEvDw[2],
            Ctx->GpiLastEvDw[3],
            UkeGsiRead32(Ctx, UkeGsiCmdRegOffset(gpii, UKE_GSI_CNTXT_ERROR_LOG))
        );
    }
    if (!NT_SUCCESS(status)) {
        (void)UkeSpiGpiRecover(Ctx);
        return status;
    }

    if (emitConfig0) {
        Ctx->GsiLastParams = *Params;
        Ctx->GsiConfigValid = TRUE;
    }
    if (hasRx && RxDma != NULL) {
        UkeInvalidateDmaFromDevice(RxDma);
    }
    return STATUS_SUCCESS;
}
#endif

static BOOLEAN UkeSpiTargetParamsChanged(
    const UKE_SPI_TARGET_PARAMS *A,
    const UKE_SPI_TARGET_PARAMS *B
)
{
    return (A->ConnectionSpeed != B->ConnectionSpeed ||
            A->DataBitLength != B->DataBitLength ||
            A->ClockPhase != B->ClockPhase ||
            A->ClockPolarity != B->ClockPolarity ||
            A->DeviceSelection != B->DeviceSelection ||
            A->CsActiveHigh != B->CsActiveHigh ||
            A->ThreeWire != B->ThreeWire) ? TRUE : FALSE;
}

static NTSTATUS UkeSpiConfigureSmmuBypass(PUKE_SPI_DEV_CTX Ctx)
{
    UKE_ARB_SMMU_REQ req;
    UKE_ARB_SMMU_GRANT grant;
    NTSTATUS status;

    Ctx->SmmuBypassConfigured = FALSE;
    Ctx->SmmuOwnedSlot = FALSE;
    Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
    Ctx->SmmuSlot = 0xFFFFFFFFU;
    Ctx->SmmuBank = 0xFFFFFFFFU;

    RtlZeroMemory(&req, sizeof(req));
    req.Sid = UKE_SM7675_QUP0_SMMU_SID;
    req.SidMask = 0U;
    req.TransMode = UKE_SMMU_MODE_BYPASS_S1_OFF;
    req.CbarAttr = UKE_SMMU_CBAR_TYPE_S1_BYPASS_S2;
    req.AllowShare = 0U;
    req.PreferCbHint = 70U;
    req.AllowReuseExisting = 1U;

    status = UkeArbSmmuAcquire(&Ctx->Arb, &req, &grant);
    if (NT_SUCCESS(status)) {
        Ctx->SmmuBypassConfigured = TRUE;
        Ctx->SmmuOwnedSlot = TRUE;
        Ctx->SmmuHandle = grant.Handle;
        Ctx->SmmuSlot = grant.SmrIdx;
        Ctx->SmmuBank = grant.CbIdx;
        UkeSpiWriteParamDword(L"SpiSmmuSlot", grant.SmrIdx);
        UkeSpiWriteParamDword(L"SpiSmmuBank", grant.CbIdx);
        UkeSpiFlushHex5("6a_SMMU_OK", grant.SmrIdx, grant.CbIdx, grant.Handle, grant.Shared, 0U);
    } else {
        UkeSpiFlushHex5("6a_SMMU_FAIL", (ULONG)status, 0U, 0U, 0U, 0U);
    }

    UkeSpiWriteParamDword(L"SpiSmmuStatus", (ULONG)status);
    return status;
}

static VOID UkeSpiReleaseSmmuBypass(PUKE_SPI_DEV_CTX Ctx)
{
    if (Ctx->SmmuBypassConfigured && Ctx->SmmuHandle != UKE_ARB_INVALID_SMMU) {
        (VOID)UkeArbSmmuRelease(&Ctx->Arb, Ctx->SmmuHandle, TRUE, 0ULL);
    }
    Ctx->SmmuBypassConfigured = FALSE;
    Ctx->SmmuOwnedSlot = FALSE;
    Ctx->SmmuHandle = UKE_ARB_INVALID_SMMU;
    Ctx->SmmuSlot = 0xFFFFFFFFU;
    Ctx->SmmuBank = 0xFFFFFFFFU;
}

static VOID UkeSpiSeDmaRecover(PUKE_SPI_DEV_CTX Ctx)
{
    uke_u32 t;

    UkeWrite32(Ctx, UKE_GENI_TX_WATERMARK, 0U);
    if ((UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
        UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        for (t = 0U; t < 200U; ++t) {
            uke_u32 ms = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
            if ((ms & (UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_DONE)) != 0U ||
                (UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, ms);
                break;
            }
            KeStallExecutionProcessor(10U);
        }
        if ((UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
            UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            for (t = 0U; t < 200U; ++t) {
                uke_u32 ms = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
                if ((ms & (UKE_M_IRQ_CMD_ABORT | UKE_M_IRQ_CMD_DONE)) != 0U ||
                    (UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, ms);
                    break;
                }
                KeStallExecutionProcessor(10U);
            }
        }
    }

    UkeWrite32(Ctx, UKE_SE_DMA_TX_FSM_RST, 1U);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_FSM_RST, 1U);
    for (t = 0U; t < 100U; ++t) {
        uke_u32 ts = UkeRead32(Ctx, UKE_SE_DMA_TX_IRQ_STAT);
        uke_u32 rs = UkeRead32(Ctx, UKE_SE_DMA_RX_IRQ_STAT);
        if ((ts & UKE_SE_DMA_RESET_DONE) != 0U && (rs & UKE_SE_DMA_RESET_DONE) != 0U) {
            break;
        }
        KeStallExecutionProcessor(5U);
    }
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
}

static VOID UkeSpiSeDmaApplyConfig(
    PUKE_SPI_DEV_CTX Ctx,
    const UKE_SPI_TARGET_PARAMS *Params,
    BOOLEAN Loopback
)
{
    uke_u32 txCfg0, txCfg1, rxCfg0, rxCfg1;
    uke_u32 dfsIdx = 0U, clkDiv = 1U, coreHz = UKE_SM7675_XO_HZ;
    uke_u32 cpol, clkCfg;

    UkeSpiCalcPacking(Params->DataBitLength, &txCfg0, &txCfg1, &rxCfg0, &rxCfg1);
    UkeWrite32(Ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) | 1U);
    UkeWrite32(Ctx, UKE_SPI_TRANS_CFG, UkeRead32(Ctx, UKE_SPI_TRANS_CFG) & ~UKE_SPI_TRANS_CFG_CS_TOGGLE);
    UkeWrite32(Ctx, UKE_GENI_BYTE_GRANULARITY, (Params->DataBitLength >= 16U) ? 1U : 0U);
    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG0, txCfg0);
    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG1, txCfg1);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG0, rxCfg0);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG1, rxCfg1);

    UkeWrite32(Ctx, UKE_SPI_WORD_LEN, UkeSpiCalcWordLenReg(Params->DataBitLength));
    cpol = UkeRead32(Ctx, UKE_SPI_CPOL);
    UkeWrite32(Ctx, UKE_SPI_CPOL, UkeSpiBuildCpolReg(cpol, Params->ClockPolarity));
    UkeWrite32(Ctx, UKE_SPI_CPHA, UkeSpiBuildCphaReg(Params->ClockPhase));
    UkeWrite32(Ctx, UKE_SPI_LOOPBACK, Loopback ? 1U : 0U);
    UkeWrite32(Ctx, UKE_SPI_DEMUX_SEL, UkeSpiBuildDemuxSel(Params->DeviceSelection));
    UkeWrite32(Ctx, UKE_SPI_DEMUX_OUTPUT_INV, UkeSpiBuildDemuxInv(Params->DeviceSelection, Params->CsActiveHigh));
    UkeWrite32(Ctx, UKE_SPI_DELAY_COUNTERS, 0U);

    UkeSpiResolveClockSelection(Ctx, Params->ConnectionSpeed, &dfsIdx, &clkDiv, &coreHz);
    Ctx->ActiveDfsSlot = dfsIdx;
    Ctx->ActiveCoreHz = coreHz;
    Ctx->RtDfsSlot = dfsIdx;
    Ctx->RtDfsCoreHz = coreHz;
    clkCfg = (clkDiv << 4) | 1U;
    UkeWrite32(Ctx, UKE_GENI_CLK_SEL, dfsIdx & UKE_GENI_CLK_SEL_MASK);
    UkeWrite32(Ctx, UKE_GENI_SER_M_CLK_CFG, clkCfg);
    Ctx->LastSerClk = clkCfg;

    Ctx->SeDmaLastParams = *Params;
    Ctx->SeDmaLoopbackActive = Loopback;
    Ctx->SeDmaConfigValid = TRUE;
}

static NTSTATUS UkeSpiSeDmaRunSegment(
    PUKE_SPI_DEV_CTX Ctx,
    const UKE_SPI_TARGET_PARAMS *Params,
    const UKE_SPI_SEGMENT *Seg,
    const UKE_DMA_BUF *TxDma,
    const UKE_DMA_BUF *RxDma,
    BOOLEAN Loopback
)
{
    BOOLEAN hasTx = ((Seg->Mode == UKE_SPI_M_CMD_TX_ONLY || Seg->Mode == UKE_SPI_M_CMD_TX_AND_RX) && Seg->ByteLen > 0U);
    BOOLEAN hasRx = ((Seg->Mode == UKE_SPI_M_CMD_RX_ONLY || Seg->Mode == UKE_SPI_M_CMD_TX_AND_RX) && Seg->ByteLen > 0U);
    BOOLEAN txDone = !hasTx;
    BOOLEAN rxDone = !hasRx;
    BOOLEAN mCmdDone = FALSE;
    uke_u32 transLen;
    uke_u32 mCmd0;
    LARGE_INTEGER freq, t0, now;
    LONGLONG deadlineTicks;
    NTSTATUS status = STATUS_IO_TIMEOUT;

    if (Seg->ByteLen == 0U) {
        return STATUS_SUCCESS;
    }

    if (Seg->DelayInUs > 0U) {
        KeStallExecutionProcessor((Seg->DelayInUs > 500U) ? 500U : Seg->DelayInUs);
    }

    if (!Ctx->SeDmaConfigValid ||
        Ctx->SeDmaLoopbackActive != Loopback ||
        UkeSpiTargetParamsChanged(Params, &Ctx->SeDmaLastParams)) {
        UkeSpiSeDmaApplyConfig(Ctx, Params, Loopback);
    }

    transLen = UkeSpiBytesToTransLen(Seg->ByteLen, Params->DataBitLength);

    if (hasTx) {
        if (TxDma == NULL || TxDma->Va == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        UkeFlushDmaToDevice(TxDma);
        UkeWrite32(Ctx, UKE_SPI_TX_TRANS_LEN, transLen);
    } else {
        UkeWrite32(Ctx, UKE_SPI_TX_TRANS_LEN, 0U);
    }

    if (hasRx) {
        if (RxDma == NULL || RxDma->Va == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        UkeInvalidateDmaFromDevice(RxDma);
        UkeWrite32(Ctx, UKE_SPI_RX_TRANS_LEN, transLen);
    } else {
        UkeWrite32(Ctx, UKE_SPI_RX_TRANS_LEN, 0U);
    }

    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);

    mCmd0 = UkeSpiBuildMCmd0(Seg->Mode, Seg->Fragmentation);
    Ctx->LastMCmd0 = mCmd0;
    UkeWrite32(Ctx, UKE_GENI_M_CMD0, mCmd0);
    UkeDmaBarrier();

    if (hasRx) {
        uke_u64 rxPa = (uke_u64)RxDma->Pa.QuadPart + (uke_u64)Seg->RxOffset;
        UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_EN_SET, UKE_SE_DMA_DONE | UKE_SE_DMA_EOT | UKE_SE_DMA_AHB_ERR);
        UkeWrite32(Ctx, UKE_SE_DMA_RX_PTR_L, (uke_u32)(rxPa & 0xFFFFFFFFULL));
        UkeWrite32(Ctx, UKE_SE_DMA_RX_PTR_H, (uke_u32)(rxPa >> 32));
        UkeWrite32(Ctx, UKE_SE_DMA_RX_ATTR, 0U);
        UkeDmaBarrier();
        UkeWrite32(Ctx, UKE_SE_DMA_RX_LEN, Seg->ByteLen);
    }

    if (hasTx) {
        uke_u64 txPa = (uke_u64)TxDma->Pa.QuadPart + (uke_u64)Seg->TxOffset;
        UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_EN_SET, UKE_SE_DMA_DONE | UKE_SE_DMA_EOT | UKE_SE_DMA_AHB_ERR);
        UkeWrite32(Ctx, UKE_SE_DMA_TX_PTR_L, (uke_u32)(txPa & 0xFFFFFFFFULL));
        UkeWrite32(Ctx, UKE_SE_DMA_TX_PTR_H, (uke_u32)(txPa >> 32));
        UkeWrite32(Ctx, UKE_SE_DMA_TX_ATTR, UKE_SE_DMA_TX_ATTR_EOT_BUF);
        UkeDmaBarrier();
        UkeWrite32(Ctx, UKE_SE_DMA_TX_LEN, Seg->ByteLen);
    }

    t0 = KeQueryPerformanceCounter(&freq);
    deadlineTicks = (freq.QuadPart > 0) ? ((LONGLONG)UKE_SPI_TIMEOUT_MS * freq.QuadPart) / 1000LL : 0LL;

    {
        for (;;) {
            uke_u32 ts = hasTx ? UkeRead32(Ctx, UKE_SE_DMA_TX_IRQ_STAT) : 0U;
            uke_u32 rs = hasRx ? UkeRead32(Ctx, UKE_SE_DMA_RX_IRQ_STAT) : 0U;
            uke_u32 ms = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);

            if (ts != 0U) {
                UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, ts);
            }
            if (rs != 0U) {
                UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, rs);
            }
            if (ms != 0U) {
                UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, ms);
            }

            if ((ts & UKE_SE_DMA_AHB_ERR) != 0U ||
                (rs & UKE_SE_DMA_AHB_ERR) != 0U ||
                (ms & UKE_SPI_M_IRQ_ERROR_MASK) != 0U) {
                Ctx->SeDmaLastDmaTxStat = ts;
                Ctx->SeDmaLastDmaRxStat = rs;
                Ctx->SeDmaLastMStat = ms;
                status = STATUS_IO_DEVICE_ERROR;
                break;
            }

            if ((ts & UKE_SE_DMA_DONE) != 0U) {
                txDone = TRUE;
            }
            if ((rs & UKE_SE_DMA_DONE) != 0U) {
                rxDone = TRUE;
            }
            if ((ms & UKE_M_IRQ_CMD_DONE) != 0U) {
                mCmdDone = TRUE;
            }

            if (txDone && rxDone) {
                status = STATUS_SUCCESS;
                break;
            }

            now = KeQueryPerformanceCounter(NULL);
            if (deadlineTicks > 0LL && (now.QuadPart - t0.QuadPart) >= deadlineTicks) {
                Ctx->SeDmaLastDmaTxStat = UkeRead32(Ctx, UKE_SE_DMA_TX_IRQ_STAT);
                Ctx->SeDmaLastDmaRxStat = UkeRead32(Ctx, UKE_SE_DMA_RX_IRQ_STAT);
                Ctx->SeDmaLastMStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
                status = STATUS_IO_TIMEOUT;
                break;
            }
            /* Avoid KeDelayExecutionThread for sub-ms SPI DMA waits: Windows rounds
             * relative sleeps up to the system timer tick (~15.6 ms), which drops
             * 144 Hz touch frames during fast swipes. */
            KeStallExecutionProcessor(1U);
        }
    }

    /* For TX-only commands, ensure the SPI shift engine finishes clocking before releasing or starting next segment */
    if (NT_SUCCESS(status) && !hasRx && !mCmdDone) {
        uke_u32 waitUs;
        for (waitUs = 0U; waitUs < 5000U; ++waitUs) {
            uke_u32 ms = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
            if ((ms & UKE_M_IRQ_CMD_DONE) != 0U) {
                UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, ms);
                break;
            }
            if ((UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                break;
            }
            KeStallExecutionProcessor(1U);
        }
    }

    Ctx->SeDmaLastTxIn = hasTx ? UkeRead32(Ctx, UKE_SE_DMA_TX_LEN_IN) : 0U;
    Ctx->SeDmaLastRxIn = hasRx ? UkeRead32(Ctx, UKE_SE_DMA_RX_LEN_IN) : 0U;
    Ctx->SeDmaLastStatus = (ULONG)status;
    if (!Loopback) {
        Ctx->SeDmaXferCount++;
    }

    if (NT_SUCCESS(status)) {
        if (hasRx) {
            UkeInvalidateDmaFromDevice(RxDma);
        }
        return STATUS_SUCCESS;
    }

    if (status == STATUS_IO_TIMEOUT) {
        Ctx->SeDmaTmoCount++;
    } else {
        Ctx->SeDmaErrCount++;
    }
    Ctx->LastTmoMStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
    Ctx->LastTmoGeniStat = UkeRead32(Ctx, UKE_GENI_STATUS);
    Ctx->LastTmoGeniIos = UkeRead32(Ctx, UKE_GENI_IOS);
    Ctx->LastTmoSeIrqEn = UkeRead32(Ctx, UKE_GENI_SE_IRQ_EN);
    Ctx->LastTmoDmaMode = UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN);
    UkeSpiSeDmaRecover(Ctx);
    return status;
}

static VOID UkeSpiSeDmaDeinit(PUKE_SPI_DEV_CTX Ctx);

static NTSTATUS UkeSpiSeDmaInit(PUKE_SPI_DEV_CTX Ctx)
{
    NTSTATUS status;

    status = UkeSpiConfigureSmmuBypass(Ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = UkeAllocDmaBuf(&Ctx->TxDmaBounce, Ctx->BounceCapacity);
    if (!NT_SUCCESS(status)) {
        UkeSpiReleaseSmmuBypass(Ctx);
        return status;
    }
    status = UkeAllocDmaBuf(&Ctx->RxDmaBounce, Ctx->BounceCapacity);
    if (!NT_SUCCESS(status)) {
        UkeFreeDmaBuf(&Ctx->TxDmaBounce);
        UkeSpiReleaseSmmuBypass(Ctx);
        return status;
    }

    /* Switch GENI SE into poll-only SE_DMA mode (no GSI, SE_IRQ_EN=0 so GIC never races polling) */
    UkeWrite32(Ctx, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_SPI_LOOPBACK, 0U);
    UkeWrite32(Ctx, UKE_SPI_DEMUX_SEL, 0U);
    UkeWrite32(Ctx, UKE_SPI_CPHA, 0U);
    UkeWrite32(Ctx, UKE_SPI_CPOL, 0U);
    UkeWrite32(Ctx, UKE_SPI_DEMUX_OUTPUT_INV, 0U);
    UkeWrite32(Ctx, UKE_SPI_TRANS_CFG, UkeRead32(Ctx, UKE_SPI_TRANS_CFG) & ~UKE_SPI_TRANS_CFG_CS_TOGGLE);
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) | 1U);
    UkeWrite32(Ctx, UKE_GENI_SE_IRQ_EN, 0U);
    UkeDmaBarrier();

    Ctx->SeDmaConfigValid = FALSE;
    Ctx->SeDmaLoopbackActive = FALSE;
    UkeSpiFlushHex5(
        "7a_SEDMA_READY",
        (ULONG)(Ctx->TxDmaBounce.Pa.QuadPart & 0xFFFFFFFFULL),
        (ULONG)(Ctx->RxDmaBounce.Pa.QuadPart & 0xFFFFFFFFULL),
        UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN),
        UkeRead32(Ctx, UKE_GENI_SE_IRQ_EN),
        UkeRead32(Ctx, UKE_GENI_STATUS)
    );

    /* 16-byte internal loopback self-test to verify SMMU SID 0xA3 + SE_DMA + RCG + packing before target attaches */
    {
        static const uke_u8 kPattern[16] = {
            0x11U, 0x22U, 0x33U, 0x44U, 0x55U, 0x66U, 0x77U, 0x88U,
            0x99U, 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU, 0x00U
        };
        UKE_SPI_TARGET_PARAMS loopParams;
        UKE_SPI_SEGMENT loopSeg;
        NTSTATUS loopSt;
        uke_u32 match = 0U;
        uke_u32 k;
        uke_u32 rxWord0 = 0U;

        RtlZeroMemory(&loopParams, sizeof(loopParams));
        loopParams.ConnectionSpeed = UKE_SM7675_XO_HZ;
        loopParams.DataBitLength = 8U;

        RtlZeroMemory(&loopSeg, sizeof(loopSeg));
        loopSeg.Mode = UKE_SPI_M_CMD_TX_AND_RX;
        loopSeg.ByteLen = 16U;
        loopSeg.TxLen = 16U;
        loopSeg.RxLen = 16U;

        UkeDmaCopyIn(Ctx->TxDmaBounce.Va, kPattern, sizeof(kPattern));
        loopSt = UkeSpiSeDmaRunSegment(Ctx, &loopParams, &loopSeg, &Ctx->TxDmaBounce, &Ctx->RxDmaBounce, TRUE);
        if (NT_SUCCESS(loopSt)) {
            const volatile uke_u8 *rx = (const volatile uke_u8 *)Ctx->RxDmaBounce.Va;
            for (k = 0U; k < 16U; ++k) {
                if (rx[k] == kPattern[k]) {
                    match++;
                }
            }
            rxWord0 = (uke_u32)rx[0] | ((uke_u32)rx[1] << 8) | ((uke_u32)rx[2] << 16) | ((uke_u32)rx[3] << 24);
        }
        Ctx->SeDmaLoopRc = (ULONG)loopSt;
        Ctx->SeDmaLoopMatch = match;
        UkeSpiWriteParamDword(L"SpiSeDmaLoopRc", (ULONG)loopSt);
        UkeSpiWriteParamDword(L"SpiSeDmaLoopMatch", match);
        UkeSpiWriteParamDword(L"SpiSeDmaLoopTxIn", Ctx->SeDmaLastTxIn);
        UkeSpiWriteParamDword(L"SpiSeDmaLoopRxIn", Ctx->SeDmaLastRxIn);
        UkeSpiFlushHex5("7b_SEDMA_LOOP", (ULONG)loopSt, match, Ctx->SeDmaLastTxIn, Ctx->SeDmaLastRxIn, rxWord0);

        /* Disable loopback and force full target config on first real SPI transfer */
        UkeWrite32(Ctx, UKE_SPI_LOOPBACK, 0U);
        Ctx->SeDmaLoopbackActive = FALSE;
        Ctx->SeDmaConfigValid = FALSE;

        if (!NT_SUCCESS(loopSt) || match != 16U) {
            UkeSpiSeDmaDeinit(Ctx);
            return NT_SUCCESS(loopSt) ? STATUS_IO_DEVICE_ERROR : loopSt;
        }
    }

    Ctx->UseSeDma = TRUE;
    return STATUS_SUCCESS;
}

static VOID UkeSpiSeDmaDeinit(PUKE_SPI_DEV_CTX Ctx)
{
    if (Ctx->SeBase != NULL && Ctx->ClocksReady && Ctx->EngineUsable) {
        UkeSpiSeDmaRecover(Ctx);
        UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(Ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
    }
    /* S7 / ADR-005: Isolate SMMU strictly BEFORE freeing DMA bounce buffers. */
    UkeSpiReleaseSmmuBypass(Ctx);
    UkeFreeDmaBuf(&Ctx->TxDmaBounce);
    UkeFreeDmaBuf(&Ctx->RxDmaBounce);
    Ctx->UseSeDma = FALSE;
    Ctx->SeDmaConfigValid = FALSE;
    Ctx->SeDmaLoopbackActive = FALSE;
}

static NTSTATUS UkeMapModifyPage32(uke_u64 PhysAddr, uke_u32 ClearMask, uke_u32 SetMask, uke_u32 *OutNewVal)
{
    PHYSICAL_ADDRESS pagePhys;
    uke_u32 pageOff = (uke_u32)(PhysAddr & 0xFFFULL);
    PVOID mapVa;
    uke_u32 val;

    pagePhys.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    mapVa = MmMapIoSpaceEx(pagePhys, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (mapVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    val = READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    val = (val & ~ClearMask) | SetMask;
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff), val);
    val = READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    MmUnmapIoSpace(mapVa, 0x1000U);

    if (OutNewVal != NULL) {
        *OutNewVal = val;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UkeMapReadPage32(uke_u64 PhysAddr, uke_u32 *OutVal)
{
    PHYSICAL_ADDRESS pagePhys;
    uke_u32 pageOff = (uke_u32)(PhysAddr & 0xFFFULL);
    PVOID mapVa;

    pagePhys.QuadPart = (LONGLONG)(PhysAddr & ~0xFFFULL);
    mapVa = MmMapIoSpaceEx(pagePhys, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
    if (mapVa == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    *OutVal = READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    MmUnmapIoSpace(mapVa, 0x1000U);
    return STATUS_SUCCESS;
}

static NTSTATUS UkeSpiEnableClocksAndPins(PUKE_SPI_DEV_CTX Ctx)
{
    UKE_SPI_HW_CONFIG cfg;
    NTSTATUS status;
    uke_u32 cbcr = 0;
    uke_u32 cmd = 0;
    uke_u32 tries;

    Ctx->ClocksReady = FALSE;
    Ctx->DfsEnabled = FALSE;
    Ctx->DfsCtrlVal = 0U;
    RtlZeroMemory(Ctx->DfsSlots, sizeof(Ctx->DfsSlots));
    Ctx->ActiveDfsSlot = 0U;
    Ctx->ActiveCoreHz = UKE_SM7675_XO_HZ;
    Ctx->ClkPllVoteBefore = 0U;
    Ctx->ClkPllVoteAfter = 0U;
    if (!UkeSpiLookupHardwareConfig((uke_u64)Ctx->SePhysBase.QuadPart, &cfg)) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Ctx->HwCfg = cfg;
    UkeSpiFlushStepFile("1_CLK_ENTER");

    /* Vote wrap0 + SE4 clocks (and GPLL0 only if needed and not already voted) BEFORE touching RCG, then verify all 5 CBCRs. */
    {
        uke_u32 cbcrBefore = 0U;
        uke_u32 voteBefore = 0U;
        uke_u32 voteAfter = 0U;
        uke_u32 dfsCtrl = 0U;
        uke_u32 coreCbcr = 0U;
        uke_u32 core2xCbcr = 0U;
        uke_u32 mAhbCbcr = 0U;
        uke_u32 sAhbCbcr = 0U;
        BOOLEAN clocksReady = FALSE;
        BOOLEAN needGpll0 = FALSE;

        status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.HaltRegOffset, &cbcrBefore);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.VoteRegOffset, &voteBefore);
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + UKE_RCG2_DFS_CTRL_OFFSET, &dfsCtrl);

        if ((dfsCtrl & UKE_RCG2_DFS_EN) != 0U) {
            uke_u32 slot;
            Ctx->DfsEnabled = TRUE;
            Ctx->DfsCtrlVal = dfsCtrl;
            for (slot = 0U; slot < UKE_RCG2_DFS_SLOTS; ++slot) {
                uke_u32 sCfg = 0U, sM = 0U, sN = 0U;
                (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + UKE_RCG2_PERF_DFS_CFG_BASE + (slot * 4ULL), &sCfg);
                (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + UKE_RCG2_PERF_DFS_M_BASE + (slot * 4ULL), &sM);
                (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + UKE_RCG2_PERF_DFS_N_BASE + (slot * 4ULL), &sN);
                Ctx->DfsSlots[slot].CfgRcgr = sCfg;
                Ctx->DfsSlots[slot].MVal = sM;
                Ctx->DfsSlots[slot].NVal = sN;
                Ctx->DfsSlots[slot].RateHz = UkeSpiEstimateFreqFromRcg(sCfg, sM, sN);
                if (UkeSpiRcgSrcNeedsGpll0(sCfg) != 0) {
                    needGpll0 = TRUE;
                }
            }
        }

        if (needGpll0 || Ctx->DfsEnabled) {
            (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_APCS_PLL_ENA_VOTE, &Ctx->ClkPllVoteBefore);
            status = UkeArbClkVoteByGccOffset(&Ctx->Arb, UKE_GCC_APCS_PLL_ENA_VOTE, UKE_GCC_GPLL0_VOTE_BIT, TRUE);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_APCS_PLL_ENA_VOTE, &Ctx->ClkPllVoteAfter);
        }
        UkeSpiFlushStepFile("2_CLK_PLL_DONE");

        status = UkeArbClkVoteByGccOffset(&Ctx->Arb, cfg.VoteRegOffset, cfg.VoteMask, TRUE);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.VoteRegOffset, &voteAfter);

        if ((dfsCtrl & 1U) == 0U) {
            /* Plain freq_tbl RCG (wrap0 S4 0x183C8): program exact F(19.2MHz, TCXO=0, div=1, M=0, N=0, D=0), then UPDATE */
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 8ULL, 0xFFFFFFFFU, 0U, NULL);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 12ULL, 0xFFFFFFFFU, 0U, NULL);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 16ULL, 0xFFFFFFFFU, 0U, NULL);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapModifyPage32(
                UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 4ULL,
                UKE_GCC_CFG_RCGR_RATE_MASK,
                1U,
                NULL
            );
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, 0U, 1U, NULL);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            cmd = 1U;
            for (tries = 0U; tries < 40U; ++tries) {
                status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, &cmd);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
                if ((cmd & 1U) == 0U) {
                    break;
                }
                KeStallExecutionProcessor(25U);
            }
            if ((cmd & 1U) != 0U) {
                return STATUS_IO_TIMEOUT;
            }
        }

        cbcr = cbcrBefore;
        for (tries = 0U; tries < 200U; ++tries) {
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.HaltRegOffset, &cbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_QUPV3_WRAP0_CORE_CBCR, &coreCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_QUPV3_WRAP0_CORE_2X_CBCR, &core2xCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_QUPV3_WRAP0_M_AHB_CBCR, &mAhbCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + UKE_GCC_QUPV3_WRAP0_S_AHB_CBCR, &sAhbCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            if (UkeSpiIsBranchClockReady(cbcr, 0) != 0 &&
                UkeSpiIsBranchClockReady(coreCbcr, 0) != 0 &&
                UkeSpiIsBranchClockReady(core2xCbcr, 0) != 0 &&
                UkeSpiIsBranchClockReady(mAhbCbcr, 1) != 0 &&
                UkeSpiIsBranchClockReady(sAhbCbcr, 1) != 0) {
                clocksReady = TRUE;
                break;
            }
            KeStallExecutionProcessor(50U);
        }

        UkeSpiWriteParamDword(L"ClkDfsCtrl", dfsCtrl);
        UkeSpiWriteParamDword(L"ClkVoteBefore", voteBefore);
        UkeSpiWriteParamDword(L"ClkVoteAfter", voteAfter);
        UkeSpiWriteParamDword(L"ClkCbcrBefore", cbcrBefore);
        UkeSpiWriteParamDword(L"ClkCbcrAfter", cbcr);
        UkeSpiWriteParamDword(L"ClkCoreCbcr", coreCbcr);
        UkeSpiWriteParamDword(L"ClkCore2xCbcr", core2xCbcr);
        UkeSpiWriteParamDword(L"ClkMAhbCbcr", mAhbCbcr);
        UkeSpiWriteParamDword(L"ClkSAhbCbcr", sAhbCbcr);

        if (!clocksReady) {
            return STATUS_IO_TIMEOUT;
        }
        UkeSpiFlushStepFile("3_CLK_CBCR_OK");
    }

    for (tries = 0U; tries < cfg.PinCount; ++tries) {
        uke_u64 ctlAddr = UKE_SM7675_TLMM_BASE + ((uke_u64)cfg.Pins[tries].Pin * UKE_TLMM_PIN_STRIDE);
        uke_u32 oldCtl = 0;
        uke_u32 newCtl;

        status = UkeMapReadPage32(ctlAddr, &oldCtl);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        newCtl = UkeSpiBuildTlmmCtl(oldCtl, &cfg.Pins[tries]);
        if (newCtl != oldCtl) {
            status = UkeMapModifyPage32(ctlAddr, 0xFFFFFFFFU, newCtl, NULL);
            if (!NT_SUCCESS(status)) {
                return status;
            }
        }
        (void)UkeMapReadPage32(ctlAddr, &newCtl);
        if (tries == 0U) UkeSpiWriteParamDword(L"PrepPin0", newCtl);
        else if (tries == 1U) UkeSpiWriteParamDword(L"PrepPin1", newCtl);
        else if (tries == 2U) UkeSpiWriteParamDword(L"PrepPin2", newCtl);
        else if (tries == 3U) UkeSpiWriteParamDword(L"PrepPin3", newCtl);
    }
    UkeSpiFlushStepFile("4_TLMM_DONE");

    {
        uke_u32 cmdRcgr = 0U, cfgRcgr = 0U;
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, &cmdRcgr);
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 4ULL, &cfgRcgr);
        UkeSpiWriteParamDword(L"ClkCmdRcgr", cmdRcgr);
        UkeSpiWriteParamDword(L"ClkCfgRcgr", cfgRcgr);
        UkeSpiWriteParamDword(L"ClkPllVoteBefore", Ctx->ClkPllVoteBefore);
        UkeSpiWriteParamDword(L"ClkPllVoteAfter", Ctx->ClkPllVoteAfter);
        UkeSpiWriteParamDword(L"ClkDfs0Cfg", Ctx->DfsSlots[0].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs0M", Ctx->DfsSlots[0].MVal);
        UkeSpiWriteParamDword(L"ClkDfs0N", Ctx->DfsSlots[0].NVal);
        UkeSpiWriteParamDword(L"ClkDfs1Cfg", Ctx->DfsSlots[1].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs1M", Ctx->DfsSlots[1].MVal);
        UkeSpiWriteParamDword(L"ClkDfs1N", Ctx->DfsSlots[1].NVal);
        UkeSpiWriteParamDword(L"ClkDfs2Cfg", Ctx->DfsSlots[2].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs3Cfg", Ctx->DfsSlots[3].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs4Cfg", Ctx->DfsSlots[4].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs5Cfg", Ctx->DfsSlots[5].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs6Cfg", Ctx->DfsSlots[6].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs7Cfg", Ctx->DfsSlots[7].CfgRcgr);
        UkeSpiWriteParamDword(L"ClkDfs0RateHz", Ctx->DfsSlots[0].RateHz);
        UkeSpiWriteParamDword(L"ClkDfs1RateHz", Ctx->DfsSlots[1].RateHz);
        UkeSpiWriteParamDword(L"ClkDfs2RateHz", Ctx->DfsSlots[2].RateHz);
    }

    Ctx->ClocksReady = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeSpiCopyFromMdlChain(PMDL Mdl, uke_u8 *Dst, uke_u32 Length)
{
    uke_u32 copied = 0U;
    PMDL cur = Mdl;

    while (cur != NULL && copied < Length) {
        PVOID va = MmGetSystemAddressForMdlSafe(cur, NormalPagePriority | MdlMappingNoExecute);
        uke_u32 chunk = MmGetMdlByteCount(cur);

        if (va == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (chunk > (Length - copied)) {
            chunk = Length - copied;
        }
        if (chunk > 0U) {
            UkeDmaCopyIn(Dst + copied, va, chunk);
            copied += chunk;
        }
        cur = cur->Next;
    }

    return (copied == Length) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

static NTSTATUS UkeSpiCopyToMdlChain(PMDL Mdl, const uke_u8 *Src, uke_u32 Length)
{
    uke_u32 copied = 0U;
    PMDL cur = Mdl;

    while (cur != NULL && copied < Length) {
        PVOID va = MmGetSystemAddressForMdlSafe(cur, NormalPagePriority | MdlMappingNoExecute);
        uke_u32 chunk = MmGetMdlByteCount(cur);

        if (va == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (chunk > (Length - copied)) {
            chunk = Length - copied;
        }
        if (chunk > 0U) {
            UkeDmaCopyOut(va, Src + copied, chunk);
            copied += chunk;
        }
        cur = cur->Next;
    }

    return (copied == Length) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

static VOID UkeSpiFreeDynamicBuffers(PUKE_SPI_DEV_CTX Ctx)
{
    UkeFreeDmaBuf(&Ctx->DynTxDma);
    UkeFreeDmaBuf(&Ctx->DynRxDma);
    if (Ctx->DynTxBuf != NULL) {
        ExFreePoolWithTag(Ctx->DynTxBuf, UKE_SPI_POOL_TAG);
        Ctx->DynTxBuf = NULL;
    }
    if (Ctx->DynRxBuf != NULL) {
        ExFreePoolWithTag(Ctx->DynRxBuf, UKE_SPI_POOL_TAG);
        Ctx->DynRxBuf = NULL;
    }
}

static uke_u8 *UkeSpiTxPtr(PUKE_SPI_DEV_CTX Ctx)
{
    if (Ctx->DynTxDma.Va != NULL) {
        return (uke_u8 *)Ctx->DynTxDma.Va;
    }
    if (Ctx->TxDmaBounce.Va != NULL) {
        return (uke_u8 *)Ctx->TxDmaBounce.Va;
    }
    return (Ctx->DynTxBuf != NULL) ? Ctx->DynTxBuf : Ctx->TxBounce;
}

static uke_u8 *UkeSpiRxPtr(PUKE_SPI_DEV_CTX Ctx)
{
    if (Ctx->DynRxDma.Va != NULL) {
        return (uke_u8 *)Ctx->DynRxDma.Va;
    }
    if (Ctx->RxDmaBounce.Va != NULL) {
        return (uke_u8 *)Ctx->RxDmaBounce.Va;
    }
    return (Ctx->DynRxBuf != NULL) ? Ctx->DynRxBuf : Ctx->RxBounce;
}

static const UKE_DMA_BUF *UkeSpiActiveTxDma(const UKE_SPI_DEV_CTX *Ctx)
{
    return (Ctx->DynTxDma.Va != NULL) ? &Ctx->DynTxDma : &Ctx->TxDmaBounce;
}

static const UKE_DMA_BUF *UkeSpiActiveRxDma(const UKE_SPI_DEV_CTX *Ctx)
{
    return (Ctx->DynRxDma.Va != NULL) ? &Ctx->DynRxDma : &Ctx->RxDmaBounce;
}

static VOID UkeSpiPushTxFifo(PUKE_SPI_DEV_CTX Ctx, const UKE_SPI_SEGMENT *Seg)
{
    const uke_u8 *txBuf = UkeSpiTxPtr(Ctx) + Seg->TxOffset;

    while (Ctx->CurTxPos < Seg->ByteLen) {
        uke_u32 usedWords = UkeRead32(Ctx, UKE_GENI_TX_FIFO_STATUS) & 0x01FFFFFFU;
        uke_u32 word;
        uke_u32 rem;
        uke_u32 step;
        uke_u8 chunk[4];
        uke_u32 i;

        if (usedWords >= Ctx->TxFifoDepth) {
            break;
        }
        rem = Seg->ByteLen - Ctx->CurTxPos;
        step = (rem < 4U) ? rem : 4U;
        for (i = 0U; i < step; ++i) {
            uke_u32 idx = Ctx->CurTxPos + i;
            chunk[i] = (idx < Seg->TxLen) ? txBuf[idx] : 0U;
        }
        word = UkeSpiPackFifoWord(chunk, step);
        UkeWrite32(Ctx, UKE_GENI_TX_FIFO0, word);
        Ctx->CurTxPos += step;
    }

    if (Ctx->CurTxPos >= Seg->ByteLen) {
        UkeWrite32(Ctx, UKE_GENI_TX_WATERMARK, 0U);
    } else {
        UkeWrite32(Ctx, UKE_GENI_TX_WATERMARK, 1U);
    }
}

static VOID UkeSpiDrainRxFifo(PUKE_SPI_DEV_CTX Ctx, const UKE_SPI_SEGMENT *Seg)
{
    uke_u8 *rxBuf = UkeSpiRxPtr(Ctx) + Seg->RxOffset;
    uke_u32 st = UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
    uke_u32 wc = st & 0x01FFFFFFU;
    uke_u32 i;

    for (i = 0U; i < wc; ++i) {
        uke_u32 word = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
        if (Ctx->CurRxPos < Seg->RxLen) {
            uke_u32 want = Seg->RxLen - Ctx->CurRxPos;
            if (want > 4U) {
                want = 4U;
            }
            UkeSpiUnpackFifoWord(word, rxBuf + Ctx->CurRxPos, want);
            Ctx->CurRxPos += want;
        }
    }
}

static BOOLEAN UkeSpiKickSegmentSync(_In_ WDFINTERRUPT Interrupt, _In_ PVOID Context)
{
    PUKE_SPI_DEV_CTX ctx = (PUKE_SPI_DEV_CTX)Context;
    const UKE_SPI_SEGMENT *seg = &ctx->Segments[ctx->CurSegment];
    uke_u32 txCfg0, txCfg1, rxCfg0, rxCfg1;
    uke_u32 clkCfg, transLen, cpol;
    BOOLEAN hasTx = (seg->Mode == UKE_SPI_M_CMD_TX_ONLY || seg->Mode == UKE_SPI_M_CMD_TX_AND_RX);
    BOOLEAN hasRx = (seg->Mode == UKE_SPI_M_CMD_RX_ONLY || seg->Mode == UKE_SPI_M_CMD_TX_AND_RX);

    UNREFERENCED_PARAMETER(Interrupt);

    if (ctx->ActiveRequest == NULL || ctx->Completing) {
        return FALSE;
    }

    ctx->CurTxPos = 0U;
    ctx->CurRxPos = 0U;
    ctx->CurStatus = STATUS_SUCCESS;
    ctx->SegmentFinished = FALSE;

    if (seg->ByteLen == 0U) {
        ctx->SegmentFinished = TRUE;
        WdfInterruptQueueDpcForIsr(Interrupt);
        return TRUE;
    }

    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);

    if (ctx->CurSegment == 0U) {
        UkeSpiCalcPacking(ctx->ActiveParams.DataBitLength, &txCfg0, &txCfg1, &rxCfg0, &rxCfg1);
        UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
        UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, 0U);
        UkeWrite32(ctx, UKE_SPI_TRANS_CFG, UkeRead32(ctx, UKE_SPI_TRANS_CFG) & ~1U);
        UkeWrite32(ctx, UKE_GENI_BYTE_GRANULARITY, (ctx->ActiveParams.DataBitLength >= 16U) ? 1U : 0U);
        UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG0, txCfg0);
        UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG1, txCfg1);
        UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG0, rxCfg0);
        UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG1, rxCfg1);

        UkeWrite32(ctx, UKE_SPI_WORD_LEN, UkeSpiCalcWordLenReg(ctx->ActiveParams.DataBitLength));
        cpol = UkeRead32(ctx, UKE_SPI_CPOL);
        UkeWrite32(ctx, UKE_SPI_CPOL, UkeSpiBuildCpolReg(cpol, ctx->ActiveParams.ClockPolarity));
        UkeWrite32(ctx, UKE_SPI_CPHA, UkeSpiBuildCphaReg(ctx->ActiveParams.ClockPhase));
        UkeWrite32(ctx, UKE_SPI_LOOPBACK, 0U);
        UkeWrite32(ctx, UKE_SPI_DEMUX_SEL, UkeSpiBuildDemuxSel(ctx->ActiveParams.DeviceSelection));
        UkeWrite32(ctx, UKE_SPI_DEMUX_OUTPUT_INV, UkeSpiBuildDemuxInv(ctx->ActiveParams.DeviceSelection, ctx->ActiveParams.CsActiveHigh));
        UkeWrite32(ctx, UKE_SPI_DELAY_COUNTERS, 0U);

        {
            uke_u32 dfsIdx = 0U;
            uke_u32 clkDiv = 1U;
            uke_u32 coreHz = UKE_SM7675_XO_HZ;

            UkeSpiResolveClockSelection(ctx, ctx->ActiveParams.ConnectionSpeed, &dfsIdx, &clkDiv, &coreHz);
            ctx->ActiveDfsSlot = dfsIdx;
            ctx->ActiveCoreHz = coreHz;
            ctx->RtDfsSlot = dfsIdx;
            ctx->RtDfsCoreHz = coreHz;
            clkCfg = (clkDiv << 4) | 1U;
            UkeWrite32(ctx, UKE_GENI_CLK_SEL, dfsIdx & UKE_GENI_CLK_SEL_MASK);
            UkeWrite32(ctx, UKE_GENI_SER_M_CLK_CFG, clkCfg);
        }
    }

    transLen = UkeSpiBytesToTransLen(seg->ByteLen, ctx->ActiveParams.DataBitLength);
    UkeWrite32(ctx, UKE_SPI_TX_TRANS_LEN, hasTx ? transLen : 0U);
    UkeWrite32(ctx, UKE_SPI_RX_TRANS_LEN, hasRx ? transLen : 0U);
    UkeWrite32(ctx, UKE_GENI_RX_WATERMARK, 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, UKE_SPI_M_IRQ_ENABLE_ALL | UKE_GENI_INIT_M_IRQ_EN);
    {
        uke_u32 mCmd0 = UkeSpiBuildMCmd0(seg->Mode, seg->Fragmentation);
        ctx->LastMCmd0 = mCmd0;
        ctx->LastSerClk = UkeRead32(ctx, UKE_GENI_SER_M_CLK_CFG);
        ctx->KickCount++;
        UkeWrite32(ctx, UKE_GENI_M_CMD0, mCmd0);
        KeMemoryBarrier();
        UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, hasTx ? 1U : 0U);
        KeMemoryBarrier();
        ctx->LastKickMStat = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
        ctx->LastKickGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
        ctx->LastKickGeniIos = UkeRead32(ctx, UKE_GENI_IOS);
        ctx->LastKickTxStat = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS);
    }
    return TRUE;
}

static BOOLEAN UkeSpiCancelSync(_In_ WDFINTERRUPT Interrupt, _In_ PVOID Context)
{
    PUKE_SPI_DEV_CTX ctx = (PUKE_SPI_DEV_CTX)Context;
    uke_u32 t;
    UNREFERENCED_PARAMETER(Interrupt);

    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
    if ((UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
        UkeWrite32(ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        for (t = 0U; t < 20U; ++t) {
            if ((UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                break;
            }
            KeStallExecutionProcessor(10U);
        }
        if ((UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
            UkeWrite32(ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            for (t = 0U; t < 20U; ++t) {
                if ((UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                    break;
                }
                KeStallExecutionProcessor(10U);
            }
        }
    }
    UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    return TRUE;
}

static VOID UkeSpiFinishRequest(
    PUKE_SPI_DEV_CTX Ctx,
    SPBREQUEST Req,
    uke_u32 SegCount,
    const UKE_SPI_SEGMENT *Segs,
    NTSTATUS FinalStatus
)
{
    uke_u32 totalBytes = 0U;
    uke_u32 i;

    if (NT_SUCCESS(FinalStatus)) {
        for (i = 0U; i < SegCount; ++i) {
            const UKE_SPI_SEGMENT *seg = &Segs[i];
            if (seg->RxMdl != NULL && seg->RxLen > 0U) {
                NTSTATUS copySt = UkeSpiCopyToMdlChain(seg->RxMdl, UkeSpiRxPtr(Ctx) + seg->RxOffset, seg->RxLen);
                if (!NT_SUCCESS(copySt)) {
                    FinalStatus = copySt;
                    break;
                }
            }
            totalBytes += (seg->RxLen > 0U) ? seg->RxLen : seg->TxLen;
        }
    }

    UkeSpiFreeDynamicBuffers(Ctx);

    if (NT_SUCCESS(FinalStatus)) {
        WdfRequestSetInformation((WDFREQUEST)Req, totalBytes);
    }
    Ctx->LastFinalStatus = (ULONG)FinalStatus;
    UkeSpiTraceStep(Ctx, 50U, FinalStatus);
    if (Ctx->RtTraceCount < 0xFFFFFFFFUL) {
        Ctx->RtTraceCount++;
    }
    if (Ctx->TelemetryWorkItem != NULL) {
        ULONGLONG now100ns = KeQueryInterruptTime();
        if (!NT_SUCCESS(FinalStatus) ||
            Ctx->RtTraceCount <= 4U ||
            (now100ns - Ctx->LastTelemetryTime) >= UKE_SPI_TELEMETRY_INTERVAL_100NS) {
            Ctx->LastTelemetryTime = now100ns;
            WdfWorkItemEnqueue(Ctx->TelemetryWorkItem);
        }
    }
    SpbRequestComplete(Req, FinalStatus);
}

static VOID UkeSpiCompleteRequest(PUKE_SPI_DEV_CTX Ctx, uke_u32 ExpectedSeq, NTSTATUS FinalStatus)
{
    SPBREQUEST req = NULL;

    WdfSpinLockAcquire(Ctx->ReqLock);
    if (Ctx->ActiveRequest != NULL && Ctx->ActiveSeq == ExpectedSeq) {
        req = Ctx->ActiveRequest;
        Ctx->ActiveRequest = NULL;
        Ctx->Completing = FALSE;
        Ctx->Generation++;
    }
    WdfSpinLockRelease(Ctx->ReqLock);

    if (req == NULL) {
        return;
    }

    WdfTimerStop(Ctx->WatchdogTimer, FALSE);
    UkeSpiFinishRequest(Ctx, req, Ctx->NumSegments, Ctx->Segments, FinalStatus);
}

static VOID UkeSpiSetOpenKeyDword(_In_ HANDLE ParamsKey, _In_ PCWSTR ValueName, _In_ ULONG Value)
{
    UNICODE_STRING uValName;
    RtlInitUnicodeString(&uValName, ValueName);
    (void)ZwSetValueKey(ParamsKey, &uValName, 0, REG_DWORD, &Value, (ULONG)sizeof(Value));
}

static VOID EvtTelemetryWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(WdfWorkItemGetParentObject(WorkItem));
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    NTSTATUS status;

    if (ctx == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeSpiSvcPath.Length == 0 || g_UkeSpiSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeSpiSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    status = ZwOpenKey(&svcKey, KEY_CREATE_SUB_KEY | KEY_SET_VALUE, &oaSvc);
    if (!NT_SUCCESS(status)) {
        return;
    }

    RtlInitUnicodeString(&paramsSubkey, L"Parameters");
    InitializeObjectAttributes(&oaParams, &paramsSubkey, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, svcKey, NULL);
    status = ZwCreateKey(&paramsKey, KEY_SET_VALUE, &oaParams, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    if (NT_SUCCESS(status)) {
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgKickCount", ctx->KickCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrTotal", ctx->IsrTotal);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrFalseCount", ctx->IsrFalseCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgDpcCount", ctx->DpcCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoCount", ctx->TmoCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgLastMCmd0", ctx->LastMCmd0);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgLastSerClk", ctx->LastSerClk);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgKickMStat", ctx->LastKickMStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgKickGeniStat", ctx->LastKickGeniStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgKickGeniIos", ctx->LastKickGeniIos);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgKickTxStat", ctx->LastKickTxStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrRawM", ctx->LastIsrRawM);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrEnM", ctx->LastIsrEnM);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrRawS", ctx->LastIsrRawS);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrDmaTx", ctx->LastIsrDmaTx);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrDmaRx", ctx->LastIsrDmaRx);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgIsrGeniStat", ctx->LastIsrGeniStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoMStat", ctx->LastTmoMStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoSStat", ctx->LastTmoSStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoGeniStat", ctx->LastTmoGeniStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoGeniIos", ctx->LastTmoGeniIos);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoSeIrqEn", ctx->LastTmoSeIrqEn);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoDmaMode", ctx->LastTmoDmaMode);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoTxStat", ctx->LastTmoTxStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoRxStat", ctx->LastTmoRxStat);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgTmoMCmdCtrl", ctx->LastTmoMCmdCtrl);
        UkeSpiSetOpenKeyDword(paramsKey, L"DbgLastFinalStatus", ctx->LastFinalStatus);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtStep", ctx->RtStep);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtTraceCount", ctx->RtTraceCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtIrql", ctx->RtIrql);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtForceFd", ctx->RtForceFd);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtXferCount", ctx->RtXferCount);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtDfsSlot", ctx->RtDfsSlot);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtDfsCoreHz", ctx->RtDfsCoreHz);
        UkeSpiSetOpenKeyDword(paramsKey, L"SpiRtLastStatus", ctx->RtLastStatus);

        if (ctx->UseSeDma) {
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaXferCount", ctx->SeDmaXferCount);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaErrCount", ctx->SeDmaErrCount);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaTmoCount", ctx->SeDmaTmoCount);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastStatus", ctx->SeDmaLastStatus);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastTxIn", ctx->SeDmaLastTxIn);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastRxIn", ctx->SeDmaLastRxIn);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastDmaTxStat", ctx->SeDmaLastDmaTxStat);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastDmaRxStat", ctx->SeDmaLastDmaRxStat);
            UkeSpiSetOpenKeyDword(paramsKey, L"SpiSeDmaLastMStat", ctx->SeDmaLastMStat);
        }
        ZwClose(paramsKey);
    }
    ZwClose(svcKey);
}

static BOOLEAN EvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(WdfInterruptGetDevice(Interrupt));
    uke_u32 rawM;
    uke_u32 status;
    uke_u32 enabled;
    uke_u32 rawS;
    uke_u32 dmaTx;
    uke_u32 dmaRx;

    UNREFERENCED_PARAMETER(MessageID);

    if (ctx->SeBase == NULL || !ctx->ClocksReady || !ctx->EngineUsable) {
        return FALSE;
    }
    if (ctx->UseSeDma) {
        if (UkeRead32(ctx, UKE_GENI_SE_IRQ_EN) != 0U) {
            UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0U);
            return TRUE;
        }
        return FALSE;
    }

    ctx->IsrTotal++;
    rawM = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
    enabled = UkeRead32(ctx, UKE_GENI_M_IRQ_EN);
    rawS = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
    dmaTx = UkeRead32(ctx, UKE_SE_DMA_TX_IRQ_STAT);
    dmaRx = UkeRead32(ctx, UKE_SE_DMA_RX_IRQ_STAT);

    ctx->LastIsrRawM = rawM;
    ctx->LastIsrEnM = enabled;
    ctx->LastIsrRawS = rawS;
    ctx->LastIsrDmaTx = dmaTx;
    ctx->LastIsrDmaRx = dmaRx;
    ctx->LastIsrGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);

    if (rawS != 0U) {
        UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, rawS);
    }
    if (dmaTx != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, dmaTx);
    }
    if (dmaRx != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, dmaRx);
    }

    status = rawM & enabled;
    if (status == 0U && rawS == 0U && dmaTx == 0U && dmaRx == 0U) {
        ctx->IsrFalseCount++;
        return FALSE;
    }

    if (status != 0U) {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, status);
    }

    if (ctx->ActiveRequest != NULL && !ctx->Completing && ctx->CurSegment < ctx->NumSegments) {
        const UKE_SPI_SEGMENT *seg = &ctx->Segments[ctx->CurSegment];

        if ((status & UKE_SPI_M_IRQ_ERROR_MASK) != 0U) {
            ctx->CurStatus = STATUS_IO_DEVICE_ERROR;
            ctx->SegmentFinished = TRUE;
            UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
            WdfInterruptQueueDpcForIsr(Interrupt);
            return TRUE;
        }

        if ((status & (UKE_M_IRQ_RX_FIFO_WM | UKE_M_IRQ_RX_FIFO_LAST | UKE_M_IRQ_CMD_DONE)) != 0U &&
            (seg->Mode == UKE_SPI_M_CMD_RX_ONLY || seg->Mode == UKE_SPI_M_CMD_TX_AND_RX)) {
            UkeSpiDrainRxFifo(ctx, seg);
        }

        if ((status & UKE_M_IRQ_TX_FIFO_WM) != 0U &&
            (seg->Mode == UKE_SPI_M_CMD_TX_ONLY || seg->Mode == UKE_SPI_M_CMD_TX_AND_RX)) {
            UkeSpiPushTxFifo(ctx, seg);
        }

        if ((status & UKE_M_IRQ_CMD_DONE) != 0U) {
            ctx->CurStatus = STATUS_SUCCESS;
            ctx->SegmentFinished = TRUE;
            UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
            WdfInterruptQueueDpcForIsr(Interrupt);
        }
    } else if (status != 0U) {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
    }

    return TRUE;
}

static VOID EvtInterruptDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(WdfInterruptGetDevice(Interrupt));
    NTSTATUS segSt = STATUS_SUCCESS;
    uke_u32 seq = 0U;
    uke_u32 nextDelayUs = 0U;
    BOOLEAN advanceNext = FALSE;
    BOOLEAN finishReq = FALSE;

    UNREFERENCED_PARAMETER(AssociatedObject);

    WdfSpinLockAcquire(ctx->ReqLock);
    ctx->DpcCount++;
    if (ctx->ActiveRequest != NULL && !ctx->Completing && ctx->SegmentFinished) {
        seq = ctx->ActiveSeq;
        segSt = ctx->CurStatus;
        if (!NT_SUCCESS(segSt)) {
            ctx->Completing = TRUE;
            finishReq = TRUE;
        } else if ((ctx->CurSegment + 1U) < ctx->NumSegments) {
            ctx->CurSegment++;
            ctx->SegmentFinished = FALSE;
            nextDelayUs = ctx->Segments[ctx->CurSegment].DelayInUs;
            advanceNext = TRUE;
        } else {
            ctx->Completing = TRUE;
            finishReq = TRUE;
        }
    }
    WdfSpinLockRelease(ctx->ReqLock);

    if (finishReq) {
        if (!NT_SUCCESS(segSt)) {
            WdfInterruptSynchronize(ctx->Interrupt, UkeSpiCancelSync, ctx);
        }
        UkeSpiCompleteRequest(ctx, seq, segSt);
        return;
    }

    if (advanceNext) {
        if (nextDelayUs > 0U) {
            uke_u32 d = (nextDelayUs > 500U) ? 500U : nextDelayUs;
            KeStallExecutionProcessor(d);
        }
        WdfTimerStart(ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(UKE_SPI_TIMEOUT_MS));
        if (!WdfInterruptSynchronize(ctx->Interrupt, UkeSpiKickSegmentSync, ctx)) {
            UkeSpiCompleteRequest(ctx, seq, STATUS_UNSUCCESSFUL);
        }
    }
}

static VOID EvtWatchdogTimer(_In_ WDFTIMER Timer)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(WdfTimerGetParentObject(Timer));
    uke_u32 seq = 0U;
    BOOLEAN shouldTimeout = FALSE;

    WdfSpinLockAcquire(ctx->ReqLock);
    if (ctx->ActiveRequest != NULL && !ctx->Completing) {
        ctx->Completing = TRUE;
        seq = ctx->ActiveSeq;
        ctx->TmoCount++;
        shouldTimeout = TRUE;
    }
    WdfSpinLockRelease(ctx->ReqLock);

    if (shouldTimeout) {
        if (ctx->SeBase != NULL && ctx->ClocksReady) {
            ctx->LastTmoMStat = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
            ctx->LastTmoSStat = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
            ctx->LastTmoGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
            ctx->LastTmoGeniIos = UkeRead32(ctx, UKE_GENI_IOS);
            ctx->LastTmoSeIrqEn = UkeRead32(ctx, UKE_GENI_SE_IRQ_EN);
            ctx->LastTmoDmaMode = UkeRead32(ctx, UKE_GENI_DMA_MODE_EN);
            ctx->LastTmoTxStat = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS);
            ctx->LastTmoRxStat = UkeRead32(ctx, UKE_GENI_RX_FIFO_STATUS);
            ctx->LastTmoMCmdCtrl = UkeRead32(ctx, UKE_GENI_M_CMD_CTRL_REG);
        }
        WdfInterruptSynchronize(ctx->Interrupt, UkeSpiCancelSync, ctx);
        UkeSpiCompleteRequest(ctx, seq, STATUS_IO_TIMEOUT);
    }
}

static NTSTATUS UkeSpiAllocateBounceIfNeeded(
    PUKE_SPI_DEV_CTX Ctx,
    uke_u32 NeedTxBytes,
    uke_u32 NeedRxBytes
)
{
    NTSTATUS status;

    UkeSpiFreeDynamicBuffers(Ctx);
    if (NeedTxBytes > Ctx->BounceCapacity) {
        if (Ctx->UseSeDma || Ctx->UseGpiDma) {
            status = UkeAllocDmaBuf(&Ctx->DynTxDma, NeedTxBytes);
            if (!NT_SUCCESS(status)) {
                return status;
            }
        } else {
            Ctx->DynTxBuf = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NeedTxBytes, UKE_SPI_POOL_TAG);
            if (Ctx->DynTxBuf == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }
    }
    if (NeedRxBytes > Ctx->BounceCapacity) {
        if (Ctx->UseSeDma || Ctx->UseGpiDma) {
            status = UkeAllocDmaBuf(&Ctx->DynRxDma, NeedRxBytes);
            if (!NT_SUCCESS(status)) {
                UkeSpiFreeDynamicBuffers(Ctx);
                return status;
            }
        } else {
            Ctx->DynRxBuf = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, NeedRxBytes, UKE_SPI_POOL_TAG);
            if (Ctx->DynRxBuf == NULL) {
                UkeSpiFreeDynamicBuffers(Ctx);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
        }
    }
    return STATUS_SUCCESS;
}

static VOID UkeSpiExecuteSeDmaTransfer(
    PUKE_SPI_DEV_CTX Ctx,
    SPBTARGET Target,
    SPBREQUEST Request,
    uke_u32 SegCount,
    const UKE_SPI_SEGMENT *Segs
)
{
    const UKE_SPI_TARGET_PARAMS params = UkeSpiGetTargetCtx(Target)->Params;
    const UKE_DMA_BUF *txDma = UkeSpiActiveTxDma(Ctx);
    const UKE_DMA_BUF *rxDma = UkeSpiActiveRxDma(Ctx);
    NTSTATUS status = STATUS_SUCCESS;
    uke_u32 i;

    for (i = 0U; i < SegCount; ++i) {
        status = UkeSpiSeDmaRunSegment(Ctx, &params, &Segs[i], txDma, rxDma, FALSE);
        if (!NT_SUCCESS(status)) {
            break;
        }
    }

    UkeSpiFinishRequest(Ctx, Request, SegCount, Segs, status);
}

static NTSTATUS UkeSpiSubmitSegments(
    PUKE_SPI_DEV_CTX Ctx,
    SPBTARGET Target,
    SPBREQUEST Request,
    uke_u32 SegCount,
    const UKE_SPI_SEGMENT *Segs
)
{
    uke_u32 i;
    uke_u32 seq;

    WdfSpinLockAcquire(Ctx->ReqLock);
    if (Ctx->ActiveRequest != NULL) {
        WdfSpinLockRelease(Ctx->ReqLock);
        UkeSpiFreeDynamicBuffers(Ctx);
        return STATUS_DEVICE_BUSY;
    }
    Ctx->ActiveRequest = Request;
    Ctx->ActiveParams = UkeSpiGetTargetCtx(Target)->Params;
    Ctx->NumSegments = SegCount;
    Ctx->CurSegment = 0U;
    Ctx->SegmentFinished = FALSE;
    Ctx->Completing = FALSE;
    Ctx->TotalTransferred = 0U;
    seq = ++Ctx->Generation;
    Ctx->ActiveSeq = seq;
    for (i = 0U; i < SegCount; ++i) {
        Ctx->Segments[i] = Segs[i];
    }
    WdfSpinLockRelease(Ctx->ReqLock);

    if (Segs[0].DelayInUs > 0U) {
        KeStallExecutionProcessor((Segs[0].DelayInUs > 500U) ? 500U : Segs[0].DelayInUs);
    }

    WdfTimerStart(Ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(UKE_SPI_TIMEOUT_MS));
    if (!WdfInterruptSynchronize(Ctx->Interrupt, UkeSpiKickSegmentSync, Ctx)) {
        UkeSpiCompleteRequest(Ctx, seq, STATUS_UNSUCCESSFUL);
        return STATUS_UNSUCCESSFUL;
    }

    return STATUS_PENDING;
}

static VOID UkeSpiProcessTransferListImpl(
    _In_ WDFDEVICE Controller,
    _In_ SPBTARGET Target,
    _In_ SPBREQUEST Request,
    _In_ ULONG TransferCount,
    _In_ BOOLEAN ForceFullDuplex
)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Controller);
    UKE_SPI_SEGMENT segs[UKE_SPI_MAX_SEGMENTS];
    uke_u32 totalTx = 0U;
    uke_u32 totalRx = 0U;
    NTSTATUS st;
    ULONG i;

    RtlZeroMemory(segs, sizeof(segs));
    ctx->RtIrql = (ULONG)KeGetCurrentIrql();
    ctx->RtForceFd = ForceFullDuplex ? 1U : 0U;
    ctx->RtXferCount = TransferCount;
    if (UkeSpiShouldPersistTrace(ctx, STATUS_SUCCESS)) {
        UkeSpiWriteParamDword(L"SpiRtIrql", ctx->RtIrql);
        UkeSpiWriteParamDword(L"SpiRtForceFd", ctx->RtForceFd);
        UkeSpiWriteParamDword(L"SpiRtXferCount", ctx->RtXferCount);
        UkeSpiWriteParamDword(L"SpiRtTraceCount", ctx->RtTraceCount);
    }
    UkeSpiTraceStep(ctx, 10U, STATUS_SUCCESS);

    if (!ctx->EngineUsable || !ctx->ClocksReady || ctx->SeBase == NULL) {
        UkeSpiTraceStep(ctx, 11U, STATUS_DEVICE_NOT_READY);
        SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }

    if (TransferCount == 0U || TransferCount > UKE_SPI_MAX_SEGMENTS) {
        UkeSpiTraceStep(ctx, 12U, STATUS_INVALID_PARAMETER);
        SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    if (ForceFullDuplex) {
        SPB_TRANSFER_DESCRIPTOR txDesc, rxDesc;
        PMDL txMdl = NULL, rxMdl = NULL;
        uke_u32 byteLen;

        if (TransferCount != 2U) {
            UkeSpiTraceStep(ctx, 13U, STATUS_INVALID_PARAMETER);
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        SPB_TRANSFER_DESCRIPTOR_INIT(&txDesc);
        SPB_TRANSFER_DESCRIPTOR_INIT(&rxDesc);
        SpbRequestGetTransferParameters(Request, 0U, &txDesc, &txMdl);
        SpbRequestGetTransferParameters(Request, 1U, &rxDesc, &rxMdl);
        if (txDesc.Direction != SpbTransferDirectionToDevice ||
            rxDesc.Direction != SpbTransferDirectionFromDevice ||
            txDesc.TransferLength > 0x100000ULL || rxDesc.TransferLength > 0x100000ULL) {
            UkeSpiTraceStep(ctx, 14U, STATUS_INVALID_PARAMETER);
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        byteLen = ((uke_u32)txDesc.TransferLength > (uke_u32)rxDesc.TransferLength)
                  ? (uke_u32)txDesc.TransferLength
                  : (uke_u32)rxDesc.TransferLength;
        if (byteLen == 0U) {
            UkeSpiTraceStep(ctx, 50U, STATUS_SUCCESS);
            WdfRequestSetInformation((WDFREQUEST)Request, 0U);
            SpbRequestComplete(Request, STATUS_SUCCESS);
            return;
        }
        st = UkeSpiAllocateBounceIfNeeded(ctx, byteLen, byteLen);
        if (!NT_SUCCESS(st)) {
            UkeSpiTraceStep(ctx, 15U, st);
            SpbRequestComplete(Request, st);
            return;
        }
        if (txDesc.TransferLength > 0U && txMdl != NULL) {
            st = UkeSpiCopyFromMdlChain(txMdl, UkeSpiTxPtr(ctx), (uke_u32)txDesc.TransferLength);
            if (!NT_SUCCESS(st)) {
                UkeSpiTraceStep(ctx, 16U, st);
                UkeSpiFreeDynamicBuffers(ctx);
                SpbRequestComplete(Request, st);
                return;
            }
        }
        if ((uke_u32)txDesc.TransferLength < byteLen) {
            UkeDmaFill(UkeSpiTxPtr(ctx) + (uke_u32)txDesc.TransferLength, byteLen - (uke_u32)txDesc.TransferLength, 0U);
        }
        segs[0].Mode = UKE_SPI_M_CMD_TX_AND_RX;
        segs[0].Fragmentation = 0U;
        segs[0].ByteLen = byteLen;
        segs[0].DelayInUs = txDesc.DelayInUs;
        segs[0].TxOffset = 0U;
        segs[0].TxLen = (uke_u32)txDesc.TransferLength;
        segs[0].RxOffset = 0U;
        segs[0].RxLen = (uke_u32)rxDesc.TransferLength;
        segs[0].RxMdl = rxMdl;

        UkeSpiTraceStep(ctx, 20U, STATUS_SUCCESS);
        if (ctx->UseSeDma) {
            UkeSpiExecuteSeDmaTransfer(ctx, Target, Request, 1U, segs);
        } else {
            st = UkeSpiSubmitSegments(ctx, Target, Request, 1U, segs);
            if (st != STATUS_PENDING && st != STATUS_UNSUCCESSFUL) {
                SpbRequestComplete(Request, st);
            }
        }
        return;
    }

    for (i = 0U; i < TransferCount; ++i) {
        SPB_TRANSFER_DESCRIPTOR desc;
        PMDL mdl = NULL;
        uke_u32 len;

        SPB_TRANSFER_DESCRIPTOR_INIT(&desc);
        SpbRequestGetTransferParameters(Request, i, &desc, &mdl);
        if (desc.TransferLength > 0x100000ULL) {
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        len = (uke_u32)desc.TransferLength;
        segs[i].ByteLen = len;
        segs[i].DelayInUs = desc.DelayInUs;
        segs[i].Fragmentation = (i + 1U < TransferCount) ? 1U : 0U;
        if (desc.Direction == SpbTransferDirectionToDevice) {
            segs[i].Mode = UKE_SPI_M_CMD_TX_ONLY;
            segs[i].TxOffset = totalTx;
            segs[i].TxLen = len;
            totalTx += len;
        } else if (desc.Direction == SpbTransferDirectionFromDevice) {
            segs[i].Mode = UKE_SPI_M_CMD_RX_ONLY;
            segs[i].RxOffset = totalRx;
            segs[i].RxLen = len;
            segs[i].RxMdl = mdl;
            totalRx += len;
        } else {
            UkeSpiTraceStep(ctx, 17U, STATUS_INVALID_PARAMETER);
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
    }

    st = UkeSpiAllocateBounceIfNeeded(ctx, totalTx, totalRx);
    if (!NT_SUCCESS(st)) {
        UkeSpiTraceStep(ctx, 18U, st);
        SpbRequestComplete(Request, st);
        return;
    }

    for (i = 0U; i < TransferCount; ++i) {
        if (segs[i].Mode == UKE_SPI_M_CMD_TX_ONLY && segs[i].TxLen > 0U) {
            SPB_TRANSFER_DESCRIPTOR desc;
            PMDL mdl = NULL;
            SPB_TRANSFER_DESCRIPTOR_INIT(&desc);
            SpbRequestGetTransferParameters(Request, i, &desc, &mdl);
            if (mdl == NULL) {
                UkeSpiTraceStep(ctx, 19U, STATUS_INVALID_PARAMETER);
                UkeSpiFreeDynamicBuffers(ctx);
                SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
                return;
            }
            st = UkeSpiCopyFromMdlChain(mdl, UkeSpiTxPtr(ctx) + segs[i].TxOffset, segs[i].TxLen);
            if (!NT_SUCCESS(st)) {
                UkeSpiTraceStep(ctx, 19U, st);
                UkeSpiFreeDynamicBuffers(ctx);
                SpbRequestComplete(Request, st);
                return;
            }
        }
    }

    UkeSpiTraceStep(ctx, 20U, STATUS_SUCCESS);
    if (ctx->UseSeDma) {
        UkeSpiExecuteSeDmaTransfer(ctx, Target, Request, (uke_u32)TransferCount, segs);
    } else {
        st = UkeSpiSubmitSegments(ctx, Target, Request, (uke_u32)TransferCount, segs);
        if (st != STATUS_PENDING && st != STATUS_UNSUCCESSFUL) {
            SpbRequestComplete(Request, st);
        }
    }
}

static VOID UkeSpiProcessTransferList(
    _In_ WDFDEVICE Controller,
    _In_ SPBTARGET Target,
    _In_ SPBREQUEST Request,
    _In_ ULONG TransferCount,
    _In_ BOOLEAN ForceFullDuplex
)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Controller);
    if (ctx == NULL || InterlockedCompareExchange(&ctx->InD0, 0, 0) == 0 ||
        !ExAcquireRundownProtection(&ctx->IoRundown)) {
        SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    UkeSpiProcessTransferListImpl(Controller, Target, Request, TransferCount, ForceFullDuplex);
    ExReleaseRundownProtection(&ctx->IoRundown);
}

static NTSTATUS EvtSpbTargetConnect(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target)
{
    SPB_CONNECTION_PARAMETERS conn;
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER rhProps;
    PPNP_SERIAL_BUS_DESCRIPTOR rawDesc;
    PUKE_SPI_TARGET_CTX tCtx = UkeSpiGetTargetCtx(Target);
    ULONG rhLen;

    UNREFERENCED_PARAMETER(Controller);

    UkeSpiWriteParamDword(L"TargetConnectCount", (ULONG)(++g_UkeSpiTargetConnectCount));
    UkeSpiWriteParamDword(L"TargetConnectStep", 1U);

    SPB_CONNECTION_PARAMETERS_INIT(&conn);
    SpbTargetGetConnectionParameters(Target, &conn);
    if (conn.ConnectionParameters == NULL) {
        return UkeSpiFailTargetConnect(2U);
    }

    rhProps = (PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER)conn.ConnectionParameters;
    rhLen = rhProps->PropertiesLength;
    UkeSpiWriteParamDword(L"TargetRhVersion", rhProps->Version);
    UkeSpiWriteParamDword(L"TargetRhPropLen", rhLen);
    if (rhLen < (ULONG)sizeof(PNP_SERIAL_BUS_DESCRIPTOR) || rhLen > 0x10000U) {
        return UkeSpiFailTargetConnect(3U);
    }

    rawDesc = (PPNP_SERIAL_BUS_DESCRIPTOR)&rhProps->ConnectionProperties[0];
    UkeSpiWriteParamDword(L"TargetDescTag", (ULONG)rawDesc->Tag);
    UkeSpiWriteParamDword(L"TargetDescBusType", (ULONG)rawDesc->SerialBusType);
    UkeSpiWriteParamDword(L"TargetDescLen", (ULONG)rawDesc->Length);

    if (!UkeSpiParseRhConnectionProperties((const uke_u8 *)rhProps, (uke_u32)(8U + rhLen), &tCtx->Params)) {
        return UkeSpiFailTargetConnect(4U);
    }

    UkeSpiWriteParamDword(L"TargetSpeedHz", tCtx->Params.ConnectionSpeed);
    UkeSpiWriteParamDword(L"TargetCs", (ULONG)tCtx->Params.DeviceSelection);
    UkeSpiWriteParamDword(L"TargetBitsPerWord", (ULONG)tCtx->Params.DataBitLength);
    UkeSpiWriteParamDword(L"TargetConnectStep", 5U);
    UkeSpiWriteParamDword(L"TargetConnectStatus", (ULONG)STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static VOID EvtSpbTargetDisconnect(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target)
{
    UNREFERENCED_PARAMETER(Controller);
    UNREFERENCED_PARAMETER(Target);
}

static VOID EvtSpbControllerLock(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST LockRequest)
{
    UNREFERENCED_PARAMETER(Controller);
    UNREFERENCED_PARAMETER(Target);
    SpbRequestComplete(LockRequest, STATUS_SUCCESS);
}

static VOID EvtSpbControllerUnlock(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST UnlockRequest)
{
    UNREFERENCED_PARAMETER(Controller);
    UNREFERENCED_PARAMETER(Target);
    SpbRequestComplete(UnlockRequest, STATUS_SUCCESS);
}

static VOID EvtSpbIoRead(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST Request, _In_ size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    UkeSpiProcessTransferList(Controller, Target, Request, 1U, FALSE);
}

static VOID EvtSpbIoWrite(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST Request, _In_ size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    UkeSpiProcessTransferList(Controller, Target, Request, 1U, FALSE);
}

static VOID EvtSpbIoSequence(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST Request, _In_ ULONG TransferCount)
{
    UkeSpiProcessTransferList(Controller, Target, Request, TransferCount, FALSE);
}

static VOID EvtSpbIoInCallerContext(_In_ WDFDEVICE Device, _In_ WDFREQUEST Request)
{
    WDF_REQUEST_PARAMETERS params;
    NTSTATUS status;

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);
    if (params.Type == WdfRequestTypeDeviceControl &&
        params.Parameters.DeviceIoControl.IoControlCode == IOCTL_SPB_FULL_DUPLEX) {
        status = SpbRequestCaptureIoOtherTransferList((SPBREQUEST)Request);
        if (!NT_SUCCESS(status)) {
            WdfRequestComplete(Request, status);
            return;
        }
    }

    status = WdfDeviceEnqueueRequest(Device, Request);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
    }
}

static VOID EvtSpbControllerIoOther(
    _In_ WDFDEVICE Controller,
    _In_ SPBTARGET Target,
    _In_ SPBREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    SPB_REQUEST_PARAMETERS params;

    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    if (IoControlCode != IOCTL_SPB_FULL_DUPLEX) {
        SpbRequestComplete(Request, STATUS_NOT_SUPPORTED);
        return;
    }

    SPB_REQUEST_PARAMETERS_INIT(&params);
    SpbRequestGetParameters(Request, &params);
    UkeSpiProcessTransferList(Controller, Target, Request, params.SequenceTransferCount, TRUE);
}

static BOOLEAN UkeSpiMaskIrqsSynced(_In_opt_ WDFINTERRUPT Interrupt, _In_ WDFCONTEXT Context)
{
    PUKE_SPI_DEV_CTX ctx = (PUKE_SPI_DEV_CTX)Context;
    UNREFERENCED_PARAMETER(Interrupt);
    if (ctx != NULL && ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
        UkeWrite32(ctx, UKE_GENI_GSI_EVENT_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0U);
    }
    return TRUE;
}

static NTSTATUS EvtInterruptDisable(_In_ WDFINTERRUPT Interrupt, _In_ WDFDEVICE AssociatedDevice)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(AssociatedDevice);
    (void)UkeSpiMaskIrqsSynced(Interrupt, ctx);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Device);
    ULONG i, count = WdfCmResourceListGetCount(ResourcesTranslated);
    BOOLEAN foundMem = FALSE;
    BOOLEAN foundInt = FALSE;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    ctx->EngineUsable = FALSE;
    ctx->UseSeDma = FALSE;
    ctx->UseGpiDma = FALSE;
    ctx->GsiReady = FALSE;
    ctx->GsiGpii = UKE_GSI_INVALID_GPII;
    UkeSpiFlushStepFile("0_PREP_ENTER");

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory &&
            desc->u.Memory.Start.QuadPart == (LONGLONG)UKE_GSI_PHYS_BASE) {
            /* Do not map GSI/GPI MMIO: SM7675 SPI4 uses GENI SE_DMA + apps_smmu SID 0xA3 bypass */
            continue;
        } else if (desc->Type == CmResourceTypeMemory && !foundMem && desc->u.Memory.Length >= UKE_GENI_SE_SPAN) {
            ctx->SePhysBase = desc->u.Memory.Start;
            ctx->SeSpan = (desc->u.Memory.Length > UKE_GENI_SE_HLOS_MAP_SPAN)
                          ? UKE_GENI_SE_HLOS_MAP_SPAN
                          : desc->u.Memory.Length;
            ctx->SeBase = (volatile ULONG *)MmMapIoSpaceEx(ctx->SePhysBase, ctx->SeSpan, PAGE_READWRITE | PAGE_NOCACHE);
            if (ctx->SeBase == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            foundMem = TRUE;
        } else if (desc->Type == CmResourceTypeInterrupt && !foundInt && ctx->Interrupt == NULL) {
            WDF_INTERRUPT_CONFIG irqCfg;
            WDF_INTERRUPT_CONFIG_INIT(&irqCfg, EvtInterruptIsr, EvtInterruptDpc);
            irqCfg.EvtInterruptDisable = EvtInterruptDisable;
            irqCfg.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
            irqCfg.InterruptTranslated = desc;
            status = WdfInterruptCreate(Device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            foundInt = TRUE;
        }
    }

    if (!foundMem || !foundInt) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    status = UkeArbClientConnectWithRetry(&ctx->Arb, &GUID_UKE_ARB_CLIENT_SPI, "uke-qup-spi", 5000U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = UkeSpiEnableClocksAndPins(ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        PHYSICAL_ADDRESS wrapPa;
        volatile ULONG *wrapBase;
        uke_u32 qupHwVer = 0U;
        uke_u32 fwRev;

        wrapPa.QuadPart = (LONGLONG)UKE_QUP_WRAP0_BASE;
        wrapBase = (volatile ULONG *)MmMapIoSpaceEx(wrapPa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
        if (wrapBase != NULL) {
            qupHwVer = wrapBase[UKE_QUP_WRAP_HW_VER_REG / 4U];
            MmUnmapIoSpace((PVOID)wrapBase, 0x1000U);
        }

        fwRev = UkeRead32(ctx, UKE_GENI_FW_REVISION_RO);
        ctx->HwProto = (fwRev >> 8) & 0xFFU;
        ctx->TxFifoDepth = UkeSpiDecodeFifoDepth(qupHwVer, UkeRead32(ctx, UKE_GENI_HW_PARAM_0));
        ctx->RxFifoDepth = UkeSpiDecodeFifoDepth(qupHwVer, UkeRead32(ctx, UKE_GENI_HW_PARAM_1));

        UkeSpiWriteParamDword(L"QupHwVer", qupHwVer);
        UkeSpiWriteParamDword(L"HwProto", ctx->HwProto);
        UkeSpiWriteParamDword(L"TxFifoDepth", ctx->TxFifoDepth);
        UkeSpiWriteParamDword(L"RxFifoDepth", ctx->RxFifoDepth);

        if (!UkeSpiIsEngineUsable(fwRev)) {
            ctx->EngineUsable = FALSE;
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        }
        ctx->EngineUsable = TRUE;
    }

    /* Keep the CPU route masked until D0 entry knows the transfer mode. */
    UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_GENI_CGC_CTRL, UkeRead32(ctx, UKE_GENI_CGC_CTRL) | 0x7FU);
    UkeWrite32(ctx, UKE_SE_DMA_GENERAL_CFG, UkeRead32(ctx, UKE_SE_DMA_GENERAL_CFG) | 0xFU);
    UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
    UkeWrite32(ctx, UKE_GENI_FORCE_DEFAULT_REG, 1U);
    UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
    UkeWrite32(ctx, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_RX_WATERMARK, 0U);
    UkeWrite32(ctx, UKE_GENI_RX_RFR_WATERMARK, (ctx->RxFifoDepth >= 2U) ? (ctx->RxFifoDepth - 2U) : 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
    KeStallExecutionProcessor(10U);
    UkeSpiFlushStepFile("5_SE_INIT_DONE");

    ctx->BounceCapacity = UKE_SPI_DEFAULT_BOUNCE;
    if ((UkeRead32(ctx, UKE_GENI_DMA_IF_EN_RO) & 1U) != 0U) {
        NTSTATUS seDmaStatus;

        UkeSpiFlushStepFile("6_SEDMA_ENTER");
        seDmaStatus = UkeSpiSeDmaInit(ctx);
        UkeSpiWriteParamDword(L"SpiSeDmaInitStatus", (ULONG)seDmaStatus);
        if (!NT_SUCCESS(seDmaStatus)) {
            UkeSpiFlushHex5("6z_SEDMA_INIT_FAIL", (ULONG)seDmaStatus, 0U, 0U, 0U, 0U);
            return seDmaStatus;
        }
    } else {
        ctx->UseSeDma = FALSE;
    }

    UkeSpiWriteParamDword(L"SpiUseSeDma", ctx->UseSeDma ? 1U : 0U);
    UkeSpiWriteParamDword(L"SpiGpiUsedMode", 0U);
    UkeSpiWriteParamDword(L"PrepGeniStat", UkeRead32(ctx, UKE_GENI_STATUS));
    UkeSpiWriteParamDword(L"PrepDmaIfEn", UkeRead32(ctx, UKE_GENI_DMA_IF_EN_RO));
    UkeSpiWriteParamDword(L"PrepIfDisRo", UkeRead32(ctx, UKE_GENI_FW_REVISION_RO));
    UkeSpiWriteParamDword(L"PrepGeniIos", UkeRead32(ctx, UKE_GENI_IOS));
    UkeSpiWriteParamDword(L"PrepSeIrqEn", UkeRead32(ctx, UKE_GENI_SE_IRQ_EN));
    UkeSpiWriteParamDword(L"PrepMIrqEn", UkeRead32(ctx, UKE_GENI_M_IRQ_EN));
    UkeSpiWriteParamDword(L"PrepSIrqEn", UkeRead32(ctx, UKE_GENI_S_IRQ_EN));
    UkeSpiWriteParamDword(L"PrepDmaMode", UkeRead32(ctx, UKE_GENI_DMA_MODE_EN));

    if (!ctx->UseSeDma) {
        ctx->TxBounce = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, ctx->BounceCapacity, UKE_SPI_POOL_TAG);
        ctx->RxBounce = (uke_u8 *)ExAllocatePool2(POOL_FLAG_NON_PAGED, ctx->BounceCapacity, UKE_SPI_POOL_TAG);
        if (ctx->TxBounce == NULL || ctx->RxBounce == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    UkeSpiFlushStepFile("10_PREP_SUCCESS");
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Device);
    if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
        UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
        /* SE_DMA polls DONE/ERR latches; only FIFO transfers need a CPU IRQ. */
        if (!ctx->UseSeDma) {
            UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0xFFFFFFFFU);
        }
        UkeSpiWriteParamDword(L"SpiD0SeIrqEn", UkeRead32(ctx, UKE_GENI_SE_IRQ_EN));
        ctx->SeDmaConfigValid = FALSE;
    }
    ExReInitializeRundownProtection(&ctx->IoRundown);
    InterlockedExchange(&ctx->InD0, 1);
    UKE_TRACE_POWER(g_UkeSpiTrace, "D0Entry", (ULONG)PreviousState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Device);

    InterlockedExchange(&ctx->InD0, 0);
    ExWaitForRundownProtectionRelease(&ctx->IoRundown);

    WdfTimerStop(ctx->WatchdogTimer, TRUE);
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }
    /* EvtDeviceD0Exit runs after KMDF EvtInterruptDisable; never call WdfInterruptSynchronize here. */
    (void)UkeSpiMaskIrqsSynced(NULL, ctx);
    if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable && ctx->UseSeDma) {
        UkeSpiSeDmaRecover(ctx);
        UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
    }
    UKE_TRACE_POWER(g_UkeSpiTrace, "D0Exit", (ULONG)TargetState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_SPI_DEV_CTX ctx = UkeSpiGetDevCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    WdfTimerStop(ctx->WatchdogTimer, TRUE);
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }

    /* S7: Mask IRQs (interrupt already disconnected) -> halt DMA & release SMMU -> free DMA buffers -> unmap MMIO. */
    (void)UkeSpiMaskIrqsSynced(NULL, ctx);

    if (ctx->UseSeDma || ctx->SmmuBypassConfigured ||
        ctx->TxDmaBounce.Va != NULL || ctx->RxDmaBounce.Va != NULL) {
        UkeSpiSeDmaDeinit(ctx);
    }
    UkeSpiFreeDynamicBuffers(ctx);

    if (ctx->TxBounce != NULL) {
        ExFreePoolWithTag(ctx->TxBounce, UKE_SPI_POOL_TAG);
        ctx->TxBounce = NULL;
    }
    if (ctx->RxBounce != NULL) {
        ExFreePoolWithTag(ctx->RxBounce, UKE_SPI_POOL_TAG);
        ctx->RxBounce = NULL;
    }
    if (ctx->SeBase != NULL) {
        MmUnmapIoSpace((PVOID)ctx->SeBase, ctx->SeSpan);
        ctx->SeBase = NULL;
        ctx->SeSpan = 0U;
    }

    ctx->UseSeDma = FALSE;
    ctx->UseGpiDma = FALSE;
    ctx->ClocksReady = FALSE;
    ctx->EngineUsable = FALSE;
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    UKE_TRACE_LIFECYCLE(g_UkeSpiTrace, "ReleaseHardware", STATUS_SUCCESS, 0U);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs, targetAttrs, lockAttrs, timerAttrs;
    WDF_TIMER_CONFIG timerCfg;
    SPB_CONTROLLER_CONFIG spbCfg;
    WDFDEVICE device;
    PUKE_SPI_DEV_CTX ctx;

    UNREFERENCED_PARAMETER(Driver);

    status = SpbDeviceInitConfig(DeviceInit);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCfg);
    pnpCfg.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCfg.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCfg.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCfg.EvtDeviceD0Exit = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCfg);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_SPI_DEV_CTX);
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeSpiGetDevCtx(device);
    RtlZeroMemory(ctx, sizeof(*ctx));
    ctx->Device = device;
    ExInitializeRundownProtection(&ctx->IoRundown);
    ExRundownCompleted(&ctx->IoRundown);

    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->ReqLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG_INIT(&timerCfg, EvtWatchdogTimer);
    timerCfg.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
    timerAttrs.ParentObject = device;
    status = WdfTimerCreate(&timerCfg, &timerAttrs, &ctx->WatchdogTimer);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtTelemetryWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->TelemetryWorkItem);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    SPB_CONTROLLER_CONFIG_INIT(&spbCfg);
    spbCfg.ControllerDispatchType = WdfIoQueueDispatchSequential;
    spbCfg.PowerManaged = WdfFalse;
    spbCfg.EvtSpbTargetConnect = EvtSpbTargetConnect;
    spbCfg.EvtSpbTargetDisconnect = EvtSpbTargetDisconnect;
    spbCfg.EvtSpbControllerLock = EvtSpbControllerLock;
    spbCfg.EvtSpbControllerUnlock = EvtSpbControllerUnlock;
    spbCfg.EvtSpbIoRead = EvtSpbIoRead;
    spbCfg.EvtSpbIoWrite = EvtSpbIoWrite;
    spbCfg.EvtSpbIoSequence = EvtSpbIoSequence;

    status = SpbDeviceInitialize(device, &spbCfg);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&targetAttrs, UKE_SPI_TARGET_CTX);
    SpbControllerSetTargetAttributes(device, &targetAttrs);
    SpbControllerSetIoOtherCallback(device, EvtSpbControllerIoOther, EvtSpbIoInCallerContext);

    return STATUS_SUCCESS;
}

static VOID EvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeSpiTrace);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeSpiTrace);
    UkeSpiInitTelemetryPath(RegistryPath);
    UkeSpiWriteParamDword(L"TargetConnectCount", 0U);
    UkeSpiWriteParamDword(L"TargetConnectStep", 0U);
    UkeSpiWriteParamDword(L"TargetConnectStatus", 0U);
    UkeSpiWriteParamDword(L"SpiRtStep", 0U);
    UkeSpiWriteParamDword(L"SpiRtTraceCount", 0U);
    UkeSpiWriteParamDword(L"SpiRtLastStatus", 0U);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    config.EvtDriverUnload = EvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeSpiTrace);
    }
    return status;
}
