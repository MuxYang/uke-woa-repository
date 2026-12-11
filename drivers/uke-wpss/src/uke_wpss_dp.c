// SPDX-License-Identifier: MIT
#include "uke_wpss_dp.h"

#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
#include <intrin.h>
#endif

/* =========================================================================
 * Low-Level MMIO, Barrier & Zero-CRT Helpers
 * ========================================================================= */

static UINT32 UkeDpRead32(const volatile UINT8 *barVa, UINT32 barOff)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return (UINT32)READ_REGISTER_ULONG((volatile ULONG *)(barVa + barOff));
#else
    return *(const volatile UINT32 *)(barVa + barOff);
#endif
}

static void UkeDpWrite32(volatile UINT8 *barVa, UINT32 barOff, UINT32 val)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_ULONG((volatile ULONG *)(barVa + barOff), (ULONG)val);
#else
    *(volatile UINT32 *)(barVa + barOff) = val;
#endif
}

static void UkeDpBarrierSt(void)
{
#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
    __dsb(_ARM64_BARRIER_OSHST);
#elif defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#endif
}

static void UkeDpZeroMem(void *dst, UINT32 size)
{
    UINT8 *p = (UINT8 *)dst;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void UkeDpCopyMem(UINT8 *dst, const UINT8 *src, UINT32 len)
{
    UINT32 i;
    for (i = 0U; i < len; ++i) {
        dst[i] = src[i];
    }
}

static void UkeDpWriteLe16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
}

static void UkeDpWriteLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
    p[2] = (UINT8)((v >> 16U) & 0xFFU);
    p[3] = (UINT8)((v >> 24U) & 0xFFU);
}

static UINT16 UkeDpReadLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8U));
}

static UINT32 UkeDpReadLe32(const UINT8 *p)
{
    return (UINT32)p[0] |
           ((UINT32)p[1] << 8U) |
           ((UINT32)p[2] << 16U) |
           ((UINT32)p[3] << 24U);
}

static UINT64 UkeDpNowUs(const UKE_DP_STATE *dp)
{
    if (dp != 0 && dp->Ops.GetTimeUs != 0) {
        return dp->Ops.GetTimeUs(dp->Ops.UserCtx);
    }
    return 0ULL;
}

static void UkeDpDelayUs(const UKE_DP_STATE *dp, UINT32 us)
{
    if (dp != 0 && dp->Ops.DelayUs != 0) {
        dp->Ops.DelayUs(dp->Ops.UserCtx, us);
    }
}

static int UkeDpWdogFired(const UKE_DP_STATE *dp)
{
    if (dp != 0 && dp->Ops.CheckWdogFired != 0) {
        return (dp->Ops.CheckWdogFired(dp->Ops.UserCtx) != 0U) ? 1 : 0;
    }
    return 0;
}

static void UkeDpDcCivac(const UKE_DP_STATE *dp, void *va, UINT64 length)
{
    if (dp != 0 && dp->Ops.DcCivacRange != 0 && va != 0 && length > 0ULL) {
        dp->Ops.DcCivacRange(dp->Ops.UserCtx, va, length);
    }
}

static UINT8 *UkeDpPoolAlloc(
    UKE_DP_STATE *dp,
    UINT32 size,
    UINT32 align,
    UINT64 *outIova
)
{
    UINT32 mask;
    UINT32 alignedOff;

    if (dp == 0 || outIova == 0 || size == 0U || align == 0U) {
        return 0;
    }

    mask = align - 1U;
    alignedOff = (dp->PoolUsed + mask) & ~mask;
    if (alignedOff < dp->PoolUsed ||
        alignedOff > dp->PoolSize ||
        size > (dp->PoolSize - alignedOff)) {
        return 0;
    }

    dp->PoolUsed = alignedOff + size;
    *outIova = dp->PoolIova + (UINT64)alignedOff;
    return dp->PoolVa + alignedOff;
}

/* =========================================================================
 * Pure-C Wire Encoders (Spec 05 Sec.1, Sec.2, Sec.3, Sec.4.1)
 * ========================================================================= */

void UkeDpEncodeBuffAddrInfo(
    UINT32 outDesc[2],
    UINT64 iova,
    UINT32 swCookie,
    UINT8 rbm
)
{
    if (outDesc == 0) {
        return;
    }
    outDesc[0] = (UINT32)(iova & 0xFFFFFFFFULL);
    outDesc[1] = (UINT32)((iova >> 32U) & 0xFFULL) |
                 (((UINT32)(rbm & 0x7U)) << 8U) |
                 ((swCookie & 0x1FFFFFU) << 11U);
}

void UkeDpBuildHttVersionReq(UINT8 outBody[UKE_HTT_VERSION_REQ_BODY_BYTES])
{
    if (outBody == 0) {
        return;
    }
    /* Word 0: [7:0] = 0x00 (HTT_H2T_MSG_TYPE_VERSION_REQ), [31:8] = 0 */
    UkeDpWriteLe32(outBody + 0U, (UINT32)UKE_HTT_H2T_MSG_TYPE_VERSION_REQ);
}

void UkeDpBuildHttSringSetup(
    const UKE_DP_SRING_SETUP_PARAMS *params,
    UINT8 outBody[UKE_HTT_SRING_SETUP_BODY_BYTES]
)
{
    UINT32 w0;
    UINT32 w3;
    UINT32 w11;
    UINT32 ringSizeWords;

    if (params == 0 || outBody == 0) {
        return;
    }

    UkeDpZeroMem(outBody, UKE_HTT_SRING_SETUP_BODY_BYTES);

    w0 = (((UINT32)params->HttRingType) << 24U) |
         (((UINT32)params->HttRingId) << 16U) |
         (((UINT32)params->PdevId) << 8U) |
         (UINT32)UKE_HTT_H2T_MSG_TYPE_SRING_SETUP;

    ringSizeWords = params->NumEntries * params->EntrySizeDwords;
    w3 = (ringSizeWords & 0xFFFFU) |
         ((params->EntrySizeDwords & 0x1FFU) << 16U) |
         ((params->LoopcntDisable != 0U ? 1U : 0U) << 25U) |
         ((params->SwapFlags & 0x38U) << 24U);

    w11 = (((params->IntrTimerUs >> 3U) & 0xFFFFU) << 16U) |
          ((params->IntrBatchEntries * params->EntrySizeDwords) & 0x7FFFU);

    UkeDpWriteLe32(outBody + 0U,  w0);
    UkeDpWriteLe32(outBody + 4U,  (UINT32)(params->RingBaseIova & 0xFFFFFFFFULL));
    UkeDpWriteLe32(outBody + 8U,  (UINT32)(params->RingBaseIova >> 32U));
    UkeDpWriteLe32(outBody + 12U, w3);
    UkeDpWriteLe32(outBody + 16U, (UINT32)(params->HpAddrIova & 0xFFFFFFFFULL));
    UkeDpWriteLe32(outBody + 20U, (UINT32)(params->HpAddrIova >> 32U));
    UkeDpWriteLe32(outBody + 24U, (UINT32)(params->TpAddrIova & 0xFFFFFFFFULL));
    UkeDpWriteLe32(outBody + 28U, (UINT32)(params->TpAddrIova >> 32U));
    UkeDpWriteLe32(outBody + 32U, (UINT32)(params->MsiAddrIova & 0xFFFFFFFFULL));
    UkeDpWriteLe32(outBody + 36U, (UINT32)(params->MsiAddrIova >> 32U));
    UkeDpWriteLe32(outBody + 40U, params->MsiData);
    UkeDpWriteLe32(outBody + 44U, w11);
    UkeDpWriteLe32(outBody + 48U, params->LowThreshWords & 0xFFFFU);
    UkeDpWriteLe32(outBody + 52U, 0U);
}

void UkeDpBuildHttRxRingCfg(
    UINT8 pdevId,
    UINT8 httRingId,
    UINT16 rxBufSize,
    UINT32 hostTlvFilter,
    UINT32 fpCtrlFilter,
    UINT32 fpDataFilter,
    UINT16 dropThresh,
    UINT8 outBody[UKE_HTT_RX_RING_CFG_BODY_BYTES]
)
{
    UINT32 w0;
    UINT32 w4 = 0U;
    UINT32 w5 = 0U;
    UINT32 w6 = 0U;
    UINT32 s;

    if (outBody == 0) {
        return;
    }

    UkeDpZeroMem(outBody, UKE_HTT_RX_RING_CFG_BODY_BYTES);

    /*
     * Word 0:
     *   [7:0]   = 0x0C (HTT_H2T_MSG_TYPE_RX_RING_CFG)
     *   [15:8]  = pdevId (1 for mac0)
     *   [23:16] = httRingId (0 = HTT_RXDMA_HOST_BUF_RING)
     *   [26]    = offset_valid (1 -> 0x04000000)
     *   [27]    = rx_drop_thresh_valid (1 if dropThresh != 0 -> 0x08000000)
     */
    w0 = (UINT32)UKE_HTT_H2T_MSG_TYPE_RX_RING_CFG |
         (((UINT32)pdevId) << 8U) |
         (((UINT32)httRingId) << 16U) |
         (1U << 26U) |
         ((dropThresh != 0U ? 1U : 0U) << 27U);

    /* Word 4: FP control subtypes 0..9 (3 bits per subtype: bit 3*s = FP; BAR subtype 8 -> bit 24) */
    for (s = 0U; s < 10U; ++s) {
        if ((fpCtrlFilter & (1U << s)) != 0U) {
            w4 |= (1U << (s * 3U));
        }
    }

    /* Word 5: FP control subtypes 10..15 in [17:0], plus FP_DATA MCAST (bit14->bit18) & UCAST (bit15->bit21) */
    for (s = 10U; s < 16U; ++s) {
        if ((fpCtrlFilter & (1U << s)) != 0U) {
            w5 |= (1U << ((s - 10U) * 3U));
        }
    }
    if ((fpDataFilter & 0x4000U) != 0U) {
        w5 |= (1U << 18U); /* 0x00040000: FP_DATA_MCAST_BCAST */
    }
    if ((fpDataFilter & 0x8000U) != 0U) {
        w5 |= (1U << 21U); /* 0x00200000: FP_DATA_UCAST */
    }

    /* Word 6: packed rx_tlv_filter_in_flags from host tlv_filter (0x407F -> 0x000000BF, Spec 05 Sec.3.2) */
    w6 = (hostTlvFilter & 0x3FU) |
         (((hostTlvFilter >> 13U) & 0x1U) << 6U) |
         (((hostTlvFilter >> 6U) & 0x1U) << 7U) |
         (((hostTlvFilter >> 7U) & 0x3FU) << 8U);

    UkeDpWriteLe32(outBody + 0U,  w0);
    UkeDpWriteLe32(outBody + 4U,  (UINT32)rxBufSize);
    UkeDpWriteLe32(outBody + 8U,  0U); /* mgmt subtypes 0..9 -> route to FW (WMI_MGMT_RX) */
    UkeDpWriteLe32(outBody + 12U, 0U); /* mgmt subtypes 10..15 */
    UkeDpWriteLe32(outBody + 16U, w4);
    UkeDpWriteLe32(outBody + 20U, w5);
    UkeDpWriteLe32(outBody + 24U, w6);
    UkeDpWriteLe32(outBody + 28U, (((UINT32)UKE_HTT_RX_HDR_OFFSET_QCA6750) << 16U) |
                                   (UINT32)UKE_HTT_RX_PKT_OFFSET_QCA6750);
    UkeDpWriteLe32(outBody + 32U, (((UINT32)UKE_HTT_RX_MPDU_START_OFF_QCA6750) << 16U) |
                                   (UINT32)UKE_HTT_RX_MPDU_END_OFF_QCA6750);
    UkeDpWriteLe32(outBody + 36U, (((UINT32)UKE_HTT_RX_MSDU_START_OFF_QCA6750) << 16U) |
                                   (UINT32)UKE_HTT_RX_MSDU_END_OFF_QCA6750);
    UkeDpWriteLe32(outBody + 40U, (UINT32)UKE_HTT_RX_ATTN_OFFSET_QCA6750);
    UkeDpWriteLe32(outBody + 44U, (UINT32)(dropThresh & 0x03FFU));
    /* Words 12..27 remain 0 */
}

void UkeDpBuildHttRxRingCfgEmpty(
    UINT8 pdevId,
    UINT8 httRingId,
    UINT16 rxBufSize,
    UINT8 outBody[UKE_HTT_RX_RING_CFG_BODY_BYTES]
)
{
    UINT32 w0;

    if (outBody == 0) {
        return;
    }

    UkeDpZeroMem(outBody, UKE_HTT_RX_RING_CFG_BODY_BYTES);
    /* offset_valid=0, rx_drop_thresh_valid=0, all TLV/FP filter masks = 0 */
    w0 = (UINT32)UKE_HTT_H2T_MSG_TYPE_RX_RING_CFG |
         (((UINT32)pdevId) << 8U) |
         (((UINT32)httRingId) << 16U);
    UkeDpWriteLe32(outBody + 0U, w0);
    UkeDpWriteLe32(outBody + 4U, (UINT32)rxBufSize);
}

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
/* Build 56-byte (14 x u32) HTT_H2T_MSG_TYPE_RX_FSE_SETUP_CFG (0x12) matching dp_htt_rx_flow_fst_setup */
static void UkeDpBuildHttRxFseSetupCfg(
    UINT8 pdevId,
    UINT32 maxEntries,
    UINT32 maxSearch,
    UINT32 cmemBaLo,
    UINT32 cmemBaHi,
    UINT8 outBody[56]
)
{
    static const UINT32 kToeplitzKey[10] = {
        0x6D5A1B99U, 0x255B0EC2U, 0x4167253DU, 0x43A38FB0U, 0xD0CA2BCBU,
        0xAE7B30B4U, 0x77CB2DA3U, 0x8030F20CU, 0x6A42B73BU, 0x0351335AU
    };
    UINT32 k;

    if (outBody == 0) {
        return;
    }

    UkeDpZeroMem(outBody, 56U);
    UkeDpWriteLe32(outBody + 0U, 0x12U | (((UINT32)pdevId) << 8U));
    UkeDpWriteLe32(outBody + 4U, (maxEntries & 0xFFFFFU) | ((maxSearch & 0xFFU) << 20U));
    UkeDpWriteLe32(outBody + 8U, cmemBaLo);
    UkeDpWriteLe32(outBody + 12U, cmemBaHi);
    for (k = 0U; k < 10U; ++k) {
        UINT32 kw = kToeplitzKey[k];
        if (k == 9U) {
            kw &= 0x07FFFFFFU;
        }
        UkeDpWriteLe32(outBody + 16U + (k * 4U), kw);
    }
}
#endif

/* =========================================================================
 * Stage 1: BAR Slot 1 UMAC SRNG Initialization (Spec 05 Sec.4.2 - 4.4)
 * ========================================================================= */

static UINT32 UkeDpSetupUmacRing(
    UKE_DP_STATE *dp,
    UINT32 ringId,
    UINT32 isDst,
    UINT32 numEntries,
    UINT32 entrySizeDwords,
    UINT32 intReg0,
    UINT32 intReg1,
    UINT32 preInitMode, /* 0=none, 1=REO_CMD cmd_number, 2=TCL_DATA 0x7288 */
    UKE_DP_UMAC_RING **outRing
)
{
    UKE_DP_UMAC_RING *r;
    UINT32 reg0Off = 0U;
    UINT32 reg1Off = 0U;
    UINT32 ringBytes;
    UINT64 iova = 0ULL;
    UINT8 *va;
    UINT32 misc;
    UINT32 baseMsb;
    UINT32 i;

    if (outRing != 0) {
        *outRing = 0;
    }
    if (dp->UmacRingCount >= UKE_DP_UMAC_MAX_RINGS) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (!UkeCeMapRegOffset(intReg0, &reg0Off) ||
        !UkeCeMapRegOffset(intReg1, &reg1Off)) {
        return UKE_DP_ERR_BAD_WINDOW;
    }

    r = &dp->UmacRings[dp->UmacRingCount];
    UkeDpZeroMem(r, (UINT32)sizeof(*r));

    ringBytes = numEntries * entrySizeDwords * 4U;
    va = UkeDpPoolAlloc(dp, ringBytes, 128U, &iova);
    if (va == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }

    r->RingId          = ringId;
    r->IsDst           = isDst;
    r->NumEntries      = numEntries;
    r->EntrySizeDwords = entrySizeDwords;
    r->RingSizeDwords  = numEntries * entrySizeDwords;
    r->Reg0BarOff      = reg0Off;
    r->Reg1BarOff      = reg1Off;
    r->RingVa          = (UINT32 *)(void *)va;
    r->RingIova        = iova;

    /* Pre-initialize REO_CMD or TCL_DATA descriptors before enabling ring (Spec 05 Sec.4.4) */
    if (preInitMode == 1U) {
        /* hal_reo_init_cmd_ring: *(UINT16 *)(entry + 4) = i + 1 (1-based cmd_number) */
        UINT32 strideBytes = entrySizeDwords * 4U;
        for (i = 0U; i < numEntries; ++i) {
            UkeDpWriteLe16(va + (i * strideBytes) + 4U, (UINT16)(i + 1U));
        }
    } else if (preInitMode == 2U) {
        /* hal_tx_init_data_ring_li: *(UINT32 *)(entry + 0) = 0x00007288 */
        for (i = 0U; i < numEntries; ++i) {
            r->RingVa[i * entrySizeDwords] = UKE_DP_TCL_DATA_CMD_TLV_HDR;
        }
    }

    /* Allocate 64-byte aligned HW writeback slot (skipped ONLY for WBM_IDLE_LINK 0x78) */
    if (ringId != UKE_DP_RING_ID_WBM_IDLE_LINK) {
        UINT8 *wbVa = UkeDpPoolAlloc(dp, 64U, 64U, &iova);
        if (wbVa == 0) {
            return UKE_DP_ERR_POOL_TOO_SMALL;
        }
        r->WbPtrVa   = (volatile UINT32 *)(void *)wbVa;
        r->WbPtrIova = iova;
        *r->WbPtrVa  = 0U;
    }

    /* 1. Disable ring before reconfiguration */
    misc = UkeDpRead32(dp->BarVa, reg0Off + UKE_SRNG_REG_MISC);
    misc &= ~UKE_SRNG_MISC_RING_ENABLE;
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MISC, misc);

    /* 2. Disable MSI1 (Gate F3b polling / non-MSI UMAC init) */
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MSI1_BASE_LSB, 0U);
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MSI1_BASE_MSB, 0U);
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MSI1_DATA, 0U);

    /* 3. Ring base DMA IOVA and ring size in 32-bit DWORDs (bits [27:8]) */
    baseMsb = ((UINT32)(r->RingIova >> 32U) & 0xFFU) |
              ((r->RingSizeDwords & 0xFFFFFU) << UKE_SRNG_BASE_MSB_SIZE_SHIFT);
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_BASE_LSB, (UINT32)(r->RingIova & 0xFFFFFFFFULL));
    UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_BASE_MSB, baseMsb);

    /* 4. Ring ID / Entry size, writeback address, and interrupt setup */
    if (isDst != 0U) {
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_ID,
            ((ringId & 0xFFU) << 8U) | (entrySizeDwords & 0xFFU));
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_DST_HP_ADDR_LSB,
            (UINT32)(r->WbPtrIova & 0xFFFFFFFFULL));
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_DST_HP_ADDR_MSB,
            (UINT32)(r->WbPtrIova >> 32U));
        /* Batch threshold = 1 entry to trigger immediate HP DMA writeback (MSI1 disabled) */
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_DST_INT_SETUP,
            (1U * entrySizeDwords) & 0x7FFFU);
    } else {
        /* SRC rings write entrySizeDwords ONLY to REG_ID (no ring_id << 8!) */
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_ID, entrySizeDwords & 0xFFU);
        /* CRITICAL WBM_IDLE_LINK (0x78) exception: skip TP_ADDR writes (Spec 05 Sec.4.3) */
        if (ringId != UKE_DP_RING_ID_WBM_IDLE_LINK) {
            UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_SRC_TP_ADDR_LSB,
                (UINT32)(r->WbPtrIova & 0xFFFFFFFFULL));
            UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_SRC_TP_ADDR_MSB,
                (UINT32)(r->WbPtrIova >> 32U));
        }
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_SRC_INT_SETUP, 0U);
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_SRC_INT2_SETUP, 0U);
    }

    /* 5. Zero HP/TP doorbells, PoC-clean pre-initialized descriptors, and enable ring */
    UkeDpDcCivac(dp, va, (UINT64)ringBytes);
    if (r->WbPtrVa != 0) {
        UkeDpDcCivac(dp, (void *)(UINT8 *)r->WbPtrVa, 64ULL);
    }
    UkeDpBarrierSt();
    UkeDpWrite32(dp->BarVa, reg1Off + UKE_SRNG_REG1_HP, 0U);
    UkeDpWrite32(dp->BarVa, reg1Off + UKE_SRNG_REG1_TP, 0U);

    if (isDst != 0U) {
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MISC, UKE_SRNG_MISC_DST_ENABLE);
    } else if (ringId == UKE_DP_RING_ID_WBM_IDLE_LINK) {
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MISC, UKE_DP_SRNG_MISC_WBM_IDLE_ENABLE);
    } else {
        UkeDpWrite32(dp->BarVa, reg0Off + UKE_SRNG_REG_MISC, UKE_SRNG_MISC_SRC_ENABLE);
    }
    UkeDpBarrierSt();

    r->Initialized = 1U;
    dp->UmacRingCount++;
    if (outRing != 0) {
        *outRing = r;
    }
    return UKE_DP_OK;
}

static UINT32 UkeDpInitReoGlobalRegs(UKE_DP_STATE *dp)
{
    UINT32 offGen = 0U;
    UINT32 offIx0 = 0U;
    UINT32 offIx2 = 0U;
    UINT32 offIx3 = 0U;
    UINT32 offErr0 = 0U;
    UINT32 offErr1 = 0U;
    UINT32 offMisc = 0U;
    UINT32 offAc0 = 0U;
    UINT32 offAc1 = 0U;
    UINT32 offAc2 = 0U;
    UINT32 offAc3 = 0U;
    UINT32 val;

    if (!UkeCeMapRegOffset(UKE_DP_UMAC_REO_GENERAL_ENABLE, &offGen) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_DST_RING_CTRL_IX0, &offIx0) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_DST_RING_CTRL_IX2, &offIx2) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_DST_RING_CTRL_IX3, &offIx3) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_ERR_DST_MAP_IX0, &offErr0) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_ERR_DST_MAP_IX1, &offErr1) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_MISC_CTL, &offMisc) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_AGING_TH_AC0, &offAc0) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_AGING_TH_AC1, &offAc1) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_AGING_TH_AC2, &offAc2) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_REO_AGING_TH_AC3, &offAc3)) {
        return UKE_DP_ERR_BAD_WINDOW;
    }

    /* REO_R0_GENERAL_ENABLE (bar+0x0B8000): (rd & ~0xF0) | 0x0C */
    val = UkeDpRead32(dp->BarVa, offGen);
    val = (val & 0xFFFFFF0FU) | 0x0000000CU;
    UkeDpWrite32(dp->BarVa, offGen, val);

    /* REO_R0_MISC_CTL (bar+0x0B85D8): clear bits[20:17] (frag_dst_ring = 0) */
    val = UkeDpRead32(dp->BarVa, offMisc);
    val &= 0xFFE1FFFFU;
    UkeDpWrite32(dp->BarVa, offMisc, val);

    /* REO aging thresholds: AC0..2 = 100000 us (0x186A0), AC3 = 40000 us (0x9C40) */
    UkeDpWrite32(dp->BarVa, offAc0, UKE_DP_REO_AGING_TH_AC012_US);
    UkeDpWrite32(dp->BarVa, offAc1, UKE_DP_REO_AGING_TH_AC012_US);
    UkeDpWrite32(dp->BarVa, offAc2, UKE_DP_REO_AGING_TH_AC012_US);
    UkeDpWrite32(dp->BarVa, offAc3, UKE_DP_REO_AGING_TH_AC3_US);

    /* REO destination ring remap & error destination remap (hal_reo_setup_generic_li + hal_reo_set_err_dst_remap_6750) */
    UkeDpWrite32(dp->BarVa, offIx0, UKE_DP_REO_REMAP_IX0_QCA6750);
    UkeDpWrite32(dp->BarVa, offIx2, UKE_DP_REO_REMAP_IX2_QCA6750);
    UkeDpWrite32(dp->BarVa, offIx3, UKE_DP_REO_REMAP_IX3_QCA6750);
    UkeDpWrite32(dp->BarVa, offErr0, UKE_DP_REO_ERR_DST_MAP_IX0_QCA6750);
    UkeDpWrite32(dp->BarVa, offErr1, UKE_DP_REO_ERR_DST_MAP_IX1_QCA6750);
    UkeDpBarrierSt();

    dp->ReoIx0Readback    = UkeDpRead32(dp->BarVa, offIx0);
    dp->ReoIx2Readback    = UkeDpRead32(dp->BarVa, offIx2);
    dp->ReoErrIx0Readback = UkeDpRead32(dp->BarVa, offErr0);
    dp->ReoErrIx1Readback = UkeDpRead32(dp->BarVa, offErr1);
    return UKE_DP_OK;
}

/* Program QCA6750 TCL1 DSCP-to-TID map table 0 (verified verbatim from hal_tx_set_dscp_tid_map_6750) */
static UINT32 UkeDpInitTclDscpTidMap(UKE_DP_STATE *dp)
{
    static const UINT8 kDefaultDscpTid[64] = {
        0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
        1U, 1U, 1U, 1U, 1U, 1U, 1U, 1U,
        2U, 2U, 2U, 2U, 2U, 2U, 2U, 2U,
        3U, 3U, 3U, 3U, 3U, 3U, 3U, 3U,
        4U, 4U, 4U, 4U, 4U, 4U, 4U, 4U,
        5U, 5U, 5U, 5U, 5U, 5U, 5U, 5U,
        6U, 6U, 6U, 6U, 6U, 6U, 6U, 6U,
        7U, 7U, 7U, 7U, 7U, 7U, 7U, 7U
    };
    UINT32 offCtrl = 0U;
    UINT32 offMap  = 0U;
    UINT8 hwMap[24];
    UINT32 i;
    UINT32 cnt = 0U;
    UINT32 ctrl;

    if (!UkeCeMapRegOffset(UKE_DP_UMAC_TCL1_RING_CMN_CTRL_REG, &offCtrl) ||
        !UkeCeMapRegOffset(UKE_DP_UMAC_TCL1_DSCP_TID_MAP0_BASE, &offMap)) {
        return UKE_DP_ERR_BAD_WINDOW;
    }

    for (i = 0U; i < 64U; i += 8U) {
        UINT32 v = ((UINT32)kDefaultDscpTid[i + 0U] << 0U)  |
                   ((UINT32)kDefaultDscpTid[i + 1U] << 3U)  |
                   ((UINT32)kDefaultDscpTid[i + 2U] << 6U)  |
                   ((UINT32)kDefaultDscpTid[i + 3U] << 9U)  |
                   ((UINT32)kDefaultDscpTid[i + 4U] << 12U) |
                   ((UINT32)kDefaultDscpTid[i + 5U] << 15U) |
                   ((UINT32)kDefaultDscpTid[i + 6U] << 18U) |
                   ((UINT32)kDefaultDscpTid[i + 7U] << 21U);
        hwMap[cnt + 0U] = (UINT8)(v & 0xFFU);
        hwMap[cnt + 1U] = (UINT8)((v >> 8U) & 0xFFU);
        hwMap[cnt + 2U] = (UINT8)((v >> 16U) & 0xFFU);
        cnt += 3U;
    }

    ctrl = UkeDpRead32(dp->BarVa, offCtrl);
    UkeDpWrite32(dp->BarVa, offCtrl, ctrl | UKE_DP_TCL1_CMN_CTRL_DSCP_PROG_EN);
    UkeDpBarrierSt();

    for (i = 0U; i < 24U; i += 4U) {
        UkeDpWrite32(dp->BarVa, offMap + i, UkeDpReadLe32(hwMap + i));
    }
    UkeDpBarrierSt();

    ctrl = UkeDpRead32(dp->BarVa, offCtrl);
    UkeDpWrite32(dp->BarVa, offCtrl, ctrl & ~UKE_DP_TCL1_CMN_CTRL_DSCP_PROG_EN);
    UkeDpBarrierSt();
    return UKE_DP_OK;
}

UINT32 UkeDpInitUmacSrngs(
    UKE_DP_STATE *dp,
    volatile UINT8 *barVa,
    UINT32 barSize,
    UINT8 *dpPoolVa,
    UINT64 dpPoolIova,
    UINT32 dpPoolSize,
    const UKE_DP_OPS *ops
)
{
    UKE_DP_UMAC_RING *wbmIdle = 0;
    UINT64 linkPoolIova = 0ULL;
    UINT8 *linkPoolVa;
    UINT32 rc;
    UINT32 i;

    if (dp == 0 || barVa == 0 || dpPoolVa == 0) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (barSize < UKE_CE_BAR_MIN_SIZE || dpPoolSize < UKE_DP_DMA_POOL_MIN_SIZE) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }

    UkeDpZeroMem(dp, (UINT32)sizeof(*dp));
    UkeDpZeroMem(dpPoolVa, dpPoolSize);

    dp->BarVa    = barVa;
    dp->BarSize  = barSize;
    dp->PoolVa   = dpPoolVa;
    dp->PoolIova = dpPoolIova;
    dp->PoolSize = dpPoolSize;
    dp->PoolUsed = 0U;
    if (ops != 0) {
        dp->Ops = *ops;
    }

    /* 1. WBM_IDLE_LINK (0x78, SRC, 8192 x 8B, MISC=0x43, no TP_ADDR) + 4096 x 128B link descriptors */
    dp->LastStep = UKE_DP_STEP_UMAC_WBM_IDLE;
    rc = UkeDpSetupUmacRing(
        dp,
        UKE_DP_RING_ID_WBM_IDLE_LINK,
        0U,
        UKE_DP_WBM_IDLE_RING_ENTRIES,
        2U,
        UKE_DP_UMAC_WBM_IDLE_REG0,
        UKE_DP_UMAC_WBM_IDLE_REG1,
        0U,
        &wbmIdle
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    linkPoolVa = UkeDpPoolAlloc(
        dp,
        UKE_DP_LINK_DESC_COUNT * UKE_DP_LINK_DESC_SIZE,
        4096U,
        &linkPoolIova
    );
    if (linkPoolVa == 0) {
        dp->LastError = UKE_DP_ERR_POOL_TOO_SMALL;
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }
    dp->LinkDescCount    = UKE_DP_LINK_DESC_COUNT;
    dp->LinkDescPoolVa   = linkPoolVa;
    dp->LinkDescPoolIova = linkPoolIova;

    for (i = 0U; i < UKE_DP_LINK_DESC_COUNT; ++i) {
        UINT64 descIova = linkPoolIova + ((UINT64)i * (UINT64)UKE_DP_LINK_DESC_SIZE);
        UINT32 bankIdx  = i / UKE_DP_LINK_DESC_PER_PAGE;
        UINT32 inPage   = i % UKE_DP_LINK_DESC_PER_PAGE;
        UINT32 cookie   = ((UKE_DP_LINK_DESC_ID_START + bankIdx) << 5U) | inPage;
        UkeDpEncodeBuffAddrInfo(
            &wbmIdle->RingVa[i * 2U],
            descIova,
            cookie,
            (UINT8)UKE_DP_RBM_WBM_IDLE_DESC_LIST
        );
    }

    /* 2. SW2WBM_RELEASE (0x79) + WBM2SW_RELEASE[0..4] (0x80..0x84) */
    dp->LastStep = UKE_DP_STEP_UMAC_WBM_REL;
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_SW2WBM_RELEASE, 0U, 256U, 8U,
        UKE_DP_UMAC_SW2WBM_REL_REG0, UKE_DP_UMAC_SW2WBM_REL_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    for (i = 0U; i < 5U; ++i) {
        UINT32 entries = (i < 4U) ? 512U : 64U;
        rc = UkeDpSetupUmacRing(
            dp,
            UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + i,
            1U,
            entries,
            8U,
            UKE_DP_UMAC_WBM2SW_REL_REG0 + (i * UKE_DP_UMAC_RING_STRIDE_REG0),
            UKE_DP_UMAC_WBM2SW_REL_REG1 + (i * UKE_DP_UMAC_RING_STRIDE_REG1),
            0U,
            0
        );
        if (rc != UKE_DP_OK) {
            dp->LastError = rc;
            return rc;
        }
    }

    /* 3. REO_DST[0..3] (0x01..0x04), REO_EXCEPTION (0x09), REO_REINJECT (0x10), REO_CMD (0x14), REO_STATUS (0x15) */
    dp->LastStep = UKE_DP_STEP_UMAC_REO;
    for (i = 0U; i < 4U; ++i) {
        UINT32 entries = (i == 0U) ? 512U : 256U;
        rc = UkeDpSetupUmacRing(
            dp,
            UKE_DP_RING_ID_REO_DST_BASE + i,
            1U,
            entries,
            16U,
            UKE_DP_UMAC_REO_DST_REG0 + (i * UKE_DP_UMAC_RING_STRIDE_REG0),
            UKE_DP_UMAC_REO_DST_REG1 + (i * UKE_DP_UMAC_RING_STRIDE_REG1),
            0U,
            0
        );
        if (rc != UKE_DP_OK) {
            dp->LastError = rc;
            return rc;
        }
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_REO_EXCEPTION, 1U, 128U, 16U,
        UKE_DP_UMAC_REO_EXCEP_REG0, UKE_DP_UMAC_REO_EXCEP_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_REO_REINJECT, 0U, 128U, 8U,
        UKE_DP_UMAC_REO_REINJ_REG0, UKE_DP_UMAC_REO_REINJ_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_REO_CMD, 0U, 128U, 10U,
        UKE_DP_UMAC_REO_CMD_REG0, UKE_DP_UMAC_REO_CMD_REG1, 1U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_REO_STATUS, 1U, 256U, 26U,
        UKE_DP_UMAC_REO_STATUS_REG0, UKE_DP_UMAC_REO_STATUS_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    /* 4. TCL_DATA[0..2] (0x18..0x1A), TCL_CMD_CREDIT (0x28), TCL_STATUS (0x29) */
    dp->LastStep = UKE_DP_STEP_UMAC_TCL;
    for (i = 0U; i < 3U; ++i) {
        UINT32 entries = (i == 0U) ? 512U : 64U;
        rc = UkeDpSetupUmacRing(
            dp,
            UKE_DP_RING_ID_TCL_DATA_BASE + i,
            0U,
            entries,
            8U,
            UKE_DP_UMAC_TCL_DATA_REG0 + (i * UKE_DP_UMAC_RING_STRIDE_REG0),
            UKE_DP_UMAC_TCL_DATA_REG1 + (i * UKE_DP_UMAC_RING_STRIDE_REG1),
            2U,
            0
        );
        if (rc != UKE_DP_OK) {
            dp->LastError = rc;
            return rc;
        }
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_TCL_CMD_CREDIT, 0U, 128U, 8U,
        UKE_DP_UMAC_TCL_CMD_REG0, UKE_DP_UMAC_TCL_CMD_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpSetupUmacRing(
        dp, UKE_DP_RING_ID_TCL_STATUS, 1U, 32U, 9U,
        UKE_DP_UMAC_TCL_STATUS_REG0, UKE_DP_UMAC_TCL_STATUS_REG1, 0U, 0
    );
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    /* 5. REO global registers (aging enable, frag_dst=0, AC0..3 thresholds) + TCL1 DSCP-to-TID map 0 */
    dp->LastStep = UKE_DP_STEP_UMAC_REO_GLOBAL;
    rc = UkeDpInitReoGlobalRegs(dp);
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpInitTclDscpTidMap(dp);
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    /* Clean PoC cache on all UMAC rings + 128B link descriptors BEFORE advancing WBM_IDLE_LINK HP */
    UkeDpDcCivac(dp, dp->PoolVa, (UINT64)dp->PoolUsed);
    UkeDpBarrierSt();

    /* Advance WBM_IDLE_LINK HP (in 32-bit DWORDs = LinkDescCount * 2 = 8192) */
    wbmIdle->SwHpDwords = UKE_DP_LINK_DESC_COUNT * 2U;
    UkeDpWrite32(dp->BarVa, wbmIdle->Reg1BarOff + UKE_SRNG_REG1_HP, wbmIdle->SwHpDwords);
    UkeDpBarrierSt();

    dp->UmacInitialized = 1U;
    dp->LastStep        = UKE_DP_STEP_UMAC_DONE;
    dp->LastError       = UKE_DP_OK;
    return UKE_DP_OK;
}

/* =========================================================================
 * Stage 2: CE4/CE1 HTT Handshake & LMAC Ring Setup (Spec 05 Sec.1 - Sec.3)
 * ========================================================================= */

static UINT32 UkeDpSendHttH2t(
    UKE_DP_STATE *dp,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 totalLen = UKE_HTC_FRAME_HDR_SIZE + bodyLen;
    UINT32 attempt;

    if (dp == 0 || dp->Ce == 0 || dp->HttEpId == 0U || body == 0 || bodyLen == 0U) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (totalLen > UKE_CE4_BUF_SIZE || totalLen > (UINT32)sizeof(dp->HttTxBuf)) {
        return UKE_DP_ERR_INVALID_ARG;
    }

    /* 8-byte HTC header on CE4 (credit flow disabled via connFlags=0x0008, Spec 05 Sec.1.1) */
    UkeDpZeroMem(dp->HttTxBuf, UKE_HTC_FRAME_HDR_SIZE);
    dp->HttTxBuf[0] = dp->HttEpId;
    dp->HttTxBuf[1] = 0U;
    UkeDpWriteLe16(dp->HttTxBuf + 2U, (UINT16)bodyLen);
    dp->HttTxBuf[4] = 0U;
    dp->HttTxBuf[5] = dp->HttSeqNo++;
    UkeDpCopyMem(dp->HttTxBuf + UKE_HTC_FRAME_HDR_SIZE, body, bodyLen);

    for (attempt = 0U; attempt < 200U; ++attempt) {
        UINT32 ceRc = UkeCe4Send(dp->Ce, dp->HttTxBuf, totalLen, (UINT16)dp->HttEpId);
        if (ceRc == UKE_CE_OK) {
            return UKE_DP_OK;
        }
        if (ceRc != UKE_CE_ERR_RING_FULL) {
            return UKE_DP_ERR_CE4_TX;
        }
        UkeDpDelayUs(dp, 500U);
    }

    return UKE_DP_ERR_CE4_TX;
}

static void UkeDpRecordOtherT2h(
    UKE_DP_STATE *dp,
    const UINT8 *frame,
    UINT32 nbytes
)
{
    UINT32 w0 = 0U;

    if (dp == 0) {
        return;
    }
    if (frame != 0 && nbytes >= (UKE_HTC_FRAME_HDR_SIZE + 4U)) {
        UINT8 epId = frame[0];
        UINT8 flags = frame[1];
        UINT16 payLen = UkeDpReadLe16(frame + 2U);
        UINT32 upperLen = 0U;
        if (epId != UKE_HTC_ENDPOINT_CTRL &&
            (dp->HttEpId == 0U || epId == dp->HttEpId) &&
            (UKE_HTC_FRAME_HDR_SIZE + (UINT32)payLen) <= nbytes) {
            upperLen = (UINT32)payLen;
            if ((flags & 0x02U) != 0U) {
                UINT8 tLen = frame[4];
                if ((UINT32)tLen <= upperLen) {
                    upperLen -= (UINT32)tLen;
                } else {
                    upperLen = 0U;
                }
            }
        }
        if (upperLen >= 4U) {
            const UINT8 *httBody = frame + UKE_HTC_FRAME_HDR_SIZE;
            w0 = UkeDpReadLe32(httBody);
            UkeDpProcessHttT2hMsg(dp, httBody, upperLen);
        }
    }
    dp->HttOtherT2hCount++;
    if (dp->HttOtherT2hFirstW0 == 0U && w0 != 0U) {
        dp->HttOtherT2hFirstW0 = w0;
    }
    if (w0 != 0U) {
        dp->HttOtherT2hLastW0 = w0;
    }
}

static UINT32 UkeDpPollCe1VersionConf(UKE_DP_STATE *dp, UINT32 timeoutMs)
{
    UINT64 deadlineUs = UkeDpNowUs(dp) + ((UINT64)timeoutMs * 1000ULL);
    UINT32 maxIter = (timeoutMs * 2U) + 32U;
    UINT32 iter;

    for (iter = 0U; iter < maxIter; ++iter) {
        UINT32 burst;
        for (burst = 0U; burst < 16U; ++burst) {
            UINT32 nbytes = 0U;
            UINT16 meta = 0U;
            UINT32 ceRc = UkeCe1PollRx(
                dp->Ce,
                dp->HttRxBuf,
                (UINT32)sizeof(dp->HttRxBuf),
                &nbytes,
                &meta
            );
            UINT8 flags;
            UINT16 payLen;
            UINT32 upperLen;

            if (ceRc != UKE_CE_OK) {
                break;
            }
            if (nbytes < UKE_HTC_FRAME_HDR_SIZE) {
                continue;
            }

            flags  = dp->HttRxBuf[1];
            payLen = UkeDpReadLe16(dp->HttRxBuf + 2U);
            if ((UKE_HTC_FRAME_HDR_SIZE + (UINT32)payLen) > nbytes) {
                continue;
            }

            upperLen = (UINT32)payLen;
            if ((flags & 0x02U) != 0U) {
                UINT8 tLen = dp->HttRxBuf[4];
                if ((UINT32)tLen > upperLen) {
                    continue;
                }
                upperLen -= (UINT32)tLen;
            }
            if (upperLen < 4U) {
                continue;
            }

            {
                UINT32 w0 = UkeDpReadLe32(dp->HttRxBuf + UKE_HTC_FRAME_HDR_SIZE);
                UINT32 msgType = UKE_HTT_VER_CONF_GET_MSG_TYPE(w0);
                if (msgType == UKE_HTT_T2H_MSG_TYPE_VERSION_CONF) {
                    dp->HttVerMinor      = (UINT8)UKE_HTT_VER_CONF_GET_MINOR(w0);
                    dp->HttVerMajor      = (UINT8)UKE_HTT_VER_CONF_GET_MAJOR(w0);
                    dp->HttVersionConfRx = 1U;
                    return (dp->HttVerMajor == UKE_HTT_REQUIRED_MAJOR_VER)
                        ? UKE_DP_OK
                        : UKE_DP_ERR_HTT_VER_MISMATCH;
                }
                UkeDpRecordOtherT2h(dp, dp->HttRxBuf, nbytes);
            }
        }

        if (UkeDpWdogFired(dp) != 0) {
            return UKE_DP_ERR_WDOG_FIRED;
        }
        if (dp->Ops.GetTimeUs != 0 && UkeDpNowUs(dp) >= deadlineUs) {
            break;
        }
        UkeDpDelayUs(dp, 1000U);
    }

    return UKE_DP_ERR_HTT_VER_TIMEOUT;
}

static void UkeDpDrainCe1Briefly(UKE_DP_STATE *dp, UINT32 durationMs)
{
    UINT64 deadlineUs = UkeDpNowUs(dp) + ((UINT64)durationMs * 1000ULL);
    UINT32 iter;
    for (iter = 0U; iter < (durationMs + 2U); ++iter) {
        UINT32 burst;
        for (burst = 0U; burst < 16U; ++burst) {
            UINT32 nbytes = 0U;
            if (UkeCe1PollRx(dp->Ce, dp->HttRxBuf, (UINT32)sizeof(dp->HttRxBuf), &nbytes, 0) != UKE_CE_OK) {
                break;
            }
            UkeDpRecordOtherT2h(dp, dp->HttRxBuf, nbytes);
        }
        if (dp->Ops.GetTimeUs != 0 && UkeDpNowUs(dp) >= deadlineUs) {
            break;
        }
        if (dp->Ops.DelayUs == 0) {
            break;
        }
        UkeDpDelayUs(dp, 1000U);
    }
}

static UINT32 UkeDpAllocLmacRing(
    UKE_DP_STATE *dp,
    UINT32 slotIdx,
    UINT32 ringId,
    UINT8 httRingType,
    UINT8 httRingId,
    UINT8 pdevId,
    UINT32 isDst,
    UINT8 loopcntDisable,
    UINT32 numEntries,
    UINT32 entrySizeDwords,
    UINT32 postBufCount,
    UINT32 bufStride,
    UINT8 bufRbm,
    UINT32 cookieBase
)
{
    UKE_DP_LMAC_RING *r = &dp->LmacRings[slotIdx];
    UINT64 iova = 0ULL;
    UINT8 *va;
    UINT32 ringBytes = numEntries * entrySizeDwords * 4U;

    UkeDpZeroMem(r, (UINT32)sizeof(*r));
    r->RingId          = ringId;
    r->HttRingType     = httRingType;
    r->HttRingId       = httRingId;
    r->PdevId          = pdevId;
    r->IsDst           = isDst;
    r->LoopcntDisable  = loopcntDisable;
    r->NumEntries      = numEntries;
    r->EntrySizeDwords = entrySizeDwords;
    r->RingSizeDwords  = numEntries * entrySizeDwords;
    r->BufStride       = bufStride;
    r->BufRbm          = (UINT32)bufRbm;
    r->CookieBase      = cookieBase;

    va = UkeDpPoolAlloc(dp, ringBytes, 128U, &iova);
    if (va == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }
    r->RingVa   = (UINT32 *)(void *)va;
    r->RingIova = iova;

    /* Separate 64-byte aligned DMA slots for HP and TP (wrp_mem / rdp_mem, Spec 05 Sec.2.1) */
    va = UkeDpPoolAlloc(dp, 64U, 64U, &iova);
    if (va == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }
    r->HpAddrVa   = (volatile UINT32 *)(void *)va;
    r->HpAddrIova = iova;
    *r->HpAddrVa  = 0U;

    va = UkeDpPoolAlloc(dp, 64U, 64U, &iova);
    if (va == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }
    r->TpAddrVa   = (volatile UINT32 *)(void *)va;
    r->TpAddrIova = iova;
    *r->TpAddrVa  = 0U;

    /* Populate DMA packet/status buffers when requested (0xB8, 0xBA, 0xBC; 0xB9/0xBF start empty) */
    if (postBufCount > 0U && isDst == 0U && postBufCount < numEntries && bufStride >= 128U) {
        UINT32 k;
        UINT32 poolBytes = postBufCount * bufStride;
        va = UkeDpPoolAlloc(dp, poolBytes, 4096U, &iova);
        if (va == 0) {
            return UKE_DP_ERR_POOL_TOO_SMALL;
        }
        r->BufPoolVa    = va;
        r->BufPoolIova  = iova;
        r->BufPoolBytes = poolBytes;

        for (k = 0U; k < postBufCount; ++k) {
            UINT64 bufIova = iova + ((UINT64)k * (UINT64)bufStride);
            UkeDpEncodeBuffAddrInfo(
                &r->RingVa[k * 2U],
                bufIova,
                cookieBase + k,
                bufRbm
            );
        }
        r->PostedCount = postBufCount;
        r->SwHpDwords  = postBufCount * 2U; /* in 32-bit words */
        *r->HpAddrVa   = r->SwHpDwords;
    }

    return UKE_DP_OK;
}

static UINT32 UkeDpSendLmacSringSetup(
    UKE_DP_STATE *dp,
    const UKE_DP_LMAC_RING *r,
    UINT32 intrTimerUs,
    UINT32 intrBatchEntries,
    UINT32 lowThreshWords
)
{
    UKE_DP_SRING_SETUP_PARAMS p;
    UINT8 body[UKE_HTT_SRING_SETUP_BODY_BYTES];

    UkeDpZeroMem(&p, (UINT32)sizeof(p));
    p.HttRingType      = (UINT8)r->HttRingType;
    p.HttRingId        = (UINT8)r->HttRingId;
    p.PdevId           = (UINT8)r->PdevId;
    p.LoopcntDisable   = (UINT8)r->LoopcntDisable;
    p.RingBaseIova     = r->RingIova;
    p.NumEntries       = r->NumEntries;
    p.EntrySizeDwords  = r->EntrySizeDwords;
    p.HpAddrIova       = r->HpAddrIova;
    p.TpAddrIova       = r->TpAddrIova;
    p.MsiAddrIova      = 0ULL; /* Polling mode (no DP MSI) */
    p.MsiData          = 0U;
    p.IntrTimerUs      = intrTimerUs;
    p.IntrBatchEntries = intrBatchEntries;
    p.LowThreshWords   = lowThreshWords;
    p.SwapFlags        = 0U;

    UkeDpBuildHttSringSetup(&p, body);
    return UkeDpSendHttH2t(dp, body, (UINT32)sizeof(body));
}

static UKE_DP_UMAC_RING *UkeDpFindUmacRing(UKE_DP_STATE *dp, UINT32 ringId)
{
    UINT32 i;
    if (dp == 0) {
        return 0;
    }
    for (i = 0U; i < dp->UmacRingCount && i < UKE_DP_UMAC_MAX_RINGS; ++i) {
        if (dp->UmacRings[i].RingId == ringId) {
            return &dp->UmacRings[i];
        }
    }
    return 0;
}

static const UKE_DP_UMAC_RING *UkeDpFindUmacRingConst(const UKE_DP_STATE *dp, UINT32 ringId)
{
    UINT32 i;
    if (dp == 0) {
        return 0;
    }
    for (i = 0U; i < dp->UmacRingCount && i < UKE_DP_UMAC_MAX_RINGS; ++i) {
        if (dp->UmacRings[i].RingId == ringId) {
            return &dp->UmacRings[i];
        }
    }
    return 0;
}

static int UkeDpIsInvalidMmioVal(UINT32 val)
{
    return (val == 0xFFFFFFFFU || val == 0xCCE5CCE5U) ? 1 : 0;
}

static UINT32 UkeDpPackHpTp(UINT32 hp, UINT32 tp)
{
    return ((hp & 0xFFFFU) << 16U) | (tp & 0xFFFFU);
}

static UINT32 UkeDpReadRawUmacHpTp(
    const UKE_DP_STATE *dp,
    UINT32 ringId,
    UINT32 *outHpTp
)
{
    const UKE_DP_UMAC_RING *r = UkeDpFindUmacRingConst(dp, ringId);
    UINT32 hp;
    UINT32 tp;
    if (dp == 0 || dp->BarVa == 0 || dp->UmacInitialized == 0U || r == 0 || r->Initialized == 0U) {
        return 0U;
    }
    hp = UkeDpRead32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_HP);
    tp = UkeDpRead32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_TP);
    if (UkeDpIsInvalidMmioVal(hp) != 0 || UkeDpIsInvalidMmioVal(tp) != 0) {
        return 0U;
    }
    *outHpTp = UkeDpPackHpTp(hp, tp);
    return 1U;
}

static void UkeDpSampleLiveUmacRegs(UKE_DP_STATE *dp)
{
    UINT32 val = 0U;
    UINT32 i;
    if (dp == 0 || dp->BarVa == 0 || dp->UmacInitialized == 0U) {
        return;
    }
    if (UkeDpReadRawUmacHpTp(dp, UKE_DP_RING_ID_WBM_IDLE_LINK, &val) != 0U) {
        dp->LastLiveWbmIdleHpTp = val;
    }
    if (UkeDpReadRawUmacHpTp(dp, UKE_DP_RING_ID_REO_DST_BASE, &val) != 0U) {
        dp->LastLiveReo0HpTp = val;
    }
    if (UkeDpReadRawUmacHpTp(dp, UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 1U, &val) != 0U) {
        dp->LastLiveWbm1HpTp = val;
    }
    if (UkeDpReadRawUmacHpTp(dp, UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 3U, &val) != 0U) {
        dp->LastLiveWbm3HpTp = val;
    }
    if (UkeDpReadRawUmacHpTp(dp, UKE_DP_RING_ID_TCL_DATA_BASE, &val) != 0U) {
        dp->LastLiveTcl0HpTp = val;
    }
    for (i = 0U; i < dp->UmacRingCount && i < UKE_DP_UMAC_MAX_RINGS; ++i) {
        const UKE_DP_UMAC_RING *r = &dp->UmacRings[i];
        UINT32 hp;
        if (r->Initialized == 0U || r->IsDst == 0U || r->EntrySizeDwords == 0U) {
            continue;
        }
        hp = UkeDpRead32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_HP);
        if (hp != 0U &&
            UkeDpIsInvalidMmioVal(hp) == 0 &&
            hp < r->RingSizeDwords &&
            (hp % r->EntrySizeDwords) == 0U) {
            dp->UmacNonZeroDstMask |= (1U << i);
        }
    }
}

typedef struct _UKE_DP_LMAC_ALLOC_DESC {
    UINT32 SlotIdx;
    UINT32 RingId;
    UINT8  HttRingType;
    UINT8  HttRingId;
    UINT8  PdevId;
    UINT32 IsDst;
    UINT8  LoopcntDisable;
    UINT32 NumEntries;
    UINT32 EntrySizeDwords;
    UINT32 PostBufCount;
    UINT32 BufStride;
    UINT8  BufRbm;
    UINT32 CookieBase;
    UINT32 SetupStep;
    UINT32 IntrTimerUs;
    UINT32 IntrBatchEntries;
    UINT32 LowThreshWords;
} UKE_DP_LMAC_ALLOC_DESC;

UINT32 UkeDpAttachTargetHtt(
    UKE_DP_STATE *dp,
    UKE_CE_STATE *ce,
    UINT8 httEpId
)
{
    /* Exact 4 non-full-mon STA LMAC rings (MsiAddr=0; 0xB9 uses stock wlan_srng_rxdma_buf_cfg thresholds in kernel) */
    static const UKE_DP_LMAC_ALLOC_DESC kLmacTable[4] = {
        /* 1. 0xB8 rx_refill_buf_ring[0]: SW2SW=2, id=5, pdev=0, 4096x2w, 1536 bufs x 2048B, rbm=4 */
        {
            UKE_DP_LMAC_IDX_REFILL_0XB8, UKE_DP_RING_ID_RXDMA_REFILL_BUF0,
            (UINT8)UKE_HTT_SW_TO_SW_RING, (UINT8)UKE_HTT_HOST1_TO_FW_RXBUF_RING, 0U,
            0U, 0U, UKE_DP_RX_REFILL_RING_ENTRIES, 2U,
            UKE_DP_RX_REFILL_POST_COUNT, UKE_DP_RX_BUF_SIZE, (UINT8)UKE_DP_RX_BUF_RBM_QCA6750, 0x0001U,
            UKE_DP_STEP_HTT_SRING_0XB8, 0U, 0U, 0U
        },
        /* 2. 0xB9 rx_mac_buf_ring[0]: SW2HW=1, id=0, pdev=1, 1024x2w, bit25=1, 0 bufs (FW populates) */
        {
            UKE_DP_LMAC_IDX_MAC_BUF_0XB9, UKE_DP_RING_ID_RXDMA_MAC_BUF0,
            (UINT8)UKE_HTT_SW_TO_HW_RING, (UINT8)UKE_HTT_RXDMA_HOST_BUF_RING, 1U,
            0U, 1U, UKE_DP_RX_MAC_BUF_RING_ENTRIES, 2U,
            UKE_DP_RX_MAC_BUF_POST_COUNT, 0U, 0U, 0U,
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
            UKE_DP_STEP_HTT_SRING_0XB9, 0x200U, 0U, 0x200U
#else
            UKE_DP_STEP_HTT_SRING_0XB9, 0U, 0U, 0U
#endif
        },
        /* 3. 0xBD rxdma_err_dst_ring[0]: HW2SW=0, id=7, pdev=1, 1024x8w */
        {
            UKE_DP_LMAC_IDX_ERR_DST_0XBD, UKE_DP_RING_ID_RXDMA_ERR_DST0,
            (UINT8)UKE_HTT_HW_TO_SW_RING, (UINT8)UKE_HTT_RXDMA_NON_MONITOR_DST_RING, 1U,
            1U, 0U, UKE_DP_RX_ERR_DST_RING_ENTRIES, 8U,
            0U, 0U, 0U, 0U,
            UKE_DP_STEP_HTT_SRING_0XBD, 0U, 0U, 0U
        },
        /* 4. 0xBC rxdma_mon_status_ring[0]: SW2HW=1, id=1, pdev=1, 1024x2w, bit25=1, 512 bufs x 1536B, rbm=6 */
        {
            UKE_DP_LMAC_IDX_MON_STATUS_0XBC, UKE_DP_RING_ID_RXDMA_MON_STATUS0,
            (UINT8)UKE_HTT_SW_TO_HW_RING, (UINT8)UKE_HTT_RXDMA_MON_STATUS_RING, 1U,
            0U, 1U, UKE_DP_RX_MON_STATUS_RING_ENTRIES, 2U,
            UKE_DP_RX_MON_STATUS_POST_COUNT, UKE_DP_RX_MON_STATUS_BUF_STRIDE, (UINT8)UKE_DP_RX_MON_RBM_QCA6750, 0x20001U,
            UKE_DP_STEP_HTT_SRING_0XBC, 0U, 0U, 0U
        }
    };
    const UINT32 lmacCount = (UINT32)(sizeof(kLmacTable) / sizeof(kLmacTable[0]));
    UINT8 verBody[UKE_HTT_VERSION_REQ_BODY_BYTES];
    UINT8 rxCfgBody[UKE_HTT_RX_RING_CFG_BODY_BYTES];
    UINT32 poolBeforeLmac;
    UINT32 activeLmacCount;
    UINT32 rc;
    UINT32 idx;

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    static volatile UINT32 g_DpLmacRingLimit = 4U; /* Full stock 4 non-full-mon LMAC rings: 0xB8, 0xB9, 0xBD, 0xBC */
    static volatile UINT32 g_DpEnableRxRingCfg = 1U; /* Send stock HTT_RX_RING_CFG (0x0C) for 0xB9 + empty for 0xBC */
#else
    static volatile UINT32 g_DpLmacRingLimit = 4U; /* Host unit tests exercise all 4 LMAC rings + full HTT_RX_RING_CFG (0x0C) */
    static volatile UINT32 g_DpEnableRxRingCfg = 1U;
#endif

    if (dp == 0 || ce == 0 || ce->Initialized == 0U || httEpId == 0U) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (dp->UmacInitialized == 0U) {
        return UKE_DP_ERR_NOT_INIT;
    }

    dp->Ce      = ce;
    dp->HttEpId = httEpId;

    /* 1. Send HTT_H2T_MSG_TYPE_VERSION_REQ (0x00) on CE4 & wait for VERSION_CONF (0x00) on CE1 */
    dp->LastStep = UKE_DP_STEP_HTT_VER_REQ;
    UkeDpBuildHttVersionReq(verBody);
    rc = UkeDpSendHttH2t(dp, verBody, (UINT32)sizeof(verBody));
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    dp->LastStep = UKE_DP_STEP_HTT_VER_CONF;
    rc = UkeDpPollCe1VersionConf(dp, UKE_DP_HTT_VER_TIMEOUT_MS);
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    activeLmacCount = (g_DpLmacRingLimit < lmacCount) ? g_DpLmacRingLimit : lmacCount;
    if (activeLmacCount > 0U) {
        /* 2. Allocate & populate the non-full-mon LMAC rings (0xB8, 0xB9, 0xBD, 0xBC) */
        dp->LastStep   = UKE_DP_STEP_LMAC_ALLOC_POPULATE;
        poolBeforeLmac = dp->PoolUsed;

        for (idx = 0U; idx < activeLmacCount; ++idx) {
            const UKE_DP_LMAC_ALLOC_DESC *d = &kLmacTable[idx];
            rc = UkeDpAllocLmacRing(
                dp,
                d->SlotIdx,
                d->RingId,
                d->HttRingType,
                d->HttRingId,
                d->PdevId,
                d->IsDst,
                d->LoopcntDisable,
                d->NumEntries,
                d->EntrySizeDwords,
                d->PostBufCount,
                d->BufStride,
                d->BufRbm,
                d->CookieBase
            );
            if (rc != UKE_DP_OK) {
                dp->LastError = rc;
                return rc;
            }
        }

        /* PoC flush LMAC rings + buffers + shadow HP/TP before telling FW via HTT SRING_SETUP */
        if (dp->PoolUsed > poolBeforeLmac) {
            UkeDpDcCivac(dp, dp->PoolVa + poolBeforeLmac, (UINT64)(dp->PoolUsed - poolBeforeLmac));
        }
        UkeDpBarrierSt();

        /* 3. Send HTT_H2T_MSG_TYPE_SRING_SETUP (0x0B) in exact stock order: 0xB8->0xB9->0xBD->0xBC */
        for (idx = 0U; idx < activeLmacCount; ++idx) {
            const UKE_DP_LMAC_ALLOC_DESC *d = &kLmacTable[idx];
            dp->LastStep = d->SetupStep;
            rc = UkeDpSendLmacSringSetup(
                dp,
                &dp->LmacRings[d->SlotIdx],
                d->IntrTimerUs,
                d->IntrBatchEntries,
                d->LowThreshWords
            );
            if (rc != UKE_DP_OK) {
                dp->LastError = rc;
                return rc;
            }
            dp->HttSringSetupCount++;
        }

        UkeDpDrainCe1Briefly(dp, 5U);
        if (UkeDpWdogFired(dp) != 0) {
            dp->LastError = UKE_DP_ERR_WDOG_FIRED;
            return UKE_DP_ERR_WDOG_FIRED;
        }

        if (g_DpEnableRxRingCfg != 0U) {
            /* 4. Send HTT_H2T_MSG_TYPE_RX_RING_CFG (0x0C) for 0xB9 (0x407F/0xC001) + empty filter for 0xBC */
            dp->LastStep = UKE_DP_STEP_HTT_RX_RING_CFG;
            UkeDpBuildHttRxRingCfg(
                1U, /* pdev_id = 1 (mac0) */
                (UINT8)UKE_HTT_RXDMA_HOST_BUF_RING,
                (UINT16)UKE_DP_RX_BUF_SIZE,
                UKE_HTT_RX_TLV_FILTER_QCA6750,
                UKE_HTT_FP_CTRL_FILTER_QCA6750,
                UKE_HTT_FP_DATA_FILTER_QCA6750,
                (UINT16)UKE_HTT_RX_DROP_THRESH_QCA6750,
                rxCfgBody
            );
            rc = UkeDpSendHttH2t(dp, rxCfgBody, (UINT32)sizeof(rxCfgBody));
            if (rc != UKE_DP_OK) {
                dp->LastError = rc;
                return rc;
            }
            dp->HttRxRingCfgSent++;

            if (activeLmacCount >= 4U) {
                dp->LastStep = UKE_DP_STEP_HTT_MON_CFG;
                UkeDpBuildHttRxRingCfgEmpty(
                    1U,
                    (UINT8)UKE_HTT_RXDMA_MON_STATUS_RING,
                    (UINT16)UKE_DP_RX_MON_STATUS_BUF_SIZE,
                    rxCfgBody
                );
                rc = UkeDpSendHttH2t(dp, rxCfgBody, (UINT32)sizeof(rxCfgBody));
                if (rc != UKE_DP_OK) {
                    dp->LastError = rc;
                    return rc;
                }
                dp->HttRxRingCfgSent++;
            }

            UkeDpDrainCe1Briefly(dp, 15U);
            if (UkeDpWdogFired(dp) != 0) {
                dp->LastError = UKE_DP_ERR_WDOG_FIRED;
                return UKE_DP_ERR_WDOG_FIRED;
            }
        }
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
        /* Respond to FW HTT_T2H_MSG_TYPE_RX_FSE_CMEM_ADDR_IND (0x30) with RX_FSE_SETUP_CFG (0x12) */
        if ((dp->HttOtherT2hFirstW0 & 0xFFU) == 0x30U || (dp->HttOtherT2hLastW0 & 0xFFU) == 0x30U) {
            UINT8 fseBody[56];
            UkeDpBuildHttRxFseSetupCfg(0U, 128U, 8U, 0x0010F680U, 0x00000010U, fseBody);
            rc = UkeDpSendHttH2t(dp, fseBody, (UINT32)sizeof(fseBody));
            if (rc != UKE_DP_OK) {
                dp->LastError = rc;
                return rc;
            }
            UkeDpDrainCe1Briefly(dp, 5U);
            if (UkeDpWdogFired(dp) != 0) {
                dp->LastError = UKE_DP_ERR_WDOG_FIRED;
                return UKE_DP_ERR_WDOG_FIRED;
            }
        }
        /* Send Stock Android 12-byte HTT_H2T_MSG_TYPE_RX_FISA_CFG (0x15 = 21) matching dp_htt_rx_fisa_config */
        {
            UINT8 fisaBody[12];
            UkeDpWriteLe32(fisaBody + 0U, 0x00000015U);
            UkeDpWriteLe32(fisaBody + 4U, 0x0000001FU);
            UkeDpWriteLe32(fisaBody + 8U, 0x00000000U);
            rc = UkeDpSendHttH2t(dp, fisaBody, (UINT32)sizeof(fisaBody));
            if (rc != UKE_DP_OK) {
                dp->LastError = rc;
                return rc;
            }
            UkeDpDrainCe1Briefly(dp, 5U);
            if (UkeDpWdogFired(dp) != 0) {
                dp->LastError = UKE_DP_ERR_WDOG_FIRED;
                return UKE_DP_ERR_WDOG_FIRED;
            }
        }
#endif
    }

    /* 5. Re-program REO global + error destination remap + TCL1 DSCP-TID map AFTER HTT_RX_RING_CFG */
    rc = UkeDpInitReoGlobalRegs(dp);
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }
    rc = UkeDpInitTclDscpTidMap(dp);
    if (rc != UKE_DP_OK) {
        dp->LastError = rc;
        return rc;
    }

    /* Snapshot WBM_IDLE_LINK (0x78) MISC and live UMAC ring HP/TP before scan begins */
    {
        const UKE_DP_UMAC_RING *wbmIdle = UkeDpFindUmacRingConst(dp, UKE_DP_RING_ID_WBM_IDLE_LINK);
        if (wbmIdle != 0 && wbmIdle->Initialized != 0U) {
            dp->PostHttWbmIdleMisc = UkeDpRead32(dp->BarVa, wbmIdle->Reg0BarOff + UKE_SRNG_REG_MISC);
        }
    }
    UkeDpSampleLiveUmacRegs(dp);
    dp->PostHttWbmIdleHpTp = dp->LastLiveWbmIdleHpTp;

    dp->HttAttached = 1U;
    dp->LastStep    = UKE_DP_STEP_HTT_DONE;
    dp->LastError   = UKE_DP_OK;
    return UKE_DP_OK;
}

/* =========================================================================
 * Runtime DP Ring Drain, Link-Desc Release & 0xB8 Buffer Replenishment
 * ========================================================================= */

static int UkeDpIsValidLinkDescIova(const UKE_DP_STATE *dp, UINT64 iova)
{
    UINT64 poolBytes;
    if (dp == 0 || dp->LinkDescPoolVa == 0 || dp->LinkDescCount == 0U || iova < dp->LinkDescPoolIova) {
        return 0;
    }
    poolBytes = (UINT64)dp->LinkDescCount * (UINT64)UKE_DP_LINK_DESC_SIZE;
    if ((iova - dp->LinkDescPoolIova) >= poolBytes) {
        return 0;
    }
    if (((iova - dp->LinkDescPoolIova) & ((UINT64)UKE_DP_LINK_DESC_SIZE - 1ULL)) != 0ULL) {
        return 0;
    }
    return 1;
}

static void UkeDpRecycleRxBuf(
    UKE_DP_STATE *dp,
    UINT64 bufIova,
    UINT32 cookie,
    UINT32 *refillDirtyMask
)
{
    static const UINT32 kSrcSlots[3] = {
        UKE_DP_LMAC_IDX_REFILL_0XB8,
        UKE_DP_LMAC_IDX_MON_BUF_0XBA,
        UKE_DP_LMAC_IDX_MON_STATUS_0XBC
    };
    UINT32 s;

    for (s = 0U; s < 3U; ++s) {
        UINT32 slotIdx = kSrcSlots[s];
        UKE_DP_LMAC_RING *r = &dp->LmacRings[slotIdx];
        UINT64 off;
        UINT32 hwTp;
        UINT32 nextHp;

        if (r->RingVa == 0 || r->HpAddrVa == 0 || r->TpAddrVa == 0 ||
            r->BufPoolBytes == 0U || r->BufStride == 0U || r->RingSizeDwords < 2U ||
            bufIova < r->BufPoolIova) {
            continue;
        }
        off = bufIova - r->BufPoolIova;
        if (off >= (UINT64)r->BufPoolBytes || (off % (UINT64)r->BufStride) != 0ULL) {
            continue;
        }

        UkeDpDcCivac(dp, (void *)(UINT8 *)r->TpAddrVa, 64ULL);
        hwTp = *r->TpAddrVa;
        if (hwTp >= r->RingSizeDwords || (hwTp & 1U) != 0U) {
            return;
        }

        nextHp = (r->SwHpDwords + 2U) % r->RingSizeDwords;
        if (nextHp == hwTp) {
            return;
        }

        if (cookie == 0U) {
            cookie = r->CookieBase + (UINT32)(off / (UINT64)r->BufStride);
        }

        UkeDpEncodeBuffAddrInfo(
            &r->RingVa[r->SwHpDwords],
            bufIova,
            cookie,
            (UINT8)r->BufRbm
        );
        UkeDpDcCivac(dp, (void *)&r->RingVa[r->SwHpDwords], 8ULL);
        r->SwHpDwords = nextHp;
        *refillDirtyMask |= (1U << slotIdx);
        dp->RxBufRecycledCount++;
        return;
    }
}

static void UkeDpReturnLinkDesc(
    UKE_DP_STATE *dp,
    UINT32 w0,
    UINT32 w1,
    UINT32 *sw2wbmDirty
)
{
    UKE_DP_UMAC_RING *sw2wbm = UkeDpFindUmacRing(dp, UKE_DP_RING_ID_SW2WBM_RELEASE);
    UINT32 hwTp = 0U;
    UINT32 nextHp;
    UINT32 *slot;
    UINT32 k;

    if (sw2wbm == 0 || sw2wbm->Initialized == 0U ||
        sw2wbm->RingVa == 0 || sw2wbm->EntrySizeDwords != 8U || sw2wbm->RingSizeDwords < 8U) {
        return;
    }

    if (sw2wbm->WbPtrVa != 0) {
        UkeDpDcCivac(dp, (void *)(UINT8 *)sw2wbm->WbPtrVa, 64ULL);
        hwTp = *sw2wbm->WbPtrVa;
        if (hwTp >= sw2wbm->RingSizeDwords || (hwTp % sw2wbm->EntrySizeDwords) != 0U) {
            return;
        }
    }

    nextHp = (sw2wbm->SwHpDwords + sw2wbm->EntrySizeDwords) % sw2wbm->RingSizeDwords;
    if (nextHp == hwTp && dp->BarVa != 0) {
        UINT32 mmioTp = UkeDpRead32(dp->BarVa, sw2wbm->Reg1BarOff + UKE_SRNG_REG1_TP);
        if (UkeDpIsInvalidMmioVal(mmioTp) == 0 &&
            mmioTp < sw2wbm->RingSizeDwords &&
            (mmioTp % sw2wbm->EntrySizeDwords) == 0U &&
            !(mmioTp == 0U && hwTp != 0U)) {
            hwTp = mmioTp;
        }
    }
    if (nextHp == hwTp) {
        return;
    }

    slot = &sw2wbm->RingVa[sw2wbm->SwHpDwords];
    for (k = 0U; k < 8U; ++k) {
        slot[k] = 0U;
    }
    slot[0] = w0;
    slot[1] = w1;
    slot[2] = UKE_DP_SW2WBM_REL_LINK_DESC_W2;
    UkeDpDcCivac(dp, (void *)slot, 32ULL);

    sw2wbm->SwHpDwords = nextHp;
    *sw2wbmDirty = 1U;
    dp->LinkDescReturnedCount++;
}

static int UkeDpReadNextChainedLink(
    const UKE_DP_STATE *dp,
    const UINT8 *linkVa,
    UINT32 offset,
    UINT64 curIova,
    UINT32 *outLo,
    UINT32 *outHi,
    UINT64 *outIova
)
{
    UINT32 nLo = UkeDpReadLe32(linkVa + offset);
    UINT32 nHi = UkeDpReadLe32(linkVa + offset + 4U);
    UINT64 nIova = (UINT64)nLo | (((UINT64)(nHi & 0xFFU)) << 32U);
    UINT32 nRbm = (nHi >> 8U) & 0x7U;

    if (nIova != curIova &&
        nRbm == UKE_DP_RBM_WBM_IDLE_DESC_LIST &&
        UkeDpIsValidLinkDescIova(dp, nIova) != 0) {
        *outLo   = nLo;
        *outHi   = nHi;
        *outIova = nIova;
        return 1;
    }
    return 0;
}

UINT32 UkeDpClassifyWbmRxDesc(const UINT32 desc[8])
{
    UINT32 w2;
    UINT32 relSrc;

    if (desc == 0) {
        return UKE_DP_RX_DELIVER_NONE;
    }

    /* Verified verbatim from QCA6750 hal_rx_wbm_err_info_get_generic_li & dp_rx_wbm_err_process */
    w2     = desc[2];
    relSrc = w2 & 0x07U;

    if (relSrc == UKE_DP_WBM_REL_SRC_REO) {
        UINT32 reoPushReason = (w2 >> 24U) & 0x03U;
        if (reoPushReason == UKE_DP_WBM_PUSH_REASON_ROUTING_INST) {
            return UKE_DP_RX_DELIVER_ALL;
        }
        if (reoPushReason == UKE_DP_WBM_PUSH_REASON_ERR_DETECTED) {
            UINT32 reoErr = (w2 >> 26U) & 0x1FU;
            if (reoErr == UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0 ||
                reoErr == UKE_DP_REO_ERR_REGULAR_2K_JUMP ||
                reoErr == UKE_DP_REO_ERR_OOR) {
                return UKE_DP_RX_DELIVER_ALL;
            }
        }
        return UKE_DP_RX_DELIVER_NONE;
    }

    if (relSrc == UKE_DP_WBM_REL_SRC_RXDMA) {
        UINT32 rxdmaPushReason = (w2 >> 17U) & 0x03U;
        if (rxdmaPushReason == UKE_DP_WBM_PUSH_REASON_ROUTING_INST) {
            return UKE_DP_RX_DELIVER_ALL;
        }
        if (rxdmaPushReason == UKE_DP_WBM_PUSH_REASON_ERR_DETECTED) {
            UINT32 rxdmaErr = (w2 >> 19U) & 0x1FU;
            if (rxdmaErr == UKE_DP_RXDMA_ERR_UNENCRYPTED_FRAME) {
                return UKE_DP_RX_DELIVER_EAPOL_ONLY;
            }
            if (rxdmaErr == UKE_DP_RXDMA_ERR_WIFI_PARSE) {
                return UKE_DP_RX_DELIVER_ALL;
            }
        }
        return UKE_DP_RX_DELIVER_NONE;
    }

    return UKE_DP_RX_DELIVER_NONE;
}

UINT32 UkeDpClassifyReoExcepDesc(const UINT32 desc[8])
{
    UINT32 reoErr;

    if (desc == 0) {
        return UKE_DP_RX_DELIVER_NONE;
    }

    /* Verified verbatim from hal_rx_get_reo_error_code_li & dp_rx_err_process (mask 0x10a0 + 0) */
    reoErr = (desc[7] >> 11U) & 0x1FU;
    if (reoErr == UKE_DP_REO_ERR_QUEUE_DESC_ADDR_0 ||
        reoErr == UKE_DP_REO_ERR_REGULAR_2K_JUMP ||
        reoErr == UKE_DP_REO_ERR_OOR ||
        reoErr == UKE_DP_REO_ERR_2K_ERR_HANDLING_FLAG_SET) {
        return UKE_DP_RX_DELIVER_ALL;
    }
    return UKE_DP_RX_DELIVER_NONE;
}

static void UkeDpDeliverRxBufIfReady(UKE_DP_STATE *dp, UINT64 bufIova, UINT32 deliverMode)
{
    UKE_DP_LMAC_RING *r;
    UINT64 off;
    UINT8 *bufVa;
    UKE_DP_RX_META meta;
    const UINT8 *ethPtr;
    UINT32 ethLen;

    if (dp == 0 || dp->Ops.OnRxFrame == 0 || deliverMode == UKE_DP_RX_DELIVER_NONE) {
        return;
    }

    r = &dp->LmacRings[UKE_DP_LMAC_IDX_REFILL_0XB8];
    if (r->BufPoolVa == 0 || r->BufPoolBytes == 0U || r->BufStride == 0U || bufIova < r->BufPoolIova) {
        return;
    }
    off = bufIova - r->BufPoolIova;
    if (off >= (UINT64)r->BufPoolBytes || (off % (UINT64)r->BufStride) != 0ULL) {
        return;
    }

    bufVa = r->BufPoolVa + (UINT32)off;
    UkeDpDcCivac(dp, bufVa, (UINT64)r->BufStride);

    if (!UkeDpParseRxTlv6750(bufVa, r->BufStride, &meta)) {
        dp->RxDroppedErrCount++;
        dp->LastRxDropReason = 1U;
        return;
    }
    /*
     * Stock dp_rx_process_rxdma_err does not reject EAPOL on rxdma_err==5 (UNENCRYPTED_ERR)
     * via mpdu_end.decrypt_err; hardware already separates rxdma_err==3 (DECRYPT_ERR, dropped
     * in UkeDpClassifyWbmRxDesc). Always drop MIC errors, and drop decrypt_err on non-EAPOL paths.
     */
    if (meta.MicErr != 0U ||
        (meta.DecryptErr != 0U && deliverMode != UKE_DP_RX_DELIVER_EAPOL_ONLY)) {
        dp->RxDroppedErrCount++;
        dp->LastRxDropReason = 2U;
        return;
    }

    ethPtr = bufVa + meta.PayloadOffset;
    ethLen = meta.PayloadLen;

    /* Convert 802.3 + LLC/SNAP (AA AA 03 00 00 00 EtherType) to Ethernet II if HW used 802.3 decap */
    if (meta.DecapFormat == UKE_DP_RX_DECAP_802_3 &&
        ethLen >= 22U &&
        ethPtr[14] == 0xAAU && ethPtr[15] == 0xAAU && ethPtr[16] == 0x03U &&
        ethPtr[17] == 0x00U && ethPtr[18] == 0x00U && ethPtr[19] == 0x00U &&
        (ethLen - 8U) <= (UINT32)sizeof(dp->RxConvBuf)) {
        UkeDpCopyMem(dp->RxConvBuf + 0U,  ethPtr + 0U,  12U); /* DA + SA */
        UkeDpCopyMem(dp->RxConvBuf + 12U, ethPtr + 20U, ethLen - 20U); /* EtherType + Payload */
        ethPtr = dp->RxConvBuf;
        ethLen = ethLen - 8U;
    } else if (meta.DecapFormat != UKE_DP_RX_DECAP_ETHERNET &&
               meta.DecapFormat != UKE_DP_RX_DECAP_802_3) {
        dp->RxDroppedErrCount++;
        dp->LastRxDropReason = 3U | ((UINT32)meta.DecapFormat << 8U);
        return;
    }

    if (ethLen < 14U) {
        dp->RxDroppedErrCount++;
        dp->LastRxDropReason = 4U;
        return;
    }

    dp->LastRxEtherType = ((UINT32)ethPtr[12] << 8U) | (UINT32)ethPtr[13];

    /* For RXDMA UNENCRYPTED_ERR (5) on an RSNA peer, only deliver EAPOL (EtherType 0x888E) */
    if (deliverMode == UKE_DP_RX_DELIVER_EAPOL_ONLY &&
        (ethPtr[12] != 0x88U || ethPtr[13] != 0x8EU)) {
        dp->RxDroppedErrCount++;
        dp->LastRxDropReason = 5U;
        return;
    }

    dp->RxDeliveredCount++;
    if (dp->FirstRxLen == 0U) {
        UINT32 copyN = (ethLen < 48U) ? ethLen : 48U;
        dp->FirstRxLen  = ethLen;
        dp->FirstRxMeta = (((UINT32)meta.DecapFormat) << 24U) |
                          (((UINT32)meta.L3HdrPad) << 16U) |
                          ((UINT32)meta.MsduLen & 0xFFFFU);
        UkeDpCopyMem(dp->FirstRxBytes, ethPtr, copyN);
    }
    dp->Ops.OnRxFrame(dp->Ops.UserCtx, ethPtr, ethLen, &meta);
}

static int UkeDpIsTxCompDesc(const UKE_DP_STATE *dp, UINT32 w0, UINT32 w1)
{
    UINT32 cookie = (w1 >> 11U) & 0x1FFFFFU;
    UINT64 iova = (UINT64)w0 | (((UINT64)(w1 & 0xFFU)) << 32U);

    if (dp == 0 || dp->TxPoolsReady == 0U) {
        return 0;
    }
    if (cookie >= UKE_DP_TX_COOKIE_BASE &&
        cookie < (UKE_DP_TX_COOKIE_BASE + UKE_DP_TX_BUF_COUNT)) {
        return 1;
    }
    if (dp->TxBufPoolBytes > 0U &&
        iova >= dp->TxBufPoolIova &&
        (iova - dp->TxBufPoolIova) < (UINT64)dp->TxBufPoolBytes) {
        return 1;
    }
    return 0;
}

static void UkeDpHandleTxCompDesc(UKE_DP_STATE *dp, const UINT32 desc[8])
{
    UKE_DP_TX_COMP_INFO comp;
    UINT32 slotIdx = 0xFFFFFFFFU;

    UkeDpParseWbmTxComp(desc, &comp);

    if (comp.SwCookie >= UKE_DP_TX_COOKIE_BASE &&
        comp.SwCookie < (UKE_DP_TX_COOKIE_BASE + UKE_DP_TX_BUF_COUNT)) {
        slotIdx = comp.SwCookie - UKE_DP_TX_COOKIE_BASE;
    } else if (dp->TxBufPoolBytes > 0U) {
        UINT64 iova = (UINT64)desc[0] | (((UINT64)(desc[1] & 0xFFU)) << 32U);
        if (iova >= dp->TxBufPoolIova && (iova - dp->TxBufPoolIova) < (UINT64)dp->TxBufPoolBytes) {
            slotIdx = (UINT32)((iova - dp->TxBufPoolIova) / (UINT64)UKE_DP_TX_BUF_SIZE);
        }
    }

    if (slotIdx < UKE_DP_TX_BUF_COUNT && dp->TxSlotInUse[slotIdx] != 0U) {
        dp->TxSlotInUse[slotIdx] = 0U;
        if (dp->TxOutstanding != 0U) {
            dp->TxOutstanding--;
        }
    }
    dp->TxCompletedCount++;
    dp->LastTxCompW2        = desc[2];
    dp->LastTxCompW3        = desc[3];
    dp->LastTxCompRelSrc    = (UINT32)comp.RelSrc;
    dp->LastTxCompRelReason = (UINT32)comp.RelReason;
    dp->LastTxCompPeerId    = (UINT32)comp.PeerId;
    if (comp.RelSrc == UKE_DP_WBM_REL_SRC_TQM && comp.RelReason == 0U) {
        dp->TxCompTqmOkCount++;
    } else if (comp.RelSrc == UKE_DP_WBM_REL_SRC_FW) {
        UINT32 httStatus = (desc[2] >> 9U) & 0x0FU;
        if (httStatus == 0U) {
            dp->TxCompFwOkCount++;
        } else if (httStatus == 1U) {
            dp->TxCompFwDropCount++;
            dp->TxCompErrCount++;
        } else if (httStatus == 5U) {
            dp->TxCompFwMecCount++;
            dp->TxCompErrCount++;
        } else {
            dp->TxCompOtherErrCount++;
            dp->TxCompErrCount++;
        }
    } else {
        dp->TxCompOtherErrCount++;
        dp->TxCompErrCount++;
    }
    if (dp->Ops.OnTxComplete != 0) {
        dp->Ops.OnTxComplete(dp->Ops.UserCtx, &comp);
    }
}

static void UkeDpHandleBufOrLinkDesc(
    UKE_DP_STATE *dp,
    UINT32 w0,
    UINT32 w1,
    UINT32 deliverMode,
    UINT32 *refillDirty,
    UINT32 *sw2wbmDirty
)
{
    UINT64 iova = (UINT64)w0 | (((UINT64)(w1 & 0xFFU)) << 32U);
    UINT32 cookie = (w1 >> 11U) & 0x1FFFFFU;

    if (UkeDpIsValidLinkDescIova(dp, iova) != 0) {
        UINT32 curW0 = w0;
        UINT32 curW1 = w1;
        UINT64 curIova = iova;
        UINT32 hop;

        for (hop = 0U; hop < 8U; ++hop) {
            UINT8 *linkVa = dp->LinkDescPoolVa + (curIova - dp->LinkDescPoolIova);
            UINT32 nextW0 = 0U;
            UINT32 nextW1 = 0U;
            UINT64 nextIova = 0ULL;
            int hasNext = 0;
            UINT32 m;

            /* PoC invalidate BEFORE reading HW-written 128 B link descriptor (NEVER CPU-write it) */
            UkeDpDcCivac(dp, linkVa, (UINT64)UKE_DP_LINK_DESC_SIZE);

            for (m = 0U; m < UKE_DP_MSDU_LINK_MAX_MSDUS; ++m) {
                const UINT8 *entry = linkVa + UKE_DP_MSDU_LINK_LIST_OFFSET +
                                     (m * UKE_DP_MSDU_LINK_ENTRY_STRIDE);
                UINT32 bLo = UkeDpReadLe32(entry);
                UINT32 bHi = UkeDpReadLe32(entry + 4U);
                UINT64 bIova;
                UINT32 bCookie;

                if (bLo == 0U && (bHi & 0xFFU) == 0U) {
                    break;
                }
                bIova   = (UINT64)bLo | (((UINT64)(bHi & 0xFFU)) << 32U);
                bCookie = (bHi >> 11U) & 0x1FFFFFU;
                if (deliverMode != UKE_DP_RX_DELIVER_NONE) {
                    UkeDpDeliverRxBufIfReady(dp, bIova, deliverMode);
                }
                UkeDpRecycleRxBuf(dp, bIova, bCookie, refillDirty);
            }

            if (UkeDpReadNextChainedLink(dp, linkVa, 8U, curIova, &nextW0, &nextW1, &nextIova) != 0 ||
                UkeDpReadNextChainedLink(dp, linkVa, 0U, curIova, &nextW0, &nextW1, &nextIova) != 0) {
                hasNext = 1;
            }

            UkeDpReturnLinkDesc(dp, curW0, curW1, sw2wbmDirty);
            if (hasNext == 0) {
                break;
            }
            curW0   = nextW0;
            curW1   = nextW1;
            curIova = nextIova;
        }
        return;
    }

    if (deliverMode != UKE_DP_RX_DELIVER_NONE) {
        UkeDpDeliverRxBufIfReady(dp, iova, deliverMode);
    }
    UkeDpRecycleRxBuf(dp, iova, cookie, refillDirty);
}

static UINT32 UkeDpReadDstHwHp(const UKE_DP_STATE *dp, const UKE_DP_UMAC_RING *r)
{
    UINT32 hwHp;
    UkeDpDcCivac(dp, (void *)(UINT8 *)r->WbPtrVa, 64ULL);
    hwHp = *r->WbPtrVa;
    if (dp->BarVa != 0 &&
        ((hwHp == r->SwTpDwords && (dp->PollCallCount & 0x1FU) == 1U) ||
         (hwHp == 0U && r->SwTpDwords != 0U))) {
        UINT32 mmioHp = UkeDpRead32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_HP);
        if (UkeDpIsInvalidMmioVal(mmioHp) == 0 &&
            mmioHp < r->RingSizeDwords &&
            (mmioHp % r->EntrySizeDwords) == 0U &&
            !(mmioHp == 0U && hwHp != 0U)) {
            hwHp = mmioHp;
        }
    }
    return hwHp;
}

static UINT32 UkeDpDrainUmacDstRing(
    UKE_DP_STATE *dp,
    UKE_DP_UMAC_RING *r,
    UINT32 isReo,
    UINT32 *refillDirty,
    UINT32 *sw2wbmDirty
)
{
    UINT32 hwHp;
    UINT32 count = 0U;

    if (r->Initialized == 0U || r->IsDst == 0U || r->WbPtrVa == 0 || r->RingVa == 0 ||
        r->EntrySizeDwords < 2U || r->RingSizeDwords < r->EntrySizeDwords) {
        return 0U;
    }

    hwHp = UkeDpReadDstHwHp(dp, r);
    if (hwHp >= r->RingSizeDwords || (hwHp % r->EntrySizeDwords) != 0U) {
        return 0U;
    }

    while (r->SwTpDwords != hwHp && count < 64U) {
        UINT32 *desc = &r->RingVa[r->SwTpDwords];
        UkeDpDcCivac(dp, (void *)desc, (UINT64)r->EntrySizeDwords * 4ULL);
        if (isReo == 0U && r->EntrySizeDwords >= 8U && UkeDpIsTxCompDesc(dp, desc[0], desc[1]) != 0) {
            UkeDpHandleTxCompDesc(dp, desc);
        } else {
            UINT32 deliverMode = (isReo != 0U) ? UKE_DP_RX_DELIVER_ALL : UKE_DP_RX_DELIVER_NONE;
            if (isReo == 0U && r->EntrySizeDwords >= 8U) {
                deliverMode = UkeDpClassifyWbmRxDesc(desc);
            } else if (isReo != 0U && r->RingId == UKE_DP_RING_ID_REO_EXCEPTION && r->EntrySizeDwords >= 8U) {
                deliverMode = UkeDpClassifyReoExcepDesc(desc);
            }
            dp->LastRxRingId      = r->RingId;
            dp->LastRxDeliverMode = deliverMode;
            dp->LastRxDescW0      = desc[0];
            dp->LastRxDescW1      = desc[1];
            dp->LastRxDescW2      = (r->EntrySizeDwords >= 3U) ? desc[2] : 0U;
            dp->LastRxDescW7      = (r->EntrySizeDwords >= 8U) ? desc[7] : 0U;
            UkeDpHandleBufOrLinkDesc(dp, desc[0], desc[1], deliverMode, refillDirty, sw2wbmDirty);
        }
        r->SwTpDwords = (r->SwTpDwords + r->EntrySizeDwords) % r->RingSizeDwords;
        if (isReo != 0U) {
            dp->ReoDrainedCount++;
        } else {
            dp->WbmRelDrainedCount++;
        }
        count++;
    }

    if (count > 0U) {
        UkeDpBarrierSt();
        UkeDpWrite32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_TP, r->SwTpDwords);
    }
    return count;
}

static UINT32 UkeDpDrainStatusRing(UKE_DP_STATE *dp, UKE_DP_UMAC_RING *r)
{
    UINT32 hwHp;
    UINT32 deltaWords;
    UINT32 entries;

    if (r->Initialized == 0U || r->IsDst == 0U || r->WbPtrVa == 0 ||
        r->EntrySizeDwords == 0U || r->RingSizeDwords == 0U) {
        return 0U;
    }

    hwHp = UkeDpReadDstHwHp(dp, r);
    if (hwHp >= r->RingSizeDwords || (hwHp % r->EntrySizeDwords) != 0U || hwHp == r->SwTpDwords) {
        return 0U;
    }

    deltaWords = (hwHp >= r->SwTpDwords)
        ? (hwHp - r->SwTpDwords)
        : ((r->RingSizeDwords - r->SwTpDwords) + hwHp);
    entries = deltaWords / r->EntrySizeDwords;

    r->SwTpDwords = hwHp;
    dp->StatusDrainedCount += entries;
    UkeDpBarrierSt();
    UkeDpWrite32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_TP, r->SwTpDwords);
    return entries;
}

static UINT32 UkeDpDrainLmacDstRing(
    UKE_DP_STATE *dp,
    UINT32 slotIdx,
    UINT32 isMonDst,
    UINT32 *refillDirtyMask,
    UINT32 *sw2wbmDirty
)
{
    UKE_DP_LMAC_RING *r = &dp->LmacRings[slotIdx];
    UINT32 hwHp;
    UINT32 count = 0U;

    if (r->RingVa == 0 || r->HpAddrVa == 0 || r->TpAddrVa == 0 || r->IsDst == 0U ||
        r->EntrySizeDwords < 2U || r->RingSizeDwords < r->EntrySizeDwords) {
        return 0U;
    }

    UkeDpDcCivac(dp, (void *)(UINT8 *)r->HpAddrVa, 64ULL);
    hwHp = *r->HpAddrVa;
    if (hwHp >= r->RingSizeDwords || (hwHp % r->EntrySizeDwords) != 0U) {
        return 0U;
    }

    while (r->SwTpDwords != hwHp && count < 64U) {
        UINT32 *desc = &r->RingVa[r->SwTpDwords];
        UkeDpDcCivac(dp, (void *)desc, (UINT64)r->EntrySizeDwords * 4ULL);
        UkeDpHandleBufOrLinkDesc(dp, desc[0], desc[1], 0U, refillDirtyMask, sw2wbmDirty);
        r->SwTpDwords = (r->SwTpDwords + r->EntrySizeDwords) % r->RingSizeDwords;
        if (isMonDst != 0U) {
            dp->MonDstDrainedCount++;
        } else {
            dp->ErrDstDrainedCount++;
        }
        count++;
    }

    if (count > 0U) {
        UkeDpBarrierSt();
        *r->TpAddrVa = r->SwTpDwords;
        UkeDpDcCivac(dp, (void *)(UINT8 *)r->TpAddrVa, 64ULL);
        UkeDpBarrierSt();
    }
    return count;
}

UINT32 UkeDpPollAndReplenish(UKE_DP_STATE *dp)
{
    UINT32 totalDrained = 0U;
    UINT32 refillDirtyMask = 0U;
    UINT32 sw2wbmDirty = 0U;
    UINT32 i;
    UINT32 burst;

    if (dp == 0 || dp->UmacInitialized == 0U || dp->HttAttached == 0U || dp->BarVa == 0) {
        return 0U;
    }

    dp->PollCallCount++;

    for (i = 0U; i < dp->UmacRingCount && i < UKE_DP_UMAC_MAX_RINGS; ++i) {
        UKE_DP_UMAC_RING *r = &dp->UmacRings[i];
        if (r->Initialized == 0U || r->IsDst == 0U) {
            continue;
        }
        if (r->RingId == UKE_DP_RING_ID_REO_STATUS || r->RingId == UKE_DP_RING_ID_TCL_STATUS) {
            totalDrained += UkeDpDrainStatusRing(dp, r);
        } else if ((r->RingId >= UKE_DP_RING_ID_REO_DST_BASE &&
                    r->RingId < (UKE_DP_RING_ID_REO_DST_BASE + 4U)) ||
                   r->RingId == UKE_DP_RING_ID_REO_EXCEPTION) {
            totalDrained += UkeDpDrainUmacDstRing(dp, r, 1U, &refillDirtyMask, &sw2wbmDirty);
        } else if (r->RingId >= UKE_DP_RING_ID_WBM2SW_RELEASE_BASE &&
                   r->RingId < (UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 5U)) {
            totalDrained += UkeDpDrainUmacDstRing(dp, r, 0U, &refillDirtyMask, &sw2wbmDirty);
        }
    }

    totalDrained += UkeDpDrainLmacDstRing(dp, UKE_DP_LMAC_IDX_ERR_DST_0XBD, 0U, &refillDirtyMask, &sw2wbmDirty);
    totalDrained += UkeDpDrainLmacDstRing(dp, UKE_DP_LMAC_IDX_MON_DST_0XBE, 1U, &refillDirtyMask, &sw2wbmDirty);

    if (sw2wbmDirty != 0U) {
        UKE_DP_UMAC_RING *sw2wbm = UkeDpFindUmacRing(dp, UKE_DP_RING_ID_SW2WBM_RELEASE);
        if (sw2wbm != 0 && sw2wbm->Initialized != 0U) {
            UkeDpBarrierSt();
            UkeDpWrite32(dp->BarVa, sw2wbm->Reg1BarOff + UKE_SRNG_REG1_HP, sw2wbm->SwHpDwords);
        }
    }

    if (refillDirtyMask != 0U) {
        static const UINT32 kSrcSlots[3] = {
            UKE_DP_LMAC_IDX_REFILL_0XB8,
            UKE_DP_LMAC_IDX_MON_BUF_0XBA,
            UKE_DP_LMAC_IDX_MON_STATUS_0XBC
        };
        UINT32 s;
        UkeDpBarrierSt();
        for (s = 0U; s < 3U; ++s) {
            UINT32 slotIdx = kSrcSlots[s];
            if ((refillDirtyMask & (1U << slotIdx)) != 0U) {
                UKE_DP_LMAC_RING *r = &dp->LmacRings[slotIdx];
                if (r->HpAddrVa != 0) {
                    *r->HpAddrVa = r->SwHpDwords;
                    UkeDpDcCivac(dp, (void *)(UINT8 *)r->HpAddrVa, 64ULL);
                }
            }
        }
        UkeDpBarrierSt();
    }

    if (dp->Ce != 0 && dp->Ce->Initialized != 0U) {
        for (burst = 0U; burst < 8U; ++burst) {
            UINT32 nbytes = 0U;
            if (UkeCe1PollRx(dp->Ce, dp->HttRxBuf, (UINT32)sizeof(dp->HttRxBuf), &nbytes, 0) != UKE_CE_OK) {
                break;
            }
            UkeDpRecordOtherT2h(dp, dp->HttRxBuf, nbytes);
        }
    }

    if ((dp->PollCallCount & 0x1FU) == 1U) {
        UkeDpSampleLiveUmacRegs(dp);
    }
    return totalDrained;
}

static UINT32 UkeDpReadUmacHpTp(
    const UKE_DP_STATE *dp,
    UINT32 ringId,
    UINT32 fallbackVal
)
{
    UINT32 val = 0U;
    if (UkeDpReadRawUmacHpTp(dp, ringId, &val) != 0U) {
        return val;
    }
    return fallbackVal;
}

static UINT32 UkeDpReadLmacHpTp(const UKE_DP_STATE *dp, UINT32 slotIdx)
{
    const UKE_DP_LMAC_RING *r;
    UINT32 hp = 0U;
    UINT32 tp = 0U;
    if (dp == 0 || dp->HttAttached == 0U || slotIdx >= UKE_DP_LMAC_RING_COUNT) {
        return 0U;
    }
    r = &dp->LmacRings[slotIdx];
    if (r->HpAddrVa != 0) {
        UkeDpDcCivac(dp, (void *)(UINT8 *)r->HpAddrVa, 64ULL);
        hp = *r->HpAddrVa;
    }
    if (r->TpAddrVa != 0) {
        UkeDpDcCivac(dp, (void *)(UINT8 *)r->TpAddrVa, 64ULL);
        tp = *r->TpAddrVa;
    }
    return UkeDpPackHpTp(hp, tp);
}

void UkeDpReadRingDiag(
    const UKE_DP_STATE *dp,
    UKE_DP_RING_DIAG *outDiag
)
{
    if (outDiag == 0) {
        return;
    }
    UkeDpZeroMem(outDiag, (UINT32)sizeof(*outDiag));
    if (dp == 0) {
        return;
    }

    outDiag->ReoDrainedCount       = dp->ReoDrainedCount;
    outDiag->WbmRelDrainedCount    = dp->WbmRelDrainedCount;
    outDiag->ErrDstDrainedCount    = dp->ErrDstDrainedCount;
    outDiag->MonDstDrainedCount    = dp->MonDstDrainedCount;
    outDiag->LinkDescReturnedCount = dp->LinkDescReturnedCount;
    outDiag->RxBufRecycledCount    = dp->RxBufRecycledCount;
    outDiag->PollCallCount         = dp->PollCallCount;
    outDiag->HttOtherT2hCount      = dp->HttOtherT2hCount;
    outDiag->HttOtherT2hFirstW0    = dp->HttOtherT2hFirstW0;
    outDiag->HttOtherT2hLastW0     = dp->HttOtherT2hLastW0;
    outDiag->UmacNonZeroDstMask    = dp->UmacNonZeroDstMask;
    outDiag->ReoIx0Readback        = dp->ReoIx0Readback;
    outDiag->ReoIx2Readback        = dp->ReoIx2Readback;
    outDiag->ReoErrIx0Readback     = dp->ReoErrIx0Readback;
    outDiag->ReoErrIx1Readback     = dp->ReoErrIx1Readback;
    outDiag->PostHttWbmIdleMisc    = dp->PostHttWbmIdleMisc;
    outDiag->PostHttWbmIdleHpTp    = dp->PostHttWbmIdleHpTp;

    outDiag->B8HpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_REFILL_0XB8);
    outDiag->B9HpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_MAC_BUF_0XB9);
    outDiag->BdHpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_ERR_DST_0XBD);
    outDiag->BaHpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_MON_BUF_0XBA);
    outDiag->BcHpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_MON_STATUS_0XBC);
    outDiag->BeHpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_MON_DST_0XBE);
    outDiag->BfHpTp      = UkeDpReadLmacHpTp(dp, UKE_DP_LMAC_IDX_MON_DESC_0XBF);
    outDiag->WbmIdleHpTp = UkeDpReadUmacHpTp(dp, UKE_DP_RING_ID_WBM_IDLE_LINK, dp->LastLiveWbmIdleHpTp);
    outDiag->Reo0HpTp    = UkeDpReadUmacHpTp(dp, UKE_DP_RING_ID_REO_DST_BASE, dp->LastLiveReo0HpTp);
    outDiag->Wbm1HpTp    = UkeDpReadUmacHpTp(dp, UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 1U, dp->LastLiveWbm1HpTp);
    outDiag->Wbm3HpTp    = UkeDpReadUmacHpTp(dp, UKE_DP_RING_ID_WBM2SW_RELEASE_BASE + 3U, dp->LastLiveWbm3HpTp);
    outDiag->Tcl0HpTp    = UkeDpReadUmacHpTp(dp, UKE_DP_RING_ID_TCL_DATA_BASE, dp->LastLiveTcl0HpTp);
}

/* =========================================================================
 * Teardown (runs BEFORE UkeCeTeardown / QMI_OFF)
 * ========================================================================= */

void UkeDpTeardown(UKE_DP_STATE *dp)
{
    UINT32 i;

    if (dp == 0) {
        return;
    }

    if (dp->UmacInitialized != 0U && dp->BarVa != 0) {
        for (i = 0U; i < dp->UmacRingCount && i < UKE_DP_UMAC_MAX_RINGS; ++i) {
            UKE_DP_UMAC_RING *r = &dp->UmacRings[i];
            UINT32 misc;
            if (r->Initialized == 0U) {
                continue;
            }
            misc = UkeDpRead32(dp->BarVa, r->Reg0BarOff + UKE_SRNG_REG_MISC);
            misc &= ~(UKE_SRNG_MISC_RING_ENABLE | 0x1U);
            UkeDpWrite32(dp->BarVa, r->Reg0BarOff + UKE_SRNG_REG_MISC, misc);
            UkeDpWrite32(dp->BarVa, r->Reg0BarOff + UKE_SRNG_REG_MSI1_BASE_MSB, 0U);
            UkeDpWrite32(dp->BarVa, r->Reg0BarOff + UKE_SRNG_REG_MSI1_BASE_LSB, 0U);
            UkeDpWrite32(dp->BarVa, r->Reg0BarOff + UKE_SRNG_REG_MSI1_DATA, 0U);
            UkeDpWrite32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_HP, 0U);
            UkeDpWrite32(dp->BarVa, r->Reg1BarOff + UKE_SRNG_REG1_TP, 0U);
            r->Initialized = 0U;
        }
        UkeDpBarrierSt();
    }

    for (i = 0U; i < UKE_DP_LMAC_RING_COUNT; ++i) {
        if (dp->LmacRings[i].HpAddrVa != 0) {
            *dp->LmacRings[i].HpAddrVa = 0U;
        }
        if (dp->LmacRings[i].TpAddrVa != 0) {
            *dp->LmacRings[i].TpAddrVa = 0U;
        }
    }
    UkeDpBarrierSt();

    dp->UmacInitialized = 0U;
    dp->HttAttached     = 0U;
    dp->TxPoolsReady    = 0U;
}

/* =========================================================================
 * Stage 1 Data-Path: TCL_DATA[0] TX, QCA6750 RX TLV Parser, WBM TX Comp &
 * HTT PEER_MAP[_V2] / PEER_UNMAP[_V2]
 * Verified verbatim against stock Pad 7 qca_cld3_qca6750.ko.
 * ========================================================================= */

void UkeDpEncodeTclDataDesc(
    UINT32 outDesc[8],
    const UKE_DP_TCL_TX_PARAMS *p
)
{
    UINT32 w2;
    UINT32 w3;
    UINT32 w4;
    UINT32 w5;
    UINT32 w6;

    if (outDesc == 0) {
        return;
    }
    UkeDpZeroMem(outDesc, 32U);
    if (p == 0) {
        return;
    }

    /* Word 0: pre-init TCL_DATA_CMD TLV header (hal_tx_init_data_ring_li) */
    outDesc[0] = UKE_DP_TCL_DATA_CMD_TLV_HDR;

    /* Words 1..2: HAL_BUFF_ADDR_INFO (hal_tx_desc_set_buf_addr_generic_li) */
    outDesc[1] = (UINT32)(p->BufIova & 0xFFFFFFFFULL);
    w2 = (UINT32)((p->BufIova >> 32U) & 0xFFU) |
         (((UINT32)(p->Rbm & 0x07U)) << 8U) |
         (((UINT32)(p->SwCookie & 0x1FFFFFU)) << 11U);
    outDesc[2] = w2;

    /* Word 3: buf_type=0 | encap[3:2] | encrypt[7:4] | search_type[13:12] | addrx/y[15:14] | htt_tcl_metadata[31:16] */
    {
        UINT16 tclMeta = (p->TclMetadata != 0U)
            ? p->TclMetadata
            : UKE_DP_TCL_METADATA_VDEV(p->VdevId, 1U);
        w3 = (((UINT32)(p->EncapType & 0x03U)) << 2U) |
             (((UINT32)(p->EncryptType & 0x0FU)) << 4U) |
             (((UINT32)(p->SearchType & 0x03U)) << 12U) |
             (((UINT32)(p->AddrxEn & 0x01U)) << 14U) |
             (((UINT32)(p->AddryEn & 0x01U)) << 15U) |
             (((UINT32)tclMeta) << 16U);
    }
    outDesc[3] = w3;

    /* Word 4: data_length[15:0] | csum_en[20:16] | to_fw[21] */
    w4 = (UINT32)p->DataLen;
    if (p->CsumEn != 0U) {
        w4 |= 0x001F0000U;
    }
    if (p->ToFw != 0U) {
        w4 |= 0x00200000U;
    }
    outDesc[4] = w4;

    /* Word 5: hlos_tid_overwrite[21] | hlos_tid[25:22] | lmac_id[27:26] */
    w5 = (((UINT32)(p->LmacId & 0x03U)) << 26U);
    if (p->TidOverwrite != 0U) {
        w5 |= 0x00200000U | (((UINT32)(p->Tid & 0x0FU)) << 22U);
    }
    outDesc[5] = w5;

    /* Word 6: dscp_tid_table_num[5:0]=0 | search_index[25:6] | cache_set[29:26] | mesh[30]=0 */
    w6 = ((((UINT32)p->SearchIndex) & 0xFFFFFU) << 6U) |
         ((((UINT32)p->CacheSetNum) & 0x0FU) << 26U);
    outDesc[6] = w6;

    /* Word 7: reserved / HW ring_id */
    outDesc[7] = 0U;
}

int UkeDpParseRxTlv6750(
    const UINT8 *rxBuf,
    UINT32 rxBufSize,
    UKE_DP_RX_META *outMeta
)
{
    UINT32 msduEndFlags;
    UINT32 msduLenWord;
    UINT32 decapWord;
    UINT32 mpduErrWord;
    UINT32 payloadOff;
    UINT32 msduLen;

    if (rxBuf == 0 || outMeta == 0 || rxBufSize <= UKE_HTT_RX_PKT_OFFSET_QCA6750) {
        return 0;
    }

    UkeDpZeroMem(outMeta, (UINT32)sizeof(*outMeta));

    msduEndFlags = UkeDpReadLe32(rxBuf + UKE_DP_RX_TLV_MSDU_END_FLAGS_OFF);
    msduLenWord  = UkeDpReadLe32(rxBuf + UKE_DP_RX_TLV_MSDU_LEN_OFF);
    decapWord    = UkeDpReadLe32(rxBuf + UKE_DP_RX_TLV_DECAP_FMT_OFF);
    mpduErrWord  = UkeDpReadLe32(rxBuf + UKE_DP_RX_TLV_MPDU_ERR_OFF);

    msduLen = msduLenWord & 0x3FFFU;

    outMeta->MsduLen     = (UINT16)msduLen;
    outMeta->SwPeerId    = UkeDpReadLe16(rxBuf + UKE_DP_RX_TLV_SW_PEER_ID_OFF);
    outMeta->IsMcbc      = (UINT8)((msduEndFlags >> 25U) & 0x01U);
    outMeta->L3HdrPad    = (UINT8)((msduEndFlags >> 26U) & 0x03U);
    outMeta->FirstMsdu   = (UINT8)((msduEndFlags >> 28U) & 0x01U);
    outMeta->LastMsdu    = (UINT8)((msduEndFlags >> 29U) & 0x01U);
    outMeta->DecapFormat = (UINT8)((decapWord >> 8U) & 0x03U);
    outMeta->IsDecrypted = ((rxBuf[UKE_DP_RX_TLV_DECRYPT_BYTE_OFF] & 0x1CU) == 0U) ? 1U : 0U;
    outMeta->DecryptErr  = (UINT8)((mpduErrWord >> 12U) & 0x01U);
    outMeta->MicErr      = (UINT8)((mpduErrWord >> 15U) & 0x01U);

    payloadOff = UKE_HTT_RX_PKT_OFFSET_QCA6750 + (UINT32)outMeta->L3HdrPad;
    if (msduLen == 0U || payloadOff >= rxBufSize || (rxBufSize - payloadOff) < msduLen) {
        return 0;
    }

    outMeta->PayloadOffset = payloadOff;
    outMeta->PayloadLen    = msduLen;
    return 1;
}

void UkeDpParseWbmTxComp(
    const UINT32 desc[8],
    UKE_DP_TX_COMP_INFO *outComp
)
{
    if (outComp == 0) {
        return;
    }
    UkeDpZeroMem(outComp, (UINT32)sizeof(*outComp));
    if (desc == 0) {
        return;
    }

    /* Verified from hal_tx_comp_get_status_generic_li & hal_tx_comp_get_release_reason_generic_li */
    outComp->SwCookie  = (desc[1] >> 11U) & 0x1FFFFFU;
    outComp->RelSrc    = (UINT8)(desc[2] & 0x07U);
    outComp->RelReason = (UINT8)((desc[2] >> 13U) & 0x0FU);
    outComp->PeerId    = (UINT16)(desc[7] & 0xFFFFU);
}

UINT32 UkeDpInitTxPools(UKE_DP_STATE *dp)
{
    UINT32 txBytes = UKE_DP_TX_BUF_COUNT * UKE_DP_TX_BUF_SIZE;
    UINT32 mgmtBytes = UKE_DP_MGMT_TX_BUF_COUNT * UKE_DP_MGMT_TX_BUF_SIZE;
    UINT64 txIova = 0ULL;
    UINT64 mgmtIova = 0ULL;
    UINT8 *txVa;
    UINT8 *mgmtVa;

    if (dp == 0 || dp->UmacInitialized == 0U || dp->PoolVa == 0) {
        return UKE_DP_ERR_NOT_INIT;
    }
    if (dp->TxPoolsReady != 0U) {
        return UKE_DP_OK;
    }

    txVa = UkeDpPoolAlloc(dp, txBytes, 4096U, &txIova);
    if (txVa == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }
    mgmtVa = UkeDpPoolAlloc(dp, mgmtBytes, 4096U, &mgmtIova);
    if (mgmtVa == 0) {
        return UKE_DP_ERR_POOL_TOO_SMALL;
    }

    dp->TxBufPoolVa        = txVa;
    dp->TxBufPoolIova      = txIova;
    dp->TxBufPoolBytes     = txBytes;
    dp->TxSlotNext         = 0U;
    UkeDpZeroMem(dp->TxSlotInUse, (UINT32)sizeof(dp->TxSlotInUse));
    dp->TxOutstanding = 0U;

    dp->MgmtTxBufPoolVa    = mgmtVa;
    dp->MgmtTxBufPoolIova  = mgmtIova;
    dp->MgmtTxBufPoolBytes = mgmtBytes;
    dp->MgmtTxSlotNext     = 0U;
    UkeDpZeroMem(dp->MgmtTxSlotInUse, (UINT32)sizeof(dp->MgmtTxSlotInUse));
    dp->MgmtTxOutstanding = 0U;

    UkeDpDcCivac(dp, txVa, (UINT64)txBytes);
    UkeDpDcCivac(dp, mgmtVa, (UINT64)mgmtBytes);
    dp->TxPoolsReady = 1U;
    return UKE_DP_OK;
}

UINT32 UkeDpAllocMgmtTxSlot(
    UKE_DP_STATE *dp,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT64 *outIova,
    UINT32 *outDescId
)
{
    UINT32 i;

    if (outIova != 0) {
        *outIova = 0ULL;
    }
    if (outDescId != 0) {
        *outDescId = 0U;
    }
    if (dp == 0 || frame == 0 || frameLen == 0U || outIova == 0 || outDescId == 0) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (dp->TxPoolsReady == 0U) {
        UINT32 rc = UkeDpInitTxPools(dp);
        if (rc != UKE_DP_OK) {
            return rc;
        }
    }
    if (frameLen > UKE_DP_MGMT_TX_BUF_SIZE) {
        return UKE_DP_ERR_FRAME_TOO_LARGE;
    }

    for (i = 0U; i < UKE_DP_MGMT_TX_BUF_COUNT; ++i) {
        UINT32 idx = (dp->MgmtTxSlotNext + i) % UKE_DP_MGMT_TX_BUF_COUNT;
        if (dp->MgmtTxSlotInUse[idx] == 0U) {
            UINT8 *slotVa = dp->MgmtTxBufPoolVa + (idx * UKE_DP_MGMT_TX_BUF_SIZE);
            UINT64 slotIova = dp->MgmtTxBufPoolIova + ((UINT64)idx * (UINT64)UKE_DP_MGMT_TX_BUF_SIZE);
            dp->MgmtTxSlotInUse[idx] = 1U;
            dp->MgmtTxOutstanding++;
            dp->MgmtTxSlotNext = (idx + 1U) % UKE_DP_MGMT_TX_BUF_COUNT;
            UkeDpCopyMem(slotVa, frame, frameLen);
            UkeDpDcCivac(dp, slotVa, (UINT64)((frameLen + 63U) & ~63U));
            UkeDpBarrierSt();
            *outIova   = slotIova;
            *outDescId = UKE_DP_MGMT_TX_DESC_ID_BASE + idx;
            return UKE_DP_OK;
        }
    }
    return UKE_DP_ERR_NO_TX_SLOTS;
}

void UkeDpFreeMgmtTxSlot(UKE_DP_STATE *dp, UINT32 descId)
{
    UINT32 idx;
    if (dp == 0 || descId < UKE_DP_MGMT_TX_DESC_ID_BASE) {
        return;
    }
    idx = descId - UKE_DP_MGMT_TX_DESC_ID_BASE;
    if (idx < UKE_DP_MGMT_TX_BUF_COUNT && dp->MgmtTxSlotInUse[idx] != 0U) {
        dp->MgmtTxSlotInUse[idx] = 0U;
        if (dp->MgmtTxOutstanding != 0U) {
            dp->MgmtTxOutstanding--;
        }
    }
}

UINT32 UkeDpTransmitEthFrameEx(
    UKE_DP_STATE *dp,
    UINT8 vdevId,
    const UINT8 *ethFrame,
    UINT32 ethLen,
    UINT8 encryptType,
    UINT8 searchType,
    UINT16 searchIndex,
    UINT8 cacheSetNum,
    UINT8 tid,
    UINT32 *outCookie
)
{
    UKE_DP_UMAC_RING *tcl;
    UINT32 hwTp = 0U;
    UINT32 nextHp;
    UINT32 slotIdx = UKE_DP_TX_BUF_COUNT;
    UINT32 i;
    UINT8 *bufVa;
    UINT64 bufIova;
    UINT32 cookie;
    UKE_DP_TCL_TX_PARAMS txp;
    UINT32 *ringSlot;

    if (outCookie != 0) {
        *outCookie = 0U;
    }
    if (dp == 0 || ethFrame == 0 || ethLen < 14U) {
        return UKE_DP_ERR_INVALID_ARG;
    }
    if (dp->UmacInitialized == 0U || dp->BarVa == 0) {
        return UKE_DP_ERR_NOT_INIT;
    }
    if (ethLen > UKE_DP_TX_BUF_SIZE) {
        return UKE_DP_ERR_FRAME_TOO_LARGE;
    }
    if (dp->TxPoolsReady == 0U) {
        UINT32 rc = UkeDpInitTxPools(dp);
        if (rc != UKE_DP_OK) {
            return rc;
        }
    }

    tcl = UkeDpFindUmacRing(dp, UKE_DP_RING_ID_TCL_DATA_BASE);
    if (tcl == 0 || tcl->Initialized == 0U || tcl->RingVa == 0 ||
        tcl->EntrySizeDwords != 8U || tcl->RingSizeDwords < 16U) {
        return UKE_DP_ERR_NOT_INIT;
    }

    if (tcl->WbPtrVa != 0) {
        UkeDpDcCivac(dp, (void *)(UINT8 *)tcl->WbPtrVa, 64ULL);
        hwTp = *tcl->WbPtrVa;
        if (hwTp >= tcl->RingSizeDwords || (hwTp % tcl->EntrySizeDwords) != 0U) {
            hwTp = 0U;
        }
    }

    nextHp = (tcl->SwHpDwords + tcl->EntrySizeDwords) % tcl->RingSizeDwords;
    if (nextHp == hwTp) {
        UINT32 mmioTp = UkeDpRead32(dp->BarVa, tcl->Reg1BarOff + UKE_SRNG_REG1_TP);
        if (UkeDpIsInvalidMmioVal(mmioTp) == 0 &&
            mmioTp < tcl->RingSizeDwords &&
            (mmioTp % tcl->EntrySizeDwords) == 0U) {
            hwTp = mmioTp;
        }
        if (nextHp == hwTp) {
            return UKE_DP_ERR_TX_RING_FULL;
        }
    }

    for (i = 0U; i < UKE_DP_TX_BUF_COUNT; ++i) {
        UINT32 idx = (dp->TxSlotNext + i) % UKE_DP_TX_BUF_COUNT;
        if (dp->TxSlotInUse[idx] == 0U) {
            slotIdx = idx;
            dp->TxSlotInUse[idx] = 1U;
            dp->TxSlotNext = (idx + 1U) % UKE_DP_TX_BUF_COUNT;
            break;
        }
    }
    if (slotIdx >= UKE_DP_TX_BUF_COUNT) {
        return UKE_DP_ERR_NO_TX_SLOTS;
    }

    bufVa   = dp->TxBufPoolVa + (slotIdx * UKE_DP_TX_BUF_SIZE);
    bufIova = dp->TxBufPoolIova + ((UINT64)slotIdx * (UINT64)UKE_DP_TX_BUF_SIZE);
    cookie  = UKE_DP_TX_COOKIE_BASE + slotIdx;

    UkeDpCopyMem(bufVa, ethFrame, ethLen);
    UkeDpDcCivac(dp, bufVa, (UINT64)((ethLen + 63U) & ~63U));

    {
        UINT32 ethType = ((UINT32)ethFrame[12] << 8U) | (UINT32)ethFrame[13];
        UkeDpZeroMem(&txp, (UINT32)sizeof(txp));
        txp.BufIova      = bufIova;
        txp.SwCookie     = cookie;
        txp.DataLen      = (UINT16)ethLen;
        txp.SearchIndex  = searchIndex;
        txp.TclMetadata  = UKE_DP_TCL_METADATA_VDEV(vdevId, 1U); /* exact dp_tx_vdev_attach: 0x0401 for vdev 0, pdev 1 */
        txp.Rbm          = (UINT8)UKE_DP_RBM_SW0_BM;
        txp.VdevId       = vdevId;
        txp.EncapType    = (UINT8)UKE_DP_TX_ENCAP_ETHERNET;
        txp.EncryptType  = encryptType;
        txp.SearchType   = searchType;
        txp.CacheSetNum  = (UINT8)(cacheSetNum & 0x0FU);
        /* Verified from dp_tx_vdev_attach / dp_tx_vdev_update_search_flags: STA (opmode=3, wds=0) uses ADDRY_EN=1, ADDRX_EN=0 */
        txp.AddrxEn      = 0U;
        txp.AddryEn      = 1U;
        /* Verified from dp_tx_get_tid / dp_tx_send_exception / dp_tx_hw_enqueue_li (0x395338):
         * EAPOL (0x888E) sets TO_FW=1 (Word4 bit 21 = 0x200000) + TID=6 so FW transmits
         * 4-way handshake frames immediately while peer TQM is paused prior to AUTHORIZE=1;
         * post-key data frames set TO_FW=0 + SearchType=0 (DEFAULT) to flow straight through TQM.
         */
        txp.ToFw         = (ethType == 0x888EU) ? 1U : 0U;
        txp.TidOverwrite = 1U;
        txp.Tid          = (ethType == 0x888EU) ? 6U : (UINT8)(tid & 0x07U);
        txp.LmacId       = 0U;

        ringSlot = &tcl->RingVa[tcl->SwHpDwords];
        UkeDpEncodeTclDataDesc(ringSlot, &txp);
        UkeDpDcCivac(dp, (void *)ringSlot, 32ULL);
        UkeDpBarrierSt();

        tcl->SwHpDwords = nextHp;
        UkeDpWrite32(dp->BarVa, tcl->Reg1BarOff + UKE_SRNG_REG1_HP, tcl->SwHpDwords);
        UkeDpBarrierSt();

        dp->LastTxEtherType  = ethType;
        dp->LastTxSearchType = (UINT32)searchType;
        dp->LastTxAstIdx     = (UINT32)searchIndex;
        dp->LastTxEncType    = (UINT32)encryptType;
        dp->LastTxDescW3     = ringSlot[3];
        dp->LastTxDescW4     = ringSlot[4];
        dp->LastTxDescW5     = ringSlot[5];
        dp->LastTxDescW6     = ringSlot[6];
        if (dp->FirstTxLen == 0U) {
            UINT32 copyN = (ethLen < 32U) ? ethLen : 32U;
            dp->FirstTxLen = ethLen;
            UkeDpCopyMem(dp->FirstTxBytes, ethFrame, copyN);
        }
        dp->TxOutstanding++;
        dp->TxSubmittedCount++;
    }
    if (outCookie != 0) {
        *outCookie = cookie;
    }
    return UKE_DP_OK;
}

UINT32 UkeDpTransmitEthFrame(
    UKE_DP_STATE *dp,
    UINT8 vdevId,
    const UINT8 *ethFrame,
    UINT32 ethLen,
    UINT8 encryptType,
    UINT8 searchType,
    UINT16 searchIndex,
    UINT8 cacheSetNum,
    UINT32 *outCookie
)
{
    return UkeDpTransmitEthFrameEx(
        dp,
        vdevId,
        ethFrame,
        ethLen,
        encryptType,
        searchType,
        searchIndex,
        cacheSetNum,
        0U,
        outCookie
    );
}

static int UkeDpMacEq(const UINT8 a[6], const UINT8 b[6])
{
    UINT32 i;
    for (i = 0U; i < 6U; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

int UkeDpLookupPeerByMac(
    const UKE_DP_STATE *dp,
    const UINT8 macAddr[6],
    UKE_DP_PEER_ENTRY *outPeer
)
{
    UINT32 i;
    if (dp == 0 || macAddr == 0) {
        return 0;
    }
    for (i = 0U; i < UKE_DP_MAX_PEERS; ++i) {
        if (dp->Peers[i].Valid != 0U && UkeDpMacEq(dp->Peers[i].MacAddr, macAddr) != 0) {
            if (outPeer != 0) {
                *outPeer = dp->Peers[i];
            }
            return 1;
        }
    }
    return 0;
}

void UkeDpProcessHttT2hMsg(
    UKE_DP_STATE *dp,
    const UINT8 *httBody,
    UINT32 httLen
)
{
    UINT32 w0;
    UINT8 msgType;
    UINT8 vdevId;
    UINT16 peerId;
    UINT32 i;

    if (dp == 0 || httBody == 0 || httLen < 4U) {
        return;
    }

    w0      = UkeDpReadLe32(httBody);
    msgType = (UINT8)(w0 & 0xFFU);
    vdevId  = (UINT8)((w0 >> 8U) & 0xFFU);
    peerId  = (UINT16)((w0 >> 16U) & 0xFFFFU);

    /*
     * Verified verbatim from stock qca_cld3_qca6750.ko dp_htt_t2h_msg_handler:
     *   - PEER_MAP    (0x03, len >= 12): mac=+4, ast_idx=u16(+10), ast_hash=0
     *   - PEER_MAP_V2 (0x1E, len >= 16): mac=+4, ast_idx[0]=u16(+10), ast_hash=u16(+12)
     *   - PEER_MAP_V3 (0x2B, len >= 16): mac=+4, ast_idx=u16(+12), ast_hash=(u32(+12)>>16)&0xF
     */
    if ((msgType == UKE_HTT_T2H_MSG_TYPE_PEER_MAP && httLen >= 12U) ||
        (msgType == UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2 && httLen >= 16U) ||
        (msgType == UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V3 && httLen >= 16U)) {
        const UINT8 *mac = httBody + 4U;
        UINT16 astIdx;
        UINT16 astHash;
        UINT32 slot = UKE_DP_MAX_PEERS;

        if (msgType == UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V3) {
            UINT32 w3 = UkeDpReadLe32(httBody + 12U);
            astIdx  = (UINT16)(w3 & 0xFFFFU);
            astHash = (UINT16)((w3 >> 16U) & 0x0FU);
        } else if (msgType == UKE_HTT_T2H_MSG_TYPE_PEER_MAP_V2) {
            astIdx  = UkeDpReadLe16(httBody + 10U);
            astHash = UkeDpReadLe16(httBody + 12U);
        } else {
            astIdx  = UkeDpReadLe16(httBody + 10U);
            astHash = 0U;
        }

        for (i = 0U; i < UKE_DP_MAX_PEERS; ++i) {
            if (dp->Peers[i].Valid != 0U &&
                (dp->Peers[i].PeerId == peerId || UkeDpMacEq(dp->Peers[i].MacAddr, mac) != 0)) {
                slot = i;
                break;
            }
            if (dp->Peers[i].Valid == 0U && slot == UKE_DP_MAX_PEERS) {
                slot = i;
            }
        }
        if (slot < UKE_DP_MAX_PEERS) {
            dp->Peers[slot].Valid   = 1U;
            dp->Peers[slot].PeerId  = peerId;
            dp->Peers[slot].VdevId  = vdevId;
            dp->Peers[slot].AstIdx  = astIdx;
            dp->Peers[slot].AstHash = astHash;
            UkeDpCopyMem(dp->Peers[slot].MacAddr, mac, 6U);
            dp->LastPeerMapW0 = w0;
            dp->LastPeerMapW3 = (httLen >= 16U) ? UkeDpReadLe32(httBody + 12U) : (UINT32)astIdx;
            dp->PeerMapCount++;
        }
    } else if (msgType == UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP ||
               msgType == UKE_HTT_T2H_MSG_TYPE_PEER_UNMAP_V2) {
        for (i = 0U; i < UKE_DP_MAX_PEERS; ++i) {
            if (dp->Peers[i].Valid != 0U && dp->Peers[i].PeerId == peerId) {
                UkeDpZeroMem(&dp->Peers[i], (UINT32)sizeof(dp->Peers[i]));
                dp->PeerUnmapCount++;
                break;
            }
        }
    }
}
