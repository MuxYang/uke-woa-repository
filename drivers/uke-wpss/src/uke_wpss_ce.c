// SPDX-License-Identifier: MIT
#include "uke_wpss_ce.h"

#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
#include <intrin.h>
#endif

static UINT32 UkeCeRead32(const volatile UINT8 *barVa, UINT32 barOff)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return (UINT32)READ_REGISTER_ULONG((volatile ULONG *)(barVa + barOff));
#else
    return *(const volatile UINT32 *)(barVa + barOff);
#endif
}

static void UkeCeWrite32(volatile UINT8 *barVa, UINT32 barOff, UINT32 val)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_ULONG((volatile ULONG *)(barVa + barOff), (ULONG)val);
#else
    *(volatile UINT32 *)(barVa + barOff) = val;
#endif
}

static void UkeCeBarrierSt(void)
{
#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
    __dsb(_ARM64_BARRIER_OSHST);
#elif defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#endif
}

static void UkeCeBarrierLd(void)
{
#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
    __dmb(_ARM64_BARRIER_ISHLD);
#elif defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#endif
}

static void UkeCeZeroMem(void *ptr, UINT32 size)
{
    UINT8 *p = (UINT8 *)ptr;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void UkeCeCopyMem(UINT8 *dst, const UINT8 *src, UINT32 len)
{
    UINT32 i;
    for (i = 0U; i < len; ++i) {
        dst[i] = src[i];
    }
}

static UINT16 UkeCeReadLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8U));
}

static UINT32 UkeCeReadLe32(const UINT8 *p)
{
    return (UINT32)p[0] |
           ((UINT32)p[1] << 8U) |
           ((UINT32)p[2] << 16U) |
           ((UINT32)p[3] << 24U);
}

int UkeCeMapRegOffset(UINT32 internalRegOffset, UINT32 *outBarOffset)
{
    UINT32 win;
    UINT32 low;

    if (outBarOffset == 0) {
        return 0;
    }

    if (internalRegOffset < UKE_CE_DIRECT_LIMIT) {
        *outBarOffset = internalRegOffset;
        return 1;
    }

    win = (internalRegOffset >> UKE_CE_WIN_SHIFT) & UKE_CE_WIN_MASK;
    low = internalRegOffset & UKE_CE_WIN_OFF_MASK;

    if (win == UKE_CE_WIN_ID_UMAC) {
        *outBarOffset = UKE_CE_BAR_SLOT_UMAC + low;
        return 1;
    }
    if (win == UKE_CE_WIN_ID_WFSS_CE) {
        *outBarOffset = UKE_CE_BAR_SLOT_WFSS_CE + low;
        return 1;
    }
    if (win == UKE_CE_WIN_ID_CMEM) {
        *outBarOffset = UKE_CE_BAR_SLOT_CMEM + low;
        return 1;
    }

    *outBarOffset = 0U;
    return 0;
}

int UkeCeDecodeHtcReady(
    const UINT8 *pkt,
    UINT32 pktLen,
    UKE_HTC_READY_INFO *outInfo
)
{
    UINT8 epId;
    UINT16 payloadLen;
    UINT16 msgId;

    if (outInfo != 0) {
        UkeCeZeroMem(outInfo, (UINT32)sizeof(*outInfo));
    }
    if (pkt == 0 || pktLen < (UKE_HTC_FRAME_HDR_SIZE + UKE_HTC_READY_MIN_PAYLOAD)) {
        return 0;
    }

    epId       = pkt[0];
    payloadLen = UkeCeReadLe16(pkt + 2U);
    if (epId != UKE_HTC_ENDPOINT_CTRL) {
        return 0;
    }
    if (payloadLen < UKE_HTC_READY_MIN_PAYLOAD ||
        ((UINT32)UKE_HTC_FRAME_HDR_SIZE + (UINT32)payloadLen) > pktLen) {
        return 0;
    }

    msgId = UkeCeReadLe16(pkt + UKE_HTC_FRAME_HDR_SIZE + 0U);
    if (msgId != UKE_HTC_MSG_READY_ID && msgId != UKE_HTC_MSG_READY_EXT_ID) {
        return 0;
    }

    if (outInfo != 0) {
        outInfo->Valid          = 1U;
        outInfo->EndpointId     = epId;
        outInfo->PayloadLen     = payloadLen;
        outInfo->RawPacketBytes = pktLen;
        outInfo->MessageId      = msgId;
        outInfo->CreditCount    = UkeCeReadLe16(pkt + UKE_HTC_FRAME_HDR_SIZE + 2U);
        outInfo->CreditSize     = UkeCeReadLe16(pkt + UKE_HTC_FRAME_HDR_SIZE + 4U);
        outInfo->MaxEndpoints   = pkt[UKE_HTC_FRAME_HDR_SIZE + 6U];

        if (msgId == UKE_HTC_MSG_READY_EXT_ID || payloadLen >= UKE_HTC_READY_EXT_MIN_PAYLOAD) {
            outInfo->IsExtended = 1U;
            if (payloadLen >= UKE_HTC_READY_EXT_MIN_PAYLOAD) {
                UINT32 extWord = UkeCeReadLe32(pkt + UKE_HTC_FRAME_HDR_SIZE + 8U);
                outInfo->HtcVersion       = (UINT8)(extWord & 0xFFU);
                outInfo->MaxMsgsPerBundle = (UINT8)((extWord >> 8U) & 0xFFU);
            }
        }
    }

    return 1;
}

static UINT8 *UkeCePoolAlloc(
    UKE_CE_STATE *ce,
    UINT32 size,
    UINT32 align,
    UINT64 *outIova
)
{
    UINT32 mask;
    UINT32 alignedOff;

    if (ce == 0 || outIova == 0 || size == 0U || align == 0U) {
        return 0;
    }

    mask = align - 1U;
    alignedOff = (ce->DmaPoolUsed + mask) & ~mask;
    if (alignedOff < ce->DmaPoolUsed ||
        alignedOff > ce->DmaPoolSize ||
        size > (ce->DmaPoolSize - alignedOff)) {
        return 0;
    }

    ce->DmaPoolUsed = alignedOff + size;
    *outIova = ce->DmaPoolIova + (UINT64)alignedOff;
    return ce->DmaPoolVa + alignedOff;
}

static void UkeCeProgramSrngHw(
    volatile UINT8 *barVa,
    UKE_SRNG_RING *ring,
    UINT32 intrBatchEntries
)
{
    UINT32 reg0 = ring->Reg0BarOff;
    UINT32 reg1 = ring->Reg1BarOff;
    UINT32 misc;
    UINT32 baseMsb;
    UINT32 intSetup = 0U;

    /* 1. Disable ring before reconfiguration */
    misc = UkeCeRead32(barVa, reg0 + UKE_SRNG_REG_MISC);
    misc &= ~UKE_SRNG_MISC_RING_ENABLE;
    UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MISC, misc);

    /* 2. MSI1 doorbell configuration (MSI1_BASE_MSB |= 0x100 enables MSI1) */
    if (ring->MsiEnabled != 0U) {
        UINT32 msiLsb = (UINT32)(ring->MsiBaseIova & 0xFFFFFFFFULL);
        UINT32 msiMsb = ((UINT32)(ring->MsiBaseIova >> 32U) & 0xFFU) | UKE_SRNG_MSI1_BASE_MSB_ENABLE;
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_BASE_LSB, msiLsb);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_BASE_MSB, msiMsb);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_DATA, ring->MsiData);
    } else {
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_BASE_LSB, 0U);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_BASE_MSB, 0U);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MSI1_DATA, 0U);
    }

    /* 3. Ring base DMA IOVA and ring size in DWORDs (bits [27:8]) */
    baseMsb = ((UINT32)(ring->RingIova >> 32U) & 0xFFU) |
              ((ring->RingSizeDwords & 0xFFFFFU) << UKE_SRNG_BASE_MSB_SIZE_SHIFT);
    UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_BASE_LSB, (UINT32)(ring->RingIova & 0xFFFFFFFFULL));
    UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_BASE_MSB, baseMsb);

    /* 4. Ring ID / Entry size, interrupt batch threshold, and HP/TP writeback address */
    if (intrBatchEntries > 0U) {
        intSetup = (ring->EntrySizeDwords * intrBatchEntries) & 0x7FFFU;
    }

    if (ring->IsDst != 0U) {
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_ID,
            ((ring->RingId & 0xFFU) << 8U) | (ring->EntrySizeDwords & 0xFFU));
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_DST_INT_SETUP, intSetup);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_DST_HP_ADDR_LSB, (UINT32)(ring->WbPtrIova & 0xFFFFFFFFULL));
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_DST_HP_ADDR_MSB, (UINT32)(ring->WbPtrIova >> 32U));
    } else {
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_ID, ring->EntrySizeDwords & 0xFFU);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_SRC_INT_SETUP, intSetup);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_SRC_INT2_SETUP, 0U);
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_SRC_TP_ADDR_LSB, (UINT32)(ring->WbPtrIova & 0xFFFFFFFFULL));
        UkeCeWrite32(barVa, reg0 + UKE_SRNG_SRC_TP_ADDR_MSB, (UINT32)(ring->WbPtrIova >> 32U));
    }

    /* 5. Zero HP/TP doorbells and DMA writeback pointer, then enable ring */
    *ring->WbPtrVa   = 0U;
    ring->SwHpDwords = 0U;
    ring->SwTpDwords = 0U;
    UkeCeBarrierSt();

    UkeCeWrite32(barVa, reg1 + UKE_SRNG_REG1_HP, 0U);
    UkeCeWrite32(barVa, reg1 + UKE_SRNG_REG1_TP, 0U);
    UkeCeWrite32(barVa, reg0 + UKE_SRNG_REG_MISC,
        (ring->IsDst != 0U) ? UKE_SRNG_MISC_DST_ENABLE : UKE_SRNG_MISC_SRC_ENABLE);
    UkeCeBarrierSt();
}

static UINT32 UkeCePostRxBufferLocked(
    UKE_CE_STATE *ce,
    UKE_CE_PIPE *pipe,
    UINT32 slotIdx
)
{
    UKE_SRNG_RING *dstRing = &pipe->PrimaryRing;
    UINT32 nextHp;
    UINT32 curTp;
    UINT32 *desc;
    UINT64 bufIova;

    UkeCeBarrierLd();
    curTp = *dstRing->WbPtrVa;
    nextHp = dstRing->SwHpDwords + dstRing->EntrySizeDwords;
    if (nextHp >= dstRing->RingSizeDwords) {
        nextHp = 0U;
    }
    if (nextHp == curTp) {
        curTp = UkeCeRead32(ce->BarVa, dstRing->Reg1BarOff + UKE_SRNG_REG1_TP);
        if (nextHp == curTp) {
            return UKE_CE_ERR_RING_FULL;
        }
    }

    bufIova = pipe->BufPoolIova + ((UINT64)slotIdx * (UINT64)pipe->BufStride);
    desc = dstRing->RingVa + dstRing->SwHpDwords;
    desc[0] = (UINT32)(bufIova & 0xFFFFFFFFULL);
    desc[1] = (UINT32)((bufIova >> 32U) & 0xFFULL);

    dstRing->SwHpDwords = nextHp;
    pipe->PostedCount++;

    UkeCeBarrierSt();
    UkeCeWrite32(ce->BarVa, dstRing->Reg1BarOff + UKE_SRNG_REG1_HP, nextHp);
    return UKE_CE_OK;
}

static UINT32 UkeCeSetupPipe(
    UKE_CE_STATE *ce,
    UINT32 ceId,
    UINT32 isRx,
    UINT32 numEntries,
    UINT32 maxBufSize,
    UINT32 bufStride,
    UINT32 pipeFlags
)
{
    UKE_CE_PIPE *pipe = &ce->Pipes[ceId];
    UINT32 reg0Off = 0U;
    UINT32 reg1Off = 0U;
    UINT32 ringBytes;
    UINT64 iova = 0ULL;
    UINT8 *va;
    UINT32 disableIntr = ((pipeFlags & UKE_CE_FLAG_DISABLE_INTR) != 0U) ? 1U : 0U;

    UkeCeZeroMem(pipe, (UINT32)sizeof(*pipe));
    pipe->CeId       = ceId;
    pipe->IsRx       = isRx;
    pipe->PipeFlags  = pipeFlags;
    pipe->NumEntries = numEntries;
    pipe->MaxBufSize = maxBufSize;
    pipe->BufStride  = bufStride;

    /* Allocate data buffer pool */
    va = UkeCePoolAlloc(ce, numEntries * bufStride, 64U, &iova);
    if (va == 0) {
        return UKE_CE_ERR_POOL_TOO_SMALL;
    }
    pipe->BufPoolVa   = va;
    pipe->BufPoolIova = iova;

    if (isRx == 0U) {
        /* Host -> Target: single CE_SRC ring */
        UKE_SRNG_RING *src = &pipe->PrimaryRing;

        if (!UkeCeMapRegOffset(UKE_CE_SRC_INT_REG0 + (ceId * UKE_CE_SRNG_STRIDE), &reg0Off) ||
            !UkeCeMapRegOffset(UKE_CE_SRC_INT_REG1 + (ceId * UKE_CE_SRNG_STRIDE), &reg1Off)) {
            return UKE_CE_ERR_BAD_WINDOW;
        }

        ringBytes = numEntries * UKE_CE_SRC_ENTRY_DWORDS * 4U;
        va = UkeCePoolAlloc(ce, ringBytes, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        src->CeId            = ceId;
        src->RingId          = UKE_CE_SRC_START_ID + ceId;
        src->IsDst           = 0U;
        src->NumEntries      = numEntries;
        src->EntrySizeDwords = UKE_CE_SRC_ENTRY_DWORDS;
        src->RingSizeDwords  = numEntries * UKE_CE_SRC_ENTRY_DWORDS;
        src->Reg0BarOff      = reg0Off;
        src->Reg1BarOff      = reg1Off;
        src->RingVa          = (UINT32 *)(void *)va;
        src->RingIova        = iova;

        va = UkeCePoolAlloc(ce, 64U, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        src->WbPtrVa         = (volatile UINT32 *)(void *)va;
        src->WbPtrIova       = iova;
        if (disableIntr != 0U) {
            src->MsiEnabled  = 0U;
            src->MsiBaseIova = 0ULL;
            src->MsiData     = 0U;
            UkeCeProgramSrngHw(ce->BarVa, src, 0U);
        } else {
            src->MsiEnabled  = 1U;
            src->MsiBaseIova = ce->MsiDoorbellIova;
            src->MsiData     = UKE_CE_MSI_BASE_DATA + ceId;
            UkeCeProgramSrngHw(ce->BarVa, src, 1U);
        }
    } else {
        /* Target -> Host: CE_DST (SRC ring) + CE_DST_STATUS (DST ring) */
        UKE_SRNG_RING *dst = &pipe->PrimaryRing;
        UKE_SRNG_RING *st  = &pipe->StatusRing;
        UINT32 maxLenReg;
        UINT32 i;

        if (!UkeCeMapRegOffset(UKE_CE_DST_INT_REG0 + (ceId * UKE_CE_SRNG_STRIDE), &reg0Off) ||
            !UkeCeMapRegOffset(UKE_CE_DST_INT_REG1 + (ceId * UKE_CE_SRNG_STRIDE), &reg1Off)) {
            return UKE_CE_ERR_BAD_WINDOW;
        }

        ringBytes = numEntries * UKE_CE_DST_ENTRY_DWORDS * 4U;
        va = UkeCePoolAlloc(ce, ringBytes, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        dst->CeId            = ceId;
        dst->RingId          = UKE_CE_DST_START_ID + ceId;
        dst->IsDst           = 0U; /* Host is producer on CE_DST */
        dst->NumEntries      = numEntries;
        dst->EntrySizeDwords = UKE_CE_DST_ENTRY_DWORDS;
        dst->RingSizeDwords  = numEntries * UKE_CE_DST_ENTRY_DWORDS;
        dst->Reg0BarOff      = reg0Off;
        dst->Reg1BarOff      = reg1Off;
        dst->RingVa          = (UINT32 *)(void *)va;
        dst->RingIova        = iova;

        va = UkeCePoolAlloc(ce, 64U, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        dst->WbPtrVa         = (volatile UINT32 *)(void *)va;
        dst->WbPtrIova       = iova;
        dst->MsiEnabled      = 1U;
        dst->MsiBaseIova     = ce->MsiDoorbellIova;
        dst->MsiData         = UKE_CE_MSI_BASE_DATA + ceId;

        UkeCeProgramSrngHw(ce->BarVa, dst, 0U);

        /* Program CE_DST max_buffer_length at CE_DST reg0 + 0xB0 bits[15:0] (hal_srng_setup_idx) */
        maxLenReg = UkeCeRead32(ce->BarVa, dst->Reg0BarOff + UKE_SRNG_CE_DST_MAX_BUF_LEN);
        maxLenReg = (maxLenReg & 0xFFFF0000U) | (maxBufSize & 0xFFFFU);
        UkeCeWrite32(ce->BarVa, dst->Reg0BarOff + UKE_SRNG_CE_DST_MAX_BUF_LEN, maxLenReg);

        /* CE_DST_STATUS ring (hardware writes RX completions and triggers MSI) */
        if (!UkeCeMapRegOffset(UKE_CE_DST_STATUS_INT_REG0 + (ceId * UKE_CE_SRNG_STRIDE), &reg0Off) ||
            !UkeCeMapRegOffset(UKE_CE_DST_STATUS_INT_REG1 + (ceId * UKE_CE_SRNG_STRIDE), &reg1Off)) {
            return UKE_CE_ERR_BAD_WINDOW;
        }

        ringBytes = numEntries * UKE_CE_DST_STATUS_ENTRY_DWORDS * 4U;
        va = UkeCePoolAlloc(ce, ringBytes, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        st->CeId            = ceId;
        st->RingId          = UKE_CE_DST_STATUS_START_ID + ceId;
        st->IsDst           = 1U; /* Host is consumer on CE_DST_STATUS */
        st->NumEntries      = numEntries;
        st->EntrySizeDwords = UKE_CE_DST_STATUS_ENTRY_DWORDS;
        st->RingSizeDwords  = numEntries * UKE_CE_DST_STATUS_ENTRY_DWORDS;
        st->Reg0BarOff      = reg0Off;
        st->Reg1BarOff      = reg1Off;
        st->RingVa          = (UINT32 *)(void *)va;
        st->RingIova        = iova;

        va = UkeCePoolAlloc(ce, 64U, 64U, &iova);
        if (va == 0) {
            return UKE_CE_ERR_POOL_TOO_SMALL;
        }
        st->WbPtrVa         = (volatile UINT32 *)(void *)va;
        st->WbPtrIova       = iova;
        st->MsiEnabled      = 1U;
        st->MsiBaseIova     = ce->MsiDoorbellIova;
        st->MsiData         = UKE_CE_MSI_BASE_DATA + ceId;

        /* Batch threshold = 1 entry so MSI fires immediately on every RX packet (HTC_READY) */
        UkeCeProgramSrngHw(ce->BarVa, st, 1U);

        /* Pre-post (numEntries - 1) empty RX buffers into CE_DST */
        for (i = 0U; i < (numEntries - 1U); ++i) {
            UINT32 rc = UkeCePostRxBufferLocked(ce, pipe, i);
            if (rc != UKE_CE_OK) {
                return rc;
            }
            pipe->BufWriteIdx = (pipe->BufWriteIdx + 1U) % numEntries;
        }
    }

    return UKE_CE_OK;
}

UINT32 UkeCeInit(
    UKE_CE_STATE *ce,
    volatile UINT8 *barVa,
    UINT32 barSize,
    UINT8 *dmaPoolVa,
    UINT64 dmaPoolIova,
    UINT32 dmaPoolSize,
    UINT64 msiDoorbellIova
)
{
    UINT32 rc;

    if (ce == 0 || barVa == 0 || dmaPoolVa == 0) {
        return UKE_CE_ERR_INVALID_ARG;
    }
    if (barSize < UKE_CE_BAR_MIN_SIZE) {
        return UKE_CE_ERR_BAR_TOO_SMALL;
    }
    if (dmaPoolSize < UKE_CE_DMA_POOL_MIN_SIZE) {
        return UKE_CE_ERR_POOL_TOO_SMALL;
    }

    UkeCeZeroMem(ce, (UINT32)sizeof(*ce));
    UkeCeZeroMem(dmaPoolVa, dmaPoolSize);

    ce->BarVa           = barVa;
    ce->BarSize         = barSize;
    ce->DmaPoolVa       = dmaPoolVa;
    ce->DmaPoolIova     = dmaPoolIova;
    ce->DmaPoolSize     = dmaPoolSize;
    ce->DmaPoolUsed     = 0U;
    ce->MsiDoorbellIova = msiDoorbellIova;

    /* CE0: SRC 16 x 2048 B (HTC_CTRL_RSVD_SVC TX, GSI 800) */
    rc = UkeCeSetupPipe(ce, 0U, 0U, UKE_CE0_ENTRIES, UKE_CE0_BUF_SIZE, UKE_CE0_BUF_STRIDE, 0U);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    /* CE1: DST 64 x 2048 B (HTT_DATA_MSG_SVC RX, GSI 801) */
    rc = UkeCeSetupPipe(ce, 1U, 1U, UKE_CE1_ENTRIES, UKE_CE1_BUF_SIZE, UKE_CE1_BUF_STRIDE, 0U);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    /* CE2: DST 32 x 3520 B (HTC/WMI RX, GSI 802) */
    rc = UkeCeSetupPipe(ce, 2U, 1U, UKE_CE2_ENTRIES, UKE_CE2_BUF_SIZE, UKE_CE2_BUF_STRIDE, 0U);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    /* CE3: SRC 32 x 3520 B (WMI TX, GSI 803) */
    rc = UkeCeSetupPipe(ce, 3U, 0U, UKE_CE3_ENTRIES, UKE_CE3_BUF_SIZE, UKE_CE3_BUF_STRIDE, 0U);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    /* CE4: SRC 256 x 256 B (HTT_DATA_MSG_SVC TX, flags=0x8 polled DIS_INTR, ring_id=0x44, bar+0x108000/+0x108400) */
    rc = UkeCeSetupPipe(ce, 4U, 0U, UKE_CE4_ENTRIES, UKE_CE4_BUF_SIZE, UKE_CE4_BUF_STRIDE, UKE_CE_FLAG_DISABLE_INTR);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    /* CE7: DST 32 x 2048 B (WMI Diag / WMAC 0x0107 RX defensive init, GSI 807); CE5..CE6 remain unused */
    rc = UkeCeSetupPipe(ce, 7U, 1U, UKE_CE7_ENTRIES, UKE_CE7_BUF_SIZE, UKE_CE7_BUF_STRIDE, 0U);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    ce->Initialized = 1U;
    return UKE_CE_OK;
}

UINT32 UkeCeSend(
    UKE_CE_STATE *ce,
    UINT32 ceId,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT16 transferId
)
{
    UKE_CE_PIPE *pipe;
    UKE_SRNG_RING *src;
    UINT32 nextHp;
    UINT32 curTp;
    UINT32 slotIdx;
    UINT8 *bufVa;
    UINT64 bufIova;
    UINT32 *desc;

    if (ce == 0 || ce->Initialized == 0U) {
        return UKE_CE_ERR_NOT_INIT;
    }
    if (ceId >= UKE_CE_MAX_PIPES ||
        ce->Pipes[ceId].PrimaryRing.NumEntries == 0U ||
        ce->Pipes[ceId].IsRx != 0U) {
        return UKE_CE_ERR_BAD_CE_ID;
    }
    if (payload == 0 || payloadLen == 0U) {
        return UKE_CE_ERR_INVALID_ARG;
    }

    pipe = &ce->Pipes[ceId];
    src  = &pipe->PrimaryRing;

    if (payloadLen > pipe->MaxBufSize || payloadLen > 0xFFFFU) {
        return UKE_CE_ERR_PKT_TOO_LARGE;
    }

    UkeCeBarrierLd();
    curTp = *src->WbPtrVa;
    nextHp = src->SwHpDwords + src->EntrySizeDwords;
    if (nextHp >= src->RingSizeDwords) {
        nextHp = 0U;
    }
    if (nextHp == curTp) {
        curTp = UkeCeRead32(ce->BarVa, src->Reg1BarOff + UKE_SRNG_REG1_TP);
        if (nextHp == curTp) {
            return UKE_CE_ERR_RING_FULL;
        }
    }

    slotIdx = pipe->BufWriteIdx;
    bufVa   = pipe->BufPoolVa + ((UINT64)slotIdx * (UINT64)pipe->BufStride);
    bufIova = pipe->BufPoolIova + ((UINT64)slotIdx * (UINT64)pipe->BufStride);
    UkeCeCopyMem(bufVa, payload, payloadLen);

    /*
     * 16-byte CE_SRC descriptor (verified in ce_send_nolock_srng):
     *   dw0: BufferAddr[31:0]
     *   dw1: BufferAddr[39:32] | (nbytes << 16)
     *   dw2: meta_data (transferId)
     *   dw3: 0
     */
    desc = src->RingVa + src->SwHpDwords;
    desc[0] = (UINT32)(bufIova & 0xFFFFFFFFULL);
    desc[1] = ((UINT32)((bufIova >> 32U) & 0xFFULL)) | ((payloadLen & 0xFFFFU) << 16U);
    desc[2] = (UINT32)transferId;
    desc[3] = 0U;

    src->SwHpDwords   = nextHp;
    pipe->BufWriteIdx = (slotIdx + 1U) % pipe->NumEntries;

    UkeCeBarrierSt();
    UkeCeWrite32(ce->BarVa, src->Reg1BarOff + UKE_SRNG_REG1_HP, nextHp);

    if (ceId == 0U) {
        ce->Ce0TxCount++;
    } else if (ceId == 3U) {
        ce->Ce3TxCount++;
    } else if (ceId == 4U) {
        ce->Ce4TxCount++;
    }
    return UKE_CE_OK;
}

UINT32 UkeCe4Send(
    UKE_CE_STATE *ce,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT16 transferId
)
{
    return UkeCeSend(ce, 4U, payload, payloadLen, transferId);
}

UINT32 UkeCePollRx(
    UKE_CE_STATE *ce,
    UINT32 ceId,
    UINT8 *outBuf,
    UINT32 outBufCap,
    UINT32 *outBytes,
    UINT16 *outMeta
)
{
    UKE_CE_PIPE *pipe;
    UKE_SRNG_RING *st;
    UINT32 hwHp;
    UINT32 *desc;
    UINT32 dw0;
    UINT32 dw1;
    UINT32 nbytes;
    UINT16 meta;
    UINT32 slotIdx;
    UINT8 *rxBufVa;
    UINT32 nextTp;
    UINT32 copyLen;

    if (outBytes != 0) {
        *outBytes = 0U;
    }
    if (outMeta != 0) {
        *outMeta = 0U;
    }
    if (ce == 0 || ce->Initialized == 0U) {
        return UKE_CE_ERR_NOT_INIT;
    }
    if (ceId >= UKE_CE_MAX_PIPES ||
        ce->Pipes[ceId].PrimaryRing.NumEntries == 0U ||
        ce->Pipes[ceId].IsRx == 0U) {
        return UKE_CE_ERR_BAD_CE_ID;
    }

    pipe = &ce->Pipes[ceId];
    st   = &pipe->StatusRing;

    hwHp = *st->WbPtrVa;
    if (hwHp == st->SwTpDwords) {
        /* Fallback MMIO HP check in case writeback lagged */
        hwHp = UkeCeRead32(ce->BarVa, st->Reg1BarOff + UKE_SRNG_REG1_HP);
        if (hwHp == st->SwTpDwords) {
            return UKE_CE_ERR_EMPTY;
        }
    }
    /* Acquire load barrier AFTER observing updated hwHp so ARM64 cannot speculatively
     * read descriptor words or RX payload before DMA/writeback visibility. */
    UkeCeBarrierLd();

    desc   = st->RingVa + st->SwTpDwords;
    dw0    = desc[0];
    dw1    = desc[1];
    nbytes = (dw0 >> 16U) & 0xFFFFU;
    meta   = (UINT16)(dw1 & 0xFFFFU);

    if (nbytes == 0U) {
        return UKE_CE_ERR_EMPTY;
    }

    /* Clear nbytes in CE_DST_STATUS descriptor after consuming (ce_completed_recv_next_nolock_srng) */
    desc[0] = dw0 & 0x0000FFFFU;

    slotIdx = pipe->BufReadIdx;
    rxBufVa = pipe->BufPoolVa + ((UINT64)slotIdx * (UINT64)pipe->BufStride);
    if (nbytes > pipe->MaxBufSize) {
        nbytes = pipe->MaxBufSize;
    }

    if (outBuf != 0 && outBufCap > 0U) {
        copyLen = (nbytes > outBufCap) ? outBufCap : nbytes;
        UkeCeCopyMem(outBuf, rxBufVa, copyLen);
    }
    if (outBytes != 0) {
        *outBytes = nbytes;
    }
    if (outMeta != 0) {
        *outMeta = meta;
    }

    /* Advance CE_DST_STATUS TP and ring doorbell */
    nextTp = st->SwTpDwords + st->EntrySizeDwords;
    if (nextTp >= st->RingSizeDwords) {
        nextTp = 0U;
    }
    st->SwTpDwords = nextTp;
    pipe->BufReadIdx = (slotIdx + 1U) % pipe->NumEntries;

    UkeCeBarrierSt();
    UkeCeWrite32(ce->BarVa, st->Reg1BarOff + UKE_SRNG_REG1_TP, nextTp);

    /* Replenish CE_DST with the freed buffer slot */
    if (UkeCePostRxBufferLocked(ce, pipe, pipe->BufWriteIdx) == UKE_CE_OK) {
        pipe->BufWriteIdx = (pipe->BufWriteIdx + 1U) % pipe->NumEntries;
    }

    if (ceId == 1U) {
        ce->Ce1RxCount++;
    } else if (ceId == 2U) {
        ce->Ce2RxCount++;
    } else if (ceId == 7U) {
        ce->Ce7RxCount++;
    }
    return UKE_CE_OK;
}

UINT32 UkeCe1PollRx(
    UKE_CE_STATE *ce,
    UINT8 *outBuf,
    UINT32 outBufCap,
    UINT32 *outBytes,
    UINT16 *outMeta
)
{
    return UkeCePollRx(ce, 1U, outBuf, outBufCap, outBytes, outMeta);
}

UINT32 UkeCePollCe2ForHtcReady(
    UKE_CE_STATE *ce,
    UKE_HTC_READY_INFO *outReady,
    UINT8 *rawOut,
    UINT32 rawCap,
    UINT32 *outRawLen
)
{
    UINT8 scratch[256];
    UINT32 iter;

    if (outRawLen != 0) {
        *outRawLen = 0U;
    }
    if (ce == 0 || ce->Initialized == 0U) {
        return UKE_CE_ERR_NOT_INIT;
    }

    for (iter = 0U; iter < UKE_CE2_ENTRIES; ++iter) {
        UINT32 nbytes = 0U;
        UINT16 meta = 0U;
        UINT32 rc = UkeCePollRx(ce, 2U, scratch, (UINT32)sizeof(scratch), &nbytes, &meta);
        UKE_HTC_READY_INFO info;
        UINT32 avail;

        if (rc != UKE_CE_OK) {
            return UKE_CE_ERR_EMPTY;
        }

        avail = (nbytes > (UINT32)sizeof(scratch)) ? (UINT32)sizeof(scratch) : nbytes;
        if (rawOut != 0 && rawCap > 0U) {
            UINT32 copyLen = (avail > rawCap) ? rawCap : avail;
            UkeCeCopyMem(rawOut, scratch, copyLen);
        }
        if (outRawLen != 0) {
            *outRawLen = nbytes;
        }

        if (UkeCeDecodeHtcReady(scratch, avail, &info) != 0) {
            ce->HtcReadyReceived = 1U;
            ce->LastHtcReady     = info;
            if (outReady != 0) {
                *outReady = info;
            }
            return UKE_CE_OK;
        }
    }

    return UKE_CE_ERR_EMPTY;
}

static void UkeCeDisableSrngHw(volatile UINT8 *barVa, const UKE_SRNG_RING *ring)
{
    UINT32 misc;

    if (barVa == 0 || ring->NumEntries == 0U) {
        return;
    }
    misc = UkeCeRead32(barVa, ring->Reg0BarOff + UKE_SRNG_REG_MISC);
    misc &= ~UKE_SRNG_MISC_RING_ENABLE;
    UkeCeWrite32(barVa, ring->Reg0BarOff + UKE_SRNG_REG_MISC, misc);
    UkeCeWrite32(barVa, ring->Reg0BarOff + UKE_SRNG_REG_MSI1_BASE_MSB, 0U);
    UkeCeWrite32(barVa, ring->Reg0BarOff + UKE_SRNG_REG_MSI1_BASE_LSB, 0U);
    UkeCeWrite32(barVa, ring->Reg0BarOff + UKE_SRNG_REG_MSI1_DATA, 0U);
    UkeCeWrite32(barVa, ring->Reg1BarOff + UKE_SRNG_REG1_HP, 0U);
    UkeCeWrite32(barVa, ring->Reg1BarOff + UKE_SRNG_REG1_TP, 0U);
}

void UkeCeTeardown(UKE_CE_STATE *ce)
{
    UINT32 i;

    if (ce == 0 || ce->Initialized == 0U) {
        return;
    }

    if (ce->BarVa != 0) {
        for (i = 0U; i < UKE_CE_MAX_PIPES; ++i) {
            UKE_CE_PIPE *pipe = &ce->Pipes[i];
            if (pipe->PrimaryRing.NumEntries == 0U) {
                continue;
            }
            if (pipe->IsRx != 0U) {
                UkeCeDisableSrngHw(ce->BarVa, &pipe->StatusRing);
            }
            UkeCeDisableSrngHw(ce->BarVa, &pipe->PrimaryRing);
        }
        UkeCeBarrierSt();
    }

    ce->Initialized = 0U;
}
