// SPDX-License-Identifier: MIT
#pragma warning(push)
#pragma warning(disable: 4324)
#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <spbcx.h>
#pragma warning(pop)
#include "uke_qup_i2c_hw.h"
#include "../../common/tier3_km/uke_km_arb_client.h"
#include "../../common/tier3_km/uke_km_trace.h"

UKE_TRACE_DEFINE_PROVIDER(g_UkeI2cTrace, "UkeWoA.QupI2c", UKE_ETW_GUID_QUP_I2C);

/* {554B4502-4932-4300-0000-000000000001} */
static const GUID GUID_UKE_ARB_CLIENT_I2C = {
    0x554B4502U, 0x4932U, 0x4300U, { 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x01U }
};

#define UKE_I2C_POOL_TAG        '2iSU'
#define UKE_I2C_MAX_SEGMENTS    16U
#define UKE_I2C_TIMEOUT_MS      500U
#define UKE_I2C_REG_MAX_CHARS   260U

static WCHAR g_UkeI2cSvcPathBuf[UKE_I2C_REG_MAX_CHARS + 1U];
static UNICODE_STRING g_UkeI2cSvcPath = { 0, 0, NULL };
static volatile LONG g_UkeI2cTargetConnectCount = 0;

static VOID UkeI2cInitTelemetryPath(_In_opt_ PUNICODE_STRING RegistryPath)
{
    USHORT copyBytes;

    if (RegistryPath == NULL || RegistryPath->Buffer == NULL || RegistryPath->Length == 0) {
        return;
    }
    copyBytes = RegistryPath->Length;
    if ((ULONG)copyBytes > UKE_I2C_REG_MAX_CHARS * sizeof(WCHAR)) {
        return;
    }
    RtlCopyMemory(g_UkeI2cSvcPathBuf, RegistryPath->Buffer, copyBytes);
    g_UkeI2cSvcPathBuf[copyBytes / sizeof(WCHAR)] = L'\0';
    g_UkeI2cSvcPath.Length = copyBytes;
    g_UkeI2cSvcPath.MaximumLength = (USHORT)sizeof(g_UkeI2cSvcPathBuf);
    g_UkeI2cSvcPath.Buffer = g_UkeI2cSvcPathBuf;
}

static VOID UkeI2cWriteParamDword(_In_ PCWSTR ValueName, _In_ ULONG Value)
{
    OBJECT_ATTRIBUTES oaSvc;
    OBJECT_ATTRIBUTES oaParams;
    HANDLE svcKey = NULL;
    HANDLE paramsKey = NULL;
    UNICODE_STRING paramsSubkey;
    UNICODE_STRING uValName;
    NTSTATUS status;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        g_UkeI2cSvcPath.Length == 0 ||
        g_UkeI2cSvcPath.Buffer == NULL) {
        return;
    }

    InitializeObjectAttributes(&oaSvc, &g_UkeI2cSvcPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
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

static NTSTATUS UkeI2cFailTargetConnect(_In_ ULONG Step)
{
    UkeI2cWriteParamDword(L"TargetConnectStep", Step);
    UkeI2cWriteParamDword(L"TargetConnectStatus", (ULONG)STATUS_INVALID_PARAMETER);
    return STATUS_INVALID_PARAMETER;
}

typedef struct _UKE_I2C_SEGMENT {
    uke_u8  Mode;       /* UKE_I2C_M_CMD_WRITE / READ */
    uke_u8  Stretch;    /* Hold bus (repeated START follows) */
    uke_u32 ByteLen;
    uke_u32 DelayInUs;
    uke_u32 BufOffset;
    PMDL    RxMdl;
} UKE_I2C_SEGMENT;

typedef struct _UKE_I2C_TARGET_CTX {
    UKE_I2C_TARGET_PARAMS Params;
} UKE_I2C_TARGET_CTX, *PUKE_I2C_TARGET_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_I2C_TARGET_CTX, UkeI2cGetTargetCtx);

typedef struct _UKE_I2C_DEV_CTX {
    WDFDEVICE       Device;
    WDFINTERRUPT    Interrupt;
    WDFSPINLOCK     ReqLock;
    WDFTIMER        WatchdogTimer;
    WDFWORKITEM     TelemetryWorkItem;
    WDFWORKITEM     PollWorkItem;
    EX_RUNDOWN_REF  IoRundown;
    volatile LONG   InD0;
    UKE_ARB_CLIENT_SESSION Arb;

    PHYSICAL_ADDRESS SePhysBase;
    ULONG           SeSpan;
    volatile ULONG *SeBase;

    uke_u32         TxFifoDepth;
    uke_u32         RxFifoDepth;
    uke_u32         HwProto;
    BOOLEAN         ClocksReady;
    BOOLEAN         EngineUsable;
    UKE_I2C_HW_CONFIG HwCfg;
    UKE_I2C_WRAP_CLOCK_SPEC WrapSpec;

    uke_u8           *TxBounce;
    PHYSICAL_ADDRESS  TxBouncePhys;
    PMDL              TxBounceMdl;
    uke_u8           *RxBounce;
    PHYSICAL_ADDRESS  RxBouncePhys;
    PMDL              RxBounceMdl;
    uke_u8            FifoRxBuf[UKE_I2C_DMA_BUF_BYTES];

    SPBREQUEST        ActiveRequest;
    UKE_I2C_TARGET_PARAMS ActiveParams;
    UKE_I2C_SEGMENT   Segments[UKE_I2C_MAX_SEGMENTS];
    uke_u32           NumSegments;
    uke_u32           CurSegment;
    uke_u32           CurTxPos;
    uke_u32           CurRxPos;
    uke_u32           RequestCounter;
    uke_u32           ActiveSeq;
    uke_u32           TimerSeq;
    NTSTATUS          CurStatus;
    BOOLEAN           SegmentFinished;
    BOOLEAN           SegmentAborted;
    BOOLEAN           Completing;
    BOOLEAN           CurSegIsDma;
    BOOLEAN           HasDmaRx;
    BOOLEAN           UsePolledMode;
    uke_u32           BusInStretch;

    /* Diagnostic telemetry snapshots for I2C3 (0xA8C000), flushed at PASSIVE_LEVEL */
    volatile ULONG  KickCount;
    volatile ULONG  DmaKickCount;
    volatile ULONG  IsrTotal;
    volatile ULONG  KickStartIsrTotal;
    volatile ULONG  PollFallbackCount;
    volatile ULONG  PollXferCount;
    volatile ULONG  GicdGrp;
    volatile ULONG  GicdEn;
    volatile ULONG  GicdPend;
    volatile ULONG  GicdAct;
    volatile ULONG  GicdRoute388;
    volatile ULONG  GicdRoute385;
    volatile ULONG  IsrFalseCount;
    volatile ULONG  DpcCount;
    volatile ULONG  TmoCount;
    volatile ULONG  LastMCmd0;
    volatile ULONG  LastSerClk;
    volatile ULONG  LastSclCnt;
    volatile ULONG  LastKickDmaMode;
    volatile ULONG  LastDmaAddrLo;
    volatile ULONG  LastDmaLen;
    volatile ULONG  LastKickMStat;
    volatile ULONG  LastKickGeniStat;
    volatile ULONG  LastKickGeniIos;
    volatile ULONG  LastKickTxStat;
    volatile ULONG  LastIsrRawM;
    volatile ULONG  LastIsrEnM;
    volatile ULONG  LastIsrRawS;
    volatile ULONG  LastIsrGeniStat;
    volatile ULONG  LastIsrDmaTx;
    volatile ULONG  LastIsrDmaRx;
    volatile ULONG  LastTmoMStat;
    volatile ULONG  LastTmoSStat;
    volatile ULONG  LastTmoGeniStat;
    volatile ULONG  LastTmoGeniIos;
    volatile ULONG  LastTmoSeIrqEn;
    volatile ULONG  LastTmoDmaMode;
    volatile ULONG  LastTmoTxStat;
    volatile ULONG  LastTmoRxStat;
    volatile ULONG  LastTmoMCmdCtrl;
    volatile ULONG  LastTmoDmaTx;
    volatile ULONG  LastTmoDmaRx;
    volatile ULONG  LastTmoDmaLenIn;
    volatile ULONG  LastFinalStatus;
} UKE_I2C_DEV_CTX, *PUKE_I2C_DEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(UKE_I2C_DEV_CTX, UkeI2cGetDevCtx);

static __inline ULONG UkeRead32(PUKE_I2C_DEV_CTX Ctx, uke_u32 Offset)
{
    return READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset));
}

static __inline VOID UkeWrite32(PUKE_I2C_DEV_CTX Ctx, uke_u32 Offset, ULONG Val)
{
    WRITE_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)Ctx->SeBase + Offset), Val);
}

static NTSTATUS UkeMapModifyPage32(uke_u64 PhysAddr, uke_u32 ClearMask, uke_u32 SetMask)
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
    (void)READ_REGISTER_ULONG((volatile ULONG *)((uke_u8 *)mapVa + pageOff));
    MmUnmapIoSpace(mapVa, 0x1000U);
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

static NTSTATUS UkeI2cEnableClocksAndPins(PUKE_I2C_DEV_CTX Ctx)
{
    UKE_I2C_HW_CONFIG cfg;
    UKE_I2C_WRAP_CLOCK_SPEC wrapSpec;
    NTSTATUS status;
    uke_u32 cbcr = 0U;
    uke_u32 cmd = 0U;
    uke_u32 tries;

    Ctx->ClocksReady = FALSE;
    if (!UkeI2cLookupHardwareConfig((uke_u64)Ctx->SePhysBase.QuadPart, &cfg) ||
        !UkeI2cGetWrapClockSpec((uke_u64)Ctx->SePhysBase.QuadPart, &wrapSpec)) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    Ctx->HwCfg = cfg;
    Ctx->WrapSpec = wrapSpec;

    /* Check GCC SE CBCR & DFS_EN; unconditionally vote wrap+SE bits and wait for all 5 domains. */
    status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.HaltRegOffset, &cbcr);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        uke_u32 cbcrBefore = cbcr;
        uke_u32 voteBefore = 0U;
        uke_u32 voteAfter = 0U;
        uke_u32 dfsCtrl = 0U;
        uke_u32 coreCbcr = 0U;
        uke_u32 core2xCbcr = 0U;
        uke_u32 mAhbCbcr = 0U;
        uke_u32 sAhbCbcr = 0U;
        BOOLEAN clocksReady = FALSE;

        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.VoteRegOffset, &voteBefore);
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 0x14ULL, &dfsCtrl);
        if ((dfsCtrl & 1U) == 0U) {
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset + 4ULL, 0xFFFFFFFFU, 0U);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapModifyPage32(UKE_SM7675_GCC_BASE + cfg.CmdRcgrOffset, 0U, 1U);
            if (!NT_SUCCESS(status)) {
                return status;
            }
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

        status = UkeArbClkVoteByGccOffset(&Ctx->Arb, cfg.VoteRegOffset, cfg.VoteMask, TRUE);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        (void)UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.VoteRegOffset, &voteAfter);
        for (tries = 0U; tries < 200U; ++tries) {
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + cfg.HaltRegOffset, &cbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + wrapSpec.CoreCbcrOffset, &coreCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + wrapSpec.Core2xCbcrOffset, &core2xCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + wrapSpec.MAhbCbcrOffset, &mAhbCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            status = UkeMapReadPage32(UKE_SM7675_GCC_BASE + wrapSpec.SAhbCbcrOffset, &sAhbCbcr);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            if (UkeI2cIsBranchClockReady(cbcr, 0) != 0 &&
                UkeI2cIsBranchClockReady(coreCbcr, 0) != 0 &&
                UkeI2cIsBranchClockReady(core2xCbcr, 0) != 0 &&
                UkeI2cIsBranchClockReady(mAhbCbcr, 1) != 0 &&
                UkeI2cIsBranchClockReady(sAhbCbcr, 1) != 0) {
                clocksReady = TRUE;
                break;
            }
            KeStallExecutionProcessor(50U);
        }
        if ((uke_u64)cfg.SePhysBase == 0x00A8C000ULL) {
            UkeI2cWriteParamDword(L"I2c3ClkDfsCtrl", dfsCtrl);
            UkeI2cWriteParamDword(L"I2c3ClkVoteBefore", voteBefore);
            UkeI2cWriteParamDword(L"I2c3ClkVoteAfter", voteAfter);
            UkeI2cWriteParamDword(L"I2c3ClkCbcrBefore", cbcrBefore);
            UkeI2cWriteParamDword(L"I2c3ClkCbcrAfter", cbcr);
            UkeI2cWriteParamDword(L"I2c3ClkCoreCbcr", coreCbcr);
            UkeI2cWriteParamDword(L"I2c3ClkCore2xCbcr", core2xCbcr);
        }
        if (!clocksReady) {
            return STATUS_IO_TIMEOUT;
        }
    }

    for (tries = 0U; tries < 2U; ++tries) {
        uke_u64 ctlAddr = UKE_SM7675_TLMM_BASE + ((uke_u64)cfg.Pins[tries].Pin * UKE_TLMM_PIN_STRIDE);
        uke_u32 oldCtl = 0;
        uke_u32 newCtl;

        status = UkeMapReadPage32(ctlAddr, &oldCtl);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        newCtl = UkeI2cBuildTlmmCtl(oldCtl, &cfg.Pins[tries]);
        if (newCtl != oldCtl) {
            status = UkeMapModifyPage32(ctlAddr, 0xFFFFFFFFU, newCtl);
            if (!NT_SUCCESS(status)) {
                return status;
            }
        }
        if ((uke_u64)cfg.SePhysBase == 0x00A8C000ULL) {
            (void)UkeMapReadPage32(ctlAddr, &newCtl);
            UkeI2cWriteParamDword((tries == 0U) ? L"I2c3PrepPin0" : L"I2c3PrepPin1", newCtl);
        }
    }

    Ctx->ClocksReady = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS UkeI2cCopyMdl(PMDL Mdl, uke_u8 *Buf, uke_u32 Length, BOOLEAN ToMdl)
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
            if (ToMdl) {
                RtlCopyMemory(va, Buf + copied, chunk);
            } else {
                RtlCopyMemory(Buf + copied, va, chunk);
            }
            copied += chunk;
        }
        cur = cur->Next;
    }

    return (copied == Length) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}

static VOID UkeI2cFreeContigBuffer(
    _In_ SIZE_T Bytes,
    _Inout_ uke_u8 **Va,
    _Inout_ PHYSICAL_ADDRESS *Pa,
    _Inout_ PMDL *Mdl
)
{
    if (*Mdl != NULL) {
        IoFreeMdl(*Mdl);
        *Mdl = NULL;
    }
    if (*Va != NULL) {
        MmFreeContiguousMemorySpecifyCache(*Va, Bytes, MmNonCached);
        *Va = NULL;
    }
    Pa->QuadPart = 0;
}

static NTSTATUS UkeI2cAllocContigBuffer(
    _In_ SIZE_T Bytes,
    _Outptr_ uke_u8 **OutVa,
    _Out_ PHYSICAL_ADDRESS *OutPa,
    _Outptr_ PMDL *OutMdl
)
{
    PHYSICAL_ADDRESS lowAddr;
    PHYSICAL_ADDRESS highAddr;
    PHYSICAL_ADDRESS boundary;
    uke_u8 *va;
    PMDL mdl;

    lowAddr.QuadPart = 0;
    highAddr.QuadPart = 0xFFFFFFFFLL;
    boundary.QuadPart = 0;
    *OutVa = NULL;
    OutPa->QuadPart = 0;
    *OutMdl = NULL;

    /* H10: Strictly allocate <4 GiB MmNonCached (no >4 GiB fallback, no ARM64 no-op KeFlushIoBuffers). */
    va = (uke_u8 *)MmAllocateContiguousMemorySpecifyCache(Bytes, lowAddr, highAddr, boundary, MmNonCached);
    if (va == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    mdl = IoAllocateMdl(va, (ULONG)Bytes, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        MmFreeContiguousMemorySpecifyCache(va, Bytes, MmNonCached);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    MmBuildMdlForNonPagedPool(mdl);
    RtlZeroMemory(va, Bytes);
    KeMemoryBarrier();

    *OutVa = va;
    *OutPa = MmGetPhysicalAddress(va);
    *OutMdl = mdl;
    return STATUS_SUCCESS;
}

static VOID UkeI2cPushTxFifo(PUKE_I2C_DEV_CTX Ctx, const UKE_I2C_SEGMENT *Seg)
{
    const uke_u8 *txBuf = Ctx->TxBounce + Seg->BufOffset;

    while (Ctx->CurTxPos < Seg->ByteLen) {
        uke_u32 usedWords = UkeRead32(Ctx, UKE_GENI_TX_FIFO_STATUS) & 0x01FFFFFFU;
        uke_u32 rem;
        uke_u32 step;
        uke_u32 word;

        if (usedWords >= Ctx->TxFifoDepth) {
            break;
        }
        rem = Seg->ByteLen - Ctx->CurTxPos;
        step = (rem < 4U) ? rem : 4U;
        word = UkeI2cPackFifoWord(txBuf + Ctx->CurTxPos, step);
        UkeWrite32(Ctx, UKE_GENI_TX_FIFO0, word);
        Ctx->CurTxPos += step;
    }

    UkeWrite32(Ctx, UKE_GENI_TX_WATERMARK, (Ctx->CurTxPos < Seg->ByteLen) ? 1U : 0U);
}

static BOOLEAN UkeI2cDrainRxFifo(PUKE_I2C_DEV_CTX Ctx, const UKE_I2C_SEGMENT *Seg)
{
    uke_u8 *rxBuf = Ctx->FifoRxBuf + Seg->BufOffset;
    const uke_u32 st = UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS);
    uke_u32 wc, lastWordBytes;
    uke_u32 i;

    if (!UkeI2cDecodeRxFifoStatus(st, Ctx->RxFifoDepth, &wc, &lastWordBytes)) {
        return FALSE;
    }
    for (i = 0U; i < wc; ++i) {
        uke_u32 word = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
        if (Ctx->CurRxPos < Seg->ByteLen) {
            const uke_u32 available = (i + 1U == wc) ? lastWordBytes : 4U;
            uke_u32 want = Seg->ByteLen - Ctx->CurRxPos;
            if (want > available) {
                want = available;
            }
            UkeI2cUnpackFifoWord(word, rxBuf + Ctx->CurRxPos, want);
            Ctx->CurRxPos += want;
        }
    }
    return TRUE;
}

/* Configure GENI SE for FIFO or SE_DMA mode (matches qcom-geni-se geni_se_select_mode). */
static VOID UkeI2cSelectSeMode(_In_ PUKE_I2C_DEV_CTX Ctx, _In_ BOOLEAN UseDma)
{
    UkeWrite32(Ctx, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_SE_IRQ_EN, 0xFFFFFFFFU);
    KeMemoryBarrier();
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, UseDma ? 1U : 0U);
    KeMemoryBarrier();
}

/* Arm SE_DMA TX or RX channel after GENI_M_CMD0 (matches geni_se_tx/rx_init_dma). */
static VOID UkeI2cStartSeDma(
    _In_ PUKE_I2C_DEV_CTX Ctx,
    _In_ BOOLEAN IsWrite,
    _In_ uke_u64 PhysAddr,
    _In_ uke_u32 ByteLen
)
{
    uke_u32 enSetReg = IsWrite ? UKE_SE_DMA_TX_IRQ_EN_SET : UKE_SE_DMA_RX_IRQ_EN_SET;
    uke_u32 ptrLReg = IsWrite ? UKE_SE_DMA_TX_PTR_L : UKE_SE_DMA_RX_PTR_L;
    uke_u32 ptrHReg = IsWrite ? UKE_SE_DMA_TX_PTR_H : UKE_SE_DMA_RX_PTR_H;
    uke_u32 attrReg = IsWrite ? UKE_SE_DMA_TX_ATTR : UKE_SE_DMA_RX_ATTR;
    uke_u32 lenReg = IsWrite ? UKE_SE_DMA_TX_LEN : UKE_SE_DMA_RX_LEN;
    uke_u32 attrVal = IsWrite ? UKE_SE_DMA_TX_ATTR_EOT_BUF : UKE_SE_DMA_RX_ATTR_DEFAULT;
    uke_u32 addrLo = (uke_u32)(PhysAddr & 0xFFFFFFFFULL);
    uke_u32 addrHi = (uke_u32)(PhysAddr >> 32);

    Ctx->DmaKickCount++;
    Ctx->LastDmaAddrLo = addrLo;
    Ctx->LastDmaLen = ByteLen;

    UkeWrite32(Ctx, enSetReg, UKE_SE_DMA_IRQ_EN_MASK);
    UkeWrite32(Ctx, ptrLReg, addrLo);
    UkeWrite32(Ctx, ptrHReg, addrHi);
    UkeWrite32(Ctx, attrReg, attrVal);
    KeMemoryBarrier();
    UkeWrite32(Ctx, lenReg, ByteLen);
    KeMemoryBarrier();
}

static BOOLEAN UkeI2cKickSegmentSync(_In_ WDFINTERRUPT Interrupt, _In_ PVOID Context)
{
    PUKE_I2C_DEV_CTX ctx = (PUKE_I2C_DEV_CTX)Context;
    const UKE_I2C_SEGMENT *seg = &ctx->Segments[ctx->CurSegment];
    UKE_I2C_TIMING_SPEC timing;
    BOOLEAN isWrite = (seg->Mode == UKE_I2C_M_CMD_WRITE);
    BOOLEAN useDma = (UkeI2cShouldUseDma(seg->ByteLen) != 0);

    UNREFERENCED_PARAMETER(Interrupt);

    if (ctx->ActiveRequest == NULL || ctx->Completing || !ctx->ClocksReady || !ctx->EngineUsable) {
        return FALSE;
    }

    ctx->CurTxPos = 0U;
    ctx->CurRxPos = 0U;
    ctx->CurStatus = STATUS_SUCCESS;
    ctx->SegmentFinished = FALSE;
    ctx->SegmentAborted = FALSE;
    ctx->CurSegIsDma = useDma;

    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);

    if (ctx->CurSegment == 0U) {
        UkeI2cSelectTiming(ctx->ActiveParams.ConnectionSpeed, &timing);
        UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
        UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
        UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
        UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
        UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
        UkeWrite32(ctx, UKE_GENI_CLK_SEL, 0U);
        UkeWrite32(ctx, UKE_GENI_SER_M_CLK_CFG, UkeI2cBuildSerClkCfg(&timing));
        UkeWrite32(ctx, UKE_I2C_SCL_COUNTERS, UkeI2cBuildSclCounters(&timing));
        UkeI2cSelectSeMode(ctx, useDma);
    } else {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        KeMemoryBarrier();
    }

    if (isWrite) {
        UkeWrite32(ctx, UKE_I2C_TX_TRANS_LEN, seg->ByteLen);
        UkeWrite32(ctx, UKE_I2C_RX_TRANS_LEN, 0U);
    } else {
        UkeWrite32(ctx, UKE_I2C_TX_TRANS_LEN, 0U);
        UkeWrite32(ctx, UKE_I2C_RX_TRANS_LEN, seg->ByteLen);
        if (!useDma) {
            uke_u32 rxWm = (seg->ByteLen > 32U && ctx->RxFifoDepth > 4U) ? 4U : 0U;
            UkeWrite32(ctx, UKE_GENI_RX_WATERMARK, rxWm);
            UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, 0U);
        }
    }

    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, UkeI2cSelectMIrqMask(useDma ? 1 : 0));
    ctx->BusInStretch = seg->Stretch;
    {
        uke_u32 mCmd0 = UkeI2cBuildMCmd0(seg->Mode, ctx->ActiveParams.SlaveAddress, seg->Stretch);
        ctx->LastMCmd0 = mCmd0;
        ctx->LastSerClk = UkeRead32(ctx, UKE_GENI_SER_M_CLK_CFG);
        ctx->LastSclCnt = UkeRead32(ctx, UKE_I2C_SCL_COUNTERS);
        ctx->KickStartIsrTotal = ctx->IsrTotal;
        ctx->KickCount++;

        UkeWrite32(ctx, UKE_GENI_M_CMD0, mCmd0);
        if (useDma) {
            uke_u64 physBase = isWrite ?
                (uke_u64)ctx->TxBouncePhys.QuadPart :
                (uke_u64)ctx->RxBouncePhys.QuadPart;
            UkeI2cStartSeDma(ctx, isWrite, physBase + seg->BufOffset, seg->ByteLen);
        } else if (isWrite) {
            UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, 1U);
            KeMemoryBarrier();
        } else {
            KeMemoryBarrier();
        }

        ctx->LastKickDmaMode = UkeRead32(ctx, UKE_GENI_DMA_MODE_EN);
        ctx->LastKickMStat = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
        ctx->LastKickGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
        ctx->LastKickGeniIos = UkeRead32(ctx, UKE_GENI_IOS);
        ctx->LastKickTxStat = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS);
    }
    return TRUE;
}

static BOOLEAN UkeI2cWaitMasterIdle(_In_ PUKE_I2C_DEV_CTX Ctx, _In_ uke_u32 DoneMask)
{
    uke_u32 tries;

    for (tries = 0U; tries < 200U; ++tries) {
        uke_u32 mStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
        uke_u32 gStat = UkeRead32(Ctx, UKE_GENI_STATUS);
        if ((mStat & DoneMask) != 0U || (gStat & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
            return TRUE;
        }
        KeStallExecutionProcessor(25U);
    }
    return FALSE;
}

static BOOLEAN UkeI2cAbortSync(_In_ WDFINTERRUPT Interrupt, _In_ PVOID Context)
{
    PUKE_I2C_DEV_CTX ctx = (PUKE_I2C_DEV_CTX)Context;
    BOOLEAN isWrite = (ctx->CurSegment < ctx->NumSegments) ?
        (ctx->Segments[ctx->CurSegment].Mode == UKE_I2C_M_CMD_WRITE) : TRUE;
    BOOLEAN idle;
    uke_u32 tries;
    UNREFERENCED_PARAMETER(Interrupt);

    if (ctx->SeBase == NULL || !ctx->ClocksReady || !ctx->EngineUsable) {
        ctx->SegmentAborted = TRUE;
        ctx->SegmentFinished = TRUE;
        ctx->CurSegIsDma = FALSE;
        ctx->BusInStretch = 0U;
        return TRUE;
    }

    UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT);
    KeMemoryBarrier();

    /* Follow i2c-msm-geni geni_i2c_stop_with_cancel: wait for CANCEL before falling back to ABORT. */
    UkeWrite32(ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
    KeMemoryBarrier();
    idle = UkeI2cWaitMasterIdle(ctx, UKE_M_IRQ_CMD_CANCEL);
    if (!idle) {
        UkeWrite32(ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
        KeMemoryBarrier();
        (void)UkeI2cWaitMasterIdle(ctx, UKE_M_IRQ_CMD_ABORT);
    }

    if (ctx->CurSegIsDma) {
        uke_u32 rstReg = isWrite ? UKE_SE_DMA_TX_FSM_RST : UKE_SE_DMA_RX_FSM_RST;
        uke_u32 statReg = isWrite ? UKE_SE_DMA_TX_IRQ_STAT : UKE_SE_DMA_RX_IRQ_STAT;
        uke_u32 lenInReg = isWrite ? UKE_SE_DMA_TX_LEN_IN : UKE_SE_DMA_RX_LEN_IN;

        UkeWrite32(ctx, rstReg, UKE_SE_DMA_FSM_RESET);
        KeMemoryBarrier();
        for (tries = 0U; tries < 200U; ++tries) {
            uke_u32 dStat = UkeRead32(ctx, statReg);
            uke_u32 dLen = UkeRead32(ctx, lenInReg);
            if ((dStat & UKE_SE_DMA_IRQ_RESET_DONE) != 0U || dLen == 0U) {
                break;
            }
            KeStallExecutionProcessor(25U);
        }
    }

    UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, 0U);
    UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    KeMemoryBarrier();
    ctx->CurSegIsDma = FALSE;
    ctx->BusInStretch = 0U;
    ctx->SegmentAborted = TRUE;
    ctx->SegmentFinished = TRUE;
    return TRUE;
}

static VOID UkeI2cCompleteRequest(PUKE_I2C_DEV_CTX Ctx, NTSTATUS FinalStatus)
{
    SPBREQUEST req;
    uke_u32 totalBytes = 0U;
    uke_u32 i;

    WdfTimerStop(Ctx->WatchdogTimer, FALSE);

    if (NT_SUCCESS(FinalStatus)) {
        if (Ctx->HasDmaRx && Ctx->RxBounceMdl != NULL) {
            KeMemoryBarrier();
            KeFlushIoBuffers(Ctx->RxBounceMdl, TRUE, TRUE);
            KeMemoryBarrier();
        }
        for (i = 0U; i < Ctx->NumSegments; ++i) {
            const UKE_I2C_SEGMENT *seg = &Ctx->Segments[i];
            if (seg->Mode == UKE_I2C_M_CMD_READ && seg->RxMdl != NULL && seg->ByteLen > 0U) {
                const uke_u8 *srcBuf = (UkeI2cShouldUseDma(seg->ByteLen) ? Ctx->RxBounce : Ctx->FifoRxBuf) + seg->BufOffset;
                NTSTATUS copySt = UkeI2cCopyMdl(seg->RxMdl, (PVOID)srcBuf, seg->ByteLen, TRUE);
                if (!NT_SUCCESS(copySt)) {
                    FinalStatus = copySt;
                    break;
                }
            }
            totalBytes += seg->ByteLen;
        }
    }

    WdfSpinLockAcquire(Ctx->ReqLock);
    req = Ctx->ActiveRequest;
    Ctx->ActiveRequest = NULL;
    Ctx->Completing = FALSE;
    WdfSpinLockRelease(Ctx->ReqLock);

    if (req == NULL) {
        return;
    }

    ExReleaseRundownProtection(&Ctx->IoRundown);

    if (NT_SUCCESS(FinalStatus)) {
        WdfRequestSetInformation((WDFREQUEST)req, totalBytes);
    }
    Ctx->LastFinalStatus = (ULONG)FinalStatus;
    /*
     * Only flush diagnostic registry telemetry on the initial bring-up transfers or on error;
     * flushing 35 ZwSetValueKey calls on every steady-state 125 Hz touchpad I2C3 read starves
     * the system worker pool and causes severe touchpad latency.
     */
    if ((uke_u64)Ctx->SePhysBase.QuadPart == 0x00A8C000ULL &&
        Ctx->TelemetryWorkItem != NULL &&
        (!NT_SUCCESS(FinalStatus) || Ctx->KickCount <= 4U || Ctx->PollXferCount <= 4U)) {
        WdfWorkItemEnqueue(Ctx->TelemetryWorkItem);
    }
    SpbRequestComplete(req, FinalStatus);
}

static VOID UkeI2cSnapshotGicdDiag(_In_ PUKE_I2C_DEV_CTX Ctx)
{
    /* Avoid raw GICD MMIO mapping (0x17100000) from a peripheral driver. */
    UNREFERENCED_PARAMETER(Ctx);
}

static VOID UkeI2cExecutePolled(_In_ PUKE_I2C_DEV_CTX ctx)
{
    NTSTATUS finalSt = STATUS_SUCCESS;
    uke_u32 segIdx;

    if (ctx->SeBase == NULL || !ctx->ClocksReady || !ctx->EngineUsable) {
        UkeI2cCompleteRequest(ctx, STATUS_NOT_SUPPORTED);
        return;
    }

    if ((uke_u64)ctx->SePhysBase.QuadPart == 0x00A8C000ULL && ctx->PollXferCount == 0U) {
        UkeI2cSnapshotGicdDiag(ctx);
    }

    for (segIdx = 0U; segIdx < ctx->NumSegments; ++segIdx) {
        const UKE_I2C_SEGMENT *seg = &ctx->Segments[segIdx];
        UKE_I2C_TIMING_SPEC timing;
        BOOLEAN isWrite = (seg->Mode == UKE_I2C_M_CMD_WRITE);
        BOOLEAN segDone = FALSE;
        ULONGLONG deadline;
        uke_u32 idleIters = 0U;
        uke_u32 mCmd0;

        ctx->CurSegment = segIdx;
        ctx->CurTxPos = 0U;
        ctx->CurRxPos = 0U;
        ctx->CurSegIsDma = FALSE;
        ctx->SegmentFinished = FALSE;
        ctx->SegmentAborted = FALSE;

        if (seg->DelayInUs > 0U) {
            uke_u32 d = (seg->DelayInUs > 500U) ? 500U : seg->DelayInUs;
            KeStallExecutionProcessor(d);
        }

        UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, 0U);
        UkeWrite32(ctx, UKE_GENI_RX_WATERMARK, 0U);

        if (segIdx == 0U) {
            UkeI2cSelectTiming(ctx->ActiveParams.ConnectionSpeed, &timing);
            UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
            UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
            UkeWrite32(ctx, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
            UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
            UkeWrite32(ctx, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
            UkeWrite32(ctx, UKE_GENI_CLK_SEL, 0U);
            UkeWrite32(ctx, UKE_GENI_SER_M_CLK_CFG, UkeI2cBuildSerClkCfg(&timing));
            UkeWrite32(ctx, UKE_I2C_SCL_COUNTERS, UkeI2cBuildSclCounters(&timing));
            UkeI2cSelectSeMode(ctx, FALSE);
        } else {
            UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
            UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
            KeMemoryBarrier();
        }

        if (isWrite) {
            UkeWrite32(ctx, UKE_I2C_TX_TRANS_LEN, seg->ByteLen);
            UkeWrite32(ctx, UKE_I2C_RX_TRANS_LEN, 0U);
        } else {
            UkeWrite32(ctx, UKE_I2C_TX_TRANS_LEN, 0U);
            UkeWrite32(ctx, UKE_I2C_RX_TRANS_LEN, seg->ByteLen);
        }

        ctx->BusInStretch = seg->Stretch;
        mCmd0 = UkeI2cBuildMCmd0(seg->Mode, ctx->ActiveParams.SlaveAddress, seg->Stretch);
        ctx->LastMCmd0 = mCmd0;
        ctx->LastSerClk = UkeRead32(ctx, UKE_GENI_SER_M_CLK_CFG);
        ctx->LastSclCnt = UkeRead32(ctx, UKE_I2C_SCL_COUNTERS);
        ctx->KickCount++;

        UkeWrite32(ctx, UKE_GENI_M_CMD0, mCmd0);
        KeMemoryBarrier();

        deadline = KeQueryInterruptTime() + ((ULONGLONG)UKE_I2C_TIMEOUT_MS * 10000ULL);
        for (;;) {
            uke_u32 prevPos = isWrite ? ctx->CurTxPos : ctx->CurRxPos;
            uke_u32 mStat;

            if (isWrite && ctx->CurTxPos < seg->ByteLen) {
                UkeI2cPushTxFifo(ctx, seg);
                UkeWrite32(ctx, UKE_GENI_TX_WATERMARK, 0U);
            } else if (!isWrite && !UkeI2cDrainRxFifo(ctx, seg)) {
                finalSt = STATUS_IO_DEVICE_ERROR;
                break;
            }

            mStat = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
            if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) {
                finalSt = ((mStat & UKE_M_IRQ_GP_IRQ_1_NACK) != 0U) ?
                    STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
                UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, mStat);
                break;
            }
            if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) {
                if ((!isWrite && !UkeI2cDrainRxFifo(ctx, seg)) ||
                    (isWrite ? ctx->CurTxPos : ctx->CurRxPos) != seg->ByteLen) {
                    finalSt = STATUS_IO_DEVICE_ERROR;
                    break;
                }
                UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
                segDone = TRUE;
                break;
            }

            if (KeQueryInterruptTime() >= deadline) {
                ctx->TmoCount++;
                ctx->LastTmoMStat = mStat;
                ctx->LastTmoSStat = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
                ctx->LastTmoGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
                ctx->LastTmoGeniIos = UkeRead32(ctx, UKE_GENI_IOS);
                ctx->LastTmoSeIrqEn = UkeRead32(ctx, UKE_GENI_SE_IRQ_EN);
                ctx->LastTmoTxStat = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS);
                ctx->LastTmoRxStat = UkeRead32(ctx, UKE_GENI_RX_FIFO_STATUS);
                finalSt = STATUS_IO_TIMEOUT;
                break;
            }

            if ((isWrite ? ctx->CurTxPos : ctx->CurRxPos) != prevPos) {
                idleIters = 0U;
                KeStallExecutionProcessor(5U);
            } else {
                idleIters++;
                if (idleIters >= 300U) {
                    /* Only yield to OS scheduler after 3.0 ms of continuous stall (avoid 15.6 ms tick on normal 1.5 ms I2C reads). */
                    LARGE_INTEGER delay;
                    idleIters = 0U;
                    delay.QuadPart = -10000LL;
                    (void)KeDelayExecutionThread(KernelMode, FALSE, &delay);
                } else {
                    KeStallExecutionProcessor(10U);
                }
            }
        }

        if (!segDone) {
            WdfInterruptSynchronize(ctx->Interrupt, UkeI2cAbortSync, ctx);
            break;
        }
    }

    if (NT_SUCCESS(finalSt)) {
        ctx->BusInStretch = 0U;
    }
    ctx->PollXferCount++;
    UkeI2cCompleteRequest(ctx, finalSt);
}

static VOID EvtPollWorkItem(_In_ WDFWORKITEM WorkItem)
{
    UkeI2cExecutePolled(UkeI2cGetDevCtx(WdfWorkItemGetParentObject(WorkItem)));
}

static VOID EvtTelemetryWorkItem(_In_ WDFWORKITEM WorkItem)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(WdfWorkItemGetParentObject(WorkItem));

    UkeI2cWriteParamDword(L"I2c3DbgKickCount", ctx->KickCount);
    UkeI2cWriteParamDword(L"I2c3DbgIsrTotal", ctx->IsrTotal);
    UkeI2cWriteParamDword(L"I2c3DbgIsrFalseCount", ctx->IsrFalseCount);
    UkeI2cWriteParamDword(L"I2c3DbgDpcCount", ctx->DpcCount);
    UkeI2cWriteParamDword(L"I2c3DbgTmoCount", ctx->TmoCount);
    UkeI2cWriteParamDword(L"I2c3DbgLastMCmd0", ctx->LastMCmd0);
    UkeI2cWriteParamDword(L"I2c3DbgLastSerClk", ctx->LastSerClk);
    UkeI2cWriteParamDword(L"I2c3DbgLastSclCnt", ctx->LastSclCnt);
    UkeI2cWriteParamDword(L"I2c3DbgKickMStat", ctx->LastKickMStat);
    UkeI2cWriteParamDword(L"I2c3DbgKickGeniStat", ctx->LastKickGeniStat);
    UkeI2cWriteParamDword(L"I2c3DbgKickGeniIos", ctx->LastKickGeniIos);
    UkeI2cWriteParamDword(L"I2c3DbgKickTxStat", ctx->LastKickTxStat);
    UkeI2cWriteParamDword(L"I2c3DbgIsrRawM", ctx->LastIsrRawM);
    UkeI2cWriteParamDword(L"I2c3DbgIsrEnM", ctx->LastIsrEnM);
    UkeI2cWriteParamDword(L"I2c3DbgIsrRawS", ctx->LastIsrRawS);
    UkeI2cWriteParamDword(L"I2c3DbgIsrGeniStat", ctx->LastIsrGeniStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoMStat", ctx->LastTmoMStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoSStat", ctx->LastTmoSStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoGeniStat", ctx->LastTmoGeniStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoGeniIos", ctx->LastTmoGeniIos);
    UkeI2cWriteParamDword(L"I2c3DbgTmoSeIrqEn", ctx->LastTmoSeIrqEn);
    UkeI2cWriteParamDword(L"I2c3DbgTmoDmaMode", ctx->LastTmoDmaMode);
    UkeI2cWriteParamDword(L"I2c3DbgTmoTxStat", ctx->LastTmoTxStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoRxStat", ctx->LastTmoRxStat);
    UkeI2cWriteParamDword(L"I2c3DbgTmoMCmdCtrl", ctx->LastTmoMCmdCtrl);
    UkeI2cWriteParamDword(L"I2c3DbgDmaKickCount", ctx->DmaKickCount);
    UkeI2cWriteParamDword(L"I2c3DbgDmaMode", ctx->LastKickDmaMode);
    UkeI2cWriteParamDword(L"I2c3DbgDmaAddrLo", ctx->LastDmaAddrLo);
    UkeI2cWriteParamDword(L"I2c3DbgDmaLen", ctx->LastDmaLen);
    UkeI2cWriteParamDword(L"I2c3DbgDmaIsrTx", ctx->LastIsrDmaTx);
    UkeI2cWriteParamDword(L"I2c3DbgDmaIsrRx", ctx->LastIsrDmaRx);
    UkeI2cWriteParamDword(L"I2c3DbgDmaTmoTx", ctx->LastTmoDmaTx);
    UkeI2cWriteParamDword(L"I2c3DbgDmaTmoRx", ctx->LastTmoDmaRx);
    UkeI2cWriteParamDword(L"I2c3DbgDmaTmoLenIn", ctx->LastTmoDmaLenIn);
    UkeI2cWriteParamDword(L"I2c3DbgLastFinalStatus", ctx->LastFinalStatus);
    UkeI2cWriteParamDword(L"I2c3DbgUsePolled", ctx->UsePolledMode ? 1U : 0U);
    UkeI2cWriteParamDword(L"I2c3DbgPollFallback", ctx->PollFallbackCount);
    UkeI2cWriteParamDword(L"I2c3DbgPollXferCount", ctx->PollXferCount);
    UkeI2cWriteParamDword(L"I2c3DbgGicdGrp", ctx->GicdGrp);
    UkeI2cWriteParamDword(L"I2c3DbgGicdEn", ctx->GicdEn);
    UkeI2cWriteParamDword(L"I2c3DbgGicdPend", ctx->GicdPend);
    UkeI2cWriteParamDword(L"I2c3DbgGicdAct", ctx->GicdAct);
    UkeI2cWriteParamDword(L"I2c3DbgGicdRoute388", ctx->GicdRoute388);
    UkeI2cWriteParamDword(L"I2c3DbgGicdRoute385", ctx->GicdRoute385);
}

static BOOLEAN EvtInterruptIsr(_In_ WDFINTERRUPT Interrupt, _In_ ULONG MessageID)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(WdfInterruptGetDevice(Interrupt));
    uke_u32 rawM;
    uke_u32 enabled;
    uke_u32 rawS;
    uke_u32 dmaTx;
    uke_u32 dmaRx;
    uke_u32 status;

    UNREFERENCED_PARAMETER(MessageID);

    if (ctx->SeBase == NULL || !ctx->ClocksReady || !ctx->EngineUsable) {
        return FALSE;
    }

    ctx->IsrTotal++;
    rawM = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
    enabled = UkeRead32(ctx, UKE_GENI_M_IRQ_EN);
    rawS = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
    dmaTx = UkeRead32(ctx, UKE_SE_DMA_TX_IRQ_STAT);
    dmaRx = UkeRead32(ctx, UKE_SE_DMA_RX_IRQ_STAT);

    status = rawM & enabled;
    if (status == 0U && rawS == 0U && dmaTx == 0U && dmaRx == 0U) {
        ctx->IsrFalseCount++;
        return FALSE;
    }

    ctx->LastIsrRawM = rawM;
    ctx->LastIsrEnM = enabled;
    ctx->LastIsrRawS = rawS;
    ctx->LastIsrGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
    if (dmaTx != 0U) {
        ctx->LastIsrDmaTx = dmaTx;
    }
    if (dmaRx != 0U) {
        ctx->LastIsrDmaRx = dmaRx;
    }

    if (rawM != 0U) {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, rawM);
    }
    if (rawS != 0U) {
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, rawS);
    }
    if (dmaTx != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, dmaTx);
    }
    if (dmaRx != 0U) {
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, dmaRx);
    }
    KeMemoryBarrier();

    if (ctx->ActiveRequest != NULL && !ctx->SegmentAborted &&
        ctx->CurSegment < ctx->NumSegments && !ctx->SegmentFinished) {
        const UKE_I2C_SEGMENT *seg = &ctx->Segments[ctx->CurSegment];
        BOOLEAN isWrite = (seg->Mode == UKE_I2C_M_CMD_WRITE);

        if ((status & UKE_I2C_M_IRQ_ERROR_MASK) != 0U ||
            (ctx->CurSegIsDma &&
             ((dmaTx & UKE_SE_DMA_TX_IRQ_ERR_MASK) != 0U ||
              (dmaRx & (UKE_SE_DMA_RX_IRQ_ERR_MASK | UKE_SE_DMA_IRQ_SBE)) != 0U))) {
            ctx->CurStatus = ((status & UKE_M_IRQ_GP_IRQ_1_NACK) != 0U) ?
                STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
            ctx->SegmentFinished = TRUE;
            UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
            WdfInterruptQueueDpcForIsr(Interrupt);
            return TRUE;
        }

        if (ctx->CurSegIsDma) {
            uke_u32 dmaStat = isWrite ? dmaTx : dmaRx;
            if ((dmaStat & UKE_SE_DMA_IRQ_DONE) != 0U) {
                ctx->CurStatus = STATUS_SUCCESS;
                ctx->SegmentFinished = TRUE;
                UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
                WdfInterruptQueueDpcForIsr(Interrupt);
            }
        } else {
            BOOLEAN fifoHealthy = TRUE;
            if ((status & (UKE_M_IRQ_RX_FIFO_WM | UKE_M_IRQ_RX_FIFO_LAST | UKE_M_IRQ_CMD_DONE)) != 0U &&
                !isWrite) {
                fifoHealthy = UkeI2cDrainRxFifo(ctx, seg);
                UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, status & (UKE_M_IRQ_RX_FIFO_WM | UKE_M_IRQ_RX_FIFO_LAST));
            }

            if ((status & UKE_M_IRQ_TX_FIFO_WM) != 0U && isWrite) {
                UkeI2cPushTxFifo(ctx, seg);
                UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, UKE_M_IRQ_TX_FIFO_WM);
            }

            if (!fifoHealthy || (status & UKE_M_IRQ_CMD_DONE) != 0U) {
                ctx->CurStatus = fifoHealthy && (isWrite ? ctx->CurTxPos : ctx->CurRxPos) == seg->ByteLen
                    ? STATUS_SUCCESS : STATUS_IO_DEVICE_ERROR;
                ctx->SegmentFinished = TRUE;
                UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
                WdfInterruptQueueDpcForIsr(Interrupt);
            }
        }
    }

    return TRUE;
}

static VOID EvtInterruptDpc(_In_ WDFINTERRUPT Interrupt, _In_ WDFOBJECT AssociatedObject)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(WdfInterruptGetDevice(Interrupt));
    NTSTATUS segSt;
    BOOLEAN finishNow = FALSE;
    uke_u32 nextDelay = 0U;

    UNREFERENCED_PARAMETER(AssociatedObject);

    WdfSpinLockAcquire(ctx->ReqLock);
    ctx->DpcCount++;
    if (ctx->ActiveRequest == NULL || ctx->Completing || !ctx->SegmentFinished) {
        WdfSpinLockRelease(ctx->ReqLock);
        return;
    }

    segSt = ctx->CurStatus;
    if (!NT_SUCCESS(segSt) || (ctx->CurSegment + 1U) >= ctx->NumSegments) {
        ctx->Completing = TRUE;
        finishNow = TRUE;
    } else {
        ctx->CurSegment++;
        ctx->SegmentFinished = FALSE;
        nextDelay = ctx->Segments[ctx->CurSegment].DelayInUs;
    }
    WdfSpinLockRelease(ctx->ReqLock);

    if (finishNow) {
        if (!NT_SUCCESS(segSt)) {
            WdfInterruptSynchronize(ctx->Interrupt, UkeI2cAbortSync, ctx);
        } else {
            ctx->BusInStretch = 0U;
        }
        UkeI2cCompleteRequest(ctx, NT_SUCCESS(segSt) ? STATUS_SUCCESS : segSt);
        return;
    }

    if (nextDelay > 0U) {
        uke_u32 d = (nextDelay > 500U) ? 500U : nextDelay;
        KeStallExecutionProcessor(d);
    }
    (void)WdfInterruptSynchronize(ctx->Interrupt, UkeI2cKickSegmentSync, ctx);
}

static VOID EvtWatchdogTimer(_In_ WDFTIMER Timer)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(WdfTimerGetParentObject(Timer));
    BOOLEAN curIsWrite = FALSE;

    WdfSpinLockAcquire(ctx->ReqLock);
    if (ctx->ActiveRequest == NULL || ctx->Completing || ctx->ActiveSeq != ctx->TimerSeq) {
        WdfSpinLockRelease(ctx->ReqLock);
        return;
    }
    ctx->Completing = TRUE;
    if (ctx->CurSegment < ctx->NumSegments) {
        curIsWrite = (ctx->Segments[ctx->CurSegment].Mode == UKE_I2C_M_CMD_WRITE);
    }
    WdfSpinLockRelease(ctx->ReqLock);

    ctx->TmoCount++;
    {
        BOOLEAN canPollFallback = FALSE;
        if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
            ctx->LastTmoMStat = UkeRead32(ctx, UKE_GENI_M_IRQ_STATUS);
            ctx->LastTmoSStat = UkeRead32(ctx, UKE_GENI_S_IRQ_STATUS);
            ctx->LastTmoGeniStat = UkeRead32(ctx, UKE_GENI_STATUS);
            ctx->LastTmoGeniIos = UkeRead32(ctx, UKE_GENI_IOS);
            ctx->LastTmoSeIrqEn = UkeRead32(ctx, UKE_GENI_SE_IRQ_EN);
            ctx->LastTmoDmaMode = UkeRead32(ctx, UKE_GENI_DMA_MODE_EN);
            ctx->LastTmoTxStat = UkeRead32(ctx, UKE_GENI_TX_FIFO_STATUS);
            ctx->LastTmoRxStat = UkeRead32(ctx, UKE_GENI_RX_FIFO_STATUS);
            ctx->LastTmoMCmdCtrl = UkeRead32(ctx, UKE_GENI_M_CMD_CTRL_REG);
            ctx->LastTmoDmaTx = UkeRead32(ctx, UKE_SE_DMA_TX_IRQ_STAT);
            ctx->LastTmoDmaRx = UkeRead32(ctx, UKE_SE_DMA_RX_IRQ_STAT);
            ctx->LastTmoDmaLenIn = UkeRead32(ctx, curIsWrite ? UKE_SE_DMA_TX_LEN_IN : UKE_SE_DMA_RX_LEN_IN);
            if (ctx->IsrTotal == ctx->KickStartIsrTotal &&
                (ctx->LastTmoMStat & UkeI2cSelectMIrqMask(0)) != 0U &&
                ctx->PollWorkItem != NULL) {
                canPollFallback = TRUE;
            }
        }
        WdfInterruptSynchronize(ctx->Interrupt, UkeI2cAbortSync, ctx);
        if (canPollFallback) {
            ctx->UsePolledMode = TRUE;
            ctx->PollFallbackCount++;
            WdfSpinLockAcquire(ctx->ReqLock);
            ctx->Completing = FALSE;
            ctx->CurSegment = 0U;
            ctx->SegmentFinished = FALSE;
            ctx->SegmentAborted = FALSE;
            WdfSpinLockRelease(ctx->ReqLock);
            WdfWorkItemEnqueue(ctx->PollWorkItem);
            return;
        }
    }
    UkeI2cCompleteRequest(ctx, STATUS_IO_TIMEOUT);
}

static VOID UkeI2cProcessTransferListImpl(
    _In_ WDFDEVICE Controller,
    _In_ SPBTARGET Target,
    _In_ SPBREQUEST Request,
    _In_ ULONG TransferCount
)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Controller);
    UKE_I2C_SEGMENT segs[UKE_I2C_MAX_SEGMENTS];
    uke_u32 totalTx = 0U;
    uke_u32 totalFifoRx = 0U;
    uke_u32 totalDmaRx = 0U;
    NTSTATUS st;
    ULONG i;

    RtlZeroMemory(segs, sizeof(segs));

    if (!ctx->ClocksReady || !ctx->EngineUsable) {
        SpbRequestComplete(Request, STATUS_NOT_SUPPORTED);
        return;
    }
    if (TransferCount == 0U || TransferCount > UKE_I2C_MAX_SEGMENTS) {
        SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    for (i = 0U; i < TransferCount; ++i) {
        SPB_TRANSFER_DESCRIPTOR desc;
        PMDL mdl = NULL;
        uke_u32 len;

        SPB_TRANSFER_DESCRIPTOR_INIT(&desc);
        SpbRequestGetTransferParameters(Request, i, &desc, &mdl);
        if (desc.TransferLength > UKE_I2C_DMA_BUF_BYTES || (desc.TransferLength != 0U && mdl == NULL)) {
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
        len = (uke_u32)desc.TransferLength;
        segs[i].ByteLen = len;
        segs[i].DelayInUs = desc.DelayInUs;
        segs[i].Stretch = (i + 1U < TransferCount) ? 1U : 0U;

        if (desc.Direction == SpbTransferDirectionToDevice) {
            segs[i].Mode = UKE_I2C_M_CMD_WRITE;
            segs[i].BufOffset = totalTx;
            totalTx += len;
        } else if (desc.Direction == SpbTransferDirectionFromDevice) {
            segs[i].Mode = UKE_I2C_M_CMD_READ;
            segs[i].RxMdl = mdl;
            if (UkeI2cShouldUseDma(len) != 0) {
                uke_u32 aligned = (totalDmaRx + 63U) & ~63U;
                segs[i].BufOffset = aligned;
                totalDmaRx = aligned + len;
            } else {
                segs[i].BufOffset = totalFifoRx;
                totalFifoRx += len;
            }
        } else {
            SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
            return;
        }
    }

    if (totalTx > UKE_I2C_DMA_BUF_BYTES ||
        totalDmaRx > UKE_I2C_DMA_BUF_BYTES ||
        totalFifoRx > (uke_u32)sizeof(ctx->FifoRxBuf)) {
        SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }
    if (ctx->TxBounce == NULL || ctx->RxBounce == NULL ||
        ctx->TxBounceMdl == NULL || ctx->RxBounceMdl == NULL) {
        SpbRequestComplete(Request, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }

    for (i = 0U; i < TransferCount; ++i) {
        if (segs[i].Mode == UKE_I2C_M_CMD_WRITE && segs[i].ByteLen > 0U) {
            SPB_TRANSFER_DESCRIPTOR desc;
            PMDL mdl = NULL;
            SPB_TRANSFER_DESCRIPTOR_INIT(&desc);
            SpbRequestGetTransferParameters(Request, i, &desc, &mdl);
            if (mdl == NULL) {
                SpbRequestComplete(Request, STATUS_INVALID_PARAMETER);
                return;
            }
            st = UkeI2cCopyMdl(mdl, ctx->TxBounce + segs[i].BufOffset, segs[i].ByteLen, FALSE);
            if (!NT_SUCCESS(st)) {
                SpbRequestComplete(Request, st);
                return;
            }
        }
    }

    if (totalTx > 0U) {
        KeMemoryBarrier();
        KeFlushIoBuffers(ctx->TxBounceMdl, FALSE, TRUE);
    }
    if (totalDmaRx > 0U) {
        KeMemoryBarrier();
        KeFlushIoBuffers(ctx->RxBounceMdl, FALSE, TRUE);
        KeFlushIoBuffers(ctx->RxBounceMdl, TRUE, TRUE);
    }
    if (totalTx > 0U || totalDmaRx > 0U) {
        KeMemoryBarrier();
    }

    {
        uke_u32 localSeq;

        if (!ExAcquireRundownProtection(&ctx->IoRundown)) {
            SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
            return;
        }
        WdfSpinLockAcquire(ctx->ReqLock);
        if (ctx->ActiveRequest != NULL) {
            WdfSpinLockRelease(ctx->ReqLock);
            ExReleaseRundownProtection(&ctx->IoRundown);
            SpbRequestComplete(Request, STATUS_DEVICE_BUSY);
            return;
        }
        ctx->RequestCounter++;
        if (ctx->RequestCounter == 0U) {
            ctx->RequestCounter = 1U;
        }
        localSeq = ctx->RequestCounter;
        ctx->ActiveRequest = Request;
        ctx->ActiveSeq = localSeq;
        ctx->TimerSeq = localSeq;
        ctx->ActiveParams = UkeI2cGetTargetCtx(Target)->Params;
        ctx->NumSegments = (uke_u32)TransferCount;
        ctx->CurSegment = 0U;
        ctx->SegmentFinished = FALSE;
        ctx->SegmentAborted = FALSE;
        ctx->Completing = FALSE;
        ctx->CurSegIsDma = FALSE;
        ctx->HasDmaRx = (totalDmaRx > 0U);
        for (i = 0U; i < TransferCount; ++i) {
            ctx->Segments[i] = segs[i];
        }
        WdfSpinLockRelease(ctx->ReqLock);

        if (ctx->UsePolledMode) {
            if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                UkeI2cExecutePolled(ctx);
            } else if (ctx->PollWorkItem != NULL) {
                WdfWorkItemEnqueue(ctx->PollWorkItem);
            } else {
                UkeI2cCompleteRequest(ctx, STATUS_UNSUCCESSFUL);
            }
        } else {
            if (segs[0].DelayInUs > 0U) {
                KeStallExecutionProcessor((segs[0].DelayInUs > 500U) ? 500U : segs[0].DelayInUs);
            }
            WdfTimerStart(ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(UKE_I2C_TIMEOUT_MS));
            if (!WdfInterruptSynchronize(ctx->Interrupt, UkeI2cKickSegmentSync, ctx)) {
                BOOLEAN claim = FALSE;
                WdfSpinLockAcquire(ctx->ReqLock);
                if (ctx->ActiveRequest != NULL && !ctx->Completing && ctx->ActiveSeq == localSeq) {
                    ctx->Completing = TRUE;
                    claim = TRUE;
                }
                WdfSpinLockRelease(ctx->ReqLock);
                if (claim) {
                    UkeI2cCompleteRequest(ctx, STATUS_UNSUCCESSFUL);
                }
            }
        }
    }
}

static VOID UkeI2cProcessTransferList(
    _In_ WDFDEVICE Controller,
    _In_ SPBTARGET Target,
    _In_ SPBREQUEST Request,
    _In_ ULONG TransferCount
)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Controller);
    if (ctx == NULL || !ctx->EngineUsable || InterlockedCompareExchange(&ctx->InD0, 0, 0) == 0) {
        SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    if (!ExAcquireRundownProtection(&ctx->IoRundown)) {
        SpbRequestComplete(Request, STATUS_DEVICE_NOT_READY);
        return;
    }
    UkeI2cProcessTransferListImpl(Controller, Target, Request, TransferCount);
    ExReleaseRundownProtection(&ctx->IoRundown);
}

static NTSTATUS EvtSpbTargetConnect(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target)
{
    SPB_CONNECTION_PARAMETERS conn;
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER rhProps;
    PPNP_SERIAL_BUS_DESCRIPTOR rawDesc;
    PUKE_I2C_TARGET_CTX tCtx = UkeI2cGetTargetCtx(Target);
    ULONG rhLen;

    UNREFERENCED_PARAMETER(Controller);

    UkeI2cWriteParamDword(L"TargetConnectCount", (ULONG)(++g_UkeI2cTargetConnectCount));
    UkeI2cWriteParamDword(L"TargetConnectStep", 1U);

    SPB_CONNECTION_PARAMETERS_INIT(&conn);
    SpbTargetGetConnectionParameters(Target, &conn);
    if (conn.ConnectionParameters == NULL) {
        return UkeI2cFailTargetConnect(2U);
    }

    rhProps = (PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER)conn.ConnectionParameters;
    rhLen = rhProps->PropertiesLength;
    UkeI2cWriteParamDword(L"TargetRhVersion", rhProps->Version);
    UkeI2cWriteParamDword(L"TargetRhPropLen", rhLen);
    if (rhLen < (ULONG)sizeof(PNP_SERIAL_BUS_DESCRIPTOR) || rhLen > 0x10000U) {
        return UkeI2cFailTargetConnect(3U);
    }

    rawDesc = (PPNP_SERIAL_BUS_DESCRIPTOR)&rhProps->ConnectionProperties[0];
    UkeI2cWriteParamDword(L"TargetDescTag", (ULONG)rawDesc->Tag);
    UkeI2cWriteParamDword(L"TargetDescBusType", (ULONG)rawDesc->SerialBusType);
    UkeI2cWriteParamDword(L"TargetDescLen", (ULONG)rawDesc->Length);

    if (!UkeI2cParseRhConnectionProperties((const uke_u8 *)rhProps, (uke_u32)(8U + rhLen), &tCtx->Params)) {
        return UkeI2cFailTargetConnect(4U);
    }

    UkeI2cWriteParamDword(L"TargetSpeedHz", tCtx->Params.ConnectionSpeed);
    UkeI2cWriteParamDword(L"TargetSlaveAddr", (ULONG)tCtx->Params.SlaveAddress);
    UkeI2cWriteParamDword(L"TargetConnectStep", 5U);
    UkeI2cWriteParamDword(L"TargetConnectStatus", (ULONG)STATUS_SUCCESS);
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
    UkeI2cProcessTransferList(Controller, Target, Request, 1U);
}

static VOID EvtSpbIoWrite(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST Request, _In_ size_t Length)
{
    UNREFERENCED_PARAMETER(Length);
    UkeI2cProcessTransferList(Controller, Target, Request, 1U);
}

static VOID EvtSpbIoSequence(_In_ WDFDEVICE Controller, _In_ SPBTARGET Target, _In_ SPBREQUEST Request, _In_ ULONG TransferCount)
{
    UkeI2cProcessTransferList(Controller, Target, Request, TransferCount);
}

static VOID UkeI2cProbeI2caNfc57(_In_ PUKE_I2C_DEV_CTX Ctx)
{
    UKE_I2C_TIMING_SPEC timing;
    uke_u32 mStat, rxWord = 0U, tries;
    NTSTATUS st = STATUS_IO_TIMEOUT;
    uke_u8 txBytes[2] = { 0xFFU, 0xFFU };
    uke_u8 rxVal = 0U;

    /* Read-only 1-shot fm19511 probe on I2CA @ 0x57: write [0xFF, 0xFF], then read 1 byte. */
    UkeI2cSelectTiming(400000U, &timing);
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_DMA_MODE_EN, 0U);
    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    UkeWrite32(Ctx, UKE_GENI_TX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG0, UKE_PACKING_8BIT_CFG0);
    UkeWrite32(Ctx, UKE_GENI_RX_PACKING_CFG1, UKE_PACKING_8BIT_CFG1);
    UkeWrite32(Ctx, UKE_GENI_CLK_SEL, 0U);
    UkeWrite32(Ctx, UKE_GENI_SER_M_CLK_CFG, UkeI2cBuildSerClkCfg(&timing));
    UkeWrite32(Ctx, UKE_I2C_SCL_COUNTERS, UkeI2cBuildSclCounters(&timing));
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);

    /* Phase 1: write 2-byte address 0xFFFF with STOP (matching fm19511_read_reg) */
    UkeWrite32(Ctx, UKE_I2C_TX_TRANS_LEN, 2U);
    UkeWrite32(Ctx, UKE_I2C_RX_TRANS_LEN, 0U);
    UkeWrite32(Ctx, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(UKE_I2C_M_CMD_WRITE, 0x57U, 0U));
    KeMemoryBarrier();
    UkeWrite32(Ctx, UKE_GENI_TX_FIFO0, UkeI2cPackFifoWord(txBytes, 2U));

    for (tries = 0U; tries < 500U; ++tries) {
        mStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
        if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) {
            st = ((mStat & UKE_M_IRQ_GP_IRQ_1_NACK) != 0U) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
            break;
        }
        if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) {
            st = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(20U);
    }

    if (!NT_SUCCESS(st)) {
        UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        KeStallExecutionProcessor(200U);
        if ((UkeRead32(Ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
            UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            KeStallExecutionProcessor(200U);
        }
        UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeI2cWriteParamDword(L"I2caNfc57Status", (ULONG)st);
        UkeI2cWriteParamDword(L"I2caNfc57Val", 0xFFFFFFFFU);
        return;
    }

    /* Phase 2: read 1 byte back from 0x57 */
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_I2C_TX_TRANS_LEN, 0U);
    UkeWrite32(Ctx, UKE_I2C_RX_TRANS_LEN, 1U);
    UkeWrite32(Ctx, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(UKE_I2C_M_CMD_READ, 0x57U, 0U));
    KeMemoryBarrier();

    st = STATUS_IO_TIMEOUT;
    for (tries = 0U; tries < 500U; ++tries) {
        mStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
        if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) {
            st = ((mStat & UKE_M_IRQ_GP_IRQ_1_NACK) != 0U) ? STATUS_NO_SUCH_DEVICE : STATUS_IO_DEVICE_ERROR;
            break;
        }
        if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) {
            if ((UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS) & 0x01FFFFFFU) > 0U) {
                rxWord = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
                UkeI2cUnpackFifoWord(rxWord, &rxVal, 1U);
            }
            st = STATUS_SUCCESS;
            break;
        }
        KeStallExecutionProcessor(20U);
    }

    if (!NT_SUCCESS(st)) {
        UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        KeStallExecutionProcessor(200U);
    }
    UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeI2cWriteParamDword(L"I2caNfc57Status", (ULONG)st);
    UkeI2cWriteParamDword(L"I2caNfc57Val", (ULONG)rxVal);

    /* Phase 3: Read 8-byte Type-2 NFC UID/header from FM19511 EEPROM offset 0x0000 */
    if (NT_SUCCESS(st)) {
        uke_u8 addr0[2] = { 0x00U, 0x00U };
        uke_u8 uidBuf[8] = { 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U };
        NTSTATUS ust = STATUS_IO_TIMEOUT;

        UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(Ctx, UKE_I2C_TX_TRANS_LEN, 2U);
        UkeWrite32(Ctx, UKE_I2C_RX_TRANS_LEN, 0U);
        UkeWrite32(Ctx, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(UKE_I2C_M_CMD_WRITE, 0x57U, 0U));
        KeMemoryBarrier();
        UkeWrite32(Ctx, UKE_GENI_TX_FIFO0, UkeI2cPackFifoWord(addr0, 2U));
        for (tries = 0U; tries < 500U; ++tries) {
            mStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
            if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) { ust = STATUS_IO_DEVICE_ERROR; break; }
            if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) { ust = STATUS_SUCCESS; break; }
            KeStallExecutionProcessor(20U);
        }
        if (NT_SUCCESS(ust)) {
            UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
            UkeWrite32(Ctx, UKE_I2C_TX_TRANS_LEN, 0U);
            UkeWrite32(Ctx, UKE_I2C_RX_TRANS_LEN, 8U);
            UkeWrite32(Ctx, UKE_GENI_M_CMD0, UkeI2cBuildMCmd0(UKE_I2C_M_CMD_READ, 0x57U, 0U));
            KeMemoryBarrier();
            ust = STATUS_IO_TIMEOUT;
            for (tries = 0U; tries < 500U; ++tries) {
                mStat = UkeRead32(Ctx, UKE_GENI_M_IRQ_STATUS);
                if ((mStat & UKE_I2C_M_IRQ_ERROR_MASK) != 0U) { ust = STATUS_IO_DEVICE_ERROR; break; }
                if ((mStat & UKE_M_IRQ_CMD_DONE) != 0U) {
                    uke_u32 avail = UkeRead32(Ctx, UKE_GENI_RX_FIFO_STATUS) & 0x01FFFFFFU;
                    if (avail >= 2U) {
                        uke_u32 w0 = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
                        uke_u32 w1 = UkeRead32(Ctx, UKE_GENI_RX_FIFO0);
                        UkeI2cUnpackFifoWord(w0, uidBuf + 0U, 4U);
                        UkeI2cUnpackFifoWord(w1, uidBuf + 4U, 4U);
                        UkeI2cWriteParamDword(L"I2caNfc57UidLo", (ULONG)w0);
                        UkeI2cWriteParamDword(L"I2caNfc57UidHi", (ULONG)w1);
                    }
                    ust = STATUS_SUCCESS;
                    break;
                }
                KeStallExecutionProcessor(20U);
            }
        }
        if (!NT_SUCCESS(ust)) {
            UkeWrite32(Ctx, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
            KeStallExecutionProcessor(200U);
        }
        UkeWrite32(Ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(Ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeI2cWriteParamDword(L"I2caNfc57UidStatus", (ULONG)ust);
    }
}

static BOOLEAN UkeI2cMaskIrqsSynced(_In_opt_ WDFINTERRUPT Interrupt, _In_ WDFCONTEXT Context)
{
    PUKE_I2C_DEV_CTX ctx = (PUKE_I2C_DEV_CTX)Context;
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
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(AssociatedDevice);
    (void)UkeI2cMaskIrqsSynced(Interrupt, ctx);
    return STATUS_SUCCESS;
}

static VOID UkeI2cQuiesceEngine(_In_ PUKE_I2C_DEV_CTX ctx)
{
    BOOLEAN active = FALSE;
    BOOLEAN dmaOn = FALSE;

    if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
        active = ((UkeRead32(ctx, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) || ctx->CurSegIsDma;
        dmaOn = ctx->CurSegIsDma || ((UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & 1U) != 0U);
    }

    /* Called only from EvtDeviceD0Exit / EvtDeviceReleaseHardware after KMDF has
     * already disabled and disconnected the interrupt (never call WdfInterruptSynchronize here). */
    (void)UkeI2cMaskIrqsSynced(NULL, ctx);
    if (active) {
        (void)UkeI2cAbortSync(NULL, ctx);
    }

    if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
        if (dmaOn) {
            UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
            UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
            UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
        }
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    }
}

static NTSTATUS EvtDevicePrepareHardware(
    _In_ WDFDEVICE Device,
    _In_ WDFCMRESLIST ResourcesRaw,
    _In_ WDFCMRESLIST ResourcesTranslated
)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Device);
    ULONG i, count = WdfCmResourceListGetCount(ResourcesTranslated);
    BOOLEAN foundMem = FALSE;
    BOOLEAN foundInt = FALSE;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    ctx->ClocksReady = FALSE;
    ctx->EngineUsable = FALSE;

    for (i = 0U; i < count; ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory && !foundMem && desc->u.Memory.Length >= UKE_GENI_SE_SPAN) {
            ctx->SePhysBase = desc->u.Memory.Start;
            ctx->SeSpan = desc->u.Memory.Length;
            ctx->SeBase = (volatile ULONG *)MmMapIoSpaceEx(ctx->SePhysBase, ctx->SeSpan, PAGE_READWRITE | PAGE_NOCACHE);
            if (ctx->SeBase == NULL) {
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            foundMem = TRUE;
        } else if (desc->Type == CmResourceTypeInterrupt && !foundInt) {
            if (ctx->Interrupt == NULL) {
                WDF_INTERRUPT_CONFIG irqCfg;
                WDF_INTERRUPT_CONFIG_INIT(&irqCfg, EvtInterruptIsr, EvtInterruptDpc);
                irqCfg.EvtInterruptDisable = EvtInterruptDisable;
                irqCfg.InterruptRaw = WdfCmResourceListGetDescriptor(ResourcesRaw, i);
                irqCfg.InterruptTranslated = desc;
                status = WdfInterruptCreate(Device, &irqCfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Interrupt);
                if (!NT_SUCCESS(status)) {
                    return status;
                }
            }
            foundInt = TRUE;
        }
    }

    if (!foundMem || !foundInt) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    status = UkeArbClientConnectWithRetry(&ctx->Arb, &GUID_UKE_ARB_CLIENT_I2C, "uke-qup-i2c", 5000U);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = UkeI2cEnableClocksAndPins(ctx);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    {
        uke_u32 fwRevisionRo = UkeRead32(ctx, UKE_GENI_IF_DISABLE_RO);
        uke_u32 dmaIfEnRo = UkeRead32(ctx, UKE_GENI_DMA_IF_EN_RO);
        PHYSICAL_ADDRESS wrapPa;
        volatile ULONG *wrapBase;
        uke_u32 qupHwVer = 0U;

        ctx->HwProto = (fwRevisionRo >> 8) & 0xFFU;
        if (UkeI2cIsEngineUsable(fwRevisionRo, dmaIfEnRo) == 0) {
            if ((uke_u64)ctx->SePhysBase.QuadPart == 0x00A8C000ULL) {
                UkeI2cWriteParamDword(L"I2c3HwProto", ctx->HwProto);
                UkeI2cWriteParamDword(L"I2c3PrepDmaIfEn", dmaIfEnRo);
            }
            ctx->EngineUsable = FALSE;
            return STATUS_SUCCESS;
        }

        /* Safe after all 5 wrap+SE clock domains unhalted & engine verified HLOS non-GSI I2C. */
        wrapPa.QuadPart = (LONGLONG)ctx->WrapSpec.WrapPhysBase;
        wrapBase = (volatile ULONG *)MmMapIoSpaceEx(wrapPa, 0x1000U, PAGE_READWRITE | PAGE_NOCACHE);
        if (wrapBase != NULL) {
            qupHwVer = wrapBase[UKE_QUP_WRAP_HW_VER_REG / 4U];
            MmUnmapIoSpace((PVOID)wrapBase, 0x1000U);
        }

        /* Exact qcom-geni-se geni_se_init sequence with idle IRQs masked until segment kick */
        UkeWrite32(ctx, UKE_GENI_GSI_EVENT_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_M_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_EN, 0U);
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_CGC_CTRL, UkeRead32(ctx, UKE_GENI_CGC_CTRL) | 0x7FU);
        UkeWrite32(ctx, UKE_SE_DMA_GENERAL_CFG, UkeRead32(ctx, UKE_SE_DMA_GENERAL_CFG) | 0xFU);
        UkeWrite32(ctx, UKE_GENI_OUTPUT_CTRL, 0x7FU);
        UkeWrite32(ctx, UKE_GENI_FORCE_DEFAULT_REG, 1U);
        UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, UkeRead32(ctx, UKE_GENI_SE_IRQ_EN) | 0xFU);
        UkeWrite32(ctx, UKE_GENI_DMA_MODE_EN, UkeRead32(ctx, UKE_GENI_DMA_MODE_EN) & ~1U);
        UkeWrite32(ctx, UKE_GENI_GSI_EVENT_EN, 0U);

        ctx->TxFifoDepth = UkeI2cDecodeFifoDepth(qupHwVer, UkeRead32(ctx, UKE_GENI_HW_PARAM_0));
        ctx->RxFifoDepth = UkeI2cDecodeFifoDepth(qupHwVer, UkeRead32(ctx, UKE_GENI_HW_PARAM_1));
        UkeWrite32(ctx, UKE_GENI_RX_WATERMARK, 0U);
        UkeWrite32(ctx, UKE_GENI_RX_RFR_WATERMARK, (ctx->RxFifoDepth >= 2U) ? (ctx->RxFifoDepth - 2U) : 0U);
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        KeMemoryBarrier();
        KeStallExecutionProcessor(10U);
    }

    if ((uke_u64)ctx->SePhysBase.QuadPart == 0x00A8C000ULL) {
        UkeI2cWriteParamDword(L"I2c3HwProto", ctx->HwProto);
        UkeI2cWriteParamDword(L"I2c3TxFifoDepth", ctx->TxFifoDepth);
        UkeI2cWriteParamDword(L"I2c3PrepGeniStat", UkeRead32(ctx, UKE_GENI_STATUS));
        UkeI2cWriteParamDword(L"I2c3PrepDmaIfEn", UkeRead32(ctx, UKE_GENI_DMA_IF_EN_RO));
        UkeI2cWriteParamDword(L"I2c3PrepGeniIos", UkeRead32(ctx, UKE_GENI_IOS));
        UkeI2cWriteParamDword(L"I2c3PrepSeIrqEn", UkeRead32(ctx, UKE_GENI_SE_IRQ_EN));
        UkeI2cWriteParamDword(L"I2c3PrepDmaMode", UkeRead32(ctx, UKE_GENI_DMA_MODE_EN));
    }

    status = UkeI2cAllocContigBuffer(UKE_I2C_DMA_BUF_BYTES, &ctx->TxBounce, &ctx->TxBouncePhys, &ctx->TxBounceMdl);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    status = UkeI2cAllocContigBuffer(UKE_I2C_DMA_BUF_BYTES, &ctx->RxBounce, &ctx->RxBouncePhys, &ctx->RxBounceMdl);
    if (!NT_SUCCESS(status)) {
        UkeI2cFreeContigBuffer(UKE_I2C_DMA_BUF_BYTES, &ctx->TxBounce, &ctx->TxBouncePhys, &ctx->TxBounceMdl);
        return status;
    }

    ctx->EngineUsable = TRUE;
    if ((uke_u64)ctx->SePhysBase.QuadPart == 0x00890000ULL) {
        UkeI2cProbeI2caNfc57(ctx);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE PreviousState)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Device);
    if (ctx->SeBase != NULL && ctx->ClocksReady && ctx->EngineUsable) {
        UkeWrite32(ctx, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
        UkeWrite32(ctx, UKE_GENI_SE_IRQ_EN, 0xFFFFFFFFU);
    }
    ExReInitializeRundownProtection(&ctx->IoRundown);
    InterlockedExchange(&ctx->InD0, 1);
    UKE_TRACE_POWER(g_UkeI2cTrace, "D0Entry", (ULONG)PreviousState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(_In_ WDFDEVICE Device, _In_ WDF_POWER_DEVICE_STATE TargetState)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Device);
    BOOLEAN completeStranded = FALSE;

    InterlockedExchange(&ctx->InD0, 0);
    ExWaitForRundownProtectionRelease(&ctx->IoRundown);

    WdfTimerStop(ctx->WatchdogTimer, TRUE);
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }
    UkeI2cQuiesceEngine(ctx);

    WdfSpinLockAcquire(ctx->ReqLock);
    if (ctx->ActiveRequest != NULL && !ctx->Completing) {
        ctx->Completing = TRUE;
        completeStranded = TRUE;
    }
    WdfSpinLockRelease(ctx->ReqLock);
    if (completeStranded) {
        UkeI2cCompleteRequest(ctx, STATUS_DEVICE_POWERED_OFF);
    }

    UKE_TRACE_POWER(g_UkeI2cTrace, "D0Exit", (ULONG)TargetState, STATUS_SUCCESS);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceReleaseHardware(_In_ WDFDEVICE Device, _In_ WDFCMRESLIST ResourcesTranslated)
{
    PUKE_I2C_DEV_CTX ctx = UkeI2cGetDevCtx(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    WdfTimerStop(ctx->WatchdogTimer, TRUE);
    if (ctx->PollWorkItem != NULL) {
        WdfWorkItemFlush(ctx->PollWorkItem);
    }
    if (ctx->TelemetryWorkItem != NULL) {
        WdfWorkItemFlush(ctx->TelemetryWorkItem);
    }
    /* S7: Mask IRQs & abort GENI strictly BEFORE freeing DMA bounce buffers (interrupt already disconnected). */
    UkeI2cQuiesceEngine(ctx);
    UkeI2cFreeContigBuffer(UKE_I2C_DMA_BUF_BYTES, &ctx->TxBounce, &ctx->TxBouncePhys, &ctx->TxBounceMdl);
    UkeI2cFreeContigBuffer(UKE_I2C_DMA_BUF_BYTES, &ctx->RxBounce, &ctx->RxBouncePhys, &ctx->RxBounceMdl);
    if (ctx->SeBase != NULL) {
        MmUnmapIoSpace((PVOID)ctx->SeBase, ctx->SeSpan);
        ctx->SeBase = NULL;
    }
    ctx->ClocksReady = FALSE;
    ctx->EngineUsable = FALSE;
    UkeArbClientDisconnect(&ctx->Arb, TRUE);
    UKE_TRACE_LIFECYCLE(g_UkeI2cTrace, "ReleaseHardware", STATUS_SUCCESS, 0U);

    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit)
{
    NTSTATUS status;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpCfg;
    WDF_OBJECT_ATTRIBUTES devAttrs, targetAttrs, timerAttrs, lockAttrs;
    WDF_TIMER_CONFIG timerCfg;
    SPB_CONTROLLER_CONFIG spbCfg;
    WDFDEVICE device;
    PUKE_I2C_DEV_CTX ctx;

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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, UKE_I2C_DEV_CTX);
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    ctx = UkeI2cGetDevCtx(device);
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

    {
        WDF_WORKITEM_CONFIG wiCfg;
        WDF_OBJECT_ATTRIBUTES wiAttrs;
        WDF_WORKITEM_CONFIG_INIT(&wiCfg, EvtPollWorkItem);
        wiCfg.AutomaticSerialization = FALSE;
        WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);
        wiAttrs.ParentObject = device;
        status = WdfWorkItemCreate(&wiCfg, &wiAttrs, &ctx->PollWorkItem);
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

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&targetAttrs, UKE_I2C_TARGET_CTX);
    SpbControllerSetTargetAttributes(device, &targetAttrs);

    return STATUS_SUCCESS;
}

static VOID EvtDriverUnload(_In_ WDFDRIVER Driver)
{
    UNREFERENCED_PARAMETER(Driver);
    UKE_TRACE_UNREGISTER(g_UkeI2cTrace);
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    UKE_TRACE_REGISTER(g_UkeI2cTrace);
    UkeI2cInitTelemetryPath(RegistryPath);
    UkeI2cWriteParamDword(L"TargetConnectCount", 0U);
    UkeI2cWriteParamDword(L"TargetConnectStep", 0U);
    UkeI2cWriteParamDword(L"TargetConnectStatus", 0U);

    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    config.EvtDriverUnload = EvtDriverUnload;
    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        UKE_TRACE_UNREGISTER(g_UkeI2cTrace);
    }
    return status;
}
