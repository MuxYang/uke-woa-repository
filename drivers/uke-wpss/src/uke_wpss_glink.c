// SPDX-License-Identifier: MIT
#include "uke_wpss_qmi_internal.h"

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

UINT32 UkeGlinkTxWrite(
    UKE_GLINK_CTX *glink,
    const UINT8 *hdr,
    UINT32 hdrLen,
    const UINT8 *data,
    UINT32 dataLen
)
{
    UINT32 total;
    UINT32 alignedTotal;
    UINT32 head;
    UINT32 first;

    if (glink == 0 || glink->TxFifoSize == 0U) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    if (hdrLen > glink->TxFifoSize || dataLen > (glink->TxFifoSize - hdrLen)) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    total = hdrLen + dataLen;
    if (total == 0U || total > (0xFFFFFFFFU - 7U)) {
        return UKE_QMI_ERR_INVALID_PARAM;
    }
    alignedTotal = (total + 7U) & ~7U;
    if (alignedTotal > glink->TxFifoSize) {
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

    if (count == 0U) {
        return;
    }
    UkeQmiZeroMem(dst, count);
    if (glink->RxFifoSize == 0U) {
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
    pilOps.DelayUs    = glink->Ops.DelayUs;
    pilOps.GetTimeUs  = glink->Ops.GetTimeUs;
    pilOps.UserCtx    = glink->Ops.UserCtx;
    pilOps.ArbSession = glink->Ops.ArbSession;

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
        UINT8 hdr[8] = { 0 };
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
                UINT8 pair[8] = {0};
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

UKE_GLINK_REMOTE_INTENT *UkeGlinkAcquireRemoteIntent(UKE_GLINK_CTX *glink, UINT32 minSize)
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
                if (sent == 0U) {
                    intent->InUse = 0U;
                }
                return UKE_QMI_ERR_GLINK_TX_FULL;
            }
            UkeGlinkDelayStep(glink, UKE_QMI_POLL_STEP_US, &fallbackUs);
        }

        err = UkeGlinkTxWrite(glink, hdr, 16U, payload + sent, chunkSize);
        if (err != UKE_QMI_OK) {
            if (sent == 0U) {
                intent->InUse = 0U;
            }
            return err;
        }
        sent += chunkSize;
    }

    return UKE_QMI_OK;
}

