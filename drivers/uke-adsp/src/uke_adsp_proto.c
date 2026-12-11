// SPDX-License-Identifier: MIT
#include "uke_adsp_proto.h"
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
#include "../../common/tier3_km/uke_km_arb_client.h"
#endif

/* =========================================================================
 * Low-Level Memory, Barrier & MMIO Helpers (Zero CRT Dependencies)
 * ========================================================================= */

static void AdspZeroMem(void *ptr, UINT32 size)
{
    UINT8 *p = (UINT8 *)ptr;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void AdspCopyMem(void *dst, const void *src, UINT32 size)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        d[i] = s[i];
    }
}

static UINT32 AdspStrLen(const char *s, UINT32 maxLen)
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

static int AdspStrEq(const char *a, const char *b)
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

static void AdspBarrier(void)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static UINT8 AdspRd8(const volatile UINT8 *base, UINT32 off)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return READ_REGISTER_UCHAR((volatile UCHAR *)(base + off));
#else
    return base[off];
#endif
}

static void AdspWr8(volatile UINT8 *base, UINT32 off, UINT8 v)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_UCHAR((volatile UCHAR *)(base + off), (UCHAR)v);
#else
    base[off] = v;
#endif
}

static UINT32 AdspRd32(const volatile UINT8 *base, UINT32 off)
{
    if ((off & 3U) == 0U) {
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
        return (UINT32)READ_REGISTER_ULONG((volatile ULONG *)(base + off));
#else
        return *(const volatile UINT32 *)(base + off);
#endif
    }
    return ((UINT32)AdspRd8(base, off + 0U)) |
           (((UINT32)AdspRd8(base, off + 1U)) << 8U) |
           (((UINT32)AdspRd8(base, off + 2U)) << 16U) |
           (((UINT32)AdspRd8(base, off + 3U)) << 24U);
}

static void AdspWr32(volatile UINT8 *base, UINT32 off, UINT32 v)
{
    if ((off & 3U) == 0U) {
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
        WRITE_REGISTER_ULONG((volatile ULONG *)(base + off), (ULONG)v);
#else
        *(volatile UINT32 *)(base + off) = v;
#endif
    } else {
        AdspWr8(base, off + 0U, (UINT8)(v & 0xFFU));
        AdspWr8(base, off + 1U, (UINT8)((v >> 8U) & 0xFFU));
        AdspWr8(base, off + 2U, (UINT8)((v >> 16U) & 0xFFU));
        AdspWr8(base, off + 3U, (UINT8)((v >> 24U) & 0xFFU));
    }
}

static void AdspMmioZero(volatile UINT8 *base, UINT32 off, UINT32 len)
{
    UINT32 pos = 0U;
    while (pos < len && (((off + pos) & 3U) != 0U)) {
        AdspWr8(base, off + pos, 0U);
        pos++;
    }
    while ((len - pos) >= 4U) {
        AdspWr32(base, off + pos, 0U);
        pos += 4U;
    }
    while (pos < len) {
        AdspWr8(base, off + pos, 0U);
        pos++;
    }
}

static void AdspMmioCopyTo(volatile UINT8 *base, UINT32 off, const UINT8 *src, UINT32 len)
{
    UINT32 pos = 0U;
    while (pos < len && (((off + pos) & 3U) != 0U)) {
        AdspWr8(base, off + pos, src[pos]);
        pos++;
    }
    while ((len - pos) >= 4U) {
        UINT32 w = ((UINT32)src[pos + 0U]) |
                   (((UINT32)src[pos + 1U]) << 8U) |
                   (((UINT32)src[pos + 2U]) << 16U) |
                   (((UINT32)src[pos + 3U]) << 24U);
        AdspWr32(base, off + pos, w);
        pos += 4U;
    }
    while (pos < len) {
        AdspWr8(base, off + pos, src[pos]);
        pos++;
    }
}

static void AdspMmioCopyFrom(const volatile UINT8 *base, UINT32 off, UINT8 *dst, UINT32 len)
{
    UINT32 pos = 0U;
    while (pos < len && (((off + pos) & 3U) != 0U)) {
        dst[pos] = AdspRd8(base, off + pos);
        pos++;
    }
    while ((len - pos) >= 4U) {
        UINT32 w = AdspRd32(base, off + pos);
        dst[pos + 0U] = (UINT8)(w & 0xFFU);
        dst[pos + 1U] = (UINT8)((w >> 8U) & 0xFFU);
        dst[pos + 2U] = (UINT8)((w >> 16U) & 0xFFU);
        dst[pos + 3U] = (UINT8)((w >> 24U) & 0xFFU);
        pos += 4U;
    }
    while (pos < len) {
        dst[pos] = AdspRd8(base, off + pos);
        pos++;
    }
}

static UINT16 RdLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8U));
}

static UINT32 RdLe32(const UINT8 *p)
{
    return ((UINT32)p[0]) |
           (((UINT32)p[1]) << 8U) |
           (((UINT32)p[2]) << 16U) |
           (((UINT32)p[3]) << 24U);
}

static void WrLe16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
}

static void WrLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
    p[2] = (UINT8)((v >> 16U) & 0xFFU);
    p[3] = (UINT8)((v >> 24U) & 0xFFU);
}

static void AdspKickIpcc(
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_ADSP_PROTO_OPS *ops,
    UINT16 clientId,
    UINT16 signalId
)
{
    UINT32 doorbell = (((UINT32)clientId) << 16U) | (UINT32)signalId;
    AdspBarrier();
    if (ops != 0 && ops->IpccKick != 0) {
        ops->IpccKick(ops->UserCtx, clientId, signalId);
        return;
    }
    if (ipccBase != 0 && ipccSize >= (UKE_ADSP_IPCC_REG_SEND_ID + 4U)) {
        AdspWr32(ipccBase, UKE_ADSP_IPCC_REG_SEND_ID, doorbell);
        AdspBarrier();
    }
}

/* =========================================================================
 * ELF32 MDT Parser (64 segments, relocatable + fixed-base support)
 * ========================================================================= */

UINT32 UkeAdspParseMdt(
    const UINT8 *mdtData,
    UINT32 mdtSize,
    UINT64 regionBase,
    UINT32 regionSize,
    UKE_ADSP_ELF_PLAN *outPlan
)
{
    UINT32 eEntry;
    UINT32 ePhoff;
    UINT16 ePhentsize;
    UINT16 ePhnum;
    UINT32 minPa = 0xFFFFFFFFU;
    UINT32 maxPa = 0U;
    UINT32 i;

    if (mdtData == 0 || outPlan == 0 || mdtSize < 52U || regionSize == 0U) {
        return UKE_ADSP_ERR_ELF;
    }
    AdspZeroMem(outPlan, (UINT32)sizeof(*outPlan));

    if (mdtData[0] != 0x7FU || mdtData[1] != 'E' || mdtData[2] != 'L' || mdtData[3] != 'F') {
        return UKE_ADSP_ERR_ELF;
    }
    if (mdtData[4] != 1U || mdtData[5] != 1U) {
        return UKE_ADSP_ERR_ELF;
    }

    eEntry     = RdLe32(mdtData + 24U);
    ePhoff     = RdLe32(mdtData + 28U);
    ePhentsize = RdLe16(mdtData + 42U);
    ePhnum     = RdLe16(mdtData + 44U);

    if (ePhentsize != 32U || ePhnum == 0U || ePhnum > UKE_ADSP_ELF_MAX_SEGMENTS) {
        return UKE_ADSP_ERR_ELF;
    }
    if (((UINT64)ePhoff + ((UINT64)ePhnum * 32ULL)) > (UINT64)mdtSize) {
        return UKE_ADSP_ERR_ELF;
    }

    outPlan->EntryPoint = eEntry;
    outPlan->PhNum      = (UINT32)ePhnum;

    for (i = 0U; i < (UINT32)ePhnum; ++i) {
        const UINT8 *ph = mdtData + ePhoff + (i * 32U);
        UINT32 pType   = RdLe32(ph + 0U);
        UINT32 pVaddr  = RdLe32(ph + 8U);
        UINT32 pPaddr  = RdLe32(ph + 12U);
        UINT32 pFilesz = RdLe32(ph + 16U);
        UINT32 pMemsz  = RdLe32(ph + 20U);
        UINT32 pFlags  = RdLe32(ph + 24U);
        UINT64 segEnd;
        UINT32 alignedEnd;
        UKE_ADSP_ELF_SEG *seg;

        if (pType != UKE_ADSP_ELF_PT_LOAD) {
            continue;
        }
        if ((pFlags & UKE_ADSP_ELF_QCOM_TYPE_MASK) == UKE_ADSP_ELF_QCOM_TYPE_HASH) {
            continue;
        }
        if (pMemsz == 0U) {
            continue;
        }
        if (pFilesz > pMemsz) {
            return UKE_ADSP_ERR_ELF;
        }
        if (outPlan->LoadableCount >= UKE_ADSP_ELF_MAX_SEGMENTS) {
            return UKE_ADSP_ERR_BOUNDS;
        }

        segEnd = (UINT64)pPaddr + (UINT64)pMemsz;
        if (segEnd > 0xFFFFF000ULL) {
            return UKE_ADSP_ERR_BOUNDS;
        }
        alignedEnd = (UINT32)((segEnd + 0xFFFULL) & ~0xFFFULL);

        if ((pFlags & UKE_ADSP_ELF_QCOM_RELOC_BIT) != 0U) {
            outPlan->Relocatable = 1U;
        }
        if (pPaddr < minPa) {
            minPa = pPaddr;
        }
        if (alignedEnd > maxPa) {
            maxPa = alignedEnd;
        }

        seg = &outPlan->Segments[outPlan->LoadableCount++];
        seg->Index     = i;
        seg->Paddr     = pPaddr;
        seg->Vaddr     = pVaddr;
        seg->Filesz    = pFilesz;
        seg->Memsz     = pMemsz;
        seg->Flags     = pFlags;
        seg->NeedsFile = (pFilesz > 0U) ? 1U : 0U;
    }

    if (outPlan->LoadableCount == 0U || maxPa <= minPa) {
        return UKE_ADSP_ERR_ELF;
    }

    outPlan->MinPa     = minPa;
    outPlan->MaxPa     = maxPa;
    outPlan->RelocSize = maxPa - minPa;

    if (outPlan->RelocSize > regionSize) {
        return UKE_ADSP_ERR_BOUNDS;
    }

    for (i = 0U; i < outPlan->LoadableCount; ++i) {
        UKE_ADSP_ELF_SEG *seg = &outPlan->Segments[i];
        UINT64 offset;
        if (outPlan->Relocatable != 0U) {
            offset = (UINT64)seg->Paddr - (UINT64)minPa;
        } else {
            if ((UINT64)seg->Paddr < regionBase) {
                return UKE_ADSP_ERR_BOUNDS;
            }
            offset = (UINT64)seg->Paddr - regionBase;
        }
        if ((offset + (UINT64)seg->Memsz) > (UINT64)regionSize) {
            return UKE_ADSP_ERR_BOUNDS;
        }
        seg->LoadOffset = (UINT32)offset;
    }

    return UKE_ADSP_OK;
}

/* =========================================================================
 * SMEM (APPS=0, ADSP=2) + TCSR HW Spinlock 3
 * ========================================================================= */

#define SMEM_TOC_SIZE        0x1000U
#define SMEM_TOC_HDR_SIZE    32U
#define SMEM_TOC_ENTRY_SIZE  48U
#define SMEM_TOC_MAX_ENTRIES 84U
#define SMEM_TOC_MAGIC       0x434F5424U
#define SMEM_PART_MAGIC      0x54525024U
#define SMEM_PART_HDR_SIZE   32U
#define SMEM_PRIV_HDR_SIZE   16U
#define SMEM_CANARY          0xA5A5U

static UINT32 TcsrAcquire(volatile UINT8 *tcsrBase, UINT32 tcsrSize, const UKE_ADSP_PROTO_OPS *ops)
{
    UINT32 iter;
    if (tcsrBase == 0 || tcsrSize < 4U) {
        return UKE_ADSP_ERR_INVALID;
    }
    for (iter = 0U; iter < 20000U; ++iter) {
        AdspWr32(tcsrBase, 0U, 1U);
        if (AdspRd32(tcsrBase, 0U) == 1U) {
            AdspBarrier();
            return UKE_ADSP_OK;
        }
        if (ops != 0 && ops->DelayUs != 0) {
            ops->DelayUs(ops->UserCtx, 50U);
        }
    }
    return UKE_ADSP_ERR_TIMEOUT;
}

static void TcsrRelease(volatile UINT8 *tcsrBase, UINT32 tcsrSize)
{
    if (tcsrBase == 0 || tcsrSize < 4U) {
        return;
    }
    AdspBarrier();
    if (AdspRd32(tcsrBase, 0U) == 1U) {
        AdspWr32(tcsrBase, 0U, 0U);
        AdspBarrier();
    }
}

UINT32 UkeAdspSmemFindPartition(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    UINT16 hostA,
    UINT16 hostB,
    UKE_ADSP_SMEM_PART *outPart
)
{
    UINT32 tocOff;
    UINT32 numEntries;
    UINT32 i;

    if (smemBase == 0 || outPart == 0 || smemSize < (2U * SMEM_TOC_SIZE)) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(outPart, (UINT32)sizeof(*outPart));

    tocOff = smemSize - SMEM_TOC_SIZE;
    if (AdspRd32(smemBase, tocOff + 0U) != SMEM_TOC_MAGIC ||
        AdspRd32(smemBase, tocOff + 4U) != 1U) {
        return UKE_ADSP_ERR_CORRUPT;
    }
    numEntries = AdspRd32(smemBase, tocOff + 8U);
    if (numEntries == 0U || numEntries > SMEM_TOC_MAX_ENTRIES) {
        return UKE_ADSP_ERR_CORRUPT;
    }

    for (i = 0U; i < numEntries; ++i) {
        UINT32 eOff     = tocOff + SMEM_TOC_HDR_SIZE + (i * SMEM_TOC_ENTRY_SIZE);
        UINT32 partOff  = AdspRd32(smemBase, eOff + 0U);
        UINT32 partSize = AdspRd32(smemBase, eOff + 4U);
        UINT32 hosts    = AdspRd32(smemBase, eOff + 12U);
        UINT32 cacheln  = AdspRd32(smemBase, eOff + 16U);
        UINT16 h0       = (UINT16)(hosts & 0xFFFFU);
        UINT16 h1       = (UINT16)((hosts >> 16U) & 0xFFFFU);

        if ((h0 == hostA && h1 == hostB) || (h0 == hostB && h1 == hostA)) {
            UINT32 hdrMagic;
            UINT32 hdrSize;
            UINT32 freeUncached;
            UINT32 freeCached;

            if (partSize < SMEM_PART_HDR_SIZE || partOff >= tocOff ||
                ((UINT64)partOff + (UINT64)partSize) > (UINT64)tocOff) {
                return UKE_ADSP_ERR_CORRUPT;
            }
            hdrMagic     = AdspRd32(smemBase, partOff + 0U);
            hdrSize      = AdspRd32(smemBase, partOff + 8U);
            freeUncached = AdspRd32(smemBase, partOff + 12U);
            freeCached   = AdspRd32(smemBase, partOff + 16U);
            if (hdrMagic != SMEM_PART_MAGIC || hdrSize != partSize ||
                freeUncached < SMEM_PART_HDR_SIZE || freeUncached > partSize ||
                freeCached < freeUncached || freeCached > partSize) {
                return UKE_ADSP_ERR_CORRUPT;
            }
            outPart->PartOffset         = partOff;
            outPart->PartSize           = partSize;
            outPart->Cacheline          = cacheln;
            outPart->OffsetFreeUncached = freeUncached;
            outPart->OffsetFreeCached   = freeCached;
            return UKE_ADSP_OK;
        }
    }

    return UKE_ADSP_ERR_NOT_FOUND;
}

static UINT32 SmemScanPartition(
    const volatile UINT8 *smemBase,
    const UKE_ADSP_SMEM_PART *part,
    UINT16 targetItem,
    UINT32 *outOffset,
    UINT32 *outSize
)
{
    UINT32 maxIters = part->PartSize / SMEM_PRIV_HDR_SIZE;
    UINT32 pos = SMEM_PART_HDR_SIZE;
    UINT32 iter;

    for (iter = 0U; iter < maxIters && pos < part->OffsetFreeUncached; ++iter) {
        UINT32 w0, entrySz, w2;
        UINT16 canary, itemId, padData, padHdr;
        UINT64 step;

        if (((UINT64)pos + SMEM_PRIV_HDR_SIZE) > (UINT64)part->OffsetFreeUncached) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        w0      = AdspRd32(smemBase, part->PartOffset + pos + 0U);
        entrySz = AdspRd32(smemBase, part->PartOffset + pos + 4U);
        w2      = AdspRd32(smemBase, part->PartOffset + pos + 8U);
        canary  = (UINT16)(w0 & 0xFFFFU);
        itemId  = (UINT16)((w0 >> 16U) & 0xFFFFU);
        padData = (UINT16)(w2 & 0xFFFFU);
        padHdr  = (UINT16)((w2 >> 16U) & 0xFFFFU);

        if (canary != SMEM_CANARY || (UINT32)padData > entrySz) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        step = (UINT64)SMEM_PRIV_HDR_SIZE + (UINT64)padHdr + (UINT64)entrySz;
        if (step < SMEM_PRIV_HDR_SIZE || ((UINT64)pos + step) > (UINT64)part->OffsetFreeUncached) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        if (itemId == targetItem) {
            if (outOffset != 0) {
                *outOffset = part->PartOffset + pos + SMEM_PRIV_HDR_SIZE + (UINT32)padHdr;
            }
            if (outSize != 0) {
                *outSize = entrySz - (UINT32)padData;
            }
            return UKE_ADSP_OK;
        }
        pos += (UINT32)step;
    }

    /* Cached region backward scan */
    if (part->OffsetFreeCached < part->PartSize) {
        UINT32 hdrSpan = (part->Cacheline == 0U)
            ? SMEM_PRIV_HDR_SIZE
            : (((SMEM_PRIV_HDR_SIZE + part->Cacheline - 1U) / part->Cacheline) * part->Cacheline);
        if (hdrSpan <= part->PartSize && (part->PartSize - part->OffsetFreeCached) >= hdrSpan) {
            pos = part->PartSize - hdrSpan;
            for (iter = 0U; iter < maxIters && pos >= part->OffsetFreeCached; ++iter) {
                UINT32 w0      = AdspRd32(smemBase, part->PartOffset + pos + 0U);
                UINT32 entrySz = AdspRd32(smemBase, part->PartOffset + pos + 4U);
                UINT32 w2      = AdspRd32(smemBase, part->PartOffset + pos + 8U);
                UINT16 canary  = (UINT16)(w0 & 0xFFFFU);
                UINT16 itemId  = (UINT16)((w0 >> 16U) & 0xFFFFU);
                UINT16 padData = (UINT16)(w2 & 0xFFFFU);
                UINT16 padHdr  = (UINT16)((w2 >> 16U) & 0xFFFFU);
                UINT64 step;

                if (canary != SMEM_CANARY || (UINT32)padData > entrySz || entrySz > pos ||
                    (pos - entrySz) < part->OffsetFreeCached) {
                    return UKE_ADSP_ERR_CORRUPT;
                }
                if (itemId == targetItem) {
                    if (outOffset != 0) {
                        *outOffset = part->PartOffset + (pos - entrySz);
                    }
                    if (outSize != 0) {
                        *outSize = entrySz - (UINT32)padData;
                    }
                    return UKE_ADSP_OK;
                }
                step = (UINT64)entrySz + ((part->Cacheline != 0U) ? (UINT64)hdrSpan : ((UINT64)SMEM_PRIV_HDR_SIZE + (UINT64)padHdr));
                if (step == 0ULL || step > (UINT64)pos) {
                    break;
                }
                pos -= (UINT32)step;
            }
        }
    }

    return UKE_ADSP_ERR_NOT_FOUND;
}

UINT32 UkeAdspSmemGetItem(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    UINT16 remoteHost,
    UINT16 itemId,
    UINT32 *outOffset,
    UINT32 *outSize
)
{
    UKE_ADSP_SMEM_PART part;
    UINT16 hostA = (remoteHost == UKE_ADSP_SMEM_HOST_GLOBAL) ? UKE_ADSP_SMEM_HOST_GLOBAL : UKE_ADSP_SMEM_HOST_APPS;
    UINT32 err = UkeAdspSmemFindPartition(smemBase, smemSize, hostA, remoteHost, &part);
    if (err != UKE_ADSP_OK) {
        return err;
    }
    return SmemScanPartition(smemBase, &part, itemId, outOffset, outSize);
}

static UINT32 UkeAdspSmemAllocUncachedLocked(
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    const UKE_ADSP_PROTO_OPS *ops,
    UINT16 remoteHost,
    UINT16 itemId,
    UINT32 reqSize,
    UINT32 *outOffset,
    UINT32 *outSize,
    UINT32 *outExisted
)
{
    UKE_ADSP_SMEM_PART part;
    UINT32 err, off = 0U, sz = 0U;
    UINT32 alignedSz;
    UINT64 total;
    UINT32 entryOff, payloadOff;

    if (smemBase == 0 || reqSize == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }
    if (outExisted != 0) {
        *outExisted = 0U;
    }

#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
    err = TcsrAcquire(tcsrLockBase, tcsrLockSize, ops);
    if (err != UKE_ADSP_OK) {
        return err;
    }
#else
    (void)tcsrLockBase;
    (void)tcsrLockSize;
    (void)ops;
#endif

    err = UkeAdspSmemFindPartition(smemBase, smemSize, UKE_ADSP_SMEM_HOST_APPS, remoteHost, &part);
    if (err != UKE_ADSP_OK) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        TcsrRelease(tcsrLockBase, tcsrLockSize);
#endif
        return err;
    }

    err = SmemScanPartition(smemBase, &part, itemId, &off, &sz);
    if (err == UKE_ADSP_OK) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        TcsrRelease(tcsrLockBase, tcsrLockSize);
#endif
        if (outOffset != 0) { *outOffset = off; }
        if (outSize != 0) { *outSize = sz; }
        if (outExisted != 0) { *outExisted = 1U; }
        return UKE_ADSP_OK;
    }
    if (err != UKE_ADSP_ERR_NOT_FOUND) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        TcsrRelease(tcsrLockBase, tcsrLockSize);
#endif
        return err;
    }

    alignedSz = (reqSize + 7U) & ~7U;
    total = (UINT64)SMEM_PRIV_HDR_SIZE + (UINT64)alignedSz;
    if (alignedSz < reqSize || ((UINT64)part.OffsetFreeUncached + total) > (UINT64)part.OffsetFreeCached) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        TcsrRelease(tcsrLockBase, tcsrLockSize);
#endif
        return UKE_ADSP_ERR_NO_SPACE;
    }

    entryOff   = part.PartOffset + part.OffsetFreeUncached;
    payloadOff = entryOff + SMEM_PRIV_HDR_SIZE;

    AdspMmioZero(smemBase, payloadOff, alignedSz);
    AdspWr32(smemBase, entryOff + 0U, ((UINT32)SMEM_CANARY) | (((UINT32)itemId) << 16U));
    AdspWr32(smemBase, entryOff + 4U, alignedSz);
    AdspWr32(smemBase, entryOff + 8U, (alignedSz - reqSize) & 0xFFFFU);
    AdspWr32(smemBase, entryOff + 12U, 0U);

    AdspBarrier();
    AdspWr32(smemBase, part.PartOffset + 12U, part.OffsetFreeUncached + (UINT32)total);
    AdspBarrier();

#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
    TcsrRelease(tcsrLockBase, tcsrLockSize);
#endif

    if (outOffset != 0) { *outOffset = payloadOff; }
    if (outSize != 0) { *outSize = reqSize; }
    return UKE_ADSP_OK;
}

UINT32 UkeAdspSmemAllocUncached(
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    const UKE_ADSP_PROTO_OPS *ops,
    UINT16 remoteHost,
    UINT16 itemId,
    UINT32 reqSize,
    UINT32 *outOffset,
    UINT32 *outSize,
    UINT32 *outExisted
)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    PUKE_ARB_CLIENT_SESSION arb;
    UINT8 savedIrql = 0U;
    UINT32 err;
    if (ops == 0 || ops->ArbSession == 0) {
        return UKE_ADSP_ERR_NOT_OPEN;
    }
    arb = (PUKE_ARB_CLIENT_SESSION)ops->ArbSession;
    if (!NT_SUCCESS(UkeArbTcsr3Lock(arb, 50000U, &savedIrql))) {
        return UKE_ADSP_ERR_TIMEOUT;
    }
    err = UkeAdspSmemAllocUncachedLocked(
        smemBase, smemSize, tcsrLockBase, tcsrLockSize, ops,
        remoteHost, itemId, reqSize, outOffset, outSize, outExisted
    );
    UkeArbTcsr3Unlock(arb, savedIrql);
    return err;
#else
    return UkeAdspSmemAllocUncachedLocked(
        smemBase, smemSize, tcsrLockBase, tcsrLockSize, ops,
        remoteHost, itemId, reqSize, outOffset, outSize, outExisted
    );
#endif
}

UINT32 UkeAdspReadCrashReason(
    const volatile UINT8 *smemBase,
    UINT32 smemSize,
    char *outBuf,
    UINT32 outBufCap
)
{
    UINT32 off = 0U, sz = 0U, copyLen, i;
    UINT32 err;

    if (outBuf == 0 || outBufCap == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }
    outBuf[0] = '\0';

    err = UkeAdspSmemGetItem(smemBase, smemSize, UKE_ADSP_SMEM_HOST_GLOBAL, UKE_ADSP_SMEM_ITEM_CRASH, &off, &sz);
    if (err != UKE_ADSP_OK) {
        return err;
    }

    copyLen = (sz >= outBufCap) ? (outBufCap - 1U) : sz;
    for (i = 0U; i < copyLen; ++i) {
        UINT8 c = AdspRd8(smemBase, off + i);
        if (c == 0U) {
            copyLen = i;
            break;
        }
        outBuf[i] = (c >= 32U && c < 127U) ? (char)c : '.';
    }
    outBuf[copyLen] = '\0';
    return UKE_ADSP_OK;
}

/* =========================================================================
 * SMP2P (out=429 "master-kernel", in=443 "slave-kernel")
 * ========================================================================= */

static void Smp2pWriteName16(volatile UINT8 *smemBase, UINT32 off, const char *name)
{
    UINT8 buf[16];
    UINT32 i;
    AdspZeroMem(buf, 16U);
    for (i = 0U; i < 15U && name[i] != '\0'; ++i) {
        buf[i] = (UINT8)name[i];
    }
    for (i = 0U; i < 4U; ++i) {
        AdspWr32(smemBase, off + (i * 4U), RdLe32(&buf[i * 4U]));
    }
}

static void Smp2pReadName16(const volatile UINT8 *smemBase, UINT32 off, char outName[16])
{
    UINT32 i;
    for (i = 0U; i < 4U; ++i) {
        UINT32 w = AdspRd32(smemBase, off + (i * 4U));
        outName[(i * 4U) + 0U] = (char)(w & 0xFFU);
        outName[(i * 4U) + 1U] = (char)((w >> 8U) & 0xFFU);
        outName[(i * 4U) + 2U] = (char)((w >> 16U) & 0xFFU);
        outName[(i * 4U) + 3U] = (char)((w >> 24U) & 0xFFU);
    }
    outName[15] = '\0';
}

UINT32 UkeAdspSmp2pInit(
    UKE_ADSP_SMP2P_CTX *ctx,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_ADSP_PROTO_OPS *ops
)
{
    UINT32 off = 0U, sz = 0U, existed = 0U;
    UINT32 err;

    if (ctx == 0 || smemBase == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(ctx, (UINT32)sizeof(*ctx));
    ctx->SmemBase     = smemBase;
    ctx->SmemSize     = smemSize;
    ctx->TcsrLockBase = tcsrLockBase;
    ctx->TcsrLockSize = tcsrLockSize;
    ctx->IpccBase     = ipccBase;
    ctx->IpccSize     = ipccSize;
    if (ops != 0) {
        ctx->Ops = *ops;
    }

    err = UkeAdspSmemAllocUncached(
        smemBase, smemSize, tcsrLockBase, tcsrLockSize, &ctx->Ops,
        UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_SMP2P_OUT,
        UKE_ADSP_SMP2P_ITEM_BYTES, &off, &sz, &existed
    );
    if (err != UKE_ADSP_OK || sz < UKE_ADSP_SMP2P_ITEM_BYTES) {
        return (err != UKE_ADSP_OK) ? err : UKE_ADSP_ERR_CORRUPT;
    }
    ctx->OutOffset = off;

    if (existed == 0U || AdspRd32(smemBase, off + 0U) != UKE_ADSP_SMP2P_MAGIC) {
        AdspMmioZero(smemBase, off, UKE_ADSP_SMP2P_ITEM_BYTES);
        AdspWr32(smemBase, off + 0x00U, UKE_ADSP_SMP2P_MAGIC);
        AdspWr32(smemBase, off + 0x04U, (1U << 8U)); /* features=SSR_ACK, version=0 initially */
        AdspWr32(smemBase, off + 0x08U, ((UINT32)UKE_ADSP_SMEM_HOST_APPS) | (((UINT32)UKE_ADSP_SMEM_HOST_ADSP) << 16U));
        AdspWr32(smemBase, off + 0x0CU, UKE_ADSP_SMP2P_MAX_ENTRIES);
        AdspWr32(smemBase, off + 0x10U, 0U);
        Smp2pWriteName16(smemBase, off + 0x14U, "master-kernel");
        AdspWr32(smemBase, off + 0x24U, 0U);
        AdspBarrier();
        AdspWr32(smemBase, off + 0x0CU, UKE_ADSP_SMP2P_MAX_ENTRIES | (1U << 16U));
        AdspBarrier();
        AdspWr32(smemBase, off + 0x04U, UKE_ADSP_SMP2P_VERSION | (1U << 8U));
        AdspBarrier();
    }

    AdspKickIpcc(ipccBase, ipccSize, &ctx->Ops, UKE_ADSP_IPCC_CLIENT_LPASS, UKE_ADSP_IPCC_SIG_SMP2P);
    return UKE_ADSP_OK;
}

UINT32 UkeAdspSmp2pPollIn(
    UKE_ADSP_SMP2P_CTX *ctx,
    UINT32 *outFound,
    UINT32 *outSlaveVal
)
{
    UINT32 sz = 0U, magic, verFeat, validEntries, i;

    if (outFound != 0) { *outFound = 0U; }
    if (outSlaveVal != 0) { *outSlaveVal = 0U; }
    if (ctx == 0 || ctx->SmemBase == 0) {
        return UKE_ADSP_ERR_INVALID;
    }

    if (ctx->InOffset == 0U) {
        UINT32 err = UkeAdspSmemGetItem(
            ctx->SmemBase, ctx->SmemSize, UKE_ADSP_SMEM_HOST_ADSP,
            UKE_ADSP_SMEM_ITEM_SMP2P_IN, &ctx->InOffset, &sz
        );
        if (err != UKE_ADSP_OK) {
            return UKE_ADSP_OK;
        }
        if (sz < UKE_ADSP_SMP2P_ITEM_BYTES) {
            ctx->InOffset = 0U;
            return UKE_ADSP_ERR_CORRUPT;
        }
    }

    AdspBarrier();
    magic = AdspRd32(ctx->SmemBase, ctx->InOffset + 0x00U);
    if (magic != UKE_ADSP_SMP2P_MAGIC) {
        return UKE_ADSP_OK;
    }
    verFeat = AdspRd32(ctx->SmemBase, ctx->InOffset + 0x04U);
    if ((verFeat & 0xFFU) != UKE_ADSP_SMP2P_VERSION) {
        return UKE_ADSP_OK;
    }

    if (ctx->Negotiated == 0U && ctx->OutOffset != 0U) {
        UINT32 outWord = AdspRd32(ctx->SmemBase, ctx->OutOffset + 0x04U);
        UINT32 neg = ((outWord >> 8U) & 0xFFFFFFU) & ((verFeat >> 8U) & 0xFFFFFFU);
        AdspWr32(ctx->SmemBase, ctx->OutOffset + 0x04U, UKE_ADSP_SMP2P_VERSION | (neg << 8U));
        AdspBarrier();
        ctx->Negotiated = 1U;
        AdspKickIpcc(ctx->IpccBase, ctx->IpccSize, &ctx->Ops, UKE_ADSP_IPCC_CLIENT_LPASS, UKE_ADSP_IPCC_SIG_SMP2P);
    }

    validEntries = (AdspRd32(ctx->SmemBase, ctx->InOffset + 0x0CU) >> 16U) & 0xFFFFU;
    if (validEntries > UKE_ADSP_SMP2P_MAX_ENTRIES) {
        validEntries = UKE_ADSP_SMP2P_MAX_ENTRIES;
    }

    for (i = 0U; i < validEntries; ++i) {
        char name[16];
        UINT32 entOff = ctx->InOffset + 0x14U + (i * UKE_ADSP_SMP2P_ENTRY_BYTES);
        Smp2pReadName16(ctx->SmemBase, entOff, name);
        if (AdspStrEq(name, "slave-kernel") != 0) {
            UINT32 v = AdspRd32(ctx->SmemBase, entOff + 0x10U);
            ctx->LastSlaveVal = v;
            if (outFound != 0) { *outFound = 1U; }
            if (outSlaveVal != 0) { *outSlaveVal = v; }
            return UKE_ADSP_OK;
        }
    }

    return UKE_ADSP_OK;
}

UINT32 UkeAdspSmp2pSetStop(UKE_ADSP_SMP2P_CTX *ctx, UINT32 assertStop)
{
    UINT32 off, oldVal, newVal;
    if (ctx == 0 || ctx->SmemBase == 0 || ctx->OutOffset == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }
    off = ctx->OutOffset + 0x24U;
    oldVal = AdspRd32(ctx->SmemBase, off);
    newVal = (assertStop != 0U) ? (oldVal | UKE_ADSP_SMP2P_BIT_STOP) : (oldVal & ~UKE_ADSP_SMP2P_BIT_STOP);
    AdspWr32(ctx->SmemBase, off, newVal);
    AdspBarrier();
    if (newVal != oldVal) {
        AdspKickIpcc(ctx->IpccBase, ctx->IpccSize, &ctx->Ops, UKE_ADSP_IPCC_CLIENT_LPASS, UKE_ADSP_IPCC_SIG_SMP2P);
    }
    return UKE_ADSP_OK;
}

/* =========================================================================
 * Multi-Channel GLINK SMEM Native Transport
 * ========================================================================= */

static UINT32 GlinkTxAvail(const UKE_ADSP_GLINK_CTX *g)
{
    UINT32 tail, head, avail;
    if (g == 0 || g->TxFifoSize <= UKE_ADSP_GLINK_FIFO_RESERVE) {
        return 0U;
    }
    tail = AdspRd32(g->SmemBase, g->DescOffset + 0x00U);
    head = AdspRd32(g->SmemBase, g->DescOffset + 0x04U);
    if (tail >= g->TxFifoSize || head >= g->TxFifoSize) {
        return 0U;
    }
    avail = (tail > head) ? (tail - head) : ((tail + g->TxFifoSize) - head);
    return (avail < UKE_ADSP_GLINK_FIFO_RESERVE) ? 0U : (avail - UKE_ADSP_GLINK_FIFO_RESERVE);
}

static UINT32 GlinkRxAvail(UKE_ADSP_GLINK_CTX *g)
{
    UINT32 tail, head;
    if (g == 0 || g->SmemBase == 0) {
        return 0U;
    }
    if (g->RxFifoOffset == 0U) {
        UINT32 rxOff = 0U, rxSz = 0U;
        if (UkeAdspSmemGetItem(g->SmemBase, g->SmemSize, UKE_ADSP_SMEM_HOST_ADSP,
                               UKE_ADSP_SMEM_ITEM_GLINK_RX, &rxOff, &rxSz) != UKE_ADSP_OK || rxSz < 64U) {
            return 0U;
        }
        g->RxFifoOffset = rxOff;
        g->RxFifoSize   = rxSz;
    }
    tail = AdspRd32(g->SmemBase, g->DescOffset + 0x08U);
    head = AdspRd32(g->SmemBase, g->DescOffset + 0x0CU);
    if (tail >= g->RxFifoSize || head >= g->RxFifoSize) {
        return 0U;
    }
    return (head >= tail) ? (head - tail) : ((head + g->RxFifoSize) - tail);
}

static UINT32 GlinkTxWrite(
    UKE_ADSP_GLINK_CTX *g,
    const UINT8 *hdr,
    UINT32 hdrLen,
    const UINT8 *data,
    UINT32 dataLen
)
{
    UINT32 total = hdrLen + dataLen;
    UINT32 aligned = (total + 7U) & ~7U;
    UINT32 head, first;

    if (g == 0 || g->TxFifoSize == 0U || aligned == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }
    if (GlinkTxAvail(g) < aligned) {
        return UKE_ADSP_ERR_AGAIN;
    }

    head = AdspRd32(g->SmemBase, g->DescOffset + 0x04U);
    if (head >= g->TxFifoSize) {
        head %= g->TxFifoSize;
    }

    if (hdrLen > 0U) {
        first = g->TxFifoSize - head;
        if (first > hdrLen) { first = hdrLen; }
        AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset + head, hdr, first);
        if (hdrLen > first) {
            AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset, hdr + first, hdrLen - first);
        }
        head += hdrLen;
        if (head >= g->TxFifoSize) { head -= g->TxFifoSize; }
    }

    if (dataLen > 0U && data != 0) {
        first = g->TxFifoSize - head;
        if (first > dataLen) { first = dataLen; }
        AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset + head, data, first);
        if (dataLen > first) {
            AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset, data + first, dataLen - first);
        }
        head += dataLen;
        if (head >= g->TxFifoSize) { head -= g->TxFifoSize; }
    }

    /* Zero 1..7 trailing alignment bytes in SMEM TX FIFO (ADSP-G9 hygiene). */
    {
        UINT32 pad = aligned - total;
        if (pad > 0U) {
            static const UINT8 zeros[8] = { 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U };
            first = g->TxFifoSize - head;
            if (first > pad) { first = pad; }
            AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset + head, zeros, first);
            if (pad > first) {
                AdspMmioCopyTo(g->SmemBase, g->TxFifoOffset, zeros + first, pad - first);
            }
            head += pad;
            if (head >= g->TxFifoSize) { head -= g->TxFifoSize; }
        }
    }

    AdspBarrier();
    AdspWr32(g->SmemBase, g->DescOffset + 0x04U, head);
    AdspBarrier();
    g->TxMsgs++;
    AdspKickIpcc(g->IpccBase, g->IpccSize, &g->Ops, UKE_ADSP_IPCC_CLIENT_LPASS, UKE_ADSP_IPCC_SIG_GLINK);
    return UKE_ADSP_OK;
}

static void GlinkRxPeek(const UKE_ADSP_GLINK_CTX *g, UINT8 *dst, UINT32 off, UINT32 cnt)
{
    UINT32 tail, pos, first;
    if (cnt == 0U || g->RxFifoSize == 0U) {
        return;
    }
    tail = AdspRd32(g->SmemBase, g->DescOffset + 0x08U);
    pos  = (tail + off) % g->RxFifoSize;
    first = g->RxFifoSize - pos;
    if (first > cnt) { first = cnt; }
    AdspMmioCopyFrom(g->SmemBase, g->RxFifoOffset + pos, dst, first);
    if (cnt > first) {
        AdspMmioCopyFrom(g->SmemBase, g->RxFifoOffset, dst + first, cnt - first);
    }
}

static void GlinkRxAdvance(UKE_ADSP_GLINK_CTX *g, UINT32 cnt)
{
    UINT32 aligned = (cnt + 7U) & ~7U;
    UINT32 tail = AdspRd32(g->SmemBase, g->DescOffset + 0x08U);
    tail = (tail + aligned) % g->RxFifoSize;
    AdspBarrier();
    AdspWr32(g->SmemBase, g->DescOffset + 0x08U, tail);
    AdspBarrier();
}

/* Check the next frame after a full batch. A malformed length is actionable
 * immediately as well, so let the parser handle it on the next pass. */
static UINT32 GlinkRxCanContinue(UKE_ADSP_GLINK_CTX *g)
{
    UINT32 avail = GlinkRxAvail(g);
    UINT8 hdr[12];
    UINT64 length = 8U;

    if (avail < 8U) {
        return 0U;
    }
    AdspBarrier();
    GlinkRxPeek(g, hdr, 0U, 8U);
    switch (RdLe16(hdr)) {
    case UKE_ADSP_GLINK_CMD_OPEN:
        length += RdLe32(hdr + 4U);
        if (length > 264U || length + 7ULL > g->RxFifoSize) { return 1U; }
        break;
    case UKE_ADSP_GLINK_CMD_RX_INTENT:
        length += (UINT64)RdLe32(hdr + 4U) * 8U;
        break;
    case UKE_ADSP_GLINK_CMD_TX_DATA:
    case UKE_ADSP_GLINK_CMD_TX_DATA_CONT:
        if (avail < 16U) { return 0U; }
        GlinkRxPeek(g, hdr + 8U, 8U, 4U);
        length = 16ULL + RdLe32(hdr + 8U);
        if (length + 7ULL > g->RxFifoSize) { return 1U; }
        break;
    case UKE_ADSP_GLINK_CMD_TX_ZERO_COPY:
        length = 24U;
        break;
    default:
        break;
    }
    return length > g->RxFifoSize || ((length + 7ULL) & ~7ULL) <= avail;
}

static UINT32 GlinkSendCmd(UKE_ADSP_GLINK_CTX *g, UINT16 cmd, UINT16 p1, UINT32 p2)
{
    UINT8 msg[8];
    WrLe16(msg + 0U, cmd);
    WrLe16(msg + 2U, p1);
    WrLe32(msg + 4U, p2);
    return GlinkTxWrite(g, msg, 8U, 0, 0U);
}

/* ADSP-G10: Bounded control-command retry queue so handshakes & RX_DONE_REUSE are never silently lost. */
static void GlinkDrainCtrlQueue(UKE_ADSP_GLINK_CTX *g)
{
    while (g->CtrlQCount > 0U) {
        UKE_ADSP_GLINK_CTRL_ITEM *it = &g->CtrlQ[g->CtrlQHead];
        if (GlinkSendCmd(g, it->Cmd, it->P1, it->P2) != UKE_ADSP_OK) {
            break;
        }
        g->CtrlQHead = (g->CtrlQHead + 1U) % UKE_ADSP_GLINK_CTRL_Q_DEPTH;
        g->CtrlQCount--;
    }
}

static void GlinkSendCmdReliable(UKE_ADSP_GLINK_CTX *g, UINT16 cmd, UINT16 p1, UINT32 p2)
{
    GlinkDrainCtrlQueue(g);
    if (g->CtrlQCount == 0U && GlinkSendCmd(g, cmd, p1, p2) == UKE_ADSP_OK) {
        return;
    }
    if (g->CtrlQCount < UKE_ADSP_GLINK_CTRL_Q_DEPTH) {
        UINT32 tail = (g->CtrlQHead + g->CtrlQCount) % UKE_ADSP_GLINK_CTRL_Q_DEPTH;
        g->CtrlQ[tail].Cmd = cmd;
        g->CtrlQ[tail].P1  = p1;
        g->CtrlQ[tail].P2  = p2;
        g->CtrlQCount++;
    } else {
        g->CtrlRetryDrops++;
    }
}

static void GlinkClearIntentRequest(UKE_ADSP_GLINK_CH *ch)
{
    ch->IntentReqPending = 0U;
    ch->IntentReqSize = 0U;
    ch->IntentReqHasCredit = 0U;
    ch->IntentReqAck = UKE_ADSP_INTENT_ACK_WAITING;
    ch->IntentReqDeadlineMs = 0U;
}

static UINT64 GlinkNowMs(const UKE_ADSP_GLINK_CTX *g)
{
    return g->Ops.NowMs != 0 ? g->Ops.NowMs(g->Ops.UserCtx) : 0ULL;
}

static void GlinkResetChannelState(UKE_ADSP_GLINK_CH *ch)
{
    UINT32 k;
    ch->RemoteCid          = 0U;
    ch->LocalOpenSent      = 0U;
    ch->LocalOpenAcked     = 0U;
    ch->RemoteOpen         = 0U;
    ch->Up                 = 0U;
    GlinkClearIntentRequest(ch);
    for (k = 0U; k < UKE_ADSP_GLINK_MAX_LOCAL_INT; ++k) {
        ch->LocalIntents[k].ReceivedLen = 0U;
        ch->LocalIntents[k].Overflowed  = 0U;
        ch->LocalIntents[k].State = UKE_ADSP_INTENT_UNPOSTED;
    }
    for (k = 0U; k < UKE_ADSP_GLINK_MAX_REMOTE_INT; ++k) {
        ch->RemoteIntents[k].Riid  = 0U;
        ch->RemoteIntents[k].Size  = 0U;
        ch->RemoteIntents[k].Valid = 0U;
        ch->RemoteIntents[k].InUse = 0U;
    }
}

static UINT32 AdspStrContains(const char *haystack, const char *needle)
{
    UINT32 i;
    UINT32 j;

    if (haystack == 0 || needle == 0 || needle[0] == '\0') {
        return 0U;
    }
    for (i = 0U; haystack[i] != '\0'; ++i) {
        for (j = 0U; needle[j] != '\0' && haystack[i + j] == needle[j]; ++j) {
        }
        if (needle[j] == '\0') {
            return 1U;
        }
    }
    return 0U;
}

UINT32 UkeAdspIsNonFatalUserPdCrash(UINT32 slaveVal, const char *crashReason)
{
    if ((slaveVal & UKE_ADSP_SMP2P_BIT_FATAL) == 0U ||
        (slaveVal & UKE_ADSP_SMP2P_BIT_READY) == 0U ||
        crashReason == 0 || crashReason[0] == '\0') {
        return 0U;
    }
    if (AdspStrContains(crashReason, "qsh_process") != 0U ||
        AdspStrContains(crashReason, "sns_registry") != 0U ||
        AdspStrContains(crashReason, "sensors_pd") != 0U) {
        return 1U;
    }
    return 0U;
}

UINT32 UkeAdspGlinkObserveFatal(UKE_ADSP_GLINK_CTX *g, UINT32 slaveVal)
{
    UINT32 i;

    if (g == 0 || g->Fatal != 0U || (slaveVal & UKE_ADSP_SMP2P_BIT_FATAL) == 0U) {
        return 0U;
    }
    g->Fatal = 1U;
    g->MoreRxPending = 0U;
    g->CtrlQHead = 0U;
    g->CtrlQCount = 0U;
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        UKE_ADSP_GLINK_CH *ch = &g->Channels[i];
        UINT32 wasUp = ch->Up;

        GlinkResetChannelState(ch);
        if (wasUp != 0U && ch->OnState != 0) {
            ch->OnState(ch->ClientCtx, i, 0U);
        }
    }
    return 1U;
}

static UINT32 GlinkSendOpen(UKE_ADSP_GLINK_CTX *g, UKE_ADSP_GLINK_CH *ch)
{
    UINT8 hdr[8];
    UINT32 nameLen = AdspStrLen(ch->Name, UKE_ADSP_GLINK_NAME_MAX - 1U) + 1U;
    UINT32 err;

    WrLe16(hdr + 0U, (UINT16)UKE_ADSP_GLINK_CMD_OPEN);
    WrLe16(hdr + 2U, (UINT16)ch->LocalCid);
    WrLe32(hdr + 4U, nameLen);
    err = GlinkTxWrite(g, hdr, 8U, (const UINT8 *)ch->Name, nameLen);
    if (err == UKE_ADSP_OK) {
        ch->LocalOpenSent = 1U;
    }
    return err;
}

static UINT32 GlinkAdvertiseIntent(UKE_ADSP_GLINK_CTX *g, UKE_ADSP_GLINK_CH *ch,
                                  UKE_ADSP_GLINK_LOCAL_INTENT *intent)
{
    UINT8 msg[16];

    WrLe16(msg + 0U, (UINT16)UKE_ADSP_GLINK_CMD_RX_INTENT);
    WrLe16(msg + 2U, (UINT16)ch->LocalCid);
    WrLe32(msg + 4U, 1U);
    WrLe32(msg + 8U, intent->Size);
    WrLe32(msg + 12U, intent->Liid);
    if (GlinkTxWrite(g, msg, sizeof(msg), 0, 0U) != UKE_ADSP_OK) {
        return 0U;
    }
    intent->State = UKE_ADSP_INTENT_POSTED;
    return 1U;
}

/* Keep completions and re-advertisements in the intent itself until each
 * command reaches the FIFO. RX_DONE must precede any reuse of the intent ID. */
static void GlinkPostLocalIntents(UKE_ADSP_GLINK_CTX *g, UKE_ADSP_GLINK_CH *ch)
{
    UINT32 i;

    for (i = 0U; i < ch->LocalIntentCount; ++i) {
        UKE_ADSP_GLINK_LOCAL_INTENT *intent = &ch->LocalIntents[i];

        if (intent->State == UKE_ADSP_INTENT_DONE || intent->State == UKE_ADSP_INTENT_DONE_REUSE) {
            UINT32 reuse = intent->State == UKE_ADSP_INTENT_DONE_REUSE;
            UINT16 cmd = (UINT16)(reuse ? UKE_ADSP_GLINK_CMD_RX_DONE_REUSE : UKE_ADSP_GLINK_CMD_RX_DONE);

            if (GlinkSendCmd(g, cmd, (UINT16)ch->LocalCid, intent->Liid) != UKE_ADSP_OK) {
                return;
            }
            intent->State = reuse ? UKE_ADSP_INTENT_POSTED : UKE_ADSP_INTENT_UNPOSTED;
        }
    }
    for (i = 0U; i < ch->LocalIntentCount; ++i) {
        UKE_ADSP_GLINK_LOCAL_INTENT *intent = &ch->LocalIntents[i];

        if (intent->State == UKE_ADSP_INTENT_UNPOSTED && GlinkAdvertiseIntent(g, ch, intent) == 0U) {
            return;
        }
    }
}

static void GlinkStartInitiators(UKE_ADSP_GLINK_CTX *g)
{
    UINT32 i;
    if (g->VersionAgreed == 0U) {
        return;
    }
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        UKE_ADSP_GLINK_CH *ch = &g->Channels[i];
        if (ch->Registered != 0U && ch->Initiator != 0U && ch->LocalOpenSent == 0U) {
            (void)GlinkSendOpen(g, ch);
        }
    }
}

static void GlinkMaybeBringUp(UKE_ADSP_GLINK_CH *ch, UINT32 chIdx)
{
    if (ch->LocalOpenAcked != 0U && ch->RemoteOpen != 0U && ch->Up == 0U) {
        ch->Up = 1U;
        if (ch->OnState != 0) {
            ch->OnState(ch->ClientCtx, chIdx, 1U);
        }
    }
}

static UKE_ADSP_GLINK_CH *GlinkFindByRemoteCid(UKE_ADSP_GLINK_CTX *g, UINT32 rcid, UINT32 *outIdx)
{
    UINT32 i;
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        if (g->Channels[i].Registered != 0U && g->Channels[i].RemoteOpen != 0U &&
            g->Channels[i].RemoteCid == rcid) {
            if (outIdx != 0) { *outIdx = i; }
            return &g->Channels[i];
        }
    }
    return 0;
}

static UKE_ADSP_GLINK_CH *GlinkFindByLocalCid(UKE_ADSP_GLINK_CTX *g, UINT32 lcid, UINT32 *outIdx)
{
    UINT32 i;
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        if (g->Channels[i].Registered != 0U && g->Channels[i].LocalCid == lcid) {
            if (outIdx != 0) { *outIdx = i; }
            return &g->Channels[i];
        }
    }
    return 0;
}

static UINT32 GlinkRecordRemoteIntent(UKE_ADSP_GLINK_CH *ch, UINT32 riid, UINT32 size)
{
    UINT32 i, freeSlot = UKE_ADSP_GLINK_MAX_REMOTE_INT;
    UINT32 replaceSlot = UKE_ADSP_GLINK_MAX_REMOTE_INT;
    UINT32 minSize = size;
    for (i = 0U; i < UKE_ADSP_GLINK_MAX_REMOTE_INT; ++i) {
        if (ch->RemoteIntents[i].Valid != 0U && ch->RemoteIntents[i].Riid == riid) {
            if (ch->RemoteIntents[i].InUse == 0U) {
                ch->RemoteIntents[i].Size = size;
                return 1U;
            }
            return 0U;
        }
        if (ch->RemoteIntents[i].Valid == 0U && freeSlot == UKE_ADSP_GLINK_MAX_REMOTE_INT) {
            freeSlot = i;
        } else if (ch->RemoteIntents[i].Valid != 0U && ch->RemoteIntents[i].InUse == 0U &&
                   ch->RemoteIntents[i].Size < minSize) {
            minSize = ch->RemoteIntents[i].Size;
            replaceSlot = i;
        }
    }
    if (freeSlot == UKE_ADSP_GLINK_MAX_REMOTE_INT) {
        freeSlot = replaceSlot;
    }
    if (freeSlot < UKE_ADSP_GLINK_MAX_REMOTE_INT) {
        ch->RemoteIntents[freeSlot].Riid  = riid;
        ch->RemoteIntents[freeSlot].Size  = size;
        ch->RemoteIntents[freeSlot].Valid = 1U;
        ch->RemoteIntents[freeSlot].InUse = 0U;
        return 1U;
    }
    return 0U;
}

static void GlinkReleaseRemoteIntent(UKE_ADSP_GLINK_CH *ch, UINT32 riid, UINT32 reuse)
{
    UINT32 i;
    for (i = 0U; i < UKE_ADSP_GLINK_MAX_REMOTE_INT; ++i) {
        if (ch->RemoteIntents[i].Valid != 0U && ch->RemoteIntents[i].Riid == riid) {
            ch->RemoteIntents[i].InUse = 0U;
            if (reuse == 0U) {
                ch->RemoteIntents[i].Valid = 0U;
            }
            return;
        }
    }
}

UINT32 UkeAdspGlinkInit(
    UKE_ADSP_GLINK_CTX *g,
    volatile UINT8 *smemBase,
    UINT32 smemSize,
    volatile UINT8 *tcsrLockBase,
    UINT32 tcsrLockSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_ADSP_PROTO_OPS *ops
)
{
    UINT32 descOff = 0U, descSz = 0U, fifoOff = 0U, fifoSz = 0U, existed = 0U;
    UINT32 err;

    if (g == 0 || smemBase == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(g, (UINT32)sizeof(*g));
    g->SmemBase     = smemBase;
    g->SmemSize     = smemSize;
    g->TcsrLockBase = tcsrLockBase;
    g->TcsrLockSize = tcsrLockSize;
    g->IpccBase     = ipccBase;
    g->IpccSize     = ipccSize;
    if (ops != 0) {
        g->Ops = *ops;
    }

    err = UkeAdspSmemAllocUncached(
        smemBase, smemSize, tcsrLockBase, tcsrLockSize, &g->Ops,
        UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_GLINK_DESC,
        32U, &descOff, &descSz, &existed
    );
    if (err != UKE_ADSP_OK || descSz < 32U) {
        return (err != UKE_ADSP_OK) ? err : UKE_ADSP_ERR_CORRUPT;
    }

    err = UkeAdspSmemAllocUncached(
        smemBase, smemSize, tcsrLockBase, tcsrLockSize, &g->Ops,
        UKE_ADSP_SMEM_HOST_ADSP, UKE_ADSP_SMEM_ITEM_GLINK_TX,
        UKE_ADSP_GLINK_FIFO_SIZE, &fifoOff, &fifoSz, &existed
    );
    if (err != UKE_ADSP_OK || fifoSz < 64U) {
        return (err != UKE_ADSP_OK) ? err : UKE_ADSP_ERR_CORRUPT;
    }

    g->DescOffset   = descOff;
    g->TxFifoOffset = fifoOff;
    g->TxFifoSize   = fifoSz;

    {
        UINT32 curTxTail = AdspRd32(smemBase, descOff + 0x00U);
        UINT32 curTxHead = AdspRd32(smemBase, descOff + 0x04U);
        UINT32 curRxTail = AdspRd32(smemBase, descOff + 0x08U);
        UINT32 curRxHead = AdspRd32(smemBase, descOff + 0x0CU);
        /*
         * If ADSP/UEFI already advanced tx_tail (curTxTail != 0 and < fifoSz),
         * align tx_head = curTxTail so ADSP reads our CMD_VERSION right away!
         * Otherwise initialize fresh pointers to 0.
         */
        if (curTxTail != 0U && curTxTail < fifoSz && (curTxTail & 7U) == 0U) {
            UINT32 lcid;
            if (curTxHead != curTxTail) {
                AdspWr32(smemBase, descOff + 0x04U, curTxTail);
            }
            /*
             * Live driver reload on an already-active GLINK session:
             * close all prior LocalCid 1..UKE_ADSP_MAX_CHANNELS (including FastRPC ch 4)
             * so ADSP cleanly tears down stale channels before CMD_VERSION re-negotiation.
             */
            AdspBarrier();
            for (lcid = 1U; lcid <= UKE_ADSP_MAX_CHANNELS; ++lcid) {
                (void)GlinkSendCmd(g, (UINT16)UKE_ADSP_GLINK_CMD_CLOSE, (UINT16)lcid, 0U);
            }
            if (g->Ops.DelayUs != 0) {
                g->Ops.DelayUs(g->Ops.UserCtx, 50000U);
            }
        } else {
            AdspWr32(smemBase, descOff + 0x04U, 0U);
        }
        /* Query actual SMEM item 480 RX FIFO size before validating curRxTail/curRxHead */
        {
            UINT32 rxOff = 0U, rxSz = 0U;
            UINT32 rxBound = UKE_ADSP_GLINK_FIFO_SIZE;
            if (UkeAdspSmemGetItem(smemBase, smemSize, UKE_ADSP_SMEM_HOST_ADSP,
                                   UKE_ADSP_SMEM_ITEM_GLINK_RX, &rxOff, &rxSz) == UKE_ADSP_OK && rxSz >= 64U) {
                g->RxFifoOffset = rxOff;
                g->RxFifoSize   = rxSz;
                rxBound         = rxSz;
            }
            if (curRxTail >= rxBound || (curRxTail & 7U) != 0U) {
                AdspWr32(smemBase, descOff + 0x08U, (curRxHead < rxBound && (curRxHead & 7U) == 0U) ? curRxHead : 0U);
            }
        }
        AdspBarrier();
    }

    err = GlinkSendCmd(g, (UINT16)UKE_ADSP_GLINK_CMD_VERSION, (UINT16)UKE_ADSP_GLINK_VER_1, UKE_ADSP_GLINK_LOCAL_FEATS);
    if (err == UKE_ADSP_OK) {
        g->VersionSent = 1U;
    }
    return err;
}

UINT32 UkeAdspGlinkRegisterChannel(
    UKE_ADSP_GLINK_CTX *g,
    UINT32 chIdx,
    const char *name,
    UINT32 initiator,
    UINT32 intentSize,
    UINT32 intentCount,
    UINT8 *intentStorage,
    UKE_ADSP_GLINK_STATE_FN onState,
    UKE_ADSP_GLINK_RX_FN onRx,
    void *clientCtx
)
{
    UKE_ADSP_GLINK_CH *ch;
    UINT32 i, nlen;

    if (g == 0 || chIdx >= UKE_ADSP_MAX_CHANNELS || name == 0 || intentSize == 0U ||
        intentCount == 0U || intentCount > UKE_ADSP_GLINK_MAX_LOCAL_INT || intentStorage == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    nlen = AdspStrLen(name, UKE_ADSP_GLINK_NAME_MAX - 1U);
    if (nlen == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }

    ch = &g->Channels[chIdx];
    AdspZeroMem(ch, (UINT32)sizeof(*ch));
    AdspCopyMem(ch->Name, name, nlen);
    ch->Name[nlen]       = '\0';
    ch->Registered       = 1U;
    ch->Initiator        = initiator ? 1U : 0U;
    ch->LocalCid         = chIdx + 1U;
    ch->LocalIntentCount = intentCount;
    ch->OnState          = onState;
    ch->OnRx             = onRx;
    ch->ClientCtx        = clientCtx;

    for (i = 0U; i < intentCount; ++i) {
        ch->LocalIntents[i].Liid        = i + 1U;
        ch->LocalIntents[i].Size        = intentSize;
        ch->LocalIntents[i].Buffer      = intentStorage + (i * intentSize);
        ch->LocalIntents[i].ReceivedLen = 0U;
    }

    if (g->VersionAgreed != 0U && ch->Initiator != 0U) {
        (void)GlinkSendOpen(g, ch);
    }
    return UKE_ADSP_OK;
}

static void AppendUnknownName(UKE_ADSP_GLINK_CTX *g, const char *name)
{
    UINT32 cur = AdspStrLen(g->UnknownNames, (UINT32)sizeof(g->UnknownNames) - 1U);
    UINT32 nameLen = AdspStrLen(name, UKE_ADSP_GLINK_NAME_MAX - 1U);
    UINT32 pos = 0U;
    UINT32 i;

    if (nameLen == 0U) {
        return;
    }
    /* Deduplicate repeated unknown channel opens so UnknownNames[64] is never saturated by duplicates. */
    while (pos < cur) {
        UINT32 segStart = pos;
        while (pos < cur && g->UnknownNames[pos] != ',') {
            pos++;
        }
        if ((pos - segStart) == nameLen) {
            UINT32 match = 1U;
            for (i = 0U; i < nameLen; ++i) {
                if (g->UnknownNames[segStart + i] != name[i]) {
                    match = 0U;
                    break;
                }
            }
            if (match != 0U) {
                return;
            }
        }
        if (pos < cur && g->UnknownNames[pos] == ',') {
            pos++;
        }
    }
    if (cur > 0U && cur + 1U < (UINT32)sizeof(g->UnknownNames)) {
        g->UnknownNames[cur++] = ',';
    }
    for (i = 0U; name[i] != '\0' && cur + 1U < (UINT32)sizeof(g->UnknownNames); ++i) {
        g->UnknownNames[cur++] = name[i];
    }
    g->UnknownNames[cur] = '\0';
}

UINT32 UkeAdspGlinkPollRx(UKE_ADSP_GLINK_CTX *g)
{
    UINT32 processed;
    UINT32 rc = UKE_ADSP_OK;
    if (g == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    if (g->Fatal != 0U) {
        return UKE_ADSP_ERR_LINK_LOST;
    }
    if (g->InPollRx != 0U) {
        return UKE_ADSP_OK;
    }
    g->InPollRx = 1U;
    g->MoreRxPending = 0U;

    GlinkDrainCtrlQueue(g);
    {
        UINT32 ci;
        for (ci = 0U; ci < UKE_ADSP_MAX_CHANNELS; ++ci) {
            UKE_ADSP_GLINK_CH *ch = &g->Channels[ci];
            if (ch->Registered != 0U && ch->LocalOpenAcked != 0U && g->CtrlQCount == 0U) {
                GlinkPostLocalIntents(g, ch);
            }
        }
    }

    for (processed = 0U; processed < UKE_ADSP_GLINK_RX_BATCH; ++processed) {
        UINT32 avail = GlinkRxAvail(g);
        UINT8 hdr[8];
        UINT16 cmd, p1;
        UINT32 p2;

        if (avail < 8U) {
            break;
        }
        AdspBarrier();
        GlinkRxPeek(g, hdr, 0U, 8U);
        cmd = RdLe16(hdr + 0U);
        p1  = RdLe16(hdr + 2U);
        p2  = RdLe32(hdr + 4U);

        switch (cmd) {
        case UKE_ADSP_GLINK_CMD_VERSION:
            GlinkRxAdvance(g, 8U);
            g->NegotiatedFeatures = p2 & UKE_ADSP_GLINK_LOCAL_FEATS;
            GlinkSendCmdReliable(g, (UINT16)UKE_ADSP_GLINK_CMD_VERSION_ACK, (UINT16)UKE_ADSP_GLINK_VER_1, g->NegotiatedFeatures);
            g->VersionAgreed = 1U;
            GlinkStartInitiators(g);
            break;

        case UKE_ADSP_GLINK_CMD_VERSION_ACK:
            GlinkRxAdvance(g, 8U);
            g->NegotiatedFeatures = p2 & UKE_ADSP_GLINK_LOCAL_FEATS;
            g->VersionAgreed = 1U;
            GlinkStartInitiators(g);
            break;

        case UKE_ADSP_GLINK_CMD_OPEN: {
            UINT32 msgLen;
            char nameBuf[68];
            UINT32 readLen;
            UINT32 i, matched = 0U;

            if (p2 > 256U || (UINT64)8ULL + (UINT64)p2 + 7ULL > (UINT64)g->RxFifoSize) {
                GlinkRxAdvance(g, avail);
                rc = UKE_ADSP_ERR_CORRUPT;
                goto poll_exit;
            }
            msgLen = (8U + p2 + 7U) & ~7U;
            if (avail < msgLen) {
                goto poll_exit;
            }
            readLen = (p2 > 64U) ? 64U : p2;
            AdspZeroMem(nameBuf, (UINT32)sizeof(nameBuf));
            if (readLen > 0U) {
                GlinkRxPeek(g, (UINT8 *)nameBuf, 8U, readLen);
            }
            nameBuf[64] = '\0';
            GlinkRxAdvance(g, 8U + p2);

            for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
                UKE_ADSP_GLINK_CH *ch = &g->Channels[i];
                if (ch->Registered != 0U && AdspStrEq(ch->Name, nameBuf) != 0) {
                    ch->RemoteCid  = (UINT32)p1;
                    ch->RemoteOpen = 1U;
                    GlinkSendCmdReliable(g, (UINT16)UKE_ADSP_GLINK_CMD_OPEN_ACK, p1, 0U);
                    if (ch->LocalOpenSent == 0U) {
                        (void)GlinkSendOpen(g, ch);
                    }
                    GlinkMaybeBringUp(ch, i);
                    matched = 1U;
                    break;
                }
            }
            if (matched == 0U) {
                g->UnknownOpenCount++;
                AppendUnknownName(g, nameBuf);
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_OPEN_ACK: {
            UINT32 idx = 0U;
            UKE_ADSP_GLINK_CH *ch = GlinkFindByLocalCid(g, (UINT32)p1, &idx);
            GlinkRxAdvance(g, 8U);
            if (ch != 0) {
                ch->LocalOpenAcked = 1U;
                GlinkPostLocalIntents(g, ch);
                GlinkMaybeBringUp(ch, idx);
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_CLOSE: {
            UINT32 idx = 0U;
            UKE_ADSP_GLINK_CH *ch = GlinkFindByRemoteCid(g, (UINT32)p1, &idx);
            GlinkRxAdvance(g, 8U);
            if (ch != 0) {
                UINT32 wasUp = ch->Up;
                /* ADSP-G8: Full per-channel state reset on CMD_CLOSE for clean reopen & SSR. */
                GlinkResetChannelState(ch);
                if (wasUp != 0U && ch->OnState != 0) {
                    ch->OnState(ch->ClientCtx, idx, 0U);
                }
            }
            GlinkSendCmdReliable(g, (UINT16)UKE_ADSP_GLINK_CMD_CLOSE_ACK, p1, 0U);
            break;
        }

        case UKE_ADSP_GLINK_CMD_RX_INTENT: {
            UINT32 count = p2;
            UINT32 msgLen, k, maxCount;
            UKE_ADSP_GLINK_CH *ch;
            maxCount = (g->RxFifoSize >= 8U) ? ((g->RxFifoSize - 8U) / 8U) : 0U;
            if (count > maxCount) {
                GlinkRxAdvance(g, avail);
                rc = UKE_ADSP_ERR_CORRUPT;
                goto poll_exit;
            }
            msgLen = 8U + (count * 8U);
            if (avail < msgLen) {
                goto poll_exit;
            }
            ch = GlinkFindByRemoteCid(g, (UINT32)p1, 0);
            if (count <= 64U) {
                for (k = 0U; k < count; ++k) {
                    UINT8 pair[8];
                    UINT32 size;

                    GlinkRxPeek(g, pair, 8U + (k * 8U), 8U);
                    size = RdLe32(pair + 0U);
                    if (ch != 0 && GlinkRecordRemoteIntent(ch, RdLe32(pair + 4U), size) != 0U &&
                        ch->IntentReqPending != 0U && size >= ch->IntentReqSize) {
                        ch->IntentReqHasCredit = 1U;
                        if (ch->IntentReqAck == UKE_ADSP_INTENT_ACK_GRANTED) {
                            GlinkClearIntentRequest(ch);
                        }
                    }
                }
            }
            GlinkRxAdvance(g, msgLen);
            break;
        }

        case UKE_ADSP_GLINK_CMD_RX_DONE:
        case UKE_ADSP_GLINK_CMD_RX_DONE_REUSE: {
            UKE_ADSP_GLINK_CH *ch = GlinkFindByRemoteCid(g, (UINT32)p1, 0);
            GlinkRxAdvance(g, 8U);
            if (ch != 0) {
                GlinkReleaseRemoteIntent(ch, p2, (cmd == UKE_ADSP_GLINK_CMD_RX_DONE_REUSE) ? 1U : 0U);
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_RX_INTENT_REQ: {
            UKE_ADSP_GLINK_CH *ch = GlinkFindByRemoteCid(g, (UINT32)p1, 0);
            GlinkDrainCtrlQueue(g);
            if (ch != 0 && g->CtrlQCount == UKE_ADSP_GLINK_CTRL_Q_DEPTH) {
                goto poll_exit;
            }
            GlinkRxAdvance(g, 8U);
            if (ch != 0) {
                UINT32 granted = 0U, k;
                /* An already advertised credit is not a response to this request. */
                if (p2 != 0U && ch->LocalOpenAcked != 0U && g->CtrlQCount == 0U) {
                    for (k = 0U; k < ch->LocalIntentCount; ++k) {
                        UKE_ADSP_GLINK_LOCAL_INTENT *intent = &ch->LocalIntents[k];
                        if (intent->Size >= p2 && intent->State == UKE_ADSP_INTENT_UNPOSTED) {
                            granted = GlinkAdvertiseIntent(g, ch, intent);
                            break;
                        }
                    }
                }
                /* Linux qcom_glink_native.c: RX_INTENT_REQ_ACK param1 MUST be channel->lcid! */
                GlinkSendCmdReliable(g, (UINT16)UKE_ADSP_GLINK_CMD_RX_INTENT_ACK, (UINT16)ch->LocalCid, granted);
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_RX_INTENT_ACK: {
            /* Remote puts its own lcid (our RemoteCid) in param1; fall back to LocalCid for peer quirks. */
            UKE_ADSP_GLINK_CH *ch = GlinkFindByRemoteCid(g, (UINT32)p1, 0);
            if (ch == 0) {
                ch = GlinkFindByLocalCid(g, (UINT32)p1, 0);
            }
            GlinkRxAdvance(g, 8U);
            if (ch != 0 && ch->IntentReqPending != 0U) {
                if (p2 == 0U) {
                    ch->IntentReqAck = UKE_ADSP_INTENT_ACK_REJECTED;
                    ch->IntentReqDeadlineMs = GlinkNowMs(g) + UKE_ADSP_GLINK_INTENT_RETRY_MS;
                } else if (ch->IntentReqHasCredit != 0U) {
                    GlinkClearIntentRequest(ch);
                } else {
                    ch->IntentReqAck = UKE_ADSP_INTENT_ACK_GRANTED;
                }
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_TX_DATA:
        case UKE_ADSP_GLINK_CMD_TX_DATA_CONT: {
            UINT8 ext[8];
            UINT32 chunkSz, leftSz, wireLen, idx = 0U;
            UKE_ADSP_GLINK_CH *ch;
            UKE_ADSP_GLINK_LOCAL_INTENT *intent = 0;

            if (avail < 16U) {
                goto poll_exit;
            }
            GlinkRxPeek(g, ext, 8U, 8U);
            chunkSz = RdLe32(ext + 0U);
            leftSz  = RdLe32(ext + 4U);
            if ((UINT64)16ULL + (UINT64)chunkSz + 7ULL > (UINT64)g->RxFifoSize) {
                GlinkRxAdvance(g, avail);
                rc = UKE_ADSP_ERR_CORRUPT;
                goto poll_exit;
            }
            wireLen = (16U + chunkSz + 7U) & ~7U;
            if (avail < wireLen) {
                goto poll_exit;
            }

            ch = GlinkFindByRemoteCid(g, (UINT32)p1, &idx);
            if (ch != 0 && p2 >= 1U && p2 <= ch->LocalIntentCount) {
                UKE_ADSP_GLINK_LOCAL_INTENT *candidate = &ch->LocalIntents[p2 - 1U];
                UKE_ADSP_GLINK_LOCAL_STATE expected = cmd == UKE_ADSP_GLINK_CMD_TX_DATA ?
                    UKE_ADSP_INTENT_POSTED : UKE_ADSP_INTENT_RECEIVING;
                if (candidate->State == expected) {
                    intent = candidate;
                }
            }

            if (intent != 0) {
                if (cmd == UKE_ADSP_GLINK_CMD_TX_DATA) {
                    intent->State = UKE_ADSP_INTENT_RECEIVING;
                    intent->ReceivedLen = 0U;
                    intent->Overflowed  = 0U;
                }
                if (intent->Overflowed == 0U &&
                    ((UINT64)intent->ReceivedLen + (UINT64)chunkSz) <= (UINT64)intent->Size) {
                    GlinkRxPeek(g, intent->Buffer + intent->ReceivedLen, 16U, chunkSz);
                    intent->ReceivedLen += chunkSz;
                } else {
                    intent->Overflowed = 1U;
                }
            }

            GlinkRxAdvance(g, 16U + chunkSz);
            g->RxMsgs++;

            if (ch != 0 && intent != 0 && leftSz == 0U) {
                UINT32 pktLen     = intent->ReceivedLen;
                UINT32 overflowed = intent->Overflowed;
                UINT32 reuse      = (g->NegotiatedFeatures & UKE_ADSP_GLINK_FEAT_REUSE) ? 1U : 0U;

                intent->ReceivedLen = 0U;
                intent->Overflowed  = 0U;
                if (overflowed != 0U) {
                    g->RxOverflowDrops++;
                } else if (ch->OnRx != 0 && pktLen > 0U) {
                    ch->OnRx(ch->ClientCtx, idx, intent->Buffer, pktLen);
                }
                intent->State = reuse ? UKE_ADSP_INTENT_DONE_REUSE : UKE_ADSP_INTENT_DONE;
                if (g->CtrlQCount == 0U) {
                    GlinkPostLocalIntents(g, ch);
                }
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_TX_ZERO_COPY:
            if (avail < 24U) { goto poll_exit; }
            GlinkRxAdvance(g, 24U);
            break;

        case UKE_ADSP_GLINK_CMD_READ_NOTIF:
            GlinkRxAdvance(g, 8U);
            AdspKickIpcc(g->IpccBase, g->IpccSize, &g->Ops, UKE_ADSP_IPCC_CLIENT_LPASS, UKE_ADSP_IPCC_SIG_GLINK);
            break;

        case UKE_ADSP_GLINK_CMD_CLOSE_ACK: {
            UINT32 idx = 0U;
            UKE_ADSP_GLINK_CH *ch = GlinkFindByLocalCid(g, (UINT32)p1, &idx);
            GlinkRxAdvance(g, 8U);
            if (ch != 0) {
                UINT32 wasUp = ch->Up;
                GlinkResetChannelState(ch);
                if (wasUp != 0U && ch->OnState != 0) {
                    ch->OnState(ch->ClientCtx, idx, 0U);
                }
            }
            break;
        }

        case UKE_ADSP_GLINK_CMD_SIGNALS:
            GlinkRxAdvance(g, 8U);
            break;

        default:
            g->UnknownCmdCount++;
            GlinkRxAdvance(g, 8U);
            break;
        }
    }

poll_exit:
    if (processed == UKE_ADSP_GLINK_RX_BATCH) {
        g->MoreRxPending = GlinkRxCanContinue(g);
    }
    g->InPollRx = 0U;
    return rc;
}

UINT32 UkeAdspGlinkTrySend(
    UKE_ADSP_GLINK_CTX *g,
    UINT32 chIdx,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UKE_ADSP_GLINK_CH *ch;
    UKE_ADSP_GLINK_REMOTE_INTENT *best = 0;
    UINT32 i, sent = 0U;

    if (g == 0 || chIdx >= UKE_ADSP_MAX_CHANNELS || payload == 0 || payloadLen == 0U) {
        return UKE_ADSP_ERR_INVALID;
    }
    if (g->Fatal != 0U) {
        return UKE_ADSP_ERR_LINK_LOST;
    }
    ch = &g->Channels[chIdx];
    if (ch->Registered == 0U || ch->Up == 0U) {
        return UKE_ADSP_ERR_NOT_OPEN;
    }

    for (i = 0U; i < UKE_ADSP_GLINK_MAX_REMOTE_INT; ++i) {
        UKE_ADSP_GLINK_REMOTE_INTENT *r = &ch->RemoteIntents[i];
        if (r->Valid != 0U && r->InUse == 0U && r->Size >= payloadLen) {
            if (best == 0 || r->Size < best->Size) {
                best = r;
            }
        }
    }
    if (best == 0) {
        UINT64 now = GlinkNowMs(g);

        if (ch->IntentReqPending != 0U && now >= ch->IntentReqDeadlineMs) {
            GlinkClearIntentRequest(ch);
        }
        if (ch->IntentReqPending == 0U) {
            GlinkDrainCtrlQueue(g);
            if (GlinkSendCmd(g, (UINT16)UKE_ADSP_GLINK_CMD_RX_INTENT_REQ, (UINT16)ch->LocalCid, payloadLen) == UKE_ADSP_OK) {
                ch->IntentReqPending = 1U;
                ch->IntentReqSize = payloadLen;
                ch->IntentReqDeadlineMs = now + UKE_ADSP_GLINK_INTENT_WAIT_MS;
            }
        }
        return UKE_ADSP_ERR_AGAIN;
    }

    GlinkDrainCtrlQueue(g);

    /* ADSP-G9: Upfront FIFO space reservation across ALL chunks so multi-chunk TX
     * never writes chunk 0 and then leaks best->InUse=1 on chunk 1 ERR_AGAIN. */
    {
        UINT32 remCheck = payloadLen;
        UINT32 totalNeeded = 0U;
        while (remCheck > 0U) {
            UINT32 c = (remCheck > UKE_ADSP_GLINK_MAX_CHUNK) ? UKE_ADSP_GLINK_MAX_CHUNK : remCheck;
            totalNeeded += (16U + c + 7U) & ~7U;
            remCheck -= c;
        }
        if (totalNeeded >= g->TxFifoSize) {
            return UKE_ADSP_ERR_INVALID;
        }
        if (GlinkTxAvail(g) < totalNeeded) {
            return UKE_ADSP_ERR_AGAIN;
        }
    }

    best->InUse = 1U;
    while (sent < payloadLen) {
        UINT32 remain  = payloadLen - sent;
        UINT32 chunkSz = (remain > UKE_ADSP_GLINK_MAX_CHUNK) ? UKE_ADSP_GLINK_MAX_CHUNK : remain;
        UINT32 leftSz  = remain - chunkSz;
        UINT16 cmd     = (sent == 0U) ? (UINT16)UKE_ADSP_GLINK_CMD_TX_DATA : (UINT16)UKE_ADSP_GLINK_CMD_TX_DATA_CONT;
        UINT8 hdr[16];
        UINT32 err;

        WrLe16(hdr + 0U, cmd);
        WrLe16(hdr + 2U, (UINT16)ch->LocalCid);
        WrLe32(hdr + 4U, best->Riid);
        WrLe32(hdr + 8U, chunkSz);
        WrLe32(hdr + 12U, leftSz);

        err = GlinkTxWrite(g, hdr, 16U, payload + sent, chunkSz);
        if (err != UKE_ADSP_OK) {
            if (sent == 0U) {
                best->InUse = 0U;
            }
            return err;
        }
        sent += chunkSz;
    }
    return UKE_ADSP_OK;
}

UINT32 UkeAdspGlinkGetUpMask(const UKE_ADSP_GLINK_CTX *g)
{
    UINT32 mask = 0U, i;
    if (g == 0) {
        return 0U;
    }
    for (i = 0U; i < UKE_ADSP_MAX_CHANNELS; ++i) {
        if (g->Channels[i].Registered != 0U && g->Channels[i].Up != 0U) {
            mask |= (1U << i);
        }
    }
    return mask;
}

/* =========================================================================
 * GPR (Generic Packet Router) Codec
 * ========================================================================= */

UINT32 UkeGprEncode(
    UINT8 *outBuf,
    UINT32 outCap,
    const UKE_GPR_PACKET *pkt,
    const void *payload,
    UINT32 payloadBytes
)
{
    UINT32 totalSize;
    if (outBuf == 0 || pkt == 0 || (payloadBytes > 0U && payload == 0)) {
        return 0U;
    }
    totalSize = UKE_GPR_HEADER_BYTES + payloadBytes;
    if (totalSize > outCap) {
        return 0U;
    }
    WrLe32(outBuf + 0U, (UKE_GPR_VERSION & 0xFU) | ((UKE_GPR_HEADER_BYTES / 4U) << 4U) | (totalSize << 8U));
    WrLe32(outBuf + 4U, (pkt->DstDomain & 0xFFU) | ((pkt->SrcDomain & 0xFFU) << 8U));
    WrLe32(outBuf + 8U, pkt->SrcPort);
    WrLe32(outBuf + 12U, pkt->DstPort);
    WrLe32(outBuf + 16U, pkt->Token);
    WrLe32(outBuf + 20U, pkt->Opcode);
    if (payloadBytes > 0U) {
        AdspCopyMem(outBuf + UKE_GPR_HEADER_BYTES, payload, payloadBytes);
    }
    return totalSize;
}

UINT32 UkeGprDecode(
    const UINT8 *inBuf,
    UINT32 inLen,
    UKE_GPR_PACKET *outPkt
)
{
    UINT32 w0, w1;
    if (inBuf == 0 || outPkt == 0 || inLen < UKE_GPR_HEADER_BYTES) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(outPkt, (UINT32)sizeof(*outPkt));
    w0 = RdLe32(inBuf + 0U);
    w1 = RdLe32(inBuf + 4U);
    outPkt->Version     = w0 & 0xFU;
    outPkt->HeaderBytes = ((w0 >> 4U) & 0xFU) * 4U;
    outPkt->Size        = w0 >> 8U;
    if (outPkt->Version != UKE_GPR_VERSION ||
        outPkt->HeaderBytes < UKE_GPR_HEADER_BYTES ||
        outPkt->Size < outPkt->HeaderBytes ||
        outPkt->Size > inLen) {
        return UKE_ADSP_ERR_CORRUPT;
    }
    outPkt->DstDomain    = w1 & 0xFFU;
    outPkt->SrcDomain    = (w1 >> 8U) & 0xFFU;
    outPkt->SrcPort      = RdLe32(inBuf + 8U);
    outPkt->DstPort      = RdLe32(inBuf + 12U);
    outPkt->Token        = RdLe32(inBuf + 16U);
    outPkt->Opcode       = RdLe32(inBuf + 20U);
    outPkt->Payload      = inBuf + outPkt->HeaderBytes;
    outPkt->PayloadBytes = outPkt->Size - outPkt->HeaderBytes;
    return UKE_ADSP_OK;
}

/* =========================================================================
 * QCOM Service Locator (SERVREG_LOC 64:0x0101) QMI Responder
 * ========================================================================= */

typedef struct _UKE_PD_DOMAIN_DEF {
    const char *DomainName;
    UINT32      InstanceId;
    const char *ExtraService;
} UKE_PD_DOMAIN_DEF;

/* Xiaomi Pad 7 (SM7675 / uke) protection domains matching adspr.jsn, adspua.jsn & UniXNU-uke */
static const UKE_PD_DOMAIN_DEF gUkePdDomains[] = {
    { "msm/adsp/audio_pd",   74U,  "avs/audio" },
    { "msm/adsp/root_pd",    74U,  0 },
    { "msm/adsp/charger_pd", 74U,  0 },
    { "msm/adsp/sensor_pd",  74U,  0 },
    { "msm/cdsp/root_pd",    76U,  0 },
    { "msm/modem/root_pd",   180U, "gps/gps_service" },
};

static int QmiParseReq(
    const UINT8 *buf,
    UINT32 len,
    UINT16 *outTxn,
    UINT16 *outMsgId,
    const UINT8 **outTlvs,
    UINT32 *outTlvLen
)
{
    UINT16 bodyLen;
    if (buf == 0 || len < 7U || buf[0] != 0U) {
        return 0;
    }
    *outTxn   = RdLe16(buf + 1U);
    *outMsgId = RdLe16(buf + 3U);
    bodyLen   = RdLe16(buf + 5U);
    if ((7U + (UINT32)bodyLen) > len) {
        return 0;
    }
    *outTlvs   = buf + 7U;
    *outTlvLen = (UINT32)bodyLen;
    return 1;
}

static const UINT8 *QmiFindTlv(const UINT8 *tlvs, UINT32 tlvLen, UINT8 type, UINT16 *outLen)
{
    UINT32 pos = 0U;
    while ((pos + 3U) <= tlvLen) {
        UINT8 t  = tlvs[pos];
        UINT16 l = RdLe16(tlvs + pos + 1U);
        pos += 3U;
        if ((pos + (UINT32)l) > tlvLen) {
            return 0;
        }
        if (t == type) {
            if (outLen != 0) { *outLen = l; }
            return tlvs + pos;
        }
        pos += (UINT32)l;
    }
    return 0;
}

UINT32 UkeAdspServlocAnswer(
    const UINT8 *reqBuf,
    UINT32 reqLen,
    UINT8 *outRsp,
    UINT32 outCap
)
{
    UINT16 txn = 0U, msgId = 0U;
    const UINT8 *tlvs = 0;
    UINT32 tlvLen = 0U;
    UINT32 pos = 7U;

    if (outRsp == 0 || outCap < 32U) {
        return 0U;
    }
    if (!QmiParseReq(reqBuf, reqLen, &txn, &msgId, &tlvs, &tlvLen)) {
        return 0U;
    }

    if (msgId == UKE_QMI_SERVREG_PFR) {
        /* PFR response: QMI result = SUCCESS */
        outRsp[pos++] = 0x02U;
        WrLe16(outRsp + pos, 4U); pos += 2U;
        WrLe16(outRsp + pos, 0U); pos += 2U;
        WrLe16(outRsp + pos, 0U); pos += 2U;
    } else if (msgId == UKE_QMI_SERVREG_GET_DOMAIN_LIST) {
        UINT16 nameLen = 0U, offLen = 0U;
        const UINT8 *nameRaw = QmiFindTlv(tlvs, tlvLen, 0x01U, &nameLen);
        const UINT8 *offRaw  = QmiFindTlv(tlvs, tlvLen, 0x10U, &offLen);
        UINT32 offset = (offRaw != 0 && offLen >= 4U) ? RdLe32(offRaw) : 0U;
        char svcName[128];
        UINT32 matchedIdx[8];
        UINT32 totalMatched = 0U;
        UINT32 i;

        AdspZeroMem(svcName, (UINT32)sizeof(svcName));
        if (nameRaw != 0) {
            UINT32 cp = (nameLen >= (UINT32)sizeof(svcName)) ? ((UINT32)sizeof(svcName) - 1U) : (UINT32)nameLen;
            AdspCopyMem(svcName, nameRaw, cp);
            svcName[cp] = '\0';
        }

        for (i = 0U; i < (UINT32)(sizeof(gUkePdDomains) / sizeof(gUkePdDomains[0])); ++i) {
            const UKE_PD_DOMAIN_DEF *d = &gUkePdDomains[i];
            int hit = (AdspStrEq(svcName, "tms/servreg") != 0) ||
                      (d->ExtraService != 0 && AdspStrEq(svcName, d->ExtraService) != 0);
            if (hit && totalMatched < 8U) {
                matchedIdx[totalMatched++] = i;
            }
        }

        /* TLV 0x02: QMI result = {0, 0} */
        outRsp[pos++] = 0x02U;
        WrLe16(outRsp + pos, 4U); pos += 2U;
        WrLe16(outRsp + pos, 0U); pos += 2U;
        WrLe16(outRsp + pos, 0U); pos += 2U;

        /* TLV 0x10: total_domains (u16) */
        outRsp[pos++] = 0x10U;
        WrLe16(outRsp + pos, 2U); pos += 2U;
        WrLe16(outRsp + pos, (UINT16)totalMatched); pos += 2U;

        /* TLV 0x11: db_revision (u16 = 1) */
        outRsp[pos++] = 0x11U;
        WrLe16(outRsp + pos, 2U); pos += 2U;
        WrLe16(outRsp + pos, 1U); pos += 2U;

        /* TLV 0x12: domain_list (only if entries remain past offset) */
        if (offset < totalMatched) {
            UINT32 count = totalMatched - offset;
            UINT32 listLenPos;
            UINT32 bodyStart;

            if ((pos + 4U) > outCap) { return 0U; }
            outRsp[pos++] = 0x12U;
            listLenPos = pos;
            pos += 2U;
            bodyStart = pos;
            outRsp[pos++] = (UINT8)count;

            for (i = offset; i < totalMatched; ++i) {
                const UKE_PD_DOMAIN_DEF *d = &gUkePdDomains[matchedIdx[i]];
                UINT32 dlen = AdspStrLen(d->DomainName, 255U);
                if ((pos + 1U + dlen + 4U + 1U + 4U) > outCap) {
                    return 0U;
                }
                outRsp[pos++] = (UINT8)dlen;
                AdspCopyMem(outRsp + pos, d->DomainName, dlen);
                pos += dlen;
                WrLe32(outRsp + pos, d->InstanceId); pos += 4U;
                outRsp[pos++] = 0U; /* service_data_valid = 0 */
                WrLe32(outRsp + pos, 0U); pos += 4U; /* service_data = 0 */
            }
            WrLe16(outRsp + listLenPos, (UINT16)(pos - bodyStart));
        }
    } else {
        return 0U;
    }

    outRsp[0] = 0x02U; /* QMI_RESPONSE */
    WrLe16(outRsp + 1U, txn);
    WrLe16(outRsp + 3U, msgId);
    WrLe16(outRsp + 5U, (UINT16)(pos - 7U));
    return pos;
}

/* =========================================================================
 * QRTR v1 Router
 * ========================================================================= */

static UINT32 QrtrSendRaw(
    UKE_ADSP_QRTR_CTX *q,
    UINT32 type,
    UINT32 srcPort,
    UINT32 dstNode,
    UINT32 dstPort,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UINT8 *wire;
    UINT32 paddedLen, totalLen, pad, err;

    if (q == 0 || q->TxFn == 0 || payload == 0 || payloadLen == 0U ||
        payloadLen > UKE_ADSP_MAX_IOCTL_PAYLOAD) {
        return UKE_ADSP_ERR_INVALID;
    }

    wire      = q->TxWireBuf;
    paddedLen = (payloadLen + 3U) & ~3U;
    totalLen  = UKE_ADSP_QRTR_HDR_V1_BYTES + paddedLen;

    WrLe32(wire + 0x00U, UKE_ADSP_QRTR_VER_1);
    WrLe32(wire + 0x04U, type);
    WrLe32(wire + 0x08U, q->LocalNode);
    WrLe32(wire + 0x0CU, srcPort);
    WrLe32(wire + 0x10U, 0U);
    WrLe32(wire + 0x14U, payloadLen);
    WrLe32(wire + 0x18U, dstNode);
    WrLe32(wire + 0x1CU, dstPort);

    AdspCopyMem(wire + UKE_ADSP_QRTR_HDR_V1_BYTES, payload, payloadLen);
    pad = paddedLen - payloadLen;
    if (pad > 0U) {
        AdspZeroMem(wire + UKE_ADSP_QRTR_HDR_V1_BYTES + payloadLen, pad);
    }

    err = q->TxFn(q->UserCtx, wire, totalLen);
    if (err == UKE_ADSP_OK) {
        q->TxPackets++;
    }
    return err;
}

static UINT32 QrtrAnnounceServloc(UKE_ADSP_QRTR_CTX *q, UINT32 dstNode)
{
    UINT8 ctrl[UKE_ADSP_QRTR_CTRL_BYTES];
    AdspZeroMem(ctrl, (UINT32)sizeof(ctrl));
    WrLe32(ctrl + 0x00U, UKE_ADSP_QRTR_TYPE_NEW_SERVER);
    WrLe32(ctrl + 0x04U, UKE_QMI_SERVREG_LOC_SERVICE);
    WrLe32(ctrl + 0x08U, UKE_QMI_SERVREG_LOC_INSTANCE);
    WrLe32(ctrl + 0x0CU, q->LocalNode);
    WrLe32(ctrl + 0x10U, UKE_ADSP_QRTR_SERVLOC_PORT);
    return QrtrSendRaw(q, UKE_ADSP_QRTR_TYPE_NEW_SERVER, UKE_ADSP_QRTR_PORT_CTRL,
                       dstNode, UKE_ADSP_QRTR_PORT_CTRL, ctrl, UKE_ADSP_QRTR_CTRL_BYTES);
}

UINT32 UkeAdspQrtrAnnounceTftp(UKE_ADSP_QRTR_CTX *q, UINT32 dstNode)
{
    UINT8 ctrl[UKE_ADSP_QRTR_CTRL_BYTES];
    if (q == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(ctrl, (UINT32)sizeof(ctrl));
    WrLe32(ctrl + 0x00U, UKE_ADSP_QRTR_TYPE_NEW_SERVER);
    WrLe32(ctrl + 0x04U, UKE_QMI_TFTP_SERVICE);
    WrLe32(ctrl + 0x08U, UKE_QMI_TFTP_INSTANCE);
    WrLe32(ctrl + 0x0CU, q->LocalNode);
    WrLe32(ctrl + 0x10U, UKE_ADSP_QRTR_TFTP_PORT);
    return QrtrSendRaw(q, UKE_ADSP_QRTR_TYPE_NEW_SERVER, UKE_ADSP_QRTR_PORT_CTRL,
                       dstNode, UKE_ADSP_QRTR_PORT_CTRL, ctrl, UKE_ADSP_QRTR_CTRL_BYTES);
}

void UkeAdspQrtrInit(
    UKE_ADSP_QRTR_CTX *q,
    UKE_ADSP_QRTR_TX_FN txFn,
    UKE_ADSP_QRTR_DATA_FN onData,
    void *userCtx
)
{
    if (q == 0) {
        return;
    }
    AdspZeroMem(q, (UINT32)sizeof(*q));
    q->LocalNode  = UKE_ADSP_QRTR_LOCAL_NODE;
    q->RemoteNode = UKE_ADSP_QRTR_NODE_BCAST;
    q->TxFn       = txFn;
    q->OnData     = onData;
    q->UserCtx    = userCtx;
}

UINT32 UkeAdspQrtrStart(UKE_ADSP_QRTR_CTX *q)
{
    UINT8 ctrl[UKE_ADSP_QRTR_CTRL_BYTES];
    UINT32 err;
    if (q == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    AdspZeroMem(ctrl, (UINT32)sizeof(ctrl));
    WrLe32(ctrl + 0x00U, UKE_ADSP_QRTR_TYPE_HELLO);
    err = QrtrSendRaw(q, UKE_ADSP_QRTR_TYPE_HELLO, UKE_ADSP_QRTR_PORT_CTRL,
                      UKE_ADSP_QRTR_NODE_BCAST, UKE_ADSP_QRTR_PORT_CTRL, ctrl, UKE_ADSP_QRTR_CTRL_BYTES);
    if (err == UKE_ADSP_OK) {
        q->HelloSent = 1U;
        (void)QrtrAnnounceServloc(q, UKE_ADSP_QRTR_NODE_BCAST);
        (void)UkeAdspQrtrAnnounceTftp(q, UKE_ADSP_QRTR_NODE_BCAST);
    }
    return err;
}

static UINT32 QrtrSignExt16(UINT16 v)
{
    return (v >= 0xFFFEU) ? (0xFFFF0000U | (UINT32)v) : (UINT32)v;
}

UINT32 UkeAdspQrtrReceive(
    UKE_ADSP_QRTR_CTX *q,
    const UINT8 *wire,
    UINT32 wireLen
)
{
    UKE_ADSP_QRTR_HDR hdr;
    const UINT8 *body = 0;
    UINT32 bodyLen = 0U;

    if (q == 0 || wire == 0 || wireLen < 16U || (wireLen & 3U) != 0U) {
        return UKE_ADSP_ERR_INVALID;
    }

    AdspZeroMem(&hdr, (UINT32)sizeof(hdr));
    if (wire[0] == UKE_ADSP_QRTR_VER_1) {
        if (wireLen < UKE_ADSP_QRTR_HDR_V1_BYTES) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        hdr.Version   = RdLe32(wire + 0x00U);
        hdr.Type      = RdLe32(wire + 0x04U);
        hdr.SrcNode   = RdLe32(wire + 0x08U);
        hdr.SrcPort   = RdLe32(wire + 0x0CU);
        hdr.ConfirmRx = RdLe32(wire + 0x10U);
        hdr.Size      = RdLe32(wire + 0x14U);
        hdr.DstNode   = RdLe32(wire + 0x18U);
        hdr.DstPort   = RdLe32(wire + 0x1CU);
        if (hdr.Version != UKE_ADSP_QRTR_VER_1 || hdr.Size == 0U ||
            ((UINT64)UKE_ADSP_QRTR_HDR_V1_BYTES + (((UINT64)hdr.Size + 3ULL) & ~3ULL)) > (UINT64)wireLen) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        body    = wire + UKE_ADSP_QRTR_HDR_V1_BYTES;
        bodyLen = hdr.Size;
    } else if (wire[0] == UKE_ADSP_QRTR_VER_3) {
        UINT32 hdrLen = 16U + (UINT32)wire[3];
        hdr.Version   = UKE_ADSP_QRTR_VER_3;
        hdr.Type      = (UINT32)wire[1];
        hdr.ConfirmRx = (UINT32)(wire[2] & 1U);
        hdr.Size      = RdLe32(wire + 4U);
        hdr.SrcNode   = QrtrSignExt16(RdLe16(wire + 8U));
        hdr.SrcPort   = QrtrSignExt16(RdLe16(wire + 10U));
        hdr.DstNode   = QrtrSignExt16(RdLe16(wire + 12U));
        hdr.DstPort   = QrtrSignExt16(RdLe16(wire + 14U));
        if (hdrLen > wireLen || hdr.Size == 0U ||
            ((UINT64)hdrLen + (((UINT64)hdr.Size + 3ULL) & ~3ULL)) > (UINT64)wireLen) {
            return UKE_ADSP_ERR_CORRUPT;
        }
        body    = wire + hdrLen;
        bodyLen = hdr.Size;
    } else {
        return UKE_ADSP_ERR_CORRUPT;
    }

    q->RxPackets++;

    if (hdr.ConfirmRx != 0U) {
        UINT8 resume[UKE_ADSP_QRTR_CTRL_BYTES];
        AdspZeroMem(resume, (UINT32)sizeof(resume));
        WrLe32(resume + 0x00U, UKE_ADSP_QRTR_TYPE_RESUME_TX);
        WrLe32(resume + 0x04U, (hdr.DstNode != 0U) ? hdr.DstNode : q->LocalNode);
        WrLe32(resume + 0x08U, hdr.DstPort);
        (void)QrtrSendRaw(q, UKE_ADSP_QRTR_TYPE_RESUME_TX, UKE_ADSP_QRTR_PORT_CTRL,
                          hdr.SrcNode, UKE_ADSP_QRTR_PORT_CTRL, resume, UKE_ADSP_QRTR_CTRL_BYTES);
    }

    switch (hdr.Type) {
    case UKE_ADSP_QRTR_TYPE_HELLO:
        q->HelloReceived = 1U;
        q->RemoteNode    = hdr.SrcNode;
        if (q->HelloSent == 0U) {
            (void)UkeAdspQrtrStart(q);
        }
        (void)QrtrAnnounceServloc(q, hdr.SrcNode);
        (void)UkeAdspQrtrAnnounceTftp(q, hdr.SrcNode);
        break;

    case UKE_ADSP_QRTR_TYPE_BYE:
        q->HelloReceived  = 0U;
        q->RemoteSvcCount = 0U;
        break;

    case UKE_ADSP_QRTR_TYPE_NEW_SERVER:
        if (bodyLen >= UKE_ADSP_QRTR_CTRL_BYTES) {
            UINT32 svc  = RdLe32(body + 0x04U);
            UINT32 inst = RdLe32(body + 0x08U);
            UINT32 node = RdLe32(body + 0x0CU);
            UINT32 port = RdLe32(body + 0x10U);
            UINT32 i, updated = 0U;
            for (i = 0U; i < q->RemoteSvcCount; ++i) {
                if (q->RemoteSvcs[i].Service == svc && q->RemoteSvcs[i].Instance == inst &&
                    q->RemoteSvcs[i].Node == node) {
                    q->RemoteSvcs[i].Port = port;
                    updated = 1U;
                    break;
                }
            }
            if (updated == 0U && q->RemoteSvcCount < UKE_ADSP_MAX_REMOTE_SVCS) {
                q->RemoteSvcs[q->RemoteSvcCount].Service  = svc;
                q->RemoteSvcs[q->RemoteSvcCount].Instance = inst;
                q->RemoteSvcs[q->RemoteSvcCount].Node     = node;
                q->RemoteSvcs[q->RemoteSvcCount].Port     = port;
                q->RemoteSvcCount++;
            }
        }
        break;

    case UKE_ADSP_QRTR_TYPE_DEL_SERVER:
        if (bodyLen >= UKE_ADSP_QRTR_CTRL_BYTES) {
            UINT32 svc  = RdLe32(body + 0x04U);
            UINT32 inst = RdLe32(body + 0x08U);
            UINT32 i;
            for (i = 0U; i < q->RemoteSvcCount; ++i) {
                if (q->RemoteSvcs[i].Service == svc && q->RemoteSvcs[i].Instance == inst) {
                    UINT32 j;
                    for (j = i; (j + 1U) < q->RemoteSvcCount; ++j) {
                        q->RemoteSvcs[j] = q->RemoteSvcs[j + 1U];
                    }
                    q->RemoteSvcCount--;
                    break;
                }
            }
        }
        break;

    case UKE_ADSP_QRTR_TYPE_NEW_LOOKUP:
        if (bodyLen >= UKE_ADSP_QRTR_CTRL_BYTES) {
            UINT32 svc = RdLe32(body + 0x04U);
            if (svc == UKE_QMI_SERVREG_LOC_SERVICE) {
                (void)QrtrAnnounceServloc(q, hdr.SrcNode);
            } else if (svc == UKE_QMI_TFTP_SERVICE) {
                (void)UkeAdspQrtrAnnounceTftp(q, hdr.SrcNode);
            }
        }
        break;

    case UKE_ADSP_QRTR_TYPE_DATA:
        if (hdr.DstPort == UKE_ADSP_QRTR_SERVLOC_PORT) {
            UINT8 rsp[512];
            UINT32 rspLen;
            q->ServlocReqs++;
            rspLen = UkeAdspServlocAnswer(body, bodyLen, rsp, (UINT32)sizeof(rsp));
            if (rspLen > 0U) {
                if (UkeAdspQrtrSendData(q, UKE_ADSP_QRTR_SERVLOC_PORT, hdr.SrcNode, hdr.SrcPort, rsp, rspLen) == UKE_ADSP_OK) {
                    q->ServlocAnswers++;
                }
            }
        } else if (q->OnData != 0) {
            q->OnData(q->UserCtx, &hdr, body, bodyLen);
        }
        break;

    default:
        break;
    }

    return UKE_ADSP_OK;
}

UINT32 UkeAdspQrtrSendData(
    UKE_ADSP_QRTR_CTX *q,
    UINT32 srcPort,
    UINT32 dstNode,
    UINT32 dstPort,
    const UINT8 *data,
    UINT32 dataLen
)
{
    return QrtrSendRaw(q, UKE_ADSP_QRTR_TYPE_DATA, srcPort, dstNode, dstPort, data, dataLen);
}

UINT32 UkeAdspQrtrLookup(
    const UKE_ADSP_QRTR_CTX *q,
    UINT32 service,
    UINT32 instance,
    UKE_ADSP_QRTR_SVC_ENTRY *outEntry
)
{
    UINT32 i;
    if (q == 0 || outEntry == 0) {
        return UKE_ADSP_ERR_INVALID;
    }
    for (i = 0U; i < q->RemoteSvcCount; ++i) {
        if (q->RemoteSvcs[i].Service == service &&
            (instance == 0xFFFFFFFFU || q->RemoteSvcs[i].Instance == instance)) {
            *outEntry = q->RemoteSvcs[i];
            return UKE_ADSP_OK;
        }
    }
    return UKE_ADSP_ERR_NOT_FOUND;
}
