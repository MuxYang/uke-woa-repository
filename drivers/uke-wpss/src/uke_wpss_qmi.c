// SPDX-License-Identifier: MIT
#include "uke_wpss_qmi.h"

/* =========================================================================
 * Low-Level Memory, Endian & MMIO Helpers (Zero CRT Dependencies)
 * ========================================================================= */

static void UkeQmiZeroMem(void *ptr, UINT32 size)
{
    UINT8 *p = (UINT8 *)ptr;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void UkeQmiCopyMem(void *dst, const void *src, UINT32 size)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        d[i] = s[i];
    }
}

static UINT32 UkeQmiStrLen(const char *s, UINT32 maxLen)
{
    UINT32 n = 0U;
    if (s == 0) {
        return 0U;
    }
    while (n < maxLen && s[n] != '\0') {
        n++;
    }
    return n;
}

static int UkeQmiStrEq(const char *a, const char *b)
{
    UINT32 i = 0U;
    if (a == 0 || b == 0) {
        return 0;
    }
    for (;;) {
        if (a[i] != b[i]) {
            return 0;
        }
        if (a[i] == '\0') {
            return 1;
        }
        i++;
    }
}

static void UkeQmiBarrier(void)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static UINT8 UkeQmiReadU8(const volatile UINT8 *base, UINT32 offset)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return READ_REGISTER_UCHAR((volatile UCHAR *)(base + offset));
#else
    return base[offset];
#endif
}

static void UkeQmiWriteU8(volatile UINT8 *base, UINT32 offset, UINT8 val)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_UCHAR((volatile UCHAR *)(base + offset), (UCHAR)val);
#else
    base[offset] = val;
#endif
}

static UINT32 UkeQmiReadU32(const volatile UINT8 *base, UINT32 offset)
{
    if ((offset & 3U) == 0U) {
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
        return (UINT32)READ_REGISTER_ULONG((volatile ULONG *)(base + offset));
#else
        return *(const volatile UINT32 *)(base + offset);
#endif
    } else {
        return ((UINT32)UkeQmiReadU8(base, offset + 0U)) |
               (((UINT32)UkeQmiReadU8(base, offset + 1U)) << 8U) |
               (((UINT32)UkeQmiReadU8(base, offset + 2U)) << 16U) |
               (((UINT32)UkeQmiReadU8(base, offset + 3U)) << 24U);
    }
}

static void UkeQmiWriteU32(volatile UINT8 *base, UINT32 offset, UINT32 val)
{
    if ((offset & 3U) == 0U) {
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
        WRITE_REGISTER_ULONG((volatile ULONG *)(base + offset), (ULONG)val);
#else
        *(volatile UINT32 *)(base + offset) = val;
#endif
    } else {
        UkeQmiWriteU8(base, offset + 0U, (UINT8)(val & 0xFFU));
        UkeQmiWriteU8(base, offset + 1U, (UINT8)((val >> 8U) & 0xFFU));
        UkeQmiWriteU8(base, offset + 2U, (UINT8)((val >> 16U) & 0xFFU));
        UkeQmiWriteU8(base, offset + 3U, (UINT8)((val >> 24U) & 0xFFU));
    }
}

static void UkeQmiMmioCopyTo(volatile UINT8 *base, UINT32 offset, const UINT8 *src, UINT32 len)
{
    UINT32 pos = 0U;

    while (pos < len && (((offset + pos) & 3U) != 0U)) {
        UkeQmiWriteU8(base, offset + pos, src[pos]);
        pos++;
    }
    while ((len - pos) >= 4U) {
        UINT32 w = ((UINT32)src[pos + 0U]) |
                   (((UINT32)src[pos + 1U]) << 8U) |
                   (((UINT32)src[pos + 2U]) << 16U) |
                   (((UINT32)src[pos + 3U]) << 24U);
        UkeQmiWriteU32(base, offset + pos, w);
        pos += 4U;
    }
    while (pos < len) {
        UkeQmiWriteU8(base, offset + pos, src[pos]);
        pos++;
    }
}

static void UkeQmiMmioCopyFrom(const volatile UINT8 *base, UINT32 offset, UINT8 *dst, UINT32 len)
{
    UINT32 pos = 0U;

    while (pos < len && (((offset + pos) & 3U) != 0U)) {
        dst[pos] = UkeQmiReadU8(base, offset + pos);
        pos++;
    }
    while ((len - pos) >= 4U) {
        UINT32 w = UkeQmiReadU32(base, offset + pos);
        dst[pos + 0U] = (UINT8)(w & 0xFFU);
        dst[pos + 1U] = (UINT8)((w >> 8U) & 0xFFU);
        dst[pos + 2U] = (UINT8)((w >> 16U) & 0xFFU);
        dst[pos + 3U] = (UINT8)((w >> 24U) & 0xFFU);
        pos += 4U;
    }
    while (pos < len) {
        dst[pos] = UkeQmiReadU8(base, offset + pos);
        pos++;
    }
}

static UINT16 UkeRdLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8U));
}

static UINT32 UkeRdLe32(const UINT8 *p)
{
    return ((UINT32)p[0]) |
           (((UINT32)p[1]) << 8U) |
           (((UINT32)p[2]) << 16U) |
           (((UINT32)p[3]) << 24U);
}

static UINT64 UkeRdLe64(const UINT8 *p)
{
    return ((UINT64)UkeRdLe32(p)) | (((UINT64)UkeRdLe32(p + 4U)) << 32U);
}

static void UkeWrLe16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
}

static void UkeWrLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
    p[2] = (UINT8)((v >> 16U) & 0xFFU);
    p[3] = (UINT8)((v >> 24U) & 0xFFU);
}

static void UkeWrLe64(UINT8 *p, UINT64 v)
{
    UkeWrLe32(p, (UINT32)(v & 0xFFFFFFFFULL));
    UkeWrLe32(p + 4U, (UINT32)((v >> 32U) & 0xFFFFFFFFULL));
}

static UINT64 UkeGlinkNowUs(const UKE_GLINK_CTX *glink, UINT64 fallbackUs)
{
    if (glink != 0 && glink->Ops.GetTimeUs != 0) {
        return glink->Ops.GetTimeUs(glink->Ops.UserCtx);
    }
    return fallbackUs;
}

static void UkeGlinkDelayStep(const UKE_GLINK_CTX *glink, UINT32 stepUs, UINT64 *fallbackUs)
{
    if (glink != 0 && glink->Ops.DelayUs != 0) {
        glink->Ops.DelayUs(glink->Ops.UserCtx, stepUs);
    }
    if (fallbackUs != 0) {
        *fallbackUs += (UINT64)stepUs;
    }
}

static UINT32 UkeGlinkKickIpcc(UKE_GLINK_CTX *glink)
{
    UINT32 doorbell = (((UINT32)UKE_IPCC_CLIENT_WPSS) << 16U) | (UINT32)UKE_IPCC_SIG_WPSS_GLINK;

    UkeQmiBarrier();
    if (glink->Ops.IpccKick != 0) {
        glink->Ops.IpccKick(glink->Ops.UserCtx, UKE_IPCC_CLIENT_WPSS, UKE_IPCC_SIG_WPSS_GLINK);
        return UKE_QMI_OK;
    }
    if (glink->IpccBase == 0 || glink->IpccSize < (UKE_IPCC_REG_SEND_ID_OFF + 4U)) {
        return UKE_QMI_ERR_IPCC_NOT_MAPPED;
    }
    UkeQmiWriteU32(glink->IpccBase, UKE_IPCC_REG_SEND_ID_OFF, doorbell);
    UkeQmiBarrier();
    return UKE_QMI_OK;
}

/* =========================================================================
 * Layer 1: GLINK SMEM Native Transport (Spec 02 Sec 3)
 * ========================================================================= */

static UINT32 UkeGlinkTxWrite(
    UKE_GLINK_CTX *glink,
    const UINT8 *hdr,
    UINT32 hdrLen,
    const UINT8 *data,
    UINT32 dataLen
)
{
    UINT32 total = hdrLen + dataLen;
    UINT32 alignedTotal = (total + 7U) & ~7U;
    UINT32 head;
    UINT32 first;

    if (glink == 0 || glink->TxFifoSize == 0U || alignedTotal == 0U) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (UkeGlinkTxAvail(glink) < alignedTotal) {
        return UKE_QMI_ERR_GLINK_TX_FULL;
    }

    head = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x04U);
    if (head >= glink->TxFifoSize) {
        head %= glink->TxFifoSize;
    }

    /* Copy header with wrap-around */
    if (hdrLen > 0U) {
        first = glink->TxFifoSize - head;
        if (first > hdrLen) {
            first = hdrLen;
        }
        UkeQmiMmioCopyTo(glink->SmemBase, glink->TxFifoOffset + head, hdr, first);
        if (hdrLen > first) {
            UkeQmiMmioCopyTo(glink->SmemBase, glink->TxFifoOffset, hdr + first, hdrLen - first);
        }
        head += hdrLen;
        if (head >= glink->TxFifoSize) {
            head -= glink->TxFifoSize;
        }
    }

    /* Copy payload with wrap-around */
    if (dataLen > 0U && data != 0) {
        first = glink->TxFifoSize - head;
        if (first > dataLen) {
            first = dataLen;
        }
        UkeQmiMmioCopyTo(glink->SmemBase, glink->TxFifoOffset + head, data, first);
        if (dataLen > first) {
            UkeQmiMmioCopyTo(glink->SmemBase, glink->TxFifoOffset, data + first, dataLen - first);
        }
        head += dataLen;
        if (head >= glink->TxFifoSize) {
            head -= glink->TxFifoSize;
        }
    }

    /* Round head up to 8-byte boundary (Spec 02 Sec 3.1) */
    head = (head + 7U) & ~7U;
    if (head >= glink->TxFifoSize) {
        head -= glink->TxFifoSize;
    }

    /* dsb st BEFORE publishing tx_head, then ring IPCC (0x18, 0) */
    UkeQmiBarrier();
    UkeQmiWriteU32(glink->SmemBase, glink->DescOffset + 0x04U, head);
    glink->TxPackets++;
    return UkeGlinkKickIpcc(glink);
}

static void UkeGlinkRxPeek(
    const UKE_GLINK_CTX *glink,
    UINT8 *dst,
    UINT32 offset,
    UINT32 count
)
{
    UINT32 tail;
    UINT32 pos;
    UINT32 first;

    if (count == 0U || glink->RxFifoSize == 0U) {
        return;
    }

    tail = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x08U);
    pos  = (tail + offset) % glink->RxFifoSize;
    first = glink->RxFifoSize - pos;
    if (first > count) {
        first = count;
    }
    UkeQmiMmioCopyFrom(glink->SmemBase, glink->RxFifoOffset + pos, dst, first);
    if (count > first) {
        UkeQmiMmioCopyFrom(glink->SmemBase, glink->RxFifoOffset, dst + first, count - first);
    }
}

static void UkeGlinkRxAdvance(UKE_GLINK_CTX *glink, UINT32 count)
{
    UINT32 aligned = (count + 7U) & ~7U;
    UINT32 tail;

    if (glink->RxFifoSize == 0U) {
        return;
    }
    tail = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x08U);
    tail = (tail + aligned) % glink->RxFifoSize;
    UkeQmiBarrier();
    UkeQmiWriteU32(glink->SmemBase, glink->DescOffset + 0x08U, tail);
    UkeQmiBarrier();
}

static UINT32 UkeGlinkSendSimpleCmd(UKE_GLINK_CTX *glink, UINT16 cmd, UINT16 p1, UINT32 p2)
{
    UINT8 msg[8];
    UkeWrLe16(msg + 0U, cmd);
    UkeWrLe16(msg + 2U, p1);
    UkeWrLe32(msg + 4U, p2);
    return UkeGlinkTxWrite(glink, msg, 8U, 0, 0U);
}

static UINT32 UkeGlinkSendOpenIpcrtr(UKE_GLINK_CTX *glink)
{
    static const UINT8 kName[7] = { 'I', 'P', 'C', 'R', 'T', 'R', '\0' };
    UINT8 hdr[8];
    UINT32 err;

    UkeWrLe16(hdr + 0U, (UINT16)UKE_GLINK_CMD_OPEN);
    UkeWrLe16(hdr + 2U, (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID);
    UkeWrLe32(hdr + 4U, (UINT32)sizeof(kName));

    err = UkeGlinkTxWrite(glink, hdr, 8U, kName, (UINT32)sizeof(kName));
    if (err == UKE_QMI_OK) {
        glink->LocalIpcrtrOpenSent = 1U;
    }
    return err;
}

static UINT32 UkeGlinkPostLocalIntents(UKE_GLINK_CTX *glink)
{
    UINT32 i;
    UINT32 err;

    if (glink->IntentsPosted != 0U) {
        return UKE_QMI_OK;
    }

    for (i = 0U; i < UKE_GLINK_LOCAL_INTENT_COUNT; ++i) {
        UINT8 msg[16];
        UkeWrLe16(msg + 0U, (UINT16)UKE_GLINK_CMD_RX_INTENT);
        UkeWrLe16(msg + 2U, (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID);
        UkeWrLe32(msg + 4U, 1U); /* count = 1 per msg (Spec 02 Sec 3.2) */
        UkeWrLe32(msg + 8U, glink->LocalIntents[i].Size);
        UkeWrLe32(msg + 12U, glink->LocalIntents[i].Liid);

        err = UkeGlinkTxWrite(glink, msg, 16U, 0, 0U);
        if (err != UKE_QMI_OK) {
            return err;
        }
    }

    glink->IntentsPosted = 1U;
    return UKE_QMI_OK;
}

UINT32 UkeGlinkInit(
    UKE_GLINK_CTX *glink,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_GLINK_OPS *ops,
    UKE_GLINK_RX_CALLBACK_FN onRxPacket,
    void *onRxCtx
)
{
    static const UINT32 kIntentSizes[UKE_GLINK_LOCAL_INTENT_COUNT] = {
        0x0800U, 0x0800U, 0x0800U, 0x0800U, 0x0800U,
        0x2000U, 0x2000U, 0x2000U,
        0x4400U, 0x4400U
    };
    UKE_PIL_OPS pilOps;
    UINT32 descOff = 0U;
    UINT32 descSz  = 0U;
    UINT32 fifoOff = 0U;
    UINT32 fifoSz  = 0U;
    UINT32 existed = 0U;
    UINT32 poolOff = 0U;
    UINT32 i;
    UINT32 err;

    if (glink == 0 || smemBase == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiZeroMem(glink, (UINT32)sizeof(*glink));
    glink->SmemBase     = smemBase;
    glink->SmemSize     = smemSize;
    glink->TcsrLockBase = tcsrLockBase;
    glink->TcsrLockSize = tcsrLockSize;
    glink->IpccBase     = ipccBase;
    glink->IpccSize     = ipccSize;
    glink->OnRxPacket   = onRxPacket;
    glink->OnRxCtx      = onRxCtx;
    if (ops != 0) {
        glink->Ops = *ops;
    }

    /* Setup local 10-intent RX pool slices */
    for (i = 0U; i < UKE_GLINK_LOCAL_INTENT_COUNT; ++i) {
        glink->LocalIntents[i].Liid        = i + 1U;
        glink->LocalIntents[i].Size        = kIntentSizes[i];
        glink->LocalIntents[i].PoolOffset  = poolOff;
        glink->LocalIntents[i].ReceivedLen = 0U;
        poolOff += kIntentSizes[i];
    }

    UkeQmiZeroMem(&pilOps, (UINT32)sizeof(pilOps));
    pilOps.DelayUs   = glink->Ops.DelayUs;
    pilOps.GetTimeUs = glink->Ops.GetTimeUs;
    pilOps.UserCtx   = glink->Ops.UserCtx;

    /* Allocate or reuse pre-existing SMEM 0x1DE (32 B descriptor) */
    err = UkeSmemAllocUncached(
        smemBase,
        smemSize,
        tcsrLockBase,
        tcsrLockSize,
        UKE_SMEM_ITEM_GLINK_DESC,
        UKE_GLINK_DESC_SIZE,
        &pilOps,
        &descOff,
        &descSz,
        &existed
    );
    if (err != UKE_PIL_OK || descSz < UKE_GLINK_DESC_SIZE) {
        return UKE_QMI_ERR_SMEM_INIT;
    }

    /* Allocate or reuse pre-existing SMEM 0x1DF (16384 B TX FIFO) */
    err = UkeSmemAllocUncached(
        smemBase,
        smemSize,
        tcsrLockBase,
        tcsrLockSize,
        UKE_SMEM_ITEM_GLINK_FIFO,
        UKE_GLINK_TX_FIFO_DEFAULT_SIZE,
        &pilOps,
        &fifoOff,
        &fifoSz,
        &existed
    );
    if (err != UKE_PIL_OK || fifoSz < 64U) {
        return UKE_QMI_ERR_SMEM_INIT;
    }

    glink->DescOffset   = descOff;
    glink->TxFifoOffset = fifoOff;
    glink->TxFifoSize   = fifoSz;
    glink->RxFifoOffset = 0U; /* Lazily discovered from 0x1E0 on first RX */
    glink->RxFifoSize   = 0U;

    /* Spec 02 Sec 3.1: zero APSS-owned tx_head (+0x04) and rx_tail (+0x08) */
    UkeQmiWriteU32(smemBase, descOff + 0x04U, 0U);
    UkeQmiWriteU32(smemBase, descOff + 0x08U, 0U);
    UkeQmiBarrier();

    /* Immediately advertise CMD_VERSION (version=1, features=0x9) */
    err = UkeGlinkSendSimpleCmd(
        glink,
        (UINT16)UKE_GLINK_CMD_VERSION,
        (UINT16)UKE_GLINK_VERSION_1,
        UKE_GLINK_LOCAL_FEATURES
    );
    if (err != UKE_QMI_OK) {
        return err;
    }
    glink->VersionSent = 1U;
    return UKE_QMI_OK;
}

UINT32 UkeGlinkTxAvail(const UKE_GLINK_CTX *glink)
{
    UINT32 tail;
    UINT32 head;
    UINT32 avail;

    if (glink == 0 || glink->SmemBase == 0 || glink->TxFifoSize <= UKE_GLINK_FIFO_FULL_RESERVE) {
        return 0U;
    }
    tail = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x00U);
    head = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x04U);
    if (tail > head) {
        avail = tail - head;
    } else {
        avail = (tail + glink->TxFifoSize) - head;
    }
    return (avail < UKE_GLINK_FIFO_FULL_RESERVE) ? 0U : (avail - UKE_GLINK_FIFO_FULL_RESERVE);
}

UINT32 UkeGlinkRxAvail(UKE_GLINK_CTX *glink)
{
    UINT32 tail;
    UINT32 head;

    if (glink == 0 || glink->SmemBase == 0) {
        return 0U;
    }

    /* Lazily locate WPSS-allocated RX FIFO 0x1E0 (Spec 02 Sec 2.3 & 3.1) */
    if (glink->RxFifoOffset == 0U) {
        UINT32 rxOff = 0U;
        UINT32 rxSz  = 0U;
        UINT32 cached = 0U;
        if (UkeSmemGetItem(
                glink->SmemBase,
                glink->SmemSize,
                UKE_SMEM_ITEM_GLINK_RX_FIFO,
                0U,
                &rxOff,
                &rxSz,
                &cached) != UKE_PIL_OK) {
            return 0U;
        }
        if (rxSz < 64U) {
            return 0U;
        }
        glink->RxFifoOffset = rxOff;
        glink->RxFifoSize   = rxSz;
    }

    tail = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x08U);
    head = UkeQmiReadU32(glink->SmemBase, glink->DescOffset + 0x0CU);
    if (tail >= glink->RxFifoSize || head >= glink->RxFifoSize) {
        return 0U;
    }
    return (head >= tail) ? (head - tail) : ((head + glink->RxFifoSize) - tail);
}

static void UkeGlinkRecordRemoteIntent(UKE_GLINK_CTX *glink, UINT32 riid, UINT32 size)
{
    UINT32 i;
    UINT32 freeSlot = UKE_GLINK_MAX_REMOTE_INTENTS;

    for (i = 0U; i < UKE_GLINK_MAX_REMOTE_INTENTS; ++i) {
        if (glink->RemoteIntents[i].Valid != 0U && glink->RemoteIntents[i].Riid == riid) {
            glink->RemoteIntents[i].Size  = size;
            glink->RemoteIntents[i].InUse = 0U;
            return;
        }
        if (glink->RemoteIntents[i].Valid == 0U && freeSlot == UKE_GLINK_MAX_REMOTE_INTENTS) {
            freeSlot = i;
        }
    }
    if (freeSlot < UKE_GLINK_MAX_REMOTE_INTENTS) {
        glink->RemoteIntents[freeSlot].Riid  = riid;
        glink->RemoteIntents[freeSlot].Size  = size;
        glink->RemoteIntents[freeSlot].Valid = 1U;
        glink->RemoteIntents[freeSlot].InUse = 0U;
    }
}

static void UkeGlinkReleaseRemoteIntent(UKE_GLINK_CTX *glink, UINT32 riid, UINT32 reuse)
{
    UINT32 i;
    for (i = 0U; i < UKE_GLINK_MAX_REMOTE_INTENTS; ++i) {
        if (glink->RemoteIntents[i].Valid != 0U && glink->RemoteIntents[i].Riid == riid) {
            if (reuse != 0U) {
                glink->RemoteIntents[i].InUse = 0U;
            } else {
                glink->RemoteIntents[i].Valid = 0U;
                glink->RemoteIntents[i].InUse = 0U;
            }
            return;
        }
    }
}

UINT32 UkeGlinkPollRx(UKE_GLINK_CTX *glink)
{
    UINT32 processed = 0U;

    if (glink == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    for (processed = 0U; processed < 64U; ++processed) {
        UINT32 avail = UkeGlinkRxAvail(glink);
        UINT8 hdr[8];
        UINT16 cmd;
        UINT16 param1;
        UINT32 param2;

        if (avail < 8U) {
            break;
        }

        UkeQmiBarrier();
        UkeGlinkRxPeek(glink, hdr, 0U, 8U);
        cmd    = UkeRdLe16(hdr + 0U);
        param1 = UkeRdLe16(hdr + 2U);
        param2 = UkeRdLe32(hdr + 4U);

        switch (cmd) {
        case UKE_GLINK_CMD_VERSION:
            UkeGlinkRxAdvance(glink, 8U);
            glink->RxVersionSeen      = 1U;
            glink->NegotiatedFeatures = param2 & UKE_GLINK_LOCAL_FEATURES;
            (void)UkeGlinkSendSimpleCmd(
                glink,
                (UINT16)UKE_GLINK_CMD_VERSION_ACK,
                (UINT16)UKE_GLINK_VERSION_1,
                glink->NegotiatedFeatures
            );
            break;

        case UKE_GLINK_CMD_VERSION_ACK:
            UkeGlinkRxAdvance(glink, 8U);
            glink->VersionAcked       = 1U;
            glink->NegotiatedFeatures = param2 & UKE_GLINK_LOCAL_FEATURES;
            break;

        case UKE_GLINK_CMD_OPEN: {
            UINT32 nameLen = param2;
            UINT32 msgLen;
            char nameBuf[68];
            UINT32 readLen;

            if (nameLen > 64U) {
                nameLen = 64U;
            }
            msgLen = (8U + param2 + 7U) & ~7U;
            if (avail < msgLen) {
                return UKE_QMI_OK; /* wait for complete message */
            }
            UkeQmiZeroMem(nameBuf, (UINT32)sizeof(nameBuf));
            readLen = (nameLen > 64U) ? 64U : nameLen;
            if (readLen > 0U) {
                UkeGlinkRxPeek(glink, (UINT8 *)nameBuf, 8U, readLen);
            }
            nameBuf[64] = '\0';
            UkeGlinkRxAdvance(glink, 8U + param2);

            if (UkeQmiStrEq(nameBuf, "IPCRTR") != 0) {
                glink->RemoteIpcrtrCid  = (UINT32)param1;
                glink->RemoteIpcrtrOpen = 1U;
                (void)UkeGlinkSendSimpleCmd(glink, (UINT16)UKE_GLINK_CMD_OPEN_ACK, param1, 0U);
                if (glink->LocalIpcrtrOpenSent == 0U) {
                    (void)UkeGlinkSendOpenIpcrtr(glink);
                }
            }
            break;
        }

        case UKE_GLINK_CMD_CLOSE:
            UkeGlinkRxAdvance(glink, 8U);
            if ((UINT32)param1 == glink->RemoteIpcrtrCid) {
                glink->RemoteIpcrtrOpen = 0U;
            }
            (void)UkeGlinkSendSimpleCmd(glink, (UINT16)UKE_GLINK_CMD_CLOSE_ACK, param1, 0U);
            break;

        case UKE_GLINK_CMD_OPEN_ACK:
            UkeGlinkRxAdvance(glink, 8U);
            if ((UINT32)param1 == UKE_GLINK_LOCAL_IPCRTR_CID) {
                glink->LocalIpcrtrAcked = 1U;
                (void)UkeGlinkPostLocalIntents(glink);
            }
            break;

        case UKE_GLINK_CMD_RX_INTENT: {
            UINT32 count = param2;
            UINT32 msgLen;
            UINT32 idx;

            if (count > 64U) {
                UkeGlinkRxAdvance(glink, 8U);
                break;
            }
            msgLen = 8U + (count * 8U);
            if (avail < msgLen) {
                return UKE_QMI_OK;
            }
            for (idx = 0U; idx < count; ++idx) {
                UINT8 pair[8];
                UINT32 sz;
                UINT32 riid;
                UkeGlinkRxPeek(glink, pair, 8U + (idx * 8U), 8U);
                sz   = UkeRdLe32(pair + 0U);
                riid = UkeRdLe32(pair + 4U);
                if ((UINT32)param1 == glink->RemoteIpcrtrCid) {
                    UkeGlinkRecordRemoteIntent(glink, riid, sz);
                }
            }
            UkeGlinkRxAdvance(glink, msgLen);
            break;
        }

        case UKE_GLINK_CMD_RX_DONE:
            UkeGlinkRxAdvance(glink, 8U);
            if ((UINT32)param1 == glink->RemoteIpcrtrCid) {
                UkeGlinkReleaseRemoteIntent(glink, param2, 0U);
            }
            break;

        case UKE_GLINK_CMD_RX_DONE_W_REUSE:
            UkeGlinkRxAdvance(glink, 8U);
            if ((UINT32)param1 == glink->RemoteIpcrtrCid) {
                UkeGlinkReleaseRemoteIntent(glink, param2, 1U);
            }
            break;

        case UKE_GLINK_CMD_RX_INTENT_REQ: {
            UINT32 granted = 0U;
            UINT32 i;
            UkeGlinkRxAdvance(glink, 8U);
            if ((UINT32)param1 == glink->RemoteIpcrtrCid) {
                for (i = 0U; i < UKE_GLINK_LOCAL_INTENT_COUNT; ++i) {
                    if (glink->LocalIntents[i].Size >= param2) {
                        granted = 1U;
                        break;
                    }
                }
                (void)UkeGlinkSendSimpleCmd(
                    glink,
                    (UINT16)UKE_GLINK_CMD_RX_INTENT_REQ_ACK,
                    (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID,
                    granted
                );
            }
            break;
        }

        case UKE_GLINK_CMD_RX_INTENT_REQ_ACK:
            UkeGlinkRxAdvance(glink, 8U);
            glink->IntentReqAcked   = 1U;
            glink->IntentReqGranted = param2;
            break;

        case UKE_GLINK_CMD_TX_DATA:
        case UKE_GLINK_CMD_TX_DATA_CONT: {
            UINT8 ext[8];
            UINT32 chunkSize;
            UINT32 leftSize;
            UINT32 wireLen;
            UKE_GLINK_LOCAL_INTENT *intent = 0;

            if (avail < 16U) {
                return UKE_QMI_OK;
            }
            UkeGlinkRxPeek(glink, ext, 8U, 8U);
            chunkSize = UkeRdLe32(ext + 0U);
            leftSize  = UkeRdLe32(ext + 4U);
            wireLen   = (16U + chunkSize + 7U) & ~7U;
            if (avail < wireLen) {
                return UKE_QMI_OK;
            }

            if ((UINT32)param1 == glink->RemoteIpcrtrCid &&
                param2 >= 1U &&
                param2 <= UKE_GLINK_LOCAL_INTENT_COUNT) {
                intent = &glink->LocalIntents[param2 - 1U];
            }

            if (intent != 0) {
                if (cmd == UKE_GLINK_CMD_TX_DATA) {
                    intent->ReceivedLen = 0U;
                }
                if (((UINT64)intent->ReceivedLen + (UINT64)chunkSize) <= (UINT64)intent->Size) {
                    UkeGlinkRxPeek(
                        glink,
                        glink->RxPool + intent->PoolOffset + intent->ReceivedLen,
                        16U,
                        chunkSize
                    );
                    intent->ReceivedLen += chunkSize;
                }
            }

            /* Advance FIFO cleanly BEFORE delivering callback or sending RX_DONE */
            UkeGlinkRxAdvance(glink, 16U + chunkSize);
            glink->RxPackets++;

            if (intent != 0 && leftSize == 0U) {
                UINT32 pktLen = intent->ReceivedLen;
                UINT16 doneCmd = ((glink->NegotiatedFeatures & UKE_GLINK_FEATURE_INTENT_REUSE) != 0U)
                    ? (UINT16)UKE_GLINK_CMD_RX_DONE_W_REUSE
                    : (UINT16)UKE_GLINK_CMD_RX_DONE;

                intent->ReceivedLen = 0U;
                if (glink->OnRxPacket != 0 && pktLen > 0U) {
                    glink->OnRxPacket(glink->OnRxCtx, glink->RxPool + intent->PoolOffset, pktLen);
                }
                (void)UkeGlinkSendSimpleCmd(
                    glink,
                    doneCmd,
                    (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID,
                    intent->Liid
                );
                if ((glink->NegotiatedFeatures & UKE_GLINK_FEATURE_INTENT_REUSE) == 0U) {
                    UINT8 intentMsg[16];
                    UkeWrLe16(intentMsg + 0U, (UINT16)UKE_GLINK_CMD_RX_INTENT);
                    UkeWrLe16(intentMsg + 2U, (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID);
                    UkeWrLe32(intentMsg + 4U, 1U);
                    UkeWrLe32(intentMsg + 8U, intent->Size);
                    UkeWrLe32(intentMsg + 12U, intent->Liid);
                    (void)UkeGlinkTxWrite(glink, intentMsg, 16U, 0, 0U);
                }
            }
            break;
        }

        case UKE_GLINK_CMD_TX_DATA_ZERO_COPY:
            if (avail < 24U) {
                return UKE_QMI_OK;
            }
            UkeGlinkRxAdvance(glink, 24U);
            break;

        case UKE_GLINK_CMD_CLOSE_ACK:
        case UKE_GLINK_CMD_SIGNALS:
            UkeGlinkRxAdvance(glink, 8U);
            break;

        case UKE_GLINK_CMD_READ_NOTIF:
            UkeGlinkRxAdvance(glink, 8U);
            (void)UkeGlinkKickIpcc(glink);
            break;

        default:
            UkeGlinkRxAdvance(glink, 8U);
            break;
        }
    }

    return UKE_QMI_OK;
}

UINT32 UkeGlinkOpenIpcrtr(UKE_GLINK_CTX *glink, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs = (timeoutMs == 0U) ? UKE_QMI_DEFAULT_TIMEOUT_MS : timeoutMs;

    if (glink == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    deadlineUs = UkeGlinkNowUs(glink, fallbackUs) + ((UINT64)effMs * 1000ULL);
    for (;;) {
        (void)UkeGlinkPollRx(glink);
        if (glink->RemoteIpcrtrOpen != 0U &&
            glink->LocalIpcrtrAcked != 0U &&
            glink->IntentsPosted != 0U) {
            return UKE_QMI_OK;
        }
        if (UkeGlinkNowUs(glink, fallbackUs) >= deadlineUs) {
            return UKE_QMI_ERR_GLINK_TIMEOUT;
        }
        UkeGlinkDelayStep(glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
}

static UKE_GLINK_REMOTE_INTENT *UkeGlinkAcquireRemoteIntent(UKE_GLINK_CTX *glink, UINT32 minSize)
{
    UKE_GLINK_REMOTE_INTENT *best = 0;
    UINT32 i;

    for (i = 0U; i < UKE_GLINK_MAX_REMOTE_INTENTS; ++i) {
        UKE_GLINK_REMOTE_INTENT *ent = &glink->RemoteIntents[i];
        if (ent->Valid != 0U && ent->InUse == 0U && ent->Size >= minSize) {
            if (best == 0 || ent->Size < best->Size) {
                best = ent;
            }
        }
    }
    if (best != 0) {
        best->InUse = 1U;
    }
    return best;
}

UINT32 UkeGlinkSendIpcrtr(
    UKE_GLINK_CTX *glink,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT32 timeoutMs
)
{
    UKE_GLINK_REMOTE_INTENT *intent = 0;
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs = (timeoutMs == 0U) ? UKE_QMI_DEFAULT_TIMEOUT_MS : timeoutMs;
    UINT32 reqSent = 0U;
    UINT32 sent = 0U;

    if (glink == 0 || payload == 0 || payloadLen == 0U) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (glink->RemoteIpcrtrOpen == 0U || glink->LocalIpcrtrAcked == 0U) {
        return UKE_QMI_ERR_GLINK_NOT_OPEN;
    }

    deadlineUs = UkeGlinkNowUs(glink, fallbackUs) + ((UINT64)effMs * 1000ULL);

    /* Acquire a free remote intent >= payloadLen, requesting one if needed */
    for (;;) {
        intent = UkeGlinkAcquireRemoteIntent(glink, payloadLen);
        if (intent != 0) {
            break;
        }
        if (reqSent == 0U) {
            glink->IntentReqAcked   = 0U;
            glink->IntentReqGranted = 0U;
            (void)UkeGlinkSendSimpleCmd(
                glink,
                (UINT16)UKE_GLINK_CMD_RX_INTENT_REQ,
                (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID,
                payloadLen
            );
            reqSent = 1U;
        }
        (void)UkeGlinkPollRx(glink);
        if (UkeGlinkNowUs(glink, fallbackUs) >= deadlineUs) {
            return UKE_QMI_ERR_GLINK_NO_INTENT;
        }
        UkeGlinkDelayStep(glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }

    /* Send payload in <= 8 KiB chunks (CMD_TX_DATA followed by CMD_TX_DATA_CONT) */
    while (sent < payloadLen) {
        UINT32 remain    = payloadLen - sent;
        UINT32 chunkSize = (remain > UKE_GLINK_MAX_TX_CHUNK) ? UKE_GLINK_MAX_TX_CHUNK : remain;
        UINT32 leftSize  = remain - chunkSize;
        UINT16 cmd       = (sent == 0U) ? (UINT16)UKE_GLINK_CMD_TX_DATA : (UINT16)UKE_GLINK_CMD_TX_DATA_CONT;
        UINT32 needed    = (16U + chunkSize + 7U) & ~7U;
        UINT8 hdr[16];
        UINT32 err;

        UkeWrLe16(hdr + 0U, cmd);
        UkeWrLe16(hdr + 2U, (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID);
        UkeWrLe32(hdr + 4U, intent->Riid);
        UkeWrLe32(hdr + 8U, chunkSize);
        UkeWrLe32(hdr + 12U, leftSize);

        while (UkeGlinkTxAvail(glink) < needed) {
            (void)UkeGlinkPollRx(glink);
            if (UkeGlinkNowUs(glink, fallbackUs) >= deadlineUs) {
                return UKE_QMI_ERR_GLINK_TX_FULL;
            }
            UkeGlinkDelayStep(glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
        }

        err = UkeGlinkTxWrite(glink, hdr, 16U, payload + sent, chunkSize);
        if (err != UKE_QMI_OK) {
            return err;
        }
        sent += chunkSize;
    }

    return UKE_QMI_OK;
}

/* =========================================================================
 * Layer 2: QRTR v1 Framing & Control Protocol (Spec 02 Sec 4)
 * ========================================================================= */

UINT32 UkeQrtrEncodeV1(
    const UKE_QRTR_HDR *hdr,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT8 *outWire,
    UINT32 outWireCap,
    UINT32 *outWireLen
)
{
    UINT32 paddedPayloadLen;
    UINT32 totalLen;
    UINT32 padBytes;

    if (hdr == 0 || payload == 0 || payloadLen == 0U || outWire == 0 || outWireLen == 0) {
        return UKE_QMI_ERR_QRTR_ENCODE;
    }

    paddedPayloadLen = (payloadLen + 3U) & ~3U;
    totalLen = UKE_QRTR_HDR_V1_SIZE + paddedPayloadLen;
    if (totalLen > outWireCap) {
        return UKE_QMI_ERR_QRTR_ENCODE;
    }

    UkeWrLe32(outWire + 0x00U, UKE_QRTR_PROTO_VER_1);
    UkeWrLe32(outWire + 0x04U, hdr->Type);
    UkeWrLe32(outWire + 0x08U, hdr->SrcNodeId);
    UkeWrLe32(outWire + 0x0CU, hdr->SrcPortId);
    UkeWrLe32(outWire + 0x10U, hdr->ConfirmRx);
    UkeWrLe32(outWire + 0x14U, payloadLen);
    UkeWrLe32(outWire + 0x18U, hdr->DstNodeId);
    UkeWrLe32(outWire + 0x1CU, hdr->DstPortId);

    UkeQmiCopyMem(outWire + UKE_QRTR_HDR_V1_SIZE, payload, payloadLen);
    padBytes = paddedPayloadLen - payloadLen;
    if (padBytes > 0U) {
        UkeQmiZeroMem(outWire + UKE_QRTR_HDR_V1_SIZE + payloadLen, padBytes);
    }

    *outWireLen = totalLen;
    return UKE_QMI_OK;
}

static UINT32 UkeQrtrSignExtend16(UINT16 val)
{
    if (val >= 0xFFFEU) {
        return 0xFFFF0000U | (UINT32)val;
    }
    return (UINT32)val;
}

UINT32 UkeQrtrDecode(
    const UINT8 *wire,
    UINT32 wireLen,
    UKE_QRTR_HDR *outHdr,
    const UINT8 **outPayload,
    UINT32 *outPayloadLen
)
{
    UINT32 ver;

    if (wire == 0 || wireLen < 16U || outHdr == 0 || outPayload == 0 || outPayloadLen == 0) {
        return UKE_QMI_ERR_QRTR_DECODE;
    }
    if ((wireLen & 3U) != 0U) {
        return UKE_QMI_ERR_QRTR_DECODE;
    }

    UkeQmiZeroMem(outHdr, (UINT32)sizeof(*outHdr));
    ver = wire[0];

    if (ver == UKE_QRTR_PROTO_VER_1) {
        UINT32 size;
        UINT32 expected;

        if (wireLen < UKE_QRTR_HDR_V1_SIZE) {
            return UKE_QMI_ERR_QRTR_DECODE;
        }
        outHdr->Version   = UkeRdLe32(wire + 0x00U);
        outHdr->Type      = UkeRdLe32(wire + 0x04U);
        outHdr->SrcNodeId = UkeRdLe32(wire + 0x08U);
        outHdr->SrcPortId = UkeRdLe32(wire + 0x0CU);
        outHdr->ConfirmRx = UkeRdLe32(wire + 0x10U);
        size              = UkeRdLe32(wire + 0x14U);
        outHdr->Size      = size;
        outHdr->DstNodeId = UkeRdLe32(wire + 0x18U);
        outHdr->DstPortId = UkeRdLe32(wire + 0x1CU);

        expected = UKE_QRTR_HDR_V1_SIZE + ((size + 3U) & ~3U);
        if (outHdr->Version != UKE_QRTR_PROTO_VER_1 || size == 0U || expected > wireLen) {
            return UKE_QMI_ERR_QRTR_DECODE;
        }
        *outPayload    = wire + UKE_QRTR_HDR_V1_SIZE;
        *outPayloadLen = size;
        return UKE_QMI_OK;
    }

    if (ver == UKE_QRTR_PROTO_VER_3) {
        UINT32 optLen = (UINT32)wire[3];
        UINT32 hdrLen = 16U + optLen;
        UINT32 size   = UkeRdLe32(wire + 4U);
        UINT32 expected;

        if (hdrLen > wireLen || size == 0U) {
            return UKE_QMI_ERR_QRTR_DECODE;
        }
        outHdr->Version   = UKE_QRTR_PROTO_VER_3;
        outHdr->Type      = (UINT32)wire[1];
        outHdr->ConfirmRx = (UINT32)(wire[2] & 1U);
        outHdr->Size      = size;
        outHdr->SrcNodeId = UkeQrtrSignExtend16(UkeRdLe16(wire + 8U));
        outHdr->SrcPortId = UkeQrtrSignExtend16(UkeRdLe16(wire + 10U));
        outHdr->DstNodeId = UkeQrtrSignExtend16(UkeRdLe16(wire + 12U));
        outHdr->DstPortId = UkeQrtrSignExtend16(UkeRdLe16(wire + 14U));

        expected = hdrLen + ((size + 3U) & ~3U);
        if (expected > wireLen) {
            return UKE_QMI_ERR_QRTR_DECODE;
        }
        *outPayload    = wire + hdrLen;
        *outPayloadLen = size;
        return UKE_QMI_OK;
    }

    return UKE_QMI_ERR_QRTR_DECODE;
}

static UINT32 UkeGlinkTrySendIpcrtrNoPoll(
    UKE_GLINK_CTX *glink,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UKE_GLINK_REMOTE_INTENT *intent;
    UINT32 needed;
    UINT8 hdr[16];
    UINT32 err;

    if (glink == 0 || payload == 0 || payloadLen == 0U || payloadLen > UKE_GLINK_MAX_TX_CHUNK) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (glink->RemoteIpcrtrOpen == 0U || glink->LocalIpcrtrAcked == 0U) {
        return UKE_QMI_ERR_GLINK_NOT_OPEN;
    }

    needed = (16U + payloadLen + 7U) & ~7U;
    if (UkeGlinkTxAvail(glink) < needed) {
        return UKE_QMI_ERR_GLINK_TX_FULL;
    }

    intent = UkeGlinkAcquireRemoteIntent(glink, payloadLen);
    if (intent == 0) {
        return UKE_QMI_ERR_GLINK_NO_INTENT;
    }

    UkeWrLe16(hdr + 0U, (UINT16)UKE_GLINK_CMD_TX_DATA);
    UkeWrLe16(hdr + 2U, (UINT16)UKE_GLINK_LOCAL_IPCRTR_CID);
    UkeWrLe32(hdr + 4U, intent->Riid);
    UkeWrLe32(hdr + 8U, payloadLen);
    UkeWrLe32(hdr + 12U, 0U);

    err = UkeGlinkTxWrite(glink, hdr, 16U, payload, payloadLen);
    if (err != UKE_QMI_OK) {
        intent->InUse = 0U;
    }
    return err;
}

static UINT32 UkeQrtrSendCtrlRaw(
    UKE_QRTR_CTX *qrtr,
    UINT32 type,
    UINT32 dstNodeId,
    const UINT8 ctrlPayload[UKE_QRTR_CTRL_PKT_SIZE],
    UINT32 timeoutMs,
    UINT32 nonBlockingNoPoll
)
{
    UKE_QRTR_HDR hdr;
    UINT8 wire[UKE_QRTR_CTRL_WIRE_SIZE];
    UINT32 wireLen = 0U;
    UINT32 err;

    UkeQmiZeroMem(&hdr, (UINT32)sizeof(hdr));
    hdr.Version   = UKE_QRTR_PROTO_VER_1;
    hdr.Type      = type;
    hdr.SrcNodeId = qrtr->LocalNodeId;
    hdr.SrcPortId = UKE_QRTR_PORT_CTRL;
    hdr.ConfirmRx = 0U;
    hdr.Size      = UKE_QRTR_CTRL_PKT_SIZE;
    hdr.DstNodeId = dstNodeId;
    hdr.DstPortId = UKE_QRTR_PORT_CTRL;

    err = UkeQrtrEncodeV1(&hdr, ctrlPayload, UKE_QRTR_CTRL_PKT_SIZE, wire, (UINT32)sizeof(wire), &wireLen);
    if (err != UKE_QMI_OK) {
        return err;
    }
    if (nonBlockingNoPoll != 0U) {
        return UkeGlinkTrySendIpcrtrNoPoll(qrtr->Glink, wire, wireLen);
    }
    return UkeGlinkSendIpcrtr(qrtr->Glink, wire, wireLen, timeoutMs);
}

static void UkeQrtrFlushPendingResume(UKE_QRTR_CTX *qrtr)
{
    while (qrtr != 0 && qrtr->PendingResumeCount > 0U) {
        UINT8 resumePkt[UKE_QRTR_CTRL_PKT_SIZE];
        UINT32 remoteNode = qrtr->PendingResumeRemoteNode[0];
        UINT32 clientNode = qrtr->PendingResumeClientNode[0];
        UINT32 clientPort = qrtr->PendingResumeClientPort[0];
        UINT32 i;

        UkeQmiZeroMem(resumePkt, (UINT32)sizeof(resumePkt));
        UkeWrLe32(resumePkt + 0x00U, UKE_QRTR_TYPE_RESUME_TX);
        UkeWrLe32(resumePkt + 0x04U, clientNode);
        UkeWrLe32(resumePkt + 0x08U, clientPort);

        if (UkeQrtrSendCtrlRaw(qrtr, UKE_QRTR_TYPE_RESUME_TX, remoteNode, resumePkt, 200U, 0U) != UKE_QMI_OK) {
            break;
        }
        qrtr->ResumeTxSentCount++;
        qrtr->PendingResumeCount--;
        for (i = 0U; i < qrtr->PendingResumeCount; ++i) {
            qrtr->PendingResumeRemoteNode[i] = qrtr->PendingResumeRemoteNode[i + 1U];
            qrtr->PendingResumeClientNode[i] = qrtr->PendingResumeClientNode[i + 1U];
            qrtr->PendingResumeClientPort[i] = qrtr->PendingResumeClientPort[i + 1U];
        }
    }
}

static void UkeQrtrOnGlinkRx(void *callbackCtx, const UINT8 *payload, UINT32 payloadLen)
{
    UKE_QRTR_CTX *qrtr = (UKE_QRTR_CTX *)callbackCtx;
    UKE_QRTR_HDR hdr;
    const UINT8 *body = 0;
    UINT32 bodyLen = 0U;

    if (qrtr == 0) {
        return;
    }
    if (UkeQrtrDecode(payload, payloadLen, &hdr, &body, &bodyLen) != UKE_QMI_OK) {
        return;
    }

    /* Spec 02 Sec 4.1: send RESUME_TX whenever confirm_rx != 0 (non-recursive!) */
    if (hdr.ConfirmRx != 0U) {
        UINT8 resumePkt[UKE_QRTR_CTRL_PKT_SIZE];
        UINT32 clientNode = (hdr.DstNodeId != 0U) ? hdr.DstNodeId : qrtr->LocalNodeId;
        UINT32 clientPort = hdr.DstPortId;
        UkeQmiZeroMem(resumePkt, (UINT32)sizeof(resumePkt));
        UkeWrLe32(resumePkt + 0x00U, UKE_QRTR_TYPE_RESUME_TX);
        UkeWrLe32(resumePkt + 0x04U, clientNode);
        UkeWrLe32(resumePkt + 0x08U, clientPort);
        if (UkeQrtrSendCtrlRaw(qrtr, UKE_QRTR_TYPE_RESUME_TX, hdr.SrcNodeId, resumePkt, 0U, 1U) == UKE_QMI_OK) {
            qrtr->ResumeTxSentCount++;
        } else if (qrtr->PendingResumeCount < 4U) {
            qrtr->PendingResumeRemoteNode[qrtr->PendingResumeCount] = hdr.SrcNodeId;
            qrtr->PendingResumeClientNode[qrtr->PendingResumeCount] = clientNode;
            qrtr->PendingResumeClientPort[qrtr->PendingResumeCount] = clientPort;
            qrtr->PendingResumeCount++;
        }
    }

    switch (hdr.Type) {
    case UKE_QRTR_TYPE_HELLO:
        qrtr->HelloReceived = 1U;
        qrtr->RemoteNodeId  = hdr.SrcNodeId;
        break;

    case UKE_QRTR_TYPE_BYE:
        qrtr->RemoteByeSeen = 1U;
        qrtr->WlfwFound     = 0U;
        qrtr->DmsFound      = 0U;
        break;

    case UKE_QRTR_TYPE_NEW_SERVER:
        if (bodyLen >= UKE_QRTR_CTRL_PKT_SIZE) {
            UINT32 svc  = UkeRdLe32(body + 0x04U);
            UINT32 inst = UkeRdLe32(body + 0x08U);
            UINT32 node = UkeRdLe32(body + 0x0CU);
            UINT32 port = UkeRdLe32(body + 0x10U);
            UINT32 qmiVer  = inst & 0xFFU;
            UINT32 qmiInst = inst >> 8U;

            /* Spec 02 Sec 4.3 & 5.2: WCN6750 WLFW is service 0x45, ver=1, inst=3 (0x0301)! */
            if (svc == UKE_QMI_SVC_WLFW &&
                qmiVer == UKE_QMI_WLFW_VERSION &&
                qmiInst == UKE_QMI_WLFW_INSTANCE_WCN6750) {
                qrtr->WlfwFound = 1U;
                qrtr->WlfwNode  = node;
                qrtr->WlfwPort  = port;
            } else if (svc == UKE_QMI_SVC_DMS && inst == UKE_QMI_DMS_QRTR_INSTANCE) {
                qrtr->DmsFound = 1U;
                qrtr->DmsNode  = node;
                qrtr->DmsPort  = port;
            }
        }
        break;

    case UKE_QRTR_TYPE_DEL_SERVER:
        if (bodyLen >= UKE_QRTR_CTRL_PKT_SIZE) {
            UINT32 svc  = UkeRdLe32(body + 0x04U);
            UINT32 inst = UkeRdLe32(body + 0x08U);
            if (svc == UKE_QMI_SVC_WLFW && inst == UKE_QMI_WLFW_QRTR_INSTANCE) {
                qrtr->WlfwFound = 0U;
            }
        }
        break;

    case UKE_QRTR_TYPE_DATA:
        if (qrtr->OnData != 0) {
            qrtr->OnData(qrtr->OnDataCtx, &hdr, body, bodyLen);
        }
        break;

    default:
        break;
    }
}

void UkeQrtrInit(
    UKE_QRTR_CTX *qrtr,
    UKE_GLINK_CTX *glink,
    UKE_QRTR_DATA_CALLBACK_FN onData,
    void *onDataCtx
)
{
    if (qrtr == 0) {
        return;
    }
    UkeQmiZeroMem(qrtr, (UINT32)sizeof(*qrtr));
    qrtr->Glink       = glink;
    qrtr->OnData      = onData;
    qrtr->OnDataCtx   = onDataCtx;
    qrtr->LocalNodeId = UKE_QRTR_LOCAL_NODE_ID;
    qrtr->LocalPortId = UKE_QRTR_LOCAL_PORT_WLFW;

    if (glink != 0) {
        glink->OnRxPacket = UkeQrtrOnGlinkRx;
        glink->OnRxCtx    = qrtr;
    }
}

UINT32 UkeQrtrSendHello(UKE_QRTR_CTX *qrtr, UINT32 timeoutMs)
{
    UINT8 pkt[UKE_QRTR_CTRL_PKT_SIZE];
    UINT32 err;

    if (qrtr == 0 || qrtr->Glink == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiZeroMem(pkt, (UINT32)sizeof(pkt));
    UkeWrLe32(pkt + 0x00U, UKE_QRTR_TYPE_HELLO);
    err = UkeQrtrSendCtrlRaw(qrtr, UKE_QRTR_TYPE_HELLO, UKE_QRTR_NODE_BCAST, pkt, timeoutMs, 0U);
    if (err == UKE_QMI_OK) {
        qrtr->HelloSent = 1U;
    }
    return err;
}

UINT32 UkeQrtrPoll(UKE_QRTR_CTX *qrtr)
{
    UINT32 err;

    if (qrtr == 0 || qrtr->Glink == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    err = UkeGlinkPollRx(qrtr->Glink);
    UkeQrtrFlushPendingResume(qrtr);
    return err;
}

UINT32 UkeQrtrSendData(
    UKE_QRTR_CTX *qrtr,
    UINT32 dstNodeId,
    UINT32 dstPortId,
    const UINT8 *payload,
    UINT32 payloadLen,
    UINT32 timeoutMs
)
{
    UKE_QRTR_HDR hdr;
    UINT32 wireLen = 0U;
    UINT32 err;

    if (qrtr == 0 || qrtr->Glink == 0 || payload == 0 || payloadLen == 0U) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiZeroMem(&hdr, (UINT32)sizeof(hdr));
    hdr.Version   = UKE_QRTR_PROTO_VER_1;
    hdr.Type      = UKE_QRTR_TYPE_DATA;
    hdr.SrcNodeId = qrtr->LocalNodeId;
    hdr.SrcPortId = qrtr->LocalPortId;
    hdr.ConfirmRx = 0U;
    hdr.Size      = payloadLen;
    hdr.DstNodeId = dstNodeId;
    hdr.DstPortId = dstPortId;

    err = UkeQrtrEncodeV1(
        &hdr,
        payload,
        payloadLen,
        qrtr->TxWireBuf,
        (UINT32)sizeof(qrtr->TxWireBuf),
        &wireLen
    );
    if (err != UKE_QMI_OK) {
        return err;
    }
    return UkeGlinkSendIpcrtr(qrtr->Glink, qrtr->TxWireBuf, wireLen, timeoutMs);
}

UINT32 UkeQrtrWaitForWlfw(UKE_QRTR_CTX *qrtr, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs = (timeoutMs == 0U) ? UKE_QMI_DEFAULT_TIMEOUT_MS : timeoutMs;

    if (qrtr == 0 || qrtr->Glink == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    deadlineUs = UkeGlinkNowUs(qrtr->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);
    for (;;) {
        (void)UkeQrtrPoll(qrtr);
        if (qrtr->RemoteByeSeen != 0U) {
            return UKE_QMI_ERR_REMOTE_BYE;
        }
        if (qrtr->WlfwFound != 0U) {
            return UKE_QMI_OK;
        }
        if (UkeGlinkNowUs(qrtr->Glink, fallbackUs) >= deadlineUs) {
            return UKE_QMI_ERR_SERVER_TIMEOUT;
        }
        UkeGlinkDelayStep(qrtr->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
}

/* =========================================================================
 * Layer 3: QMI TLV Codec & Pad 7 WLFW Encoders/Decoders (Spec 02 Sec 5)
 * ========================================================================= */

void UkeQmiTlvWriterInit(UKE_QMI_TLV_WRITER *w, UINT8 *buf, UINT32 cap)
{
    if (w == 0) {
        return;
    }
    w->Buf      = buf;
    w->Cap      = cap;
    w->Pos      = 0U;
    w->Overflow = 0U;
}

void UkeQmiTlvPutRaw(UKE_QMI_TLV_WRITER *w, UINT8 tag, const UINT8 *val, UINT16 len)
{
    UINT32 need;

    if (w == 0 || w->Buf == 0 || w->Overflow != 0U) {
        return;
    }
    need = UKE_QMI_TLV_HDR_SIZE + (UINT32)len;
    if (need > (w->Cap - w->Pos)) {
        w->Overflow = 1U;
        return;
    }
    w->Buf[w->Pos + 0U] = tag;
    UkeWrLe16(w->Buf + w->Pos + 1U, len);
    if (len > 0U && val != 0) {
        UkeQmiCopyMem(w->Buf + w->Pos + UKE_QMI_TLV_HDR_SIZE, val, (UINT32)len);
    }
    w->Pos += need;
}

void UkeQmiTlvPutU8(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT8 val)
{
    UkeQmiTlvPutRaw(w, tag, &val, 1U);
}

void UkeQmiTlvPutU16(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT16 val)
{
    UINT8 b[2];
    UkeWrLe16(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 2U);
}

void UkeQmiTlvPutU32(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT32 val)
{
    UINT8 b[4];
    UkeWrLe32(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 4U);
}

void UkeQmiTlvPutU64(UKE_QMI_TLV_WRITER *w, UINT8 tag, UINT64 val)
{
    UINT8 b[8];
    UkeWrLe64(b, val);
    UkeQmiTlvPutRaw(w, tag, b, 8U);
}

void UkeQmiTlvPutString(UKE_QMI_TLV_WRITER *w, UINT8 tag, const char *str, UINT32 maxLen)
{
    UINT32 len = UkeQmiStrLen(str, maxLen);
    if (len > 0xFFFFU) {
        len = 0xFFFFU;
    }
    UkeQmiTlvPutRaw(w, tag, (const UINT8 *)str, (UINT16)len);
}

void UkeQmiTlvIterInit(UKE_QMI_TLV_ITER *it, const UINT8 *buf, UINT32 len)
{
    if (it == 0) {
        return;
    }
    it->Buf = buf;
    it->Len = len;
    it->Pos = 0U;
}

int UkeQmiTlvIterNext(UKE_QMI_TLV_ITER *it, UKE_QMI_TLV_VIEW *outView)
{
    UINT8 tag;
    UINT16 len;

    if (it == 0 || outView == 0 || it->Buf == 0) {
        return 0;
    }
    if ((it->Len - it->Pos) < UKE_QMI_TLV_HDR_SIZE) {
        return 0;
    }

    tag = it->Buf[it->Pos + 0U];
    len = UkeRdLe16(it->Buf + it->Pos + 1U);
    if ((UINT32)len > (it->Len - it->Pos - UKE_QMI_TLV_HDR_SIZE)) {
        it->Pos = it->Len;
        return 0;
    }

    outView->Tag   = tag;
    outView->Len   = len;
    outView->Value = it->Buf + it->Pos + UKE_QMI_TLV_HDR_SIZE;
    it->Pos += UKE_QMI_TLV_HDR_SIZE + (UINT32)len;
    return 1;
}

void UkeQmiDecodeRespResult(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_RESP_STATUS *outStatus)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outStatus == 0) {
        return;
    }
    UkeQmiZeroMem(outStatus, (UINT32)sizeof(*outStatus));
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        if (v.Tag == 0x02U && v.Len >= 4U) {
            outStatus->Found  = 1U;
            outStatus->Result = UkeRdLe16(v.Value + 0U);
            outStatus->Error  = UkeRdLe16(v.Value + 2U);
            return;
        }
    }
}

void UkeQmiGetDefaultWlanCfgQca6750(UKE_QMI_WLAN_CFG_PARAMS *outCfg)
{
    /* Exact target_ce_config_wlan_qca6750 from Pad 7 qca_cld3_qca6750.ko (.data+0x3498) */
    static const UKE_QMI_CE_TGT_PIPE_CFG kTgtCfg[UKE_QMI_QCA6750_CE_TGT_COUNT] = {
        { 0U, 2,  32U,  2048U, 0x0U }, /* CE0: Host->Target HTC_CTRL */
        { 1U, 1,  32U,  2048U, 0x0U }, /* CE1: Target->Host HTT_DATA */
        { 2U, 1,  32U,  3520U, 0x0U }, /* CE2: Target->Host HTC/WMI */
        { 3U, 2,  32U,  3520U, 0x0U }, /* CE3: Host->Target WMI */
        { 4U, 2, 256U,   256U, 0x8U }, /* CE4: Host->Target HTT (DIS_INTR) */
        { 5U, 1,   2U,  2048U, 0x0U }, /* CE5: Target->Host PKTLOG/IPA */
        { 6U, 3,  32U, 16384U, 0x0U }, /* CE6: Target autonomous */
        { 7U, 1,  32U,  2048U, 0x0U }, /* CE7: Target->Host WMI_WMAC/Diag */
        { 8U, 3,  32U, 16384U, 0x0U }  /* CE8: Target autonomous */
    };

    /* Exact target_service_to_ce_map_qca6750 from Pad 7 qca_cld3_qca6750.ko (.data+0x3fb4) */
    static const UKE_QMI_CE_SVC_PIPE_CFG kSvcCfg[UKE_QMI_QCA6750_CE_SVC_COUNT] = {
        { 0x0104U, 2, 3U },
        { 0x0104U, 1, 2U },
        { 0x0102U, 2, 3U },
        { 0x0102U, 1, 2U },
        { 0x0101U, 2, 3U },
        { 0x0101U, 1, 2U },
        { 0x0103U, 2, 3U },
        { 0x0103U, 1, 2U },
        { 0x0100U, 2, 3U },
        { 0x0100U, 1, 2U },
        { 0x0001U, 2, 0U },
        { 0x0001U, 1, 2U },
        { 0x0300U, 2, 4U },
        { 0x0300U, 1, 1U },
        { 0x0600U, 1, 5U },
        { 0x0107U, 1, 7U },
        { 0x0000U, 0, 0U }
    };

    /*
     * Exact 29 shadow_reg_v2 HP/TP addresses computed by Pad 7 qca_cld3_qca6750.ko:
     * hal_construct_srng_shadow_regs (hw_srng_table_6750) +
     * ce_prepare_shadow_register_v2_cfg_srng (host_ce_config_wlan_qca6750).
     */
    static const UINT32 kShadowV2[UKE_QMI_QCA6750_SHADOW_V2_COUNT] = {
        0x00A3B02CU, 0x00A3B034U, 0x00A3B03CU, 0x00A3B044U, /* REO_DST[0..3] TP */
        0x00A3B05CU,                                        /* REO_EXCEPTION TP */
        0x00A3B018U,                                        /* REO_REINJECT HP */
        0x00A3B010U,                                        /* REO_CMD HP */
        0x00A3B074U,                                        /* REO_STATUS TP */
        0x00A46000U, 0x00A46008U, 0x00A46010U,              /* TCL_DATA[0..2] HP */
        0x00A46018U,                                        /* TCL_CMD_CREDIT HP */
        0x00A46034U,                                        /* TCL_STATUS TP */
        0x00A370B0U,                                        /* WBM_IDLE_LINK HP */
        0x00A37018U,                                        /* SW2WBM_RELEASE HP */
        0x00A370C4U, 0x00A370CCU, 0x00A370D4U, 0x00A370DCU, 0x00A370E4U, /* WBM2SW[0..4] TP */
        0x01B80400U,                                        /* CE0 SRC HP */
        0x01B83400U, 0x01B8340CU,                           /* CE1 DST HP + DST_STATUS TP */
        0x01B85400U, 0x01B8540CU,                           /* CE2 DST HP + DST_STATUS TP */
        0x01B86400U,                                        /* CE3 SRC HP */
        0x01B88400U,                                        /* CE4 SRC HP */
        0x01B8F400U, 0x01B8F40CU                            /* CE7 DST HP + DST_STATUS TP */
    };
    static const char kHostVer[] = "uke_wpss_f2b";
    UINT32 i;

    if (outCfg == 0) {
        return;
    }
    UkeQmiZeroMem(outCfg, (UINT32)sizeof(*outCfg));
    for (i = 0U; i < 16U && kHostVer[i] != '\0'; ++i) {
        outCfg->HostVersion[i] = kHostVer[i];
    }

    outCfg->TgtCfgCount = UKE_QMI_QCA6750_CE_TGT_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_CE_TGT_COUNT; ++i) {
        outCfg->TgtCfg[i] = kTgtCfg[i];
    }

    outCfg->SvcCfgCount = UKE_QMI_QCA6750_CE_SVC_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_CE_SVC_COUNT; ++i) {
        outCfg->SvcCfg[i] = kSvcCfg[i];
    }

    outCfg->ShadowRegV2Count = UKE_QMI_QCA6750_SHADOW_V2_COUNT;
    for (i = 0U; i < UKE_QMI_QCA6750_SHADOW_V2_COUNT; ++i) {
        outCfg->ShadowRegV2[i] = kShadowV2[i];
    }
}

UINT32 UkeQmiEncodeIndRegisterReq(UINT8 *outTlv, UINT32 outCap, UINT32 *outLen)
{
    UKE_QMI_TLV_WRITER w;

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5A (exact WCN6750 TLVs; TLV 0x13 msa_ready omitted for 0x6750!) */
    UkeQmiTlvPutU8(&w, 0x10U, 1U);  /* fw_ready_enable */
    UkeQmiTlvPutU8(&w, 0x14U, 1U);  /* pin_connect_result_enable */
    UkeQmiTlvPutU32(&w, 0x15U, UKE_QMI_WLFW_CLIENT_ID_LENK); /* client_id "LENK" */
    UkeQmiTlvPutU8(&w, 0x18U, 1U);  /* fw_init_done_enable */
    UkeQmiTlvPutU8(&w, 0x1BU, 1U);  /* qdss_trace_req_mem_enable */
    UkeQmiTlvPutU8(&w, 0x1CU, 1U);  /* qdss_trace_save_enable */
    UkeQmiTlvPutU8(&w, 0x1DU, 1U);  /* qdss_trace_free_enable */
    UkeQmiTlvPutU8(&w, 0x1EU, 1U);  /* respond_get_info_enable */
    UkeQmiTlvPutU8(&w, 0x1FU, 1U);  /* m3_dump_upload_req_enable */
    UkeQmiTlvPutU8(&w, 0x23U, 1U);  /* m3_dump_upload_segments_req_enable */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeHostCapReq(
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;
    UINT8 ddrRanges[48]; /* STATIC_ARR[3] of {u64 start, u64 size} */

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiZeroMem(ddrRanges, (UINT32)sizeof(ddrRanges));
    UkeWrLe64(ddrRanges + 0U,  iovaStart);
    UkeWrLe64(ddrRanges + 8U,  iovaSize);
    UkeWrLe64(ddrRanges + 16U, msaStart);
    UkeWrLe64(ddrRanges + 24U, msaSize);
    /* [2] = { 0, 0 } */

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5B (WCN6750 skips 0x2D/0x2E and sends IOVA+MSA via TLV 0x1F) */
    UkeQmiTlvPutU32(&w, 0x10U, 1U);                         /* num_clients = 1 */
    UkeQmiTlvPutU8(&w, 0x14U, 1U);                          /* ddr_range_support = 1 */
    UkeQmiTlvPutU8(&w, 0x1AU, 0U);                          /* cal_done = 0 */
    UkeQmiTlvPutRaw(&w, 0x1FU, ddrRanges, 48U);             /* host_ddr_range[3] */
    UkeQmiTlvPutU32(&w, 0x20U, UKE_QMI_HOST_BUILD_PRIMARY); /* host_build_type = 2 */
    UkeQmiTlvPutU32(&w, 0x2CU, 8U);                         /* ddr_type = 8 (LPDDR5, /memory/ddr_device_type on SM7675 uke) */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeBdfDownloadChunk(
    UINT32 boardId,
    UINT32 totalSize,
    UINT32 segId,
    const UINT8 *chunkData,
    UINT16 chunkLen,
    UINT8 isEnd,
    UINT8 bdfType,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;
    UINT32 dataTlvNeed;

    if (outTlv == 0 || outLen == 0 || chunkData == 0 || chunkLen == 0U || chunkLen > UKE_QMI_BDF_MAX_CHUNK) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    /* Spec 02 Sec 5.5F (exact WLFW_BDF_DOWNLOAD TLVs from icnss_wlfw_bdf_dnld_send_sync) */
    UkeQmiTlvPutU8(&w, 0x01U, 1U);          /* valid = 1 (mandatory) */
    UkeQmiTlvPutU32(&w, 0x10U, boardId);    /* file_id = board_id */
    UkeQmiTlvPutU32(&w, 0x11U, totalSize);  /* total_size */
    UkeQmiTlvPutU32(&w, 0x12U, segId);      /* seg_id */

    /* TLV 0x13: QMI_DATA_LEN (u16 data_len, esz=2!) + raw data[data_len] */
    dataTlvNeed = UKE_QMI_TLV_HDR_SIZE + 2U + (UINT32)chunkLen;
    if (w.Overflow == 0U && dataTlvNeed <= (w.Cap - w.Pos)) {
        w.Buf[w.Pos + 0U] = 0x13U;
        UkeWrLe16(w.Buf + w.Pos + 1U, (UINT16)(2U + chunkLen));
        UkeWrLe16(w.Buf + w.Pos + 3U, chunkLen);
        UkeQmiCopyMem(w.Buf + w.Pos + 5U, chunkData, (UINT32)chunkLen);
        w.Pos += dataTlvNeed;
    } else {
        w.Overflow = 1U;
    }

    UkeQmiTlvPutU8(&w, 0x14U, isEnd);       /* end (0 or 1) */
    UkeQmiTlvPutU8(&w, 0x15U, bdfType);     /* bdf_type (4=REGDB, 1=ELF) */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeWlanCfgReq(
    const UKE_QMI_WLAN_CFG_PARAMS *cfg,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;
    UINT32 i;

    if (cfg == 0 || outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (cfg->TgtCfgCount > UKE_QMI_WLAN_CFG_MAX_CE_TGT ||
        cfg->SvcCfgCount > UKE_QMI_WLAN_CFG_MAX_CE_SVC ||
        cfg->ShadowRegV2Count > UKE_QMI_WLAN_CFG_MAX_SHADOW_V2) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);

    /* TLV 0x10: host_version (QMI_STRING, <= 16 bytes, no NUL) */
    if (cfg->HostVersion[0] != '\0') {
        UkeQmiTlvPutString(&w, 0x10U, cfg->HostVersion, 16U);
    }

    /* TLV 0x11: u8 count + count * 20B wlfw_ce_tgt_pipe_cfg_s */
    if (cfg->TgtCfgCount > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->TgtCfgCount * 20U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x11U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->TgtCfgCount;
            p += 4U;
            for (i = 0U; i < cfg->TgtCfgCount; ++i) {
                UkeWrLe32(p + 0U,  cfg->TgtCfg[i].PipeNum);
                UkeWrLe32(p + 4U,  (UINT32)cfg->TgtCfg[i].PipeDir);
                UkeWrLe32(p + 8U,  cfg->TgtCfg[i].Nentries);
                UkeWrLe32(p + 12U, cfg->TgtCfg[i].NbytesMax);
                UkeWrLe32(p + 16U, cfg->TgtCfg[i].Flags);
                p += 20U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    /* TLV 0x12: u8 count + count * 12B wlfw_ce_svc_pipe_cfg_s */
    if (cfg->SvcCfgCount > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->SvcCfgCount * 12U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x12U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->SvcCfgCount;
            p += 4U;
            for (i = 0U; i < cfg->SvcCfgCount; ++i) {
                UkeWrLe32(p + 0U, cfg->SvcCfg[i].ServiceId);
                UkeWrLe32(p + 4U, (UINT32)cfg->SvcCfg[i].PipeDir);
                UkeWrLe32(p + 8U, cfg->SvcCfg[i].PipeNum);
                p += 12U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    /* TLV 0x14: u8 count + count * 4B wlfw_shadow_reg_v2_cfg_s (WCN6750 0x6750 branch) */
    if (cfg->ShadowRegV2Count > 0U) {
        UINT16 valLen = (UINT16)(1U + (cfg->ShadowRegV2Count * 4U));
        UINT32 need   = UKE_QMI_TLV_HDR_SIZE + (UINT32)valLen;
        if (w.Overflow == 0U && need <= (w.Cap - w.Pos)) {
            UINT8 *p = w.Buf + w.Pos;
            p[0] = 0x14U;
            UkeWrLe16(p + 1U, valLen);
            p[3] = (UINT8)cfg->ShadowRegV2Count;
            p += 4U;
            for (i = 0U; i < cfg->ShadowRegV2Count; ++i) {
                UkeWrLe32(p, cfg->ShadowRegV2[i]);
                p += 4U;
            }
            w.Pos += need;
        } else {
            w.Overflow = 1U;
        }
    }

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

UINT32 UkeQmiEncodeWlanModeReq(
    UINT32 mode,
    UINT8 hwDebug,
    UINT8 *outTlv,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UKE_QMI_TLV_WRITER w;

    if (outTlv == 0 || outLen == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    UkeQmiTlvWriterInit(&w, outTlv, outCap);
    UkeQmiTlvPutU32(&w, 0x01U, mode);   /* mandatory mode: 0=MISSION, 4=OFF */
    UkeQmiTlvPutU8(&w, 0x10U, hwDebug); /* optional hw_debug */

    if (w.Overflow != 0U) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }
    *outLen = w.Pos;
    return UKE_QMI_OK;
}

void UkeQmiDecodeCapResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_CAP_INFO *outCap)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outCap == 0) {
        return;
    }
    UkeQmiZeroMem(outCap, (UINT32)sizeof(*outCap));
    /* Default board_id to 0xFF when TLV 0x11 is omitted (matches stock QCA6750/SM7675 icnss2) */
    outCap->BoardId = 0xFFU;
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        switch (v.Tag) {
        case 0x10U: /* wlfw_rf_chip_info_s (8B) */
            if (v.Len >= 8U) {
                outCap->ChipId     = UkeRdLe32(v.Value + 0U);
                outCap->ChipFamily = UkeRdLe32(v.Value + 4U);
            }
            break;
        case 0x11U: /* wlfw_rf_board_info_s (4B) */
            if (v.Len >= 4U) {
                outCap->BoardId = UkeRdLe32(v.Value);
            }
            break;
        case 0x12U: /* wlfw_soc_info_s (4B) */
            if (v.Len >= 4U) {
                outCap->SocId = UkeRdLe32(v.Value);
            }
            break;
        case 0x13U: /* wlfw_fw_version_info_s: u32 fw_version + u8 ts_len + char[] */
            if (v.Len >= 4U) {
                outCap->FwVersion = UkeRdLe32(v.Value);
                if (v.Len >= 5U) {
                    UINT32 tsLen = (UINT32)v.Value[4];
                    UINT32 maxAvail = (UINT32)v.Len - 5U;
                    if (tsLen > maxAvail) {
                        tsLen = maxAvail;
                    }
                    if (tsLen >= (UINT32)sizeof(outCap->FwBuildTimestamp)) {
                        tsLen = (UINT32)sizeof(outCap->FwBuildTimestamp) - 1U;
                    }
                    UkeQmiCopyMem(outCap->FwBuildTimestamp, v.Value + 5U, tsLen);
                    outCap->FwBuildTimestamp[tsLen] = '\0';
                }
            }
            break;
        case 0x14U: { /* fw_build_id ASCII string */
            UINT32 n = (UINT32)v.Len;
            if (n >= (UINT32)sizeof(outCap->FwBuildId)) {
                n = (UINT32)sizeof(outCap->FwBuildId) - 1U;
            }
            UkeQmiCopyMem(outCap->FwBuildId, v.Value, n);
            outCap->FwBuildId[n] = '\0';
            break;
        }
        case 0x15U:
            if (v.Len >= 1U) {
                outCap->NumMacs = v.Value[0];
            }
            break;
        case 0x16U: /* cpr_info.voltage (mV), verified in icnss2.ko:0xeeb8..0xeed0 */
            if (v.Len >= 4U) {
                outCap->CprVoltageMv = UkeRdLe32(v.Value);
            }
            break;
        case 0x1AU:
            if (v.Len >= 8U) {
                outCap->FwCaps = UkeRdLe64(v.Value);
            }
            break;
        case 0x1EU:
            if (v.Len >= 4U) {
                outCap->BdfSupport = UkeRdLe32(v.Value);
            }
            break;
        case 0x1FU:
            if (v.Len >= 2U) {
                outCap->RegdbSupport = UkeRdLe16(v.Value);
            }
            break;
        default:
            break;
        }
    }
}

void UkeQmiDecodeDeviceInfoResp(const UINT8 *tlvBuf, UINT32 tlvLen, UKE_QMI_DEVICE_INFO *outDev)
{
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (outDev == 0) {
        return;
    }
    UkeQmiZeroMem(outDev, (UINT32)sizeof(*outDev));
    UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);

    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        switch (v.Tag) {
        case 0x10U:
            if (v.Len >= 8U) {
                outDev->BarAddr = UkeRdLe64(v.Value);
            }
            break;
        case 0x11U:
            if (v.Len >= 4U) {
                outDev->BarSize = UkeRdLe32(v.Value);
            }
            break;
        case 0x12U:
            if (v.Len >= 8U) {
                outDev->MhiStateInfoAddr = UkeRdLe64(v.Value);
            }
            break;
        case 0x13U:
            if (v.Len >= 4U) {
                outDev->MhiStateInfoSize = UkeRdLe32(v.Value);
            }
            break;
        default:
            break;
        }
    }
}

/* =========================================================================
 * QMI WLFW Session Engine & Step-by-Step + Orchestrated APIs
 * ========================================================================= */

static UINT32 UkeQmiFail(UKE_QMI_CTX *qmi, UINT32 step, UINT32 err)
{
    if (qmi != 0) {
        qmi->Diag.LastStep  = step;
        qmi->Diag.LastError = err;
    }
    return err;
}

static void UkeQmiOnQrtrData(
    void *callbackCtx,
    const UKE_QRTR_HDR *hdr,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UKE_QMI_CTX *qmi = (UKE_QMI_CTX *)callbackCtx;
    UINT8 qmiType;
    UINT16 txnId;
    UINT16 msgId;
    UINT16 msgLen;
    const UINT8 *tlvBuf;
    UINT32 tlvLen;

    (void)hdr;
    if (qmi == 0 || payload == 0 || payloadLen < UKE_QMI_HDR_SIZE) {
        return;
    }

    qmiType = payload[0];
    txnId   = UkeRdLe16(payload + 1U);
    msgId   = UkeRdLe16(payload + 3U);
    msgLen  = UkeRdLe16(payload + 5U);
    if ((UKE_QMI_HDR_SIZE + (UINT32)msgLen) > payloadLen) {
        return;
    }
    tlvBuf = payload + UKE_QMI_HDR_SIZE;
    tlvLen = (UINT32)msgLen;

    if (qmiType == UKE_QMI_TYPE_INDICATION) {
        switch (msgId) {
        case UKE_QMI_WLFW_FW_INIT_DONE_IND: {
            UKE_QMI_TLV_ITER it;
            UKE_QMI_TLV_VIEW v;
            qmi->Diag.FwInitDoneReceived = 1U;
            UkeQmiTlvIterInit(&it, tlvBuf, tlvLen);
            while (UkeQmiTlvIterNext(&it, &v) != 0) {
                if (v.Tag == 0x10U && v.Len >= 4U) {
                    qmi->Diag.HangEventOffset = UkeRdLe32(v.Value);
                } else if (v.Tag == 0x11U && v.Len >= 2U) {
                    qmi->Diag.HangEventLength = UkeRdLe16(v.Value);
                }
            }
            break;
        }
        case UKE_QMI_WLFW_FW_READY_IND:
            qmi->Diag.FwReadyReceived = 1U;
            break;
        case UKE_QMI_WLFW_CAL_DONE_IND:
            qmi->Diag.CalDoneReceived = 1U;
            break;
        case UKE_QMI_WLFW_PIN_CONNECT_IND:
            qmi->Diag.PinConnectIndReceived = 1U;
            break;
        default:
            break;
        }
        return;
    }

    if (qmiType == UKE_QMI_TYPE_RESPONSE &&
        msgId == qmi->PendingMsgId &&
        txnId == qmi->PendingTxnId) {
        UINT32 copyLen = (tlvLen > (UINT32)sizeof(qmi->QmiRespBuf))
            ? (UINT32)sizeof(qmi->QmiRespBuf)
            : tlvLen;
        if (copyLen > 0U) {
            UkeQmiCopyMem(qmi->QmiRespBuf, tlvBuf, copyLen);
        }
        qmi->RespLen      = copyLen;
        qmi->RespReceived = 1U;
    }
}

static UINT32 UkeQmiTransactSync(
    UKE_QMI_CTX *qmi,
    UINT16 msgId,
    UINT32 tlvLen,
    UKE_QMI_RESP_STATUS *outStatus
)
{
    UINT16 txnId;
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs;
    UINT32 err;
    UKE_QMI_RESP_STATUS st;

    if (qmi == 0 || qmi->Qrtr.WlfwFound == 0U) {
        return UKE_QMI_ERR_SERVER_TIMEOUT;
    }
    if ((UKE_QMI_HDR_SIZE + tlvLen) > (UINT32)sizeof(qmi->QmiTxBuf)) {
        return UKE_QMI_ERR_TLV_OVERFLOW;
    }

    txnId = qmi->NextTxnId++;
    if (txnId == 0U) {
        txnId = qmi->NextTxnId++;
    }

    qmi->QmiTxBuf[0] = UKE_QMI_TYPE_REQUEST;
    UkeWrLe16(qmi->QmiTxBuf + 1U, txnId);
    UkeWrLe16(qmi->QmiTxBuf + 3U, msgId);
    UkeWrLe16(qmi->QmiTxBuf + 5U, (UINT16)tlvLen);

    qmi->PendingTxnId   = txnId;
    qmi->PendingMsgId   = msgId;
    qmi->RespReceived   = 0U;
    qmi->RespLen        = 0U;
    qmi->Diag.LastMsgId = msgId;
    qmi->Diag.LastTxnId = txnId;

    effMs = (qmi->TimeoutMs == 0U) ? UKE_QMI_DEFAULT_TIMEOUT_MS : qmi->TimeoutMs;
    err = UkeQrtrSendData(
        &qmi->Qrtr,
        qmi->Qrtr.WlfwNode,
        qmi->Qrtr.WlfwPort,
        qmi->QmiTxBuf,
        UKE_QMI_HDR_SIZE + tlvLen,
        effMs
    );
    if (err != UKE_QMI_OK) {
        return err;
    }

    deadlineUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);
    for (;;) {
        (void)UkeQrtrPoll(&qmi->Qrtr);
        if (qmi->Qrtr.RemoteByeSeen != 0U) {
            return UKE_QMI_ERR_REMOTE_BYE;
        }
        if (qmi->RespReceived != 0U) {
            break;
        }
        if (UkeGlinkNowUs(&qmi->Glink, fallbackUs) >= deadlineUs) {
            return UKE_QMI_ERR_RESP_TIMEOUT;
        }
        UkeGlinkDelayStep(&qmi->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }

    UkeQmiDecodeRespResult(qmi->QmiRespBuf, qmi->RespLen, &st);
    qmi->Diag.LastQmiResult = st.Result;
    qmi->Diag.LastQmiError  = st.Error;
    if (outStatus != 0) {
        *outStatus = st;
    }
    if (st.Found == 0U || st.Result != 0U) {
        return UKE_QMI_ERR_QMI_RESULT_FAIL;
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiInit(
    UKE_QMI_CTX *qmi,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_GLINK_OPS *ops
)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    UkeQmiZeroMem(qmi, (UINT32)sizeof(*qmi));
    qmi->TimeoutMs = UKE_QMI_DEFAULT_TIMEOUT_MS;
    qmi->NextTxnId = 1U;

    err = UkeGlinkInit(
        &qmi->Glink,
        smemBase,
        smemSize,
        tcsrLockBase,
        tcsrLockSize,
        ipccBase,
        ipccSize,
        ops,
        0,
        0
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 1U, err);
    }

    UkeQrtrInit(&qmi->Qrtr, &qmi->Glink, UkeQmiOnQrtrData, qmi);
    return UKE_QMI_OK;
}

UINT32 UkeQmiOpenAndDiscover(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT32 effMs;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;

    err = UkeGlinkOpenIpcrtr(&qmi->Glink, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 2U, err);
    }

    err = UkeQrtrSendHello(&qmi->Qrtr, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 3U, err);
    }

    err = UkeQrtrWaitForWlfw(&qmi->Qrtr, effMs);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 4U, err);
    }

    return UKE_QMI_OK;
}

UINT32 UkeQmiSendIndRegister(UKE_QMI_CTX *qmi)
{
    UINT32 tlvLen = 0U;
    UINT32 err;
    UKE_QMI_TLV_ITER it;
    UKE_QMI_TLV_VIEW v;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeIndRegisterReq(
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 10U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_IND_REGISTER, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 11U, err);
    }

    UkeQmiTlvIterInit(&it, qmi->QmiRespBuf, qmi->RespLen);
    while (UkeQmiTlvIterNext(&it, &v) != 0) {
        if (v.Tag == 0x10U && v.Len >= 8U) {
            qmi->Diag.IndRegFwStatus = UkeRdLe64(v.Value);
        }
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendHostCap(
    UKE_QMI_CTX *qmi,
    UINT64 iovaStart,
    UINT64 iovaSize,
    UINT64 msaStart,
    UINT64 msaSize
)
{
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeHostCapReq(
        (iovaStart != 0ULL) ? iovaStart : UKE_QMI_DEFAULT_IOVA_START,
        (iovaSize != 0ULL)  ? iovaSize  : UKE_QMI_DEFAULT_IOVA_SIZE,
        (msaStart != 0ULL)  ? msaStart  : UKE_QMI_DEFAULT_MSA_START,
        (msaSize != 0ULL)   ? msaSize   : UKE_QMI_DEFAULT_MSA_SIZE,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 12U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_HOST_CAP, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 13U, err);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendCap(UKE_QMI_CTX *qmi, UKE_QMI_CAP_INFO *outCap)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_CAP, 0U, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 14U, err);
    }

    UkeQmiDecodeCapResp(qmi->QmiRespBuf, qmi->RespLen, &qmi->CapInfo);
    if (outCap != 0) {
        *outCap = qmi->CapInfo;
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendDeviceInfo(UKE_QMI_CTX *qmi, UKE_QMI_DEVICE_INFO *outDev)
{
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_DEVICE_INFO, 0U, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 15U, err);
    }

    UkeQmiDecodeDeviceInfoResp(qmi->QmiRespBuf, qmi->RespLen, &qmi->DeviceInfo);
    if (outDev != 0) {
        *outDev = qmi->DeviceInfo;
    }

    /* icnss2.ko:0xe188 enforces bar_size >= 0x200000 (2 MiB) */
    if (qmi->DeviceInfo.BarAddr == 0ULL || qmi->DeviceInfo.BarSize < UKE_QMI_MIN_BAR_SIZE) {
        return UkeQmiFail(qmi, 16U, UKE_QMI_ERR_BAD_BAR_SIZE);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendBdfDownload(
    UKE_QMI_CTX *qmi,
    UINT8 bdfType,
    UINT32 boardId,
    const UINT8 *data,
    UINT32 dataSize,
    UINT32 *outChunksSent
)
{
    UINT32 offset = 0U;
    UINT32 segId  = 0U;

    if (outChunksSent != 0) {
        *outChunksSent = 0U;
    }
    if (qmi == 0 || data == 0 || dataSize == 0U) {
        return UkeQmiFail(qmi, 17U, UKE_QMI_ERR_INVALID_PARAM);
    }

    while (offset < dataSize) {
        UINT32 remain   = dataSize - offset;
        UINT16 chunkLen = (remain > UKE_QMI_BDF_MAX_CHUNK) ? (UINT16)UKE_QMI_BDF_MAX_CHUNK : (UINT16)remain;
        UINT8  isEnd    = (remain <= UKE_QMI_BDF_MAX_CHUNK) ? 1U : 0U;
        UINT32 tlvLen   = 0U;
        UINT32 err;

        err = UkeQmiEncodeBdfDownloadChunk(
            boardId,
            dataSize,
            segId,
            data + offset,
            chunkLen,
            isEnd,
            bdfType,
            qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
            (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
            &tlvLen
        );
        if (err != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 18U, err);
        }

        err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_BDF_DOWNLOAD, tlvLen, 0);
        if (err != UKE_QMI_OK) {
            return UkeQmiFail(qmi, 19U, err);
        }

        offset += (UINT32)chunkLen;
        segId++;
        if (outChunksSent != 0) {
            *outChunksSent = segId;
        }
    }

    return UKE_QMI_OK;
}

static UINT32 UkeQmiWaitFwInitDone(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT32 effMs;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;
    deadlineUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);

    for (;;) {
        (void)UkeQrtrPoll(&qmi->Qrtr);
        if (qmi->Qrtr.RemoteByeSeen != 0U) {
            return UkeQmiFail(qmi, 20U, UKE_QMI_ERR_REMOTE_BYE);
        }
        if (qmi->Diag.FwInitDoneReceived != 0U || qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }
        if (UkeGlinkNowUs(&qmi->Glink, fallbackUs) >= deadlineUs) {
            return UkeQmiFail(qmi, 21U, UKE_QMI_ERR_FW_READY_TIMEOUT);
        }
        UkeGlinkDelayStep(&qmi->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
}

UINT32 UkeQmiRunColdBootCal(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT64 calDoneUs = 0ULL;
    UINT32 effMs;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_CALIBRATION, 0U);
    if (err != UKE_QMI_OK) {
        return err;
    }

    effMs = (timeoutMs == 0U) ? UKE_QMI_COLD_CAL_TIMEOUT_MS : timeoutMs;
    deadlineUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);

    for (;;) {
        UINT64 nowUs;

        (void)UkeQrtrPoll(&qmi->Qrtr);
        if (qmi->Qrtr.RemoteByeSeen != 0U) {
            return UkeQmiFail(qmi, 26U, UKE_QMI_ERR_REMOTE_BYE);
        }
        if (qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }

        nowUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);
        if (qmi->Diag.CalDoneReceived != 0U) {
            if (calDoneUs == 0ULL) {
                calDoneUs = nowUs;
            } else if ((nowUs - calDoneUs) >= ((UINT64)UKE_QMI_CAL_READY_GRACE_MS * 1000ULL)) {
                return UKE_QMI_OK;
            }
        }

        if (nowUs >= deadlineUs) {
            return UkeQmiFail(qmi, 27U, UKE_QMI_ERR_COLD_CAL_TIMEOUT);
        }

        UkeGlinkDelayStep(&qmi->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
}

UINT32 UkeQmiWaitFwReady(UKE_QMI_CTX *qmi, UINT32 timeoutMs)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs;
    UINT64 initDoneUs = 0ULL;
    UINT32 effMs;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    effMs = (timeoutMs == 0U) ? qmi->TimeoutMs : timeoutMs;
    deadlineUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs) + ((UINT64)effMs * 1000ULL);

    for (;;) {
        UINT64 nowUs;

        (void)UkeQrtrPoll(&qmi->Qrtr);
        if (qmi->Qrtr.RemoteByeSeen != 0U) {
            return UkeQmiFail(qmi, 20U, UKE_QMI_ERR_REMOTE_BYE);
        }

        if (qmi->Diag.FwInitDoneReceived != 0U && qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }

        nowUs = UkeGlinkNowUs(&qmi->Glink, fallbackUs);

        /*
         * Per icnss2.ko @ 0x7504 (Spec 02 Sec 5.4): on WCN6750 cold boot, FW_INIT_DONE_IND
         * itself triggers fw_ready when FW_READY_IND is not separately emitted; allow a
         * 500 ms grace window for FW_READY_IND then succeed cleanly.
         */
        if (qmi->Diag.FwInitDoneReceived != 0U) {
            if (initDoneUs == 0ULL) {
                initDoneUs = nowUs;
            } else if ((nowUs - initDoneUs) >= ((UINT64)UKE_QMI_FW_READY_GRACE_MS * 1000ULL)) {
                return UKE_QMI_OK;
            }
        }
        if (qmi->Diag.FwReadyReceived != 0U) {
            return UKE_QMI_OK;
        }

        if (nowUs >= deadlineUs) {
            return UkeQmiFail(qmi, 21U, UKE_QMI_ERR_FW_READY_TIMEOUT);
        }

        UkeGlinkDelayStep(&qmi->Glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
    }
}

UINT32 UkeQmiSendWlanCfg(UKE_QMI_CTX *qmi, const UKE_QMI_WLAN_CFG_PARAMS *cfgOrNull)
{
    UKE_QMI_WLAN_CFG_PARAMS defaultCfg;
    const UKE_QMI_WLAN_CFG_PARAMS *cfg;
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    if (cfgOrNull != 0) {
        cfg = cfgOrNull;
    } else {
        UkeQmiGetDefaultWlanCfgQca6750(&defaultCfg);
        cfg = &defaultCfg;
    }

    err = UkeQmiEncodeWlanCfgReq(
        cfg,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 22U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_WLAN_CFG, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 23U, err);
    }
    return UKE_QMI_OK;
}

UINT32 UkeQmiSendWlanMode(UKE_QMI_CTX *qmi, UINT32 mode, UINT8 hwDebug)
{
    UINT32 tlvLen = 0U;
    UINT32 err;

    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }

    err = UkeQmiEncodeWlanModeReq(
        mode,
        hwDebug,
        qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
        (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE,
        &tlvLen
    );
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 24U, err);
    }

    err = UkeQmiTransactSync(qmi, UKE_QMI_WLFW_WLAN_MODE, tlvLen, 0);
    if (err != UKE_QMI_OK) {
        return UkeQmiFail(qmi, 25U, err);
    }

    qmi->Diag.MissionModeActive = (mode == UKE_QMI_WLAN_MODE_MISSION) ? 1U : 0U;
    return UKE_QMI_OK;
}

UINT32 UkeQmiRunMissionBringup(
    UKE_QMI_CTX *qmi,
    const UKE_QMI_MISSION_PARAMS *params,
    const UKE_QMI_MISSION_HOOKS *hooks
)
{
    UINT32 err;

    if (qmi == 0 || params == 0) {
        return UkeQmiFail(qmi, 30U, UKE_QMI_ERR_INVALID_PARAM);
    }

    /* 0. GLINK "IPCRTR" + QRTR HELLO + NEW_SERVER(0x45, 0x0301) */
    err = UkeQmiOpenAndDiscover(qmi, qmi->TimeoutMs);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 1. WLFW_IND_REGISTER (0x0020) */
    err = UkeQmiSendIndRegister(qmi);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 2. WLFW_HOST_CAP (0x0034) with TLV 0x1F host_ddr_range[0..1] */
    err = UkeQmiSendHostCap(
        qmi,
        params->HostIovaStart,
        params->HostIovaSize,
        params->MsaStart,
        params->MsaSize
    );
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* 3. WLFW_CAP (0x0024) -> cpr_info.voltage, board_id, chip_id */
    err = UkeQmiSendCap(qmi, 0);
    if (err != UKE_QMI_OK) {
        return err;
    }
    if (hooks != 0 && hooks->OnCapReceived != 0) {
        if (hooks->OnCapReceived(hooks->HookCtx, &qmi->CapInfo) != 0U) {
            return UkeQmiFail(qmi, 31U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 4. WLFW_DEVICE_INFO (0x004C) -> bar_addr, bar_size */
    err = UkeQmiSendDeviceInfo(qmi, 0);
    if (err != UKE_QMI_OK) {
        return err;
    }
    if (hooks != 0 && hooks->OnDeviceInfo != 0) {
        if (hooks->OnDeviceInfo(hooks->HookCtx, &qmi->DeviceInfo) != 0U) {
            return UkeQmiFail(qmi, 32U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 5a. WLFW_BDF_DOWNLOAD (0x0025): bdf_type=4 (REGDB) regdb_xiaomi.bin */
    if (params->RegdbData != 0 && params->RegdbSize > 0U) {
        err = UkeQmiSendBdfDownload(
            qmi,
            UKE_QMI_BDF_TYPE_REGDB,
            qmi->CapInfo.BoardId,
            params->RegdbData,
            params->RegdbSize,
            &qmi->Diag.RegdbChunksSent
        );
        if (err != UKE_QMI_OK) {
            return err;
        }
    }

    /* 5b. WLFW_BDF_DOWNLOAD (0x0025): bdf_type=1 (ELF) bd_o82.elf */
    if (params->BdfData != 0 && params->BdfSize > 0U) {
        err = UkeQmiSendBdfDownload(
            qmi,
            UKE_QMI_BDF_TYPE_ELF,
            qmi->CapInfo.BoardId,
            params->BdfData,
            params->BdfSize,
            &qmi->Diag.BdfChunksSent
        );
        if (err != UKE_QMI_OK) {
            return err;
        }
    }

    /* 6. Await WLFW_FW_INIT_DONE_IND (0x0038) */
    err = UkeQmiWaitFwInitDone(qmi, (qmi->TimeoutMs > 10000U) ? qmi->TimeoutMs : 10000U);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /*
     * 7. WCN6750 Cold-Boot RF Calibration (icnss_driver_event_work @ 0x74f8..0x7534):
     *    After FW_INIT_DONE (0x0038), send WLFW_WLAN_MODE(7 = CALIBRATION) and await
     *    WLFW_CAL_DONE_IND (0x003E) + WLFW_FW_READY_IND (0x0021) (~6.5s on Pad 7).
     */
    if (qmi->Diag.FwReadyReceived == 0U) {
        if (params->SkipColdBootCal == 0U) {
            err = UkeQmiRunColdBootCal(qmi, UKE_QMI_COLD_CAL_TIMEOUT_MS);
        } else {
            err = UkeQmiWaitFwReady(qmi, (qmi->TimeoutMs > 10000U) ? qmi->TimeoutMs : 10000U);
        }
        if (err != UKE_QMI_OK) {
            return err;
        }
    }
    if (hooks != 0 && hooks->OnFwReady != 0) {
        if (hooks->OnFwReady(hooks->HookCtx, &qmi->CapInfo, &qmi->DeviceInfo) != 0U) {
            return UkeQmiFail(qmi, 33U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 8. WLFW_WLAN_CFG (0x0023): CE pipes + svc map + shadow_reg_v2 */
    err = UkeQmiSendWlanCfg(qmi, params->WlanCfgOverride);
    if (err != UKE_QMI_OK) {
        return err;
    }

    /* Allow driver to configure CE0..CE3 SRNG & MSI1 right before MISSION */
    if (hooks != 0 && hooks->OnPreMissionMode != 0) {
        if (hooks->OnPreMissionMode(hooks->HookCtx, &qmi->DeviceInfo) != 0U) {
            return UkeQmiFail(qmi, 34U, UKE_QMI_ERR_HOOK_FAILED);
        }
    }

    /* 9. WLFW_WLAN_MODE (0x0022): MISSION = 0 */
    err = UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_MISSION, params->HwDebug);
    if (err != UKE_QMI_OK) {
        return err;
    }

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /* Best-effort QMI_WLFW_INI_REQ_V01 (0x002F, enablefwlog=1) to capture Q6 logs on CE7/CE2 */
    {
        UKE_QMI_TLV_WRITER iniW;
        UkeQmiTlvWriterInit(
            &iniW,
            qmi->QmiTxBuf + UKE_QMI_HDR_SIZE,
            (UINT32)sizeof(qmi->QmiTxBuf) - UKE_QMI_HDR_SIZE
        );
        UkeQmiTlvPutU8(&iniW, 0x10U, 0U); /* enablefwlog = 0 (stock Android default, avoid RX ISR dbglog flood) */
        if (iniW.Overflow == 0U) {
            (void)UkeQmiTransactSync(qmi, 0x002FU, iniW.Pos, 0);
        }
    }
#endif

    qmi->Diag.LastError = UKE_QMI_OK;
    return UKE_QMI_OK;
}

UINT32 UkeQmiShutdownMission(UKE_QMI_CTX *qmi)
{
    if (qmi == 0) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (qmi->Qrtr.WlfwFound == 0U) {
        qmi->Diag.MissionModeActive = 0U;
        return UKE_QMI_OK;
    }
    return UkeQmiSendWlanMode(qmi, UKE_QMI_WLAN_MODE_OFF, 0U);
}
