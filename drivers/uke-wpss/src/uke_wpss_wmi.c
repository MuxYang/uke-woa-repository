// SPDX-License-Identifier: MIT
#include "uke_wpss_wmi.h"

/* =========================================================================
 * Default 2.4 GHz (ch 1-13) + 5 GHz (16 standard channels) Scan Table
 * ========================================================================= */

static const UINT32 g_UkeWmiDefaultScanChannels[UKE_WMI_DEFAULT_SCAN_CHAN_COUNT] = {
    /* 2.4 GHz channels 1..13 */
    2412U, 2417U, 2422U, 2427U, 2432U, 2437U, 2442U,
    2447U, 2452U, 2457U, 2462U, 2467U, 2472U,
    /* 5 GHz standard channels (UNII-1, UNII-2A, full UNII-2C, UNII-3) */
    5180U, 5200U, 5220U, 5240U, 5260U, 5280U, 5300U, 5320U,
    5500U, 5520U, 5540U, 5560U, 5580U, 5600U, 5620U, 5640U,
    5660U, 5680U, 5700U, 5720U,
    5745U, 5765U, 5785U, 5805U, 5825U
};

/* Stock qca_cld3_qca6750.ko host_abi_version fallback (Spec 04 Sec.2.5) */
static const UINT32 g_UkeWmiStockHostAbi[6] = {
    0x01000000U, /* abi_version_0: major=1, minor=0 */
    0x000005D2U, /* abi_version_1: 1490 */
    0x5F414351U, /* "QCA_" */
    0x00004C4DU, /* "ML\0\0" */
    0x00000000U,
    0x00000000U
};

/*
 * Qualcomm QCN vendor IE: EID 221, OUI 8c:fd:f0:01, TLV attr 9 (len 2):
 *   he_mcs_12_13_supp_80 = 0x03, he_mcs_12_13_supp_160 = 0x03.
 * This is the HE-MCS12/13 (4096-QAM) capability extension used by QCA6750;
 * standard HE capabilities stop at MCS11.
 */
static const UINT8 g_UkeWmiQcnHeMcs13Ie[10] = {
    0xDDU, 0x08U, 0x8CU, 0xFDU, 0xF0U, 0x01U, 0x09U, 0x02U, 0x03U, 0x03U
};

/* =========================================================================
 * Pure-C Zero-CRT Helpers
 * ========================================================================= */

static void UkeWmiZeroMem(void *dst, UINT32 len)
{
    UINT8 *p = (UINT8 *)dst;
    UINT32 i;
    for (i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static void UkeWmiCopyMem(void *dst, const void *src, UINT32 len)
{
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    UINT32 i;
    for (i = 0U; i < len; ++i) {
        d[i] = s[i];
    }
}

static int UkeWmiMemEq(const void *a, const void *b, UINT32 len)
{
    const UINT8 *pa = (const UINT8 *)a;
    const UINT8 *pb = (const UINT8 *)b;
    UINT32 i;
    for (i = 0U; i < len; ++i) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

static UINT16 UkeWmiReadLe16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8U));
}

static UINT32 UkeWmiReadLe32(const UINT8 *p)
{
    return (UINT32)p[0] |
           ((UINT32)p[1] << 8U) |
           ((UINT32)p[2] << 16U) |
           ((UINT32)p[3] << 24U);
}

static void UkeWmiWriteLe16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
}

static void UkeWmiWriteLe32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFFU);
    p[1] = (UINT8)((v >> 8U) & 0xFFU);
    p[2] = (UINT8)((v >> 16U) & 0xFFU);
    p[3] = (UINT8)((v >> 24U) & 0xFFU);
}

static UINT64 UkeWmiNowUs(const UKE_WMI_CTX *ctx)
{
    if (ctx != 0 && ctx->Ops.GetTimeUs != 0) {
        return ctx->Ops.GetTimeUs(ctx->Ops.UserCtx);
    }
    return 0ULL;
}

static void UkeWmiDelayUs(const UKE_WMI_CTX *ctx, UINT32 us)
{
    if (ctx != 0 && ctx->Ops.DelayUs != 0) {
        ctx->Ops.DelayUs(ctx->Ops.UserCtx, us);
    }
}

static int UkeWmiWdogFired(const UKE_WMI_CTX *ctx)
{
    if (ctx != 0 && ctx->Ops.CheckWdogFired != 0) {
        return (ctx->Ops.CheckWdogFired(ctx->Ops.UserCtx) != 0U) ? 1 : 0;
    }
    return 0;
}

static int UkeWmiIsValidUnicastMac(const UINT8 mac[6])
{
    UINT32 orAll = 0U;
    UINT32 andAll = 0xFFU;
    UINT32 i;

    if (mac == 0) {
        return 0;
    }
    for (i = 0U; i < 6U; ++i) {
        orAll |= (UINT32)mac[i];
        andAll &= (UINT32)mac[i];
    }
    if (orAll == 0U || andAll == 0xFFU) {
        return 0;
    }
    /* Bit 0 of first octet (I/G bit) MUST be 0 for unicast STA MAC */
    if ((mac[0] & 0x01U) != 0U) {
        return 0;
    }
    return 1;
}

static void UkeWmiEnsureValidMac(UKE_WMI_CTX *ctx)
{
    static const UINT8 kFallbackMac[6] = { 0x02U, 0x00U, 0x67U, 0x50U, 0x00U, 0x01U };

    if (ctx == 0) {
        return;
    }
    if (!UkeWmiIsValidUnicastMac(ctx->MacAddr)) {
        UkeWmiCopyMem(ctx->MacAddr, kFallbackMac, 6U);
    }
}

static UINT32 UkeWmiChanNumToFreqMhz(UINT32 ch)
{
    if (ch >= 1U && ch <= 13U) {
        return 2407U + (ch * 5U);
    }
    if (ch == 14U) {
        return 2484U;
    }
    if (ch >= 36U && ch <= 177U) {
        return 5000U + (ch * 5U);
    }
    return 0U;
}

const UINT32 *UkeWmiGetDefaultScanChannels(UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = UKE_WMI_DEFAULT_SCAN_CHAN_COUNT;
    }
    return g_UkeWmiDefaultScanChannels;
}

/* =========================================================================
 * Service Bitmap Query (Spec 04 Sec.2.2: 4 bits/dword 0..127, 32 bits/dword 128+)
 * ========================================================================= */

int UkeWmiIsServiceEnabled(const UKE_WMI_CTX *ctx, UINT32 wireSvcId)
{
    if (ctx == 0) {
        return 0;
    }
    if (wireSvcId < 128U) {
        UINT32 wordIdx = wireSvcId >> 2U;
        UINT32 bitIdx  = wireSvcId & 3U;
        return ((ctx->SvcBitmap[wordIdx] & (1U << bitIdx)) != 0U) ? 1 : 0;
    }
    if (wireSvcId < 256U) {
        UINT32 wordIdx = (wireSvcId - 128U) >> 5U;
        UINT32 bitIdx  = wireSvcId & 31U;
        if (wordIdx >= ctx->SvcExtDwords || wordIdx >= 8U) {
            return 0;
        }
        return ((ctx->SvcExtBitmap[wordIdx] & (1U << bitIdx)) != 0U) ? 1 : 0;
    }
    {
        UINT32 wordIdx = (wireSvcId - 256U) >> 5U;
        UINT32 bitIdx  = wireSvcId & 31U;
        if (wordIdx >= ctx->SvcAvailDwords || wordIdx >= 8U) {
            return 0;
        }
        return ((ctx->SvcAvailBitmap[wordIdx] & (1U << bitIdx)) != 0U) ? 1 : 0;
    }
}

/* =========================================================================
 * HTC Trailer & Credit Report Parsing (Spec 04 Sec.1.2)
 * ========================================================================= */

int UkeWmiProcessHtcTrailer(
    UKE_WMI_CTX *ctx,
    const UINT8 *trailer,
    UINT32 trailerLen
)
{
    UINT32 pos = 0U;

    if (ctx == 0 || trailer == 0 || trailerLen < 4U) {
        return 0;
    }

    while ((pos + 4U) <= trailerLen) {
        UINT8 recId  = trailer[pos + 0U];
        UINT8 recLen = trailer[pos + 1U];
        UINT32 nextPos = pos + 4U + (UINT32)recLen;

        if (nextPos > trailerLen) {
            break;
        }

        if (recId == UKE_HTC_RECORD_CREDITS) {
            UINT32 count = (UINT32)recLen / 4U;
            UINT32 k;
            for (k = 0U; k < count; ++k) {
                const UINT8 *ent = trailer + pos + 4U + (k * 4U);
                UINT8 epId    = ent[0];
                UINT8 credits = ent[1];
                if (epId < UKE_HTC_MAX_ENDPOINTS) {
                    ctx->EpCredits[epId] += (UINT32)credits;
                    if (ctx->WmiEpId != 0U && epId == ctx->WmiEpId) {
                        ctx->WmiTxCredits       += (UINT32)credits;
                        ctx->HtcCreditsReturned += (UINT32)credits;
                    }
                }
            }
        } else {
            ctx->HtcUnhandledRecordCount++;
        }

        pos = nextPos;
    }

    return 1;
}

/* =========================================================================
 * Sequential WMI TLV Reader Helper
 * ========================================================================= */

typedef struct _UKE_WMI_TLV_VIEW {
    UINT16       Tag;
    UINT16       Len;       /* Payload length excluding 4B TLV header */
    const UINT8 *Start;     /* Pointer to 4B TLV header (Start + 4 = payload) */
    UINT32       TotalSize; /* 4 + align4(Len), clamped to remaining bytes */
} UKE_WMI_TLV_VIEW;

static int UkeWmiNextTlv(
    const UINT8 *body,
    UINT32 bodyLen,
    UINT32 *ioPos,
    UKE_WMI_TLV_VIEW *outView
)
{
    UINT32 pos;
    UINT32 hdr;
    UINT16 tag;
    UINT16 len;
    UINT32 padded;

    if (body == 0 || ioPos == 0 || outView == 0) {
        return 0;
    }
    pos = *ioPos;
    if ((pos + 4U) > bodyLen) {
        return 0;
    }

    hdr = UkeWmiReadLe32(body + pos);
    tag = (UINT16)UKE_WMITLV_GET_TAG(hdr);
    len = (UINT16)UKE_WMITLV_GET_LEN(hdr);

    if ((pos + 4U + (UINT32)len) > bodyLen) {
        return 0;
    }

    padded = 4U + UKE_WMITLV_ALIGN4((UINT32)len);
    if ((pos + padded) > bodyLen) {
        padded = 4U + (UINT32)len;
    }

    outView->Tag       = tag;
    outView->Len       = len;
    outView->Start     = body + pos;
    outView->TotalSize = padded;
    *ioPos             = pos + padded;
    return 1;
}

/* =========================================================================
 * 802.11 Beacon / Probe Response + RSN IE Parser (Spec 04 Sec.3.7)
 * ========================================================================= */

static int UkeWmiIsXiaomiF29f(const char *ssid, UINT8 ssidLen)
{
    static const char kTarget[11] = {
        'X', 'i', 'a', 'o', 'm', 'i', '_', 'F', '2', '9', 'F'
    };
    if (ssidLen != 11U) {
        return 0;
    }
    return UkeWmiMemEq(ssid, kTarget, 11U);
}

int UkeWmiParseMgmtFrame80211(
    UKE_WMI_CTX *ctx,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT32 chanFreqMhz,
    INT32 rssiDbm
)
{
    UINT8 fcTypeSub;
    UINT16 frameFlag;
    const UINT8 *bssid;
    UINT16 cap;
    UINT32 privacy;
    UINT8 ssid[36];
    UINT8 ssidLen = 0U;
    UINT32 hasRsn = 0U;
    UINT32 hasWpa1 = 0U;
    UINT32 hasWpa2Psk = 0U;
    UINT32 hasWpa3Sae = 0U;
    UINT32 hasEap = 0U;
    UINT32 dsFreqMhz = 0U;
    UINT32 htOpFreqMhz = 0U;
    UINT32 primaryFreqMhz = 0U;
    UINT32 isOffChannelLeak = 0U;
    UINT32 off;
    UINT8 sec;
    UINT32 idx;
    UINT32 matchIdx = 0xFFFFFFFFU;

    if (ctx == 0 || frame == 0 || frameLen < 36U) {
        return 0;
    }

    fcTypeSub = (UINT8)(frame[0] & 0xFCU);
    if (fcTypeSub == 0x80U) {
        ctx->BeaconRxCount++;
        frameFlag = UKE_WIFI_AP_FLAG_BEACON;
    } else if (fcTypeSub == 0x50U) {
        ctx->ProbeRespRxCount++;
        frameFlag = UKE_WIFI_AP_FLAG_PROBE_RESP;
    } else {
        return 0;
    }

    bssid   = frame + 16U;
    cap     = UkeWmiReadLe16(frame + 34U);
    privacy = ((cap & 0x0010U) != 0U) ? 1U : 0U;
    UkeWmiZeroMem(ssid, (UINT32)sizeof(ssid));

    /* Walk 802.11 Information Elements starting at offset 36 */
    off = 36U;
    while ((off + 2U) <= frameLen) {
        UINT8 ieId  = frame[off + 0U];
        UINT8 ieLen = frame[off + 1U];
        const UINT8 *ieData;

        if ((off + 2U + (UINT32)ieLen) > frameLen) {
            break;
        }
        ieData = frame + off + 2U;

        if (ieId == 0U) {
            /* SSID IE */
            UINT8 copyLen = (ieLen > 32U) ? 32U : ieLen;
            UkeWmiZeroMem(ssid, (UINT32)sizeof(ssid));
            if (copyLen > 0U) {
                UkeWmiCopyMem(ssid, ieData, (UINT32)copyLen);
            }
            ssidLen = copyLen;
            ssid[copyLen] = '\0';
        } else if (ieId == 3U && ieLen == 1U) {
            /* DS Parameter Set: 2.4 GHz primary channel (ch 1..14) */
            UINT32 ch = (UINT32)ieData[0];
            if (ch >= 1U && ch <= 14U) {
                dsFreqMhz = UkeWmiChanNumToFreqMhz(ch);
            }
        } else if (ieId == 61U && ieLen >= 1U) {
            /* HT Operation IE: byte 0 = authoritative primary channel (5 GHz & 2.4 GHz) */
            htOpFreqMhz = UkeWmiChanNumToFreqMhz((UINT32)ieData[0]);
        } else if (ieId == 48U && ieLen >= 8U) {
            /* RSN IE (IEEE 802.11-2020 9.4.2.24) */
            UINT16 pairCnt = UkeWmiReadLe16(ieData + 6U);
            UINT32 akmOff  = 8U + ((UINT32)pairCnt * 4U);

            hasRsn = 1U;
            if (akmOff <= (UINT32)ieLen && ((UINT32)ieLen - akmOff) >= 2U) {
                UINT16 akmCnt = UkeWmiReadLe16(ieData + akmOff);
                UINT32 k;
                UINT32 p = akmOff + 2U;
                for (k = 0U; k < (UINT32)akmCnt && (p + 4U) <= (UINT32)ieLen; ++k, p += 4U) {
                    if (ieData[p + 0U] == 0x00U &&
                        ieData[p + 1U] == 0x0FU &&
                        ieData[p + 2U] == 0xACU) {
                        UINT8 suiteType = ieData[p + 3U];
                        if (suiteType == 2U || suiteType == 4U || suiteType == 6U) {
                            hasWpa2Psk = 1U;
                        } else if (suiteType == 8U || suiteType == 9U || suiteType == 24U) {
                            hasWpa3Sae = 1U;
                        } else if (suiteType == 1U || suiteType == 3U || suiteType == 5U) {
                            hasEap = 1U;
                        }
                    }
                }
            }
        } else if (ieId == 221U && ieLen >= 4U) {
            /* Vendor-specific Microsoft WPA1 OUI 00:50:F2:01 */
            if (ieData[0] == 0x00U && ieData[1] == 0x50U &&
                ieData[2] == 0xF2U && ieData[3] == 0x01U) {
                hasWpa1 = 1U;
            }
        }

        off += 2U + (UINT32)ieLen;
    }

    /* Resolve authoritative primary channel from DS (2.4 GHz) or HT Operation (5 GHz / 2.4 GHz) */
    if (chanFreqMhz >= 4900U) {
        if (htOpFreqMhz >= 4900U) {
            primaryFreqMhz = htOpFreqMhz;
        }
    } else if (chanFreqMhz > 0U) {
        if (dsFreqMhz > 0U && dsFreqMhz <= 2999U) {
            primaryFreqMhz = dsFreqMhz;
        } else if (htOpFreqMhz > 0U && htOpFreqMhz <= 2999U) {
            primaryFreqMhz = htOpFreqMhz;
        }
    } else {
        primaryFreqMhz = (dsFreqMhz != 0U) ? dsFreqMhz : htOpFreqMhz;
    }

    if (primaryFreqMhz != 0U) {
        if (chanFreqMhz != 0U && chanFreqMhz != primaryFreqMhz) {
            isOffChannelLeak = 1U;
        }
        chanFreqMhz = primaryFreqMhz;
    }

    if (hasRsn != 0U) {
        frameFlag |= UKE_WIFI_AP_FLAG_HAS_RSN;
    }
    if (hasWpa1 != 0U) {
        frameFlag |= UKE_WIFI_AP_FLAG_HAS_WPA1;
    }

    if (hasWpa2Psk != 0U && hasWpa3Sae != 0U) {
        sec = UKE_WIFI_SEC_WPA2_WPA3;
    } else if (hasWpa3Sae != 0U) {
        sec = UKE_WIFI_SEC_WPA3_SAE;
    } else if (hasWpa2Psk != 0U) {
        sec = UKE_WIFI_SEC_WPA2_PSK;
    } else if (hasRsn != 0U || hasWpa1 != 0U || hasEap != 0U) {
        sec = UKE_WIFI_SEC_OTHER;
    } else if (privacy != 0U) {
        sec = UKE_WIFI_SEC_WEP;
    } else {
        sec = UKE_WIFI_SEC_OPEN;
    }

    /* Deduplicate by (BSSID, SSID), upgrading hidden SSID on same BSSID */
    for (idx = 0U; idx < ctx->ApCount; ++idx) {
        UKE_WMI_SCAN_AP *ap = &ctx->Aps[idx];
        if (!UkeWmiMemEq(ap->Bssid, bssid, 6U)) {
            continue;
        }
        if (ap->SsidLen == ssidLen &&
            (ssidLen == 0U || UkeWmiMemEq(ap->Ssid, ssid, (UINT32)ssidLen))) {
            matchIdx = idx;
            break;
        }
        if (ap->SsidLen == 0U && ssidLen > 0U) {
            /* Upgrade previously hidden entry with revealed SSID from ProbeResp */
            UkeWmiZeroMem(ap->Ssid, (UINT32)sizeof(ap->Ssid));
            UkeWmiCopyMem(ap->Ssid, ssid, (UINT32)ssidLen);
            ap->SsidLen = ssidLen;
            matchIdx = idx;
            break;
        }
        if (ssidLen == 0U && ap->SsidLen > 0U) {
            /* Hidden Beacon for already-named BSSID */
            matchIdx = idx;
            break;
        }
    }

    if (matchIdx != 0xFFFFFFFFU) {
        UKE_WMI_SCAN_AP *ap = &ctx->Aps[matchIdx];
        ap->BeaconCount++;
        ap->FrameFlags |= frameFlag;
        if (isOffChannelLeak == 0U && rssiDbm > ap->RssiDbm) {
            ap->RssiDbm = rssiDbm;
        }
        if (chanFreqMhz != 0U) {
            ap->ChannelFreqMhz = chanFreqMhz;
        }
        if (hasRsn != 0U &&
            (ap->Security == UKE_WIFI_SEC_OPEN ||
             ap->Security == UKE_WIFI_SEC_WEP ||
             ap->Security == UKE_WIFI_SEC_OTHER)) {
            ap->Security = sec;
        }
        if (ap->Security == UKE_WIFI_SEC_WPA2_PSK && sec == UKE_WIFI_SEC_WPA2_WPA3) {
            ap->Security = sec;
        }
        ap->Capability = cap;
        idx = matchIdx;
    } else if (ctx->ApCount < UKE_WPSS_MAX_SCAN_APS) {
        UKE_WMI_SCAN_AP *ap = &ctx->Aps[ctx->ApCount];
        UkeWmiZeroMem(ap, (UINT32)sizeof(*ap));
        UkeWmiCopyMem(ap->Bssid, bssid, 6U);
        ap->SsidLen        = ssidLen;
        ap->Security       = sec;
        ap->ChannelFreqMhz = chanFreqMhz;
        ap->RssiDbm        = rssiDbm;
        ap->BeaconCount    = 1U;
        ap->Capability     = cap;
        ap->FrameFlags     = frameFlag;
        if (ssidLen > 0U) {
            UkeWmiCopyMem(ap->Ssid, ssid, (UINT32)ssidLen);
        }
        idx = ctx->ApCount;
        ctx->ApCount++;
    } else {
        return 1;
    }

    if (UkeWmiIsXiaomiF29f(ctx->Aps[idx].Ssid, ctx->Aps[idx].SsidLen)) {
        ctx->XiaomiF29fFound = 1U;
        ctx->XiaomiF29fIndex = idx;
    }

    return 1;
}

/* =========================================================================
 * WMI Event Handlers (Spec 04 Sec.2.3, 2.4, 2.6, 3.6, 3.7)
 * ========================================================================= */

static void UkeWmiHandleServiceReadyEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv;
    UINT32 tlvIdx = 0U;

    while (UkeWmiNextTlv(body, bodyLen, &pos, &tlv)) {
        if (tlvIdx == 0U && tlv.Tag == UKE_WMITLV_TAG_SVC_READY_FIXED && tlv.Len >= 80U) {
            UINT32 i;
            ctx->FwSwVersion = UkeWmiReadLe32(tlv.Start + 4U);
            for (i = 0U; i < 6U; ++i) {
                ctx->FwAbiVersion[i] = UkeWmiReadLe32(tlv.Start + 8U + (i * 4U));
            }
            ctx->HostMemReqCount = UkeWmiReadLe32(tlv.Start + 76U);
            if (ctx->HostMemReqCount > UKE_WMI_MAX_HOST_MEM_CHUNKS) {
                ctx->HostMemReqCount = UKE_WMI_MAX_HOST_MEM_CHUNKS;
            }
            if (tlv.Len >= 124U) {
                ctx->TxRxChainmask       = UkeWmiReadLe32(tlv.Start + 120U);
                ctx->DefaultDbsHwModeIdx = UkeWmiReadLe32(tlv.Start + 124U);
            }
        } else if (tlvIdx == 1U && tlv.Tag == UKE_WMITLV_TAG_HAL_REG_CAP && tlv.Len >= 36U) {
            ctx->Low2GhzChan  = UkeWmiReadLe32(tlv.Start + 24U);
            ctx->High2GhzChan = UkeWmiReadLe32(tlv.Start + 28U);
            ctx->Low5GhzChan  = UkeWmiReadLe32(tlv.Start + 32U);
            ctx->High5GhzChan = UkeWmiReadLe32(tlv.Start + 36U);
        } else if (tlvIdx == 2U && tlv.Tag == UKE_WMITLV_TAG_ARRAY_UINT32) {
            UINT32 dwords = (UINT32)tlv.Len / 4U;
            UINT32 i;
            if (dwords > 32U) {
                dwords = 32U;
            }
            for (i = 0U; i < dwords; ++i) {
                ctx->SvcBitmap[i] = UkeWmiReadLe32(tlv.Start + 4U + (i * 4U));
            }
        } else if (tlvIdx == 3U && tlv.Tag == UKE_WMITLV_TAG_ARRAY_STRUC) {
            UINT32 ePos = 0U;
            UKE_WMI_TLV_VIEW elem;
            UINT32 count = 0U;
            while (count < UKE_WMI_MAX_HOST_MEM_CHUNKS &&
                   UkeWmiNextTlv(tlv.Start + 4U, (UINT32)tlv.Len, &ePos, &elem)) {
                if (elem.Len >= 16U) {
                    ctx->HostMemReqs[count].ReqId       = UkeWmiReadLe32(elem.Start + 4U);
                    ctx->HostMemReqs[count].UnitSize    = UkeWmiReadLe32(elem.Start + 8U);
                    ctx->HostMemReqs[count].NumUnitInfo = UkeWmiReadLe32(elem.Start + 12U);
                    ctx->HostMemReqs[count].NumMaxUnits = UkeWmiReadLe32(elem.Start + 16U);
                    count++;
                }
            }
            ctx->HostMemReqCount = count;
        } else if (tlvIdx == 4U && tlv.Tag == UKE_WMITLV_TAG_ARRAY_UINT32) {
            UINT32 dwords = (UINT32)tlv.Len / 4U;
            UINT32 i;
            if (dwords > 8U) {
                dwords = 8U;
            }
            ctx->SvcExtDwords = dwords;
            for (i = 0U; i < dwords; ++i) {
                ctx->SvcExtBitmap[i] = UkeWmiReadLe32(tlv.Start + 4U + (i * 4U));
            }
        }
        tlvIdx++;
    }

    ctx->SvcExtRequired  = (UINT32)UkeWmiIsServiceEnabled(ctx, UKE_WMI_WIRE_SVC_EXT_MSG);
    ctx->SvcExt2Required = (UINT32)UkeWmiIsServiceEnabled(ctx, UKE_WMI_WIRE_SVC_EXT2_MSG);
    ctx->SvcPtrHiEnabled = (UINT32)UkeWmiIsServiceEnabled(ctx, UKE_WMI_WIRE_SVC_HOST_MEM_PTR_HI);
    ctx->SvcRegdbOffload = (UINT32)UkeWmiIsServiceEnabled(ctx, UKE_WMI_WIRE_SVC_REGULATORY_DB);
    ctx->ServiceReadyReceived = 1U;
}

static void UkeWmiHandleServiceReadyExtEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv;
    UINT32 tlvIdx = 0U;

    while (UkeWmiNextTlv(body, bodyLen, &pos, &tlv)) {
        if (tlvIdx == 1U && tlv.Tag == UKE_WMITLV_TAG_SOC_HW_MODE_CAPS && tlv.Len >= 4U) {
            ctx->NumHwModes = UkeWmiReadLe32(tlv.Start + 4U);
        } else if (tlvIdx == 2U && tlv.Tag == UKE_WMITLV_TAG_ARRAY_STRUC) {
            UINT32 ePos = 0U;
            UKE_WMI_TLV_VIEW elem;
            UINT32 count = 0U;
            while (count < 8U && UkeWmiNextTlv(tlv.Start + 4U, (UINT32)tlv.Len, &ePos, &elem)) {
                if (elem.Len >= 4U) {
                    ctx->HwModeIds[count] = UkeWmiReadLe32(elem.Start + 4U);
                    count++;
                }
            }
            if (ctx->NumHwModes == 0U) {
                ctx->NumHwModes = count;
            }
        }
        tlvIdx++;
    }

    ctx->ServiceReadyExtReceived = 1U;
}

static void UkeWmiHandleServiceReadyExt2Event(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    (void)body;
    (void)bodyLen;
    ctx->ServiceReadyExt2Received = 1U;
}

static void UkeWmiHandleServiceAvailableEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv;

    if (UkeWmiNextTlv(body, bodyLen, &pos, &tlv) && tlv.Len >= 8U) {
        UINT32 segOff = UkeWmiReadLe32(tlv.Start + 4U);
        if (segOff == 256U) {
            UINT32 dwords = ((UINT32)tlv.Len - 4U) / 4U;
            UINT32 i;
            if (dwords > 8U) {
                dwords = 8U;
            }
            ctx->SvcAvailDwords = dwords;
            for (i = 0U; i < dwords; ++i) {
                ctx->SvcAvailBitmap[i] = UkeWmiReadLe32(tlv.Start + 8U + (i * 4U));
            }
        }
    }
}

static void UkeWmiHandleReadyEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv;

    if (UkeWmiNextTlv(body, bodyLen, &pos, &tlv) &&
        tlv.Tag == UKE_WMITLV_TAG_READY_FIXED &&
        tlv.Len >= 36U) {
        UINT32 swVer = UkeWmiReadLe32(tlv.Start + 4U);
        if (swVer != 0U) {
            ctx->FwSwVersion = swVer;
        }
        ctx->FwSwVersion1  = UkeWmiReadLe32(tlv.Start + 8U);
        /* Exact MAC byte order verified in wma_rx_ready_event (Spec 04 Sec.2.6) */
        UkeWmiCopyMem(ctx->MacAddr, tlv.Start + 28U, 6U);
        UkeWmiEnsureValidMac(ctx);
        ctx->FwReadyStatus    = UkeWmiReadLe32(tlv.Start + 36U);
        ctx->WmiReadyReceived = 1U;
    }
}

static void UkeWmiHandleScanEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv;

    if (UkeWmiNextTlv(body, bodyLen, &pos, &tlv) &&
        tlv.Tag == UKE_WMITLV_TAG_SCAN_EVENT &&
        tlv.Len >= 24U) {
        UINT32 evtType = UkeWmiReadLe32(tlv.Start + 4U);
        UINT32 reason  = UkeWmiReadLe32(tlv.Start + 8U);
        UINT32 freqMhz = UkeWmiReadLe32(tlv.Start + 12U);

        ctx->ScanEventsCount++;
        ctx->ScanEventMask |= evtType;
        if (freqMhz != 0U) {
            ctx->LastScanChannelFreq = freqMhz;
        }
        if ((evtType & UKE_WMI_SCAN_EVT_STARTED) != 0U) {
            ctx->ScanStarted = 1U;
        }
        if ((evtType & UKE_WMI_SCAN_EVT_START_FAILED) != 0U) {
            ctx->ScanStartFailed     = 1U;
            ctx->ScanCompletedReason = reason;
        }
        if ((evtType & (UKE_WMI_SCAN_EVT_COMPLETED | UKE_WMI_SCAN_EVT_DEQUEUED)) != 0U) {
            ctx->ScanCompleted       = 1U;
            ctx->ScanCompletedReason = reason;
        }
    }
}

static void UkeWmiRecordRecentEvent(UKE_WMI_CTX *ctx, UINT32 eventId)
{
    if (ctx == 0) {
        return;
    }
    if (ctx->RecentEventCount < UKE_WMI_RECENT_EVT_CAP) {
        ctx->RecentEventIds[ctx->RecentEventCount++] = eventId;
    } else {
        UINT32 i;
        for (i = 0U; i + 1U < UKE_WMI_RECENT_EVT_CAP; ++i) {
            ctx->RecentEventIds[i] = ctx->RecentEventIds[i + 1U];
        }
        ctx->RecentEventIds[UKE_WMI_RECENT_EVT_CAP - 1U] = eventId;
    }
}

static void UkeWmiHandleMgmtRxEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv0;
    UKE_WMI_TLV_VIEW tlv1;
    UINT32 channel;
    INT32 snr;
    UINT32 bufLen;
    UINT32 status;
    INT32 rssi;
    UINT32 chanFreq;

    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv0) ||
        tlv0.Tag != UKE_WMITLV_TAG_MGMT_RX_HDR ||
        tlv0.Len < 68U) {
        ctx->MgmtRxDropCount++;
        return;
    }

    channel  = UkeWmiReadLe32(tlv0.Start + 4U);
    snr      = (INT32)UkeWmiReadLe32(tlv0.Start + 8U);
    bufLen   = UkeWmiReadLe32(tlv0.Start + 20U);
    status   = UkeWmiReadLe32(tlv0.Start + 24U);
    rssi     = (INT32)UkeWmiReadLe32(tlv0.Start + 48U);
    chanFreq = UkeWmiReadLe32(tlv0.Start + 68U);

    /* Discard decrypt error frames (status bit 3 = 0x08, Spec 04 Sec.3.7) */
    if ((status & 0x08U) != 0U) {
        ctx->MgmtRxDropCount++;
        return;
    }
    if (rssi >= 0) {
        rssi = snr - 96;
    }
    if (chanFreq == 0U) {
        chanFreq = UkeWmiChanNumToFreqMhz(channel);
    }

    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv1) ||
        tlv1.Tag != UKE_WMITLV_TAG_ARRAY_BYTE) {
        ctx->MgmtRxDropCount++;
        return;
    }
    if (bufLen < 24U || bufLen > (UINT32)tlv1.Len) {
        ctx->MgmtRxDropCount++;
        return;
    }

    ctx->MgmtRxCount++;
    {
        const UINT8 *frame = tlv1.Start + 4U;
        UINT8 fc0 = frame[0];
        UINT8 ftype = (UINT8)((fc0 >> 2U) & 0x03U);
        UINT8 subtype = (UINT8)((fc0 >> 4U) & 0x0FU);

        if (ftype == 0U && ctx->ConnectCaptureActive != 0U &&
            UkeWmiMemEq(frame + 16U, ctx->ConnectTargetBssid, 6U) != 0 &&
            UkeWmiMemEq(frame + 4U, ctx->MacAddr, 6U) != 0) {
            if (subtype == 0x0BU && bufLen >= 30U) {
                /* 802.11 Authentication response: algo(2), seq(2), status(2) + optional SAE payload */
                UINT16 authAlgo = UkeWmiReadLe16(frame + 24U);
                UINT16 authSeq  = UkeWmiReadLe16(frame + 26U);
                UINT16 wantAlgo = ctx->MgmtRxAuthExpectedAlgo;
                UINT16 wantSeq  = (ctx->MgmtRxAuthExpectedSeq != 0U) ? ctx->MgmtRxAuthExpectedSeq : 2U;
                if ((wantAlgo == UKE_WMI_AUTH_ALGO_ANY || authAlgo == wantAlgo) && authSeq == wantSeq) {
                    UINT32 authBodyLen = bufLen - 24U;
                    if (authBodyLen > UKE_WMI_SAE_MAX_AUTH_BODY) {
                        authBodyLen = UKE_WMI_SAE_MAX_AUTH_BODY;
                    }
                    ctx->MgmtRxAuthAlgo     = authAlgo;
                    ctx->MgmtRxAuthSeq      = authSeq;
                    ctx->MgmtRxAuthStatus   = UkeWmiReadLe16(frame + 28U);
                    ctx->MgmtRxAuthBodyLen  = (UINT16)authBodyLen;
                    UkeWmiCopyMem(ctx->MgmtRxAuthBody, frame + 24U, authBodyLen);
                    ctx->MgmtRxAuthReceived = 1U;
                }
            } else if ((subtype == 0x01U || subtype == 0x03U) && bufLen >= 30U) {
                /* 802.11 Association / Reassociation response: cap(2), status(2), aid(2), IEs... */
                UINT32 ieLen = bufLen - 30U;
                if (ieLen > (UINT32)sizeof(ctx->MgmtRxAssocRespIes)) {
                    ieLen = (UINT32)sizeof(ctx->MgmtRxAssocRespIes);
                }
                ctx->MgmtRxAssocRespCapInfo  = UkeWmiReadLe16(frame + 24U);
                ctx->MgmtRxAssocRespStatus   = UkeWmiReadLe16(frame + 26U);
                ctx->MgmtRxAssocRespAid      = (UINT16)(UkeWmiReadLe16(frame + 28U) & 0x3FFFU);
                ctx->MgmtRxAssocRespIeLen    = (UINT16)ieLen;
                if (ieLen > 0U) {
                    UkeWmiCopyMem(ctx->MgmtRxAssocRespIes, frame + 30U, ieLen);
                }
                ctx->MgmtRxAssocRespReceived = 1U;
            } else if ((subtype == 0x0CU || subtype == 0x0AU) && bufLen >= 26U) {
                /* 802.11 Deauthentication / Disassociation */
                ctx->MgmtRxDeauthReason = UkeWmiReadLe16(frame + 24U);
                ctx->MgmtRxDeauthCount++;
            }
        }

        if (ctx->Ops.OnMgmtRxFrame != 0) {
            ctx->Ops.OnMgmtRxFrame(ctx->Ops.UserCtx, frame, bufLen, chanFreq, rssi);
        }
        (void)UkeWmiParseMgmtFrame80211(ctx, frame, bufLen, chanFreq, rssi);
    }
}

static void UkeWmiHandleVdevStartRespEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv0;

    /* Verified from extract_vdev_start_resp_tlv: +4=vdev_id, +8=req_id, +12=resp_type, +16=status */
    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv0) || tlv0.Len < 16U) {
        return;
    }
    ctx->VdevStartRespVdevId   = UkeWmiReadLe32(tlv0.Start + 4U);
    ctx->VdevStartRespStatus   = UkeWmiReadLe32(tlv0.Start + 16U);
    ctx->VdevStartRespReceived = 1U;
}

static void UkeWmiHandleVdevStoppedEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv0;

    /* Verified from extract_vdev_stopped_param_tlv: +4=vdev_id */
    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv0) || tlv0.Len < 4U) {
        return;
    }
    ctx->VdevStoppedVdevId   = UkeWmiReadLe32(tlv0.Start + 4U);
    ctx->VdevStoppedReceived = 1U;
}

static void UkeWmiHandleInstallKeyCompEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv0;

    /* Verified from extract_install_key_comp_event_tlv (0x129f98..0x129fb8):
     * +4=vdev_id, +8..+15=peer_mac, +16=key_ix, +20=key_flags, +24=status */
    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv0) || tlv0.Len < 24U) {
        return;
    }
    ctx->LastKeyCompIdx    = UkeWmiReadLe32(tlv0.Start + 16U);
    ctx->LastKeyCompFlags  = UkeWmiReadLe32(tlv0.Start + 20U);
    ctx->LastKeyCompStatus = UkeWmiReadLe32(tlv0.Start + 24U);
    ctx->KeyInstallCompCount++;
}

static void UkeWmiHandleMgmtTxCompEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *body,
    UINT32 bodyLen
)
{
    UINT32 pos = 0U;
    UKE_WMI_TLV_VIEW tlv0;
    UINT32 descId;
    UINT32 status;

    /* Verified from wma_mgmt_tx_completion_handler: +4=desc_id, +8=status */
    if (!UkeWmiNextTlv(body, bodyLen, &pos, &tlv0) || tlv0.Len < 8U) {
        return;
    }
    descId = UkeWmiReadLe32(tlv0.Start + 4U);
    status = UkeWmiReadLe32(tlv0.Start + 8U);
    ctx->LastMgmtTxCompDescId = descId;
    ctx->LastMgmtTxCompStatus = status;
    ctx->MgmtTxCompCount++;
    if (ctx->Ops.FreeMgmtTxDma != 0) {
        ctx->Ops.FreeMgmtTxDma(ctx->Ops.UserCtx, descId, status);
    }
}

static void UkeWmiCaptureDbglogRecord(
    UKE_WMI_CTX *ctx,
    UINT32 tagId,
    const UINT8 *data,
    UINT32 len
)
{
    UINT32 off;

    if (ctx == 0) {
        return;
    }
    if ((len > 0U && data == 0) ||
        len > UKE_WMI_DBGLOG_BUF_BYTES ||
        ctx->DbgLogBytesCaptured > UKE_WMI_DBGLOG_BUF_BYTES ||
        (8U + len) > (UKE_WMI_DBGLOG_BUF_BYTES - ctx->DbgLogBytesCaptured)) {
        ctx->DbgLogDropCount++;
        return;
    }

    off = ctx->DbgLogBytesCaptured;
    UkeWmiWriteLe32(ctx->DbgLogBuf + off + 0U, tagId);
    UkeWmiWriteLe32(ctx->DbgLogBuf + off + 4U, len);
    if (len > 0U) {
        UkeWmiCopyMem(ctx->DbgLogBuf + off + 8U, data, len);
    }
    ctx->DbgLogBytesCaptured = off + 8U + len;
}

static void UkeWmiDispatchWmiEvent(
    UKE_WMI_CTX *ctx,
    const UINT8 *wmiPkt,
    UINT32 wmiLen
)
{
    UINT32 eventId;
    const UINT8 *body;
    UINT32 bodyLen;

    if (wmiLen < UKE_WMI_CMD_HDR_BYTES) {
        return;
    }

    eventId = UkeWmiReadLe32(wmiPkt) & 0x00FFFFFFU;
    body    = wmiPkt + UKE_WMI_CMD_HDR_BYTES;
    bodyLen = wmiLen - UKE_WMI_CMD_HDR_BYTES;

    ctx->WmiRxEvtCount++;
    ctx->LastWmiEventId = eventId;
    UkeWmiRecordRecentEvent(ctx, eventId);

    if (eventId == UKE_WMI_SERVICE_READY_EVENTID) {
        UkeWmiHandleServiceReadyEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_SERVICE_READY_EXT_EVENTID) {
        UkeWmiHandleServiceReadyExtEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_SERVICE_READY_EXT2_EVENTID) {
        UkeWmiHandleServiceReadyExt2Event(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_SERVICE_AVAILABLE_EVENTID) {
        UkeWmiHandleServiceAvailableEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_READY_EVENTID) {
        UkeWmiHandleReadyEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_SCAN_EVENTID) {
        UkeWmiHandleScanEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_VDEV_START_RESP_EVENTID) {
        UkeWmiHandleVdevStartRespEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_VDEV_STOPPED_EVENTID) {
        UkeWmiHandleVdevStoppedEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_VDEV_INSTALL_KEY_COMP_EVTID) {
        UkeWmiHandleInstallKeyCompEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_PEER_STA_KICKOUT_EVENTID) {
        ctx->PeerKickoutEventCount++;
        if (ctx->Ops.OnLinkLost != 0) {
            ctx->Ops.OnLinkLost(ctx->Ops.UserCtx, 0U, UKE_WMI_PEER_STA_KICKOUT_EVENTID);
        }
    } else if (eventId == UKE_WMI_ROAM_EVENTID) {
        UINT32 rpos = 0U;
        UKE_WMI_TLV_VIEW rtlv;
        if (UkeWmiNextTlv(body, bodyLen, &rpos, &rtlv) && rtlv.Len >= 8U) {
            UINT32 rvdev   = UkeWmiReadLe32(rtlv.Start + 4U);
            UINT32 rreason = UkeWmiReadLe32(rtlv.Start + 8U);
            if (rreason == UKE_WMI_ROAM_REASON_BMISS) {
                ctx->RoamBmissEventCount++;
                if (ctx->Ops.OnLinkLost != 0) {
                    ctx->Ops.OnLinkLost(ctx->Ops.UserCtx, rvdev, rreason);
                }
            }
        }
    } else if (eventId == UKE_WMI_PEER_DELETE_RESP_EVTID) {
        ctx->PeerDeleteRespReceived = 1U;
        ctx->PeerDeleteRespCount++;
    } else if (eventId == UKE_WMI_MGMT_RX_EVENTID) {
        UkeWmiHandleMgmtRxEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_MGMT_TX_COMPLETION_EVENTID) {
        UkeWmiHandleMgmtTxCompEvent(ctx, body, bodyLen);
    } else if (eventId == UKE_WMI_DEBUG_MESG_EVENTID) {
        ctx->DbgLogEventCount++;
        UkeWmiCaptureDbglogRecord(ctx, eventId, body, bodyLen);
    } else if (eventId == UKE_WMI_DIAG_EVENTID) {
        ctx->DiagEventCount++;
        UkeWmiCaptureDbglogRecord(ctx, eventId, body, bodyLen);
    } else if ((eventId & UKE_WMI_GRP_REGULATORY_MASK) == UKE_WMI_GRP_REGULATORY_BASE) {
        ctx->RegChanListEvents++;
    }
}

static void UkeWmiDispatchEp0Control(
    UKE_WMI_CTX *ctx,
    const UINT8 *payload,
    UINT32 payloadLen
)
{
    UINT16 msgId;

    if (payloadLen < 2U) {
        return;
    }

    msgId = UkeWmiReadLe16(payload + 0U);
    if (msgId == UKE_HTC_MSG_CONNECT_SERVICE_RESP_ID && payloadLen >= 12U) {
        UINT16 svcId  = UkeWmiReadLe16(payload + 2U);
        UINT8  status = payload[4];
        UINT8  epId   = payload[5];
        UINT16 maxMsg = UkeWmiReadLe16(payload + 6U);

        if (ctx->WaitConnRespActive != 0U && svcId == ctx->WaitConnRespSvcId) {
            ctx->WaitConnRespStatus = status;
            ctx->WaitConnRespEpId   = epId;
            ctx->WaitConnRespMaxMsg = maxMsg;
            ctx->WaitConnRespDone   = 1U;
        }
    }
}

/* =========================================================================
 * CE1/CE7 Silent Drain & CE2 HTC/WMI RX Pump
 * ========================================================================= */

static void UkeWmiDrainAuxPipe(UKE_WMI_CTX *ctx, UINT32 ceId)
{
    UINT32 iter;
    if (ctx == 0 || ctx->Ce == 0 || ceId >= UKE_CE_MAX_PIPES ||
        ctx->Ce->Pipes[ceId].PrimaryRing.NumEntries == 0U) {
        return;
    }

    for (iter = 0U; iter < 32U; ++iter) {
        UINT32 nbytes = 0U;
        UINT16 meta = 0U;
        UINT32 rc = UkeCePollRx(ctx->Ce, ceId, ctx->RxBuf, UKE_WMI_MAX_PKT_BYTES, &nbytes, &meta);
        if (rc != UKE_CE_OK) {
            break;
        }
        if (ceId == 1U) {
            ctx->Ce1DrainedCount++;
        } else if (ceId == 7U) {
            ctx->Ce7DrainedCount++;
        }
        /* Parse piggybacked HTC credit trailer, forward CE1 HTT T2H payloads, and capture CE7 diag payloads */
        if (nbytes >= UKE_HTC_HDR_BYTES) {
            UINT8 epId = ctx->RxBuf[0];
            UINT8 flags = ctx->RxBuf[1];
            UINT16 payLen = UkeWmiReadLe16(ctx->RxBuf + 2U);
            if ((UKE_HTC_HDR_BYTES + (UINT32)payLen) <= nbytes) {
                UINT32 upperLen = (UINT32)payLen;
                if ((flags & UKE_HTC_FLAG_RECV_TRAILER) != 0U) {
                    UINT8 tLen = ctx->RxBuf[4];
                    if ((UINT32)tLen <= (UINT32)payLen) {
                        upperLen = (UINT32)payLen - (UINT32)tLen;
                        if (tLen >= 4U) {
                            (void)UkeWmiProcessHtcTrailer(ctx, ctx->RxBuf + UKE_HTC_HDR_BYTES + upperLen, (UINT32)tLen);
                        }
                    } else {
                        upperLen = 0U;
                    }
                }
                if (ceId == 1U && upperLen > 0U && epId != UKE_HTC_ENDPOINT_CTRL &&
                    (ctx->HttEpId == 0U || epId == ctx->HttEpId) &&
                    ctx->Ops.OnHttT2h != 0) {
                    ctx->Ops.OnHttT2h(
                        ctx->Ops.UserCtx,
                        ctx->RxBuf + UKE_HTC_HDR_BYTES,
                        upperLen
                    );
                } else if (ceId == 7U && upperLen > 0U) {
                    ctx->Ce7CapturedCount++;
                    UkeWmiCaptureDbglogRecord(
                        ctx,
                        0xCE070000U | (UINT32)epId,
                        ctx->RxBuf + UKE_HTC_HDR_BYTES,
                        upperLen
                    );
                }
            }
        }
    }
}

UINT32 UkeWmiPumpRxOnce(UKE_WMI_CTX *ctx)
{
    UINT32 nbytes = 0U;
    UINT16 meta = 0U;
    UINT32 rc;
    UINT8 epId;
    UINT8 flags;
    UINT16 payLen;
    UINT32 upperLen;

    if (ctx == 0 || ctx->Ce == 0) {
        return UKE_CE_ERR_NOT_INIT;
    }

    /* Keep CE1 and CE7 drained so auxiliary T2H rings never stall (unless CE1 is actively polled by DP) */
    if (ctx->PauseCe1Drain == 0U) {
        UkeWmiDrainAuxPipe(ctx, 1U);
    }
    UkeWmiDrainAuxPipe(ctx, 7U);

    rc = UkeCePollRx(ctx->Ce, 2U, ctx->RxBuf, UKE_WMI_MAX_PKT_BYTES, &nbytes, &meta);
    if (rc != UKE_CE_OK) {
        return rc;
    }

    if (nbytes < UKE_HTC_HDR_BYTES) {
        return UKE_CE_OK;
    }

    epId   = ctx->RxBuf[0];
    flags  = ctx->RxBuf[1];
    payLen = UkeWmiReadLe16(ctx->RxBuf + 2U);

    if (epId >= UKE_HTC_MAX_ENDPOINTS ||
        (UKE_HTC_HDR_BYTES + (UINT32)payLen) > nbytes) {
        return UKE_CE_OK;
    }

    upperLen = (UINT32)payLen;
    if ((flags & UKE_HTC_FLAG_RECV_TRAILER) != 0U) {
        UINT8 trailerLen = ctx->RxBuf[4];
        if (trailerLen < 4U || (UINT32)trailerLen > (UINT32)payLen) {
            return UKE_CE_OK;
        }
        upperLen = (UINT32)payLen - (UINT32)trailerLen;
        (void)UkeWmiProcessHtcTrailer(
            ctx,
            ctx->RxBuf + UKE_HTC_HDR_BYTES + upperLen,
            (UINT32)trailerLen
        );
    }

    if (upperLen == 0U) {
        /* Credit-report-only HTC frame: silently consumed (Spec 04 Sec.1.2) */
        ctx->HtcCreditOnlyRxCount++;
        return UKE_CE_OK;
    }

    if (epId == UKE_HTC_ENDPOINT_CTRL) {
        UkeWmiDispatchEp0Control(ctx, ctx->RxBuf + UKE_HTC_HDR_BYTES, upperLen);
    } else if (ctx->WmiEpId != 0U && epId == ctx->WmiEpId) {
        UkeWmiDispatchWmiEvent(ctx, ctx->RxBuf + UKE_HTC_HDR_BYTES, upperLen);
    }

    return UKE_CE_OK;
}

/* =========================================================================
 * HTC EP0 & WMI CE3 TX Helpers
 * ========================================================================= */

static UINT32 UkeWmiSendCeWithRetry(
    UKE_WMI_CTX *ctx,
    UINT32 ceId,
    const UINT8 *pkt,
    UINT32 pktLen,
    UINT16 transferId
)
{
    UINT32 attempt;
    for (attempt = 0U; attempt < 200U; ++attempt) {
        UINT32 rc = UkeCeSend(ctx->Ce, ceId, pkt, pktLen, transferId);
        if (rc == UKE_CE_OK) {
            return UKE_WMI_OK;
        }
        if (rc != UKE_CE_ERR_RING_FULL) {
            return UKE_WMI_ERR_CE_TX;
        }
        UkeWmiDelayUs(ctx, 500U);
    }
    return UKE_WMI_ERR_CE_TX;
}

static UINT32 UkeWmiSendEp0Control(
    UKE_WMI_CTX *ctx,
    const UINT8 *payload,
    UINT16 payloadLen
)
{
    UINT32 totalLen = UKE_HTC_HDR_BYTES + (UINT32)payloadLen;
    if (totalLen > UKE_CE0_BUF_SIZE) {
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    UkeWmiZeroMem(ctx->TxBuf, UKE_HTC_HDR_BYTES);
    ctx->TxBuf[0] = UKE_HTC_ENDPOINT_CTRL;
    ctx->TxBuf[1] = 0U;
    UkeWmiWriteLe16(ctx->TxBuf + 2U, payloadLen);
    ctx->TxBuf[4] = 0U;
    ctx->TxBuf[5] = ctx->EpSeqNo[UKE_HTC_ENDPOINT_CTRL]++;
    UkeWmiCopyMem(ctx->TxBuf + UKE_HTC_HDR_BYTES, payload, (UINT32)payloadLen);

    return UkeWmiSendCeWithRetry(ctx, 0U, ctx->TxBuf, totalLen, UKE_HTC_ENDPOINT_CTRL);
}

static UINT32 UkeWmiConnectService(
    UKE_WMI_CTX *ctx,
    UINT16 serviceId,
    UINT16 connFlags,
    UINT8 *outEpId,
    UINT16 *outMaxMsgSize
)
{
    UINT8 req[8];
    UINT32 rc;
    UINT64 deadlineUs;
    UINT32 iter;

    if (outEpId != 0) {
        *outEpId = 0U;
    }
    if (outMaxMsgSize != 0) {
        *outMaxMsgSize = 0U;
    }

    UkeWmiZeroMem(req, (UINT32)sizeof(req));
    UkeWmiWriteLe16(req + 0U, UKE_HTC_MSG_CONNECT_SERVICE_ID);
    UkeWmiWriteLe16(req + 2U, serviceId);
    UkeWmiWriteLe16(req + 4U, connFlags);
    req[6] = 0U; /* ServiceMetaLength = 0 */
    req[7] = 0U;

    ctx->WaitConnRespActive = 1U;
    ctx->WaitConnRespSvcId  = serviceId;
    ctx->WaitConnRespStatus = 0xFFU;
    ctx->WaitConnRespEpId   = 0U;
    ctx->WaitConnRespMaxMsg = 0U;
    ctx->WaitConnRespDone   = 0U;

    rc = UkeWmiSendEp0Control(ctx, req, (UINT16)sizeof(req));
    if (rc != UKE_WMI_OK) {
        ctx->WaitConnRespActive = 0U;
        return rc;
    }

    deadlineUs = UkeWmiNowUs(ctx) + ((UINT64)UKE_WMI_HTC_CONN_TIMEOUT_MS * 1000ULL);
    for (iter = 0U; iter < (UKE_WMI_HTC_CONN_TIMEOUT_MS * 2U + 16U); ++iter) {
        UINT32 burst;
        for (burst = 0U; burst < 16U; ++burst) {
            if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
                break;
            }
            if (ctx->WaitConnRespDone != 0U) {
                break;
            }
        }
        if (ctx->WaitConnRespDone != 0U) {
            break;
        }
        if (UkeWmiWdogFired(ctx) != 0) {
            ctx->WaitConnRespActive = 0U;
            return UKE_WMI_ERR_WDOG_FIRED;
        }
        if (ctx->Ops.GetTimeUs != 0 && UkeWmiNowUs(ctx) >= deadlineUs) {
            break;
        }
        UkeWmiDelayUs(ctx, 1000U);
    }

    ctx->WaitConnRespActive = 0U;
    if (ctx->WaitConnRespDone == 0U) {
        return UKE_WMI_ERR_HTC_CONNECT_TIMEOUT;
    }
    if (ctx->WaitConnRespStatus != 0U ||
        ctx->WaitConnRespEpId == 0U ||
        ctx->WaitConnRespEpId >= UKE_HTC_MAX_ENDPOINTS ||
        ctx->WaitConnRespMaxMsg == 0U) {
        return UKE_WMI_ERR_HTC_CONNECT_FAILED;
    }

    if (outEpId != 0) {
        *outEpId = ctx->WaitConnRespEpId;
    }
    if (outMaxMsgSize != 0) {
        *outMaxMsgSize = ctx->WaitConnRespMaxMsg;
    }
    return UKE_WMI_OK;
}

static UINT32 UkeWmiSendSetupCompleteEx(UKE_WMI_CTX *ctx)
{
    UINT8 req[12];
    UkeWmiZeroMem(req, (UINT32)sizeof(req));
    UkeWmiWriteLe16(req + 0U, UKE_HTC_MSG_SETUP_COMPLETE_EX_ID);
    /* SetupFlags = 0 (credit flow enabled), MaxMsgsPerBundledRecv = 0 (IPCI) */
    return UkeWmiSendEp0Control(ctx, req, (UINT16)sizeof(req));
}

static UINT32 UkeWmiSendCmd(
    UKE_WMI_CTX *ctx,
    UINT32 cmdId,
    const UINT8 *tlvBody,
    UINT32 tlvBodyLen
)
{
    UINT32 wmiLen;
    UINT32 htcLen;
    UINT32 creditSz;
    UINT32 creditsNeeded;
    UINT8 htcFlags = 0U;
    UINT64 deadlineUs;
    UINT32 iter;
    UINT32 rc;

    if (ctx == 0 || ctx->WmiEpId == 0U || ctx->WmiEpId >= UKE_HTC_MAX_ENDPOINTS) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    wmiLen = UKE_WMI_CMD_HDR_BYTES + tlvBodyLen;
    htcLen = UKE_HTC_HDR_BYTES + wmiLen;
    if (htcLen > UKE_CE3_BUF_SIZE ||
        (ctx->WmiMaxMsgSize != 0U && wmiLen > (UINT32)ctx->WmiMaxMsgSize)) {
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    creditSz = (ctx->CreditSize != 0U) ? (UINT32)ctx->CreditSize : UKE_HTC_DEFAULT_CREDIT_SIZE;
    creditsNeeded = (htcLen + creditSz - 1U) / creditSz;
    if (creditsNeeded == 0U) {
        creditsNeeded = 1U;
    }

    /* Pause TX if WMI endpoint has insufficient credits; pump RX for credit reports */
    deadlineUs = UkeWmiNowUs(ctx) + ((UINT64)UKE_WMI_CREDIT_TIMEOUT_MS * 1000ULL);
    for (iter = 0U; ctx->WmiTxCredits < creditsNeeded && iter < (UKE_WMI_CREDIT_TIMEOUT_MS * 2U + 16U); ++iter) {
        UINT32 burst;
        for (burst = 0U; burst < 16U; ++burst) {
            if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
                break;
            }
            if (ctx->WmiTxCredits >= creditsNeeded) {
                break;
            }
        }
        if (ctx->WmiTxCredits >= creditsNeeded) {
            break;
        }
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
        if (ctx->Ops.GetTimeUs != 0 && UkeWmiNowUs(ctx) >= deadlineUs) {
            break;
        }
        UkeWmiDelayUs(ctx, 1000U);
    }

    if (ctx->WmiTxCredits < creditsNeeded) {
        return UKE_WMI_ERR_NO_CREDITS;
    }

    ctx->WmiTxCredits -= creditsNeeded;
    if (ctx->WmiTxCredits <= ctx->WmiTxCreditsPerMaxMsg) {
        htcFlags |= UKE_HTC_FLAG_NEED_CREDIT_UPDATE;
        ctx->HtcCreditReqCount++;
    }

    UkeWmiZeroMem(ctx->TxBuf, UKE_HTC_HDR_BYTES);
    ctx->TxBuf[0] = ctx->WmiEpId;
    ctx->TxBuf[1] = htcFlags;
    UkeWmiWriteLe16(ctx->TxBuf + 2U, (UINT16)wmiLen);
    ctx->TxBuf[4] = 0U;
    ctx->TxBuf[5] = ctx->EpSeqNo[ctx->WmiEpId]++;

    UkeWmiWriteLe32(ctx->TxBuf + UKE_HTC_HDR_BYTES, cmdId & 0x00FFFFFFU);
    if (tlvBodyLen > 0U && tlvBody != 0) {
        UkeWmiCopyMem(ctx->TxBuf + UKE_HTC_HDR_BYTES + UKE_WMI_CMD_HDR_BYTES, tlvBody, tlvBodyLen);
    }

    rc = UkeWmiSendCeWithRetry(ctx, 3U, ctx->TxBuf, htcLen, (UINT16)ctx->WmiEpId);
    if (rc == UKE_WMI_OK) {
        ctx->WmiTxCmdCount++;
    } else {
        /* CE did not enqueue the command: refund credits and sequence number to avoid leak. */
        ctx->WmiTxCredits += creditsNeeded;
        ctx->EpSeqNo[ctx->WmiEpId]--;
    }
    return rc;
}

/* =========================================================================
 * Dynamic Host Memory Chunk Allocation (Spec 04 Sec.2.5 Two-Pass Algorithm)
 * ========================================================================= */

static UINT32 UkeWmiAllocateHostMemChunks(UKE_WMI_CTX *ctx)
{
    UINT32 pass;
    UINT32 r;

    ctx->HostMemChunkCount = 0U;
    ctx->HostMemTotalBytes = 0ULL;

    if (ctx->HostMemReqCount == 0U) {
        return UKE_WMI_OK;
    }
    if (ctx->Ops.AllocMapHostChunk == 0) {
        return UKE_WMI_ERR_HOST_MEM_ALLOC;
    }

    /* Pass 0: contiguous requests (bit 3 = 0x08); Pass 1: non-contiguous */
    for (pass = 0U; pass < 2U; ++pass) {
        for (r = 0U; r < ctx->HostMemReqCount; ++r) {
            const UKE_WMI_HOST_MEM_REQ *req = &ctx->HostMemReqs[r];
            UINT32 isContig = ((req->NumUnitInfo & UKE_WMI_MEM_INFO_CONTIGUOUS) != 0U) ? 1U : 0U;
            UINT32 unitLen;
            UINT32 actualUnits;
            UINT64 totalBytes;
            UINT32 numChunks;
            UINT32 remUnits;
            UINT32 c;

            if ((pass == 0U && isContig == 0U) || (pass == 1U && isContig != 0U)) {
                continue;
            }

            unitLen = (req->UnitSize + 3U) & ~3U;
            if (unitLen == 0U) {
                continue;
            }

            if ((req->NumUnitInfo & UKE_WMI_MEM_INFO_NUM_PEERS) != 0U ||
                (req->NumUnitInfo & UKE_WMI_MEM_INFO_NUM_ACTIVE_PEERS) != 0U) {
                actualUnits = UKE_WMI_CFG_NUM_PEERS + 1U;
            } else {
                actualUnits = req->NumMaxUnits;
            }

            if (actualUnits == 0U) {
                continue;
            }

            totalBytes = (UINT64)actualUnits * (UINT64)unitLen;
            if (totalBytes > (16ULL * 1024ULL * 1024ULL)) {
                return UKE_WMI_ERR_HOST_MEM_LIMIT;
            }

            if (isContig != 0U) {
                /* Contiguous requests allocate as 1 contiguous chunk (no split) */
                UINT32 bypass = (req->ReqId < 32U &&
                    (((1U << req->ReqId) & UKE_WMI_HOST_MEM_CONTIG_BYPASS_MASK) != 0U)) ? 1U : 0U;
                (void)bypass;
                numChunks = 1U;
            } else {
                /* Non-contiguous requests split into <= 256 KiB chunks */
                numChunks = (UINT32)(totalBytes >> 18U) + 1U;
                if (numChunks > actualUnits) {
                    numChunks = actualUnits;
                }
                while (numChunks < actualUnits) {
                    UINT32 unitsPer = (actualUnits + numChunks - 1U) / numChunks;
                    if (((UINT64)unitsPer * (UINT64)unitLen) <= (UINT64)UKE_WMI_HOST_MEM_MAX_CHUNK_BYTES) {
                        break;
                    }
                    numChunks++;
                }
            }

            if ((ctx->HostMemChunkCount + numChunks) > UKE_WMI_MAX_HOST_MEM_CHUNKS) {
                return UKE_WMI_ERR_HOST_MEM_LIMIT;
            }

            remUnits = actualUnits;
            for (c = 0U; c < numChunks; ++c) {
                UINT32 remChunks = numChunks - c;
                UINT32 chunkUnits = (remUnits + remChunks - 1U) / remChunks;
                UINT32 chunkBytes = chunkUnits * unitLen;
                UINT32 allocBytes = (chunkBytes + 4095U) & ~4095U;
                UINT64 iova = 0ULL;
                UINT64 pa = 0ULL;
                UINT32 allocRc;
                UKE_WMI_HOST_MEM_CHUNK *dst;

                allocRc = ctx->Ops.AllocMapHostChunk(
                    ctx->Ops.UserCtx,
                    req->ReqId,
                    allocBytes,
                    &iova,
                    &pa
                );
                if (allocRc != 0U || iova == 0ULL) {
                    return UKE_WMI_ERR_HOST_MEM_ALLOC;
                }

                dst = &ctx->HostMemChunks[ctx->HostMemChunkCount++];
                dst->ReqId      = req->ReqId;
                dst->SizeBytes  = chunkBytes;
                dst->AllocBytes = allocBytes;
                dst->Reserved0  = 0U;
                dst->Iova       = iova;
                dst->Pa         = pa;
                ctx->HostMemTotalBytes += (UINT64)allocBytes;

                remUnits -= chunkUnits;
            }
        }
    }

    return UKE_WMI_OK;
}

/* =========================================================================
 * WMI Command Builders (Spec 04 Sec.2.5, 3.2, 3.3, 3.4, 3.5)
 * ========================================================================= */

static UINT32 UkeWmiSendInitCmd(UKE_WMI_CTX *ctx)
{
    UINT8 *buf = ctx->CmdScratch;
    UINT32 pos = 0U;
    UINT32 i;
    UINT32 hwModeId = 0U;
    UINT32 startFreq;
    UINT32 endFreq;
    UINT32 chunkArrBytes;

    /* Select hw_mode_id: prefer 0 (SINGLE) if present in SERVICE_READY_EXT, else HwModeIds[0] */
    if (ctx->ServiceReadyExtReceived != 0U && ctx->NumHwModes > 0U) {
        UINT32 foundZero = 0U;
        UINT32 count = (ctx->NumHwModes > 8U) ? 8U : ctx->NumHwModes;
        for (i = 0U; i < count; ++i) {
            if (ctx->HwModeIds[i] == 0U) {
                foundZero = 1U;
                break;
            }
        }
        hwModeId = (foundZero != 0U) ? 0U : ctx->HwModeIds[0];
    }
    ctx->SelectedHwModeId = hwModeId;

    chunkArrBytes = ctx->HostMemChunkCount * 20U;
    /* Total size: 32 + 336 + (4 + 20*N) + 16 + (4 + 16) = 408 + 20*N (<= 1048 B for N<=32) */
    if ((408U + chunkArrBytes) > UKE_WMI_CMD_SCRATCH_BYTES) {
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    UkeWmiZeroMem(buf, 408U + chunkArrBytes);

    /* TLV [0]: wmi_init_cmd_fixed_param (32 B, 0x004a001c) */
    UkeWmiWriteLe32(buf + pos + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_INIT_FIXED, 28U));
    for (i = 0U; i < 6U; ++i) {
        UINT32 v = (ctx->FwAbiVersion[0] != 0U) ? ctx->FwAbiVersion[i] : g_UkeWmiStockHostAbi[i];
        UkeWmiWriteLe32(buf + pos + 4U + (i * 4U), v);
    }
    UkeWmiWriteLe32(buf + pos + 28U, ctx->HostMemChunkCount);
    pos += 32U;

    /* TLV [1]: wmi_resource_config (336 B, 0x004b014c) -- exact stock QCA6750 defaults */
    UkeWmiWriteLe32(buf + pos + 0U,   UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_RESOURCE_CFG, 332U));
    UkeWmiWriteLe32(buf + pos + 4U,   UKE_WMI_CFG_NUM_VDEVS);     /* num_vdevs = 4 */
    UkeWmiWriteLe32(buf + pos + 8U,   UKE_WMI_CFG_NUM_PEERS);     /* num_peers = 38 */
    UkeWmiWriteLe32(buf + pos + 12U,  3U);                        /* num_offload_peers */
    UkeWmiWriteLe32(buf + pos + 16U,  3U);                        /* num_offload_reorder_buffs */
    UkeWmiWriteLe32(buf + pos + 20U,  2U);                        /* num_peer_keys */
    UkeWmiWriteLe32(buf + pos + 24U,  UKE_WMI_CFG_NUM_TIDS);      /* num_tids = 76 */
    UkeWmiWriteLe32(buf + pos + 28U,  16U);                       /* ast_skid_limit */
    UkeWmiWriteLe32(buf + pos + 32U,  3U);                        /* tx_chain_mask (2x2 QCA6750) */
    UkeWmiWriteLe32(buf + pos + 36U,  3U);                        /* rx_chain_mask (2x2 QCA6750) */
    UkeWmiWriteLe32(buf + pos + 40U,  100U);                      /* rx_timeout_pri[0] */
    UkeWmiWriteLe32(buf + pos + 44U,  100U);                      /* rx_timeout_pri[1] */
    UkeWmiWriteLe32(buf + pos + 48U,  100U);                      /* rx_timeout_pri[2] */
    UkeWmiWriteLe32(buf + pos + 52U,  40U);                       /* rx_timeout_pri[3] */
    UkeWmiWriteLe32(buf + pos + 56U,  2U);                        /* rx_decap_mode = ETHERNET */
    UkeWmiWriteLe32(buf + pos + 60U,  8U);                        /* scan_max_pending_req */
    UkeWmiWriteLe32(buf + pos + 64U,  3U);                        /* bmiss_offload_max_vdev */
    UkeWmiWriteLe32(buf + pos + 68U,  3U);                        /* roam_offload_max_vdev */
    UkeWmiWriteLe32(buf + pos + 72U,  8U);                        /* roam_offload_max_ap_profiles */
    UkeWmiWriteLe32(buf + pos + 88U,  1024U);                     /* tx_dbg_log_size */
    UkeWmiWriteLe32(buf + pos + 112U, 3U);                        /* gtk_offload_max_vdev */
    UkeWmiWriteLe32(buf + pos + 116U, 1056U);                     /* num_msdu_desc */
    UkeWmiWriteLe32(buf + pos + 120U, 10U);                       /* max_frag_entries */
    UkeWmiWriteLe32(buf + pos + 124U, 1U);                        /* num_tdls_vdevs */
    UkeWmiWriteLe32(buf + pos + 128U, 2U);                        /* num_tdls_conn_table_entries */
    UkeWmiWriteLe32(buf + pos + 132U, 3U);                        /* beacon_tx_offload_max_vdev */
    UkeWmiWriteLe32(buf + pos + 136U, 32U);                       /* num_multicast_filter_entries */
    UkeWmiWriteLe32(buf + pos + 144U, 6U);                        /* num_keep_alive_pattern */
    UkeWmiWriteLe32(buf + pos + 152U, 1U);                        /* max_tdls_concurrent_sleep_sta */
    UkeWmiWriteLe32(buf + pos + 156U, 1U);                        /* max_tdls_concurrent_buffer_sta */
    UkeWmiWriteLe32(buf + pos + 164U, 1U);                        /* num_ocb_vdevs */
    UkeWmiWriteLe32(buf + pos + 168U, 2U);                        /* num_ocb_channels */
    UkeWmiWriteLe32(buf + pos + 172U, 2U);                        /* num_ocb_schedules */
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    UkeWmiWriteLe32(buf + pos + 176U, 0xC110D640U);               /* flag1: Stock Android WCN6750 + BSS_CHANNEL_INFO_64 + RX_SKIP_DEFRAG */
#else
    UkeWmiWriteLe32(buf + pos + 176U, 0x40000600U);               /* flag1 */
#endif
    UkeWmiWriteLe32(buf + pos + 256U, 0U);                        /* use_pdev_id = 0 (legacy!) */
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    UkeWmiWriteLe32(buf + pos + 276U, 0x00001022U);               /* flags2: Stock Android WCN6750 (bit 12 = 0x1000) */
#else
    UkeWmiWriteLe32(buf + pos + 276U, 0x00000022U);               /* flags2 */
#endif
    UkeWmiWriteLe32(buf + pos + 280U, 16U);                       /* max_bcn_tx_power / rx_ring_size */
    UkeWmiWriteLe32(buf + pos + 324U, 2U);                        /* max_conc_cxns */
    pos += 336U;

    /* TLV [2]: wmi_host_mem_chunk[] (0x0012, 20 B per chunk) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, chunkArrBytes));
    pos += 4U;
    for (i = 0U; i < ctx->HostMemChunkCount; ++i) {
        const UKE_WMI_HOST_MEM_CHUNK *ch = &ctx->HostMemChunks[i];
        UINT32 ptrLo = (UINT32)(ch->Iova & 0xFFFFFFFFULL);
        UINT32 ptrHi = (ctx->SvcPtrHiEnabled != 0U) ? (UINT32)(ch->Iova >> 32U) : 0U;
        UkeWmiWriteLe32(buf + pos + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_HOST_MEM_CHUNK, 16U));
        UkeWmiWriteLe32(buf + pos + 4U,  ch->ReqId);
        UkeWmiWriteLe32(buf + pos + 8U,  ptrLo);
        UkeWmiWriteLe32(buf + pos + 12U, ch->SizeBytes);
        UkeWmiWriteLe32(buf + pos + 16U, ptrHi);
        pos += 20U;
    }

    /* TLV [3]: wmi_init_cmd_hw_mode_param (16 B, 0x0203000c) */
    UkeWmiWriteLe32(buf + pos + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_INIT_HW_MODE_PARAM, 12U));
    UkeWmiWriteLe32(buf + pos + 4U,  0U);       /* reserved */
    UkeWmiWriteLe32(buf + pos + 8U,  hwModeId); /* hw_mode_id */
    UkeWmiWriteLe32(buf + pos + 12U, 1U);       /* num_band_to_mac = 1 */
    pos += 16U;

    /* TLV [4]: wmi_band_to_mac_param[1] (4 B hdr + 16 B elem, pdev_id = 0) */
    startFreq = (ctx->Low2GhzChan != 0U) ? ctx->Low2GhzChan : 2412U;
    endFreq   = (ctx->High5GhzChan != 0U) ? ctx->High5GhzChan : 5825U;
    UkeWmiWriteLe32(buf + pos + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 16U));
    UkeWmiWriteLe32(buf + pos + 4U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_BAND_TO_MAC_PARAM, 12U));
    UkeWmiWriteLe32(buf + pos + 8U,  0U);        /* pdev_id = 0 (legacy QCA6750!) */
    UkeWmiWriteLe32(buf + pos + 12U, startFreq);
    UkeWmiWriteLe32(buf + pos + 16U, endFreq);
    pos += 20U;

    return UkeWmiSendCmd(ctx, UKE_WMI_INIT_CMDID, buf, pos);
}

UINT32 UkeWmiSendSetRegdomain(
    UKE_WMI_CTX *ctx,
    UINT32 regDomain,
    UINT32 rd2g,
    UINT32 rd5g,
    UINT32 ctl2g,
    UINT32 ctl5g,
    UINT32 dfsDomain
)
{
    UINT8 *buf;
    UINT32 rc;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 224U);

    /* 224 B single TLV 0x005100dc, pdev_id = 0 (Spec 04 Sec.3.2) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SET_REGDOMAIN, 220U));
    UkeWmiWriteLe32(buf + 4U,  0U);          /* pdev_id = 0 */
    UkeWmiWriteLe32(buf + 8U,  regDomain);
    UkeWmiWriteLe32(buf + 12U, rd2g);
    UkeWmiWriteLe32(buf + 16U, rd5g);
    UkeWmiWriteLe32(buf + 20U, ctl2g);
    UkeWmiWriteLe32(buf + 24U, ctl5g);
    UkeWmiWriteLe32(buf + 28U, dfsDomain);

    rc = UkeWmiSendCmd(ctx, UKE_WMI_PDEV_SET_REGDOMAIN_CMDID, buf, 224U);
    if (rc == UKE_WMI_OK) {
        ctx->RegdomainSent = 1U;
    }
    return rc;
}

UINT32 UkeWmiSendPdevSetParam(
    UKE_WMI_CTX *ctx,
    UINT32 paramId,
    UINT32 paramValue
)
{
    UINT8 *buf;
    UINT32 rc;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 16U);

    /* Exact 16 B single TLV 0x0052000C, pdev_id = 0 (Spec 05 Sec.5.2) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PDEV_SET_PARAM, 12U));
    UkeWmiWriteLe32(buf + 4U,  0U); /* pdev_id = 0 (legacy use_pdev_id=0) */
    UkeWmiWriteLe32(buf + 8U,  paramId);
    UkeWmiWriteLe32(buf + 12U, paramValue);

    rc = UkeWmiSendCmd(ctx, UKE_WMI_PDEV_SET_PARAM_CMDID, buf, 16U);
    if (rc == UKE_WMI_OK) {
        ctx->PdevParamsSent++;
    }
    return rc;
}

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
static UINT32 UkeWmiSendVdevSetParam(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 paramId,
    UINT32 paramValue
)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 16U);

    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(0x005FU, 12U)); /* wmi_vdev_set_param_cmd_fixed_param */
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  paramId);
    UkeWmiWriteLe32(buf + 12U, paramValue);

    return UkeWmiSendCmd(ctx, 0x00005008U, buf, 16U);
}

static UINT32 UkeWmiSendWlmLatencyLevel(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 level,
    UINT32 latencyFlags
)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 32U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(0x02AAU, 28U)); /* wmi_wlm_config_cmd_fixed_param */
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  level);
    UkeWmiWriteLe32(buf + 12U, latencyFlags);
    UkeWmiWriteLe32(buf + 16U, latencyFlags);
    return UkeWmiSendCmd(ctx, 0x0003C001U, buf, 32U);
}

static UINT32 UkeWmiSendSmpsParam(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 paramId,
    UINT32 paramValue
)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 16U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(0x00DAU, 12U)); /* wmi_sta_smps_param_cmd_fixed_param */
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  paramId);
    UkeWmiWriteLe32(buf + 12U, paramValue);
    return UkeWmiSendCmd(ctx, 0x00022002U, buf, 16U);
}

static UINT32 UkeWmiSendCoexConfig(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 cfgType,
    UINT32 a1,
    UINT32 a2,
    UINT32 a3,
    UINT32 a4,
    UINT32 a5,
    UINT32 a6
)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 36U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(0x020AU, 32U)); /* wmi_coex_config_cmd_fixed_param */
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  cfgType);
    UkeWmiWriteLe32(buf + 12U, a1);
    UkeWmiWriteLe32(buf + 16U, a2);
    UkeWmiWriteLe32(buf + 20U, a3);
    UkeWmiWriteLe32(buf + 24U, a4);
    UkeWmiWriteLe32(buf + 28U, a5);
    UkeWmiWriteLe32(buf + 32U, a6);
    return UkeWmiSendCmd(ctx, 0x00029003U, buf, 36U);
}

static UINT32 UkeWmiSendChAvoidUpdate(UKE_WMI_CTX *ctx)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    buf = ctx->CmdScratch;
    UkeWmiWriteLe32(buf + 0U, UKE_WMITLV_SET_HDR(0x0114U, 0U)); /* wmi_chan_avoid_update_cmd_param */
    return UkeWmiSendCmd(ctx, 0x00029002U, buf, 4U);
}
#endif

UINT32 UkeWmiSendScanChanList(
    UKE_WMI_CTX *ctx,
    const UINT32 *chanList,
    UINT32 chanCount
)
{
    UINT32 sent = 0U;
    UINT32 chunkIdx = 0U;
    UINT32 rc;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }
    if (chanList == 0 || chanCount == 0U) {
        chanList  = g_UkeWmiDefaultScanChannels;
        chanCount = UKE_WMI_DEFAULT_SCAN_CHAN_COUNT;
    }

    while (sent < chanCount) {
        UINT32 rem = chanCount - sent;
        UINT32 batchCount = (rem > UKE_WMI_SCAN_CHAN_LIST_MAX_PER_CMD)
            ? UKE_WMI_SCAN_CHAN_LIST_MAX_PER_CMD
            : rem;
        UINT32 totalLen = 16U + 4U + (batchCount * 28U);
        UINT8 *buf = ctx->CmdScratch;
        UINT32 flags = UKE_WMI_SCAN_CHAN_FLAG_MAX_BW_PRES |
                       ((chunkIdx > 0U) ? UKE_WMI_SCAN_CHAN_FLAG_APPEND : 0U);
        UINT32 k;

        if (totalLen > UKE_WMI_CMD_SCRATCH_BYTES) {
            return UKE_WMI_ERR_PKT_TOO_LARGE;
        }
        UkeWmiZeroMem(buf, totalLen);

        /* TLV [0]: wmi_scan_chan_list_cmd_fixed_param (16 B, 0x004f000c) */
        UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_SCAN_CHAN_LIST_FIXED, 12U));
        UkeWmiWriteLe32(buf + 4U,  batchCount);
        UkeWmiWriteLe32(buf + 8U,  flags);
        UkeWmiWriteLe32(buf + 12U, 0U); /* pdev_id = 0 (legacy QCA6750) */

        /* TLV [1]: wmi_channel[] (4 B ARRAY_STRUC + batchCount * 28 B) */
        UkeWmiWriteLe32(buf + 16U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, batchCount * 28U));
        for (k = 0U; k < batchCount; ++k) {
            UINT32 off = 20U + (k * 28U);
            UINT32 freq = chanList[sent + k] & 0xFFFFFU;
            UINT32 is2g = (freq <= 2999U) ? 1U : 0U;
            UINT32 isDfs = ((freq >= 5260U && freq <= 5320U) ||
                            (freq >= 5500U && freq <= 5720U)) ? 1U : 0U;
            UINT32 info = (is2g != 0U ? UKE_WMI_CHAN_MODE_11G : UKE_WMI_CHAN_MODE_11A) |
                          UKE_WMI_CHAN_INFO_ALLOW_HT |
                          UKE_WMI_CHAN_INFO_ALLOW_VHT |
                          UKE_WMI_CHAN_INFO_ALLOW_HE;
            UINT32 maxPwr = (is2g != 0U) ? 20U : 23U;
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
            UINT32 maxBw = (is2g != 0U) ? 40U
                : (((freq >= 5180U && freq <= 5320U) || (freq >= 5500U && freq <= 5640U)) ? 160U
                   : ((freq == 5825U) ? 20U : 80U));
            UINT32 regInfo1 = (maxPwr << 8U) | (maxPwr << 16U); /* max_power + max_reg_power (stock send_scan_chan_list_cmd_tlv) */
            UINT32 regInfo2 = (maxPwr << 8U) | (maxBw << 16U);  /* max_reg_power + max_bw (160 MHz 5G / 40 MHz 2G) */
#else
            UINT32 regInfo1 = (maxPwr << 16U);
            UINT32 regInfo2 = (maxPwr << 8U) | (0x01U << 16U); /* max_tx_power + 20 MHz bw (0x01) */
#endif

            if (is2g != 0U && freq >= 2467U) {
                info |= UKE_WMI_CHAN_INFO_PASSIVE;
            }
            if (isDfs != 0U) {
                info |= (UKE_WMI_CHAN_INFO_PASSIVE | UKE_WMI_CHAN_INFO_DFS);
            }

            UkeWmiWriteLe32(buf + off + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_CHANNEL, 24U));
            UkeWmiWriteLe32(buf + off + 4U,  freq);
            UkeWmiWriteLe32(buf + off + 8U,  freq);
            UkeWmiWriteLe32(buf + off + 12U, 0U);
            UkeWmiWriteLe32(buf + off + 16U, info);
            UkeWmiWriteLe32(buf + off + 20U, regInfo1);
            UkeWmiWriteLe32(buf + off + 24U, regInfo2);
        }

        rc = UkeWmiSendCmd(ctx, UKE_WMI_SCAN_CHAN_LIST_CMDID, buf, totalLen);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        sent += batchCount;
        chunkIdx++;
    }

    ctx->ScanChanListSent = 1U;
    return UKE_WMI_OK;
}

static void UkeWmiPackMacLe(const UKE_WMI_CTX *ctx, UINT32 *outLo, UINT32 *outHi)
{
    *outLo = (UINT32)ctx->MacAddr[0] |
             ((UINT32)ctx->MacAddr[1] << 8U) |
             ((UINT32)ctx->MacAddr[2] << 16U) |
             ((UINT32)ctx->MacAddr[3] << 24U);
    *outHi = (UINT32)ctx->MacAddr[4] |
             ((UINT32)ctx->MacAddr[5] << 8U);
}

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
/* Exact 16 B WMI_PDEV_SET_BASE_MACADDR_CMDID (0x400D) from send_set_base_macaddr_indicate_cmd_tlv. */
static UINT32 UkeWmiSendBaseMacAddr(UKE_WMI_CTX *ctx)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }

    UkeWmiEnsureValidMac(ctx);
    UkeWmiPackMacLe(ctx, &macLo, &macHi);

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 16U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(0x00ACU, 12U)); /* wmi_pdev_set_base_macaddr_cmd_fixed_param */
    UkeWmiWriteLe32(buf + 4U,  0U);                               /* pdev_id = 0 */
    UkeWmiWriteLe32(buf + 8U,  macLo);
    UkeWmiWriteLe32(buf + 12U, macHi);

    return UkeWmiSendCmd(ctx, 0x0000400DU, buf, 16U);
}
#endif

UINT32 UkeWmiCreateStaVdev(UKE_WMI_CTX *ctx)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;
    UINT32 rc;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    UkeWmiEnsureValidMac(ctx);

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 88U);

    UkeWmiPackMacLe(ctx, &macLo, &macHi);

    /* Exact 88 B 3-TLV layout (Spec 04 Sec.3.3) */
    /* TLV [0]: wmi_vdev_create_cmd_fixed_param (48 B, 0x0056002c) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_CREATE_FIXED, 44U));
    UkeWmiWriteLe32(buf + 4U,  0U);                   /* vdev_id = 0 */
    UkeWmiWriteLe32(buf + 8U,  UKE_WMI_VDEV_TYPE_STA);/* vdev_type = 2 (STA) */
    UkeWmiWriteLe32(buf + 12U, 0U);                   /* vdev_subtype = 0 */
    UkeWmiWriteLe32(buf + 16U, macLo);                /* vdev_macaddr31to0 */
    UkeWmiWriteLe32(buf + 20U, macHi);                /* vdev_macaddr47to32 */
    UkeWmiWriteLe32(buf + 24U, 2U);                   /* num_cfg_txrx_streams = 2 */
    UkeWmiWriteLe32(buf + 28U, 0U);                   /* pdev_id = 0 (legacy!) */
    UkeWmiWriteLe32(buf + 32U, 0U);                   /* flags = 0 */
    UkeWmiWriteLe32(buf + 36U, 0U);                   /* vdev_stats_id = 0 */

    /* TLV [1]: wmi_vdev_txrx_streams[2] (4 B array hdr + 2 x 16 B = 36 B) */
    UkeWmiWriteLe32(buf + 48U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 32U));
    /* Elem 0: 2.4 GHz (band=0, tx=2, rx=2) */
    UkeWmiWriteLe32(buf + 52U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_TXRX_STREAMS, 12U));
    UkeWmiWriteLe32(buf + 56U, 0U);
    UkeWmiWriteLe32(buf + 60U, 2U);
    UkeWmiWriteLe32(buf + 64U, 2U);
    /* Elem 1: 5 GHz (band=1, tx=2, rx=2) */
    UkeWmiWriteLe32(buf + 68U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_TXRX_STREAMS, 12U));
    UkeWmiWriteLe32(buf + 72U, 1U);
    UkeWmiWriteLe32(buf + 76U, 2U);
    UkeWmiWriteLe32(buf + 80U, 2U);

    /* TLV [2]: Empty ARRAY_STRUC (4 B, 0x00120000) */
    UkeWmiWriteLe32(buf + 84U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));

    rc = UkeWmiSendCmd(ctx, UKE_WMI_VDEV_CREATE_CMDID, buf, 88U);
    if (rc == UKE_WMI_OK) {
        ctx->VdevCreated = 1U;
    }
    return rc;
}

#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
/* Create self-peer for host unit tests (live stock Android does NOT send 0x6001 for STA VDEV 0). */
static UINT32 UkeWmiCreateSelfPeer(UKE_WMI_CTX *ctx)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }

    UkeWmiEnsureValidMac(ctx);
    UkeWmiPackMacLe(ctx, &macLo, &macHi);

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 24U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_CREATE, 16U)); /* 0x00610010 */
    UkeWmiWriteLe32(buf + 4U,  0U);                                                  /* vdev_id = 0 */
    UkeWmiWriteLe32(buf + 8U,  macLo);                                               /* peer_macaddr31to0 */
    UkeWmiWriteLe32(buf + 12U, macHi);                                               /* peer_macaddr47to32 */
    UkeWmiWriteLe32(buf + 16U, UKE_WMI_PEER_TYPE_SELF);                              /* peer_type = 1 (SELF) */
    UkeWmiWriteLe32(buf + 20U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));  /* 0x00120000 */

    return UkeWmiSendCmd(ctx, UKE_WMI_PEER_CREATE_CMDID, buf, 24U);
}
#endif

UINT32 UkeWmiStopScan(UKE_WMI_CTX *ctx, UINT32 stopAll)
{
    UINT8 *buf;
    UINT32 rc;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 24U);

    /* Exact 24 B single TLV 0x004e0014, pdev_id = 0 (Spec 04 Sec.3.5) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_STOP_SCAN_FIXED, 20U));
    UkeWmiWriteLe32(buf + 4U,  ctx->ActiveScanReqId);
    UkeWmiWriteLe32(buf + 8U,  ctx->ActiveScanId);
    UkeWmiWriteLe32(buf + 12U, (stopAll != 0U) ? UKE_WMI_SCAN_STOP_ALL : UKE_WMI_SCAN_STOP_ONE);
    UkeWmiWriteLe32(buf + 16U, 0U); /* vdev_id = 0 */
    UkeWmiWriteLe32(buf + 20U, 0U); /* pdev_id = 0 */

    rc = UkeWmiSendCmd(ctx, UKE_WMI_STOP_SCAN_CMDID, buf, 24U);
    if (rc == UKE_WMI_OK) {
        ctx->ScanStopped = 1U;
        ctx->ScanActive  = 0U;
    }
    return rc;
}

/* =========================================================================
 * Wait Loop Helper
 * ========================================================================= */

static void UkeWmiInvokePollTick(const UKE_WMI_CTX *ctx)
{
    if (ctx != 0 && ctx->Ops.OnPollTick != 0) {
        ctx->Ops.OnPollTick(ctx->Ops.UserCtx);
    }
}

static int UkeWmiScanQuiescing(const UKE_WMI_CTX *ctx)
{
    return ctx->Ops.ScanQuiescing != 0 && ctx->Ops.ScanQuiescing(ctx->Ops.UserCtx) != 0U;
}

static UINT32 UkeWmiWaitForFlag(
    UKE_WMI_CTX *ctx,
    const UINT32 *flagPtr,
    UINT32 timeoutMs,
    UINT32 timeoutErr
)
{
    UINT64 deadlineUs = UkeWmiNowUs(ctx) + ((UINT64)timeoutMs * 1000ULL);
    UINT32 maxIter = (timeoutMs * 2U) + 32U;
    UINT32 iter;

    for (iter = 0U; iter < maxIter; ++iter) {
        UINT32 burst;
        if (*flagPtr != 0U) {
            return UKE_WMI_OK;
        }
        for (burst = 0U; burst < 16U; ++burst) {
            if (UkeWmiScanQuiescing(ctx)) {
                return UKE_WMI_ERR_SCAN_QUIESCED;
            }
            if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
                break;
            }
            if (*flagPtr != 0U) {
                return UKE_WMI_OK;
            }
        }
        UkeWmiInvokePollTick(ctx);
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
        if (ctx->Ops.GetTimeUs != 0 && UkeWmiNowUs(ctx) >= deadlineUs) {
            break;
        }
        UkeWmiDelayUs(ctx, 1000U);
    }

    return (*flagPtr != 0U) ? UKE_WMI_OK : timeoutErr;
}

static void UkeWmiDrainForMs(UKE_WMI_CTX *ctx, UINT32 durationMs)
{
    UINT64 deadlineUs = UkeWmiNowUs(ctx) + ((UINT64)durationMs * 1000ULL);
    UINT32 maxIter = durationMs + 4U;
    UINT32 iter;

    for (iter = 0U; iter < maxIter; ++iter) {
        UINT32 burst;
        if (UkeWmiScanQuiescing(ctx)) {
            return;
        }
        for (burst = 0U; burst < 16U; ++burst) {
            if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
                break;
            }
        }
        UkeWmiInvokePollTick(ctx);
        if (ctx->Ops.GetTimeUs != 0 && UkeWmiNowUs(ctx) >= deadlineUs) {
            break;
        }
        if (ctx->Ops.DelayUs == 0) {
            break;
        }
        UkeWmiDelayUs(ctx, 1000U);
    }
}

/* =========================================================================
 * Gate F3 Full Boot: HTC Connect -> SETUP_COMPLETE_EX -> WMI Boot -> VDEV
 * ========================================================================= */

UINT32 UkeWmiInit(
    UKE_WMI_CTX *ctx,
    UKE_CE_STATE *ce,
    const UKE_HTC_READY_INFO *htcReady,
    const UKE_WMI_OPS *ops
)
{
    UINT32 rc;
    UINT32 creditAlloc;
    UINT16 wmiConnFlags;

    if (ctx == 0 || ce == 0 || ce->Initialized == 0U || htcReady == 0 || htcReady->Valid == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }

    UkeWmiZeroMem(ctx, (UINT32)sizeof(*ctx));
    ctx->Ce              = ce;
    ctx->HtcReady        = *htcReady;
    ctx->XiaomiF29fIndex = 0xFFFFFFFFU;
    if (ops != 0) {
        ctx->Ops = *ops;
    }

    ctx->CreditSize = (htcReady->CreditSize != 0U) ? htcReady->CreditSize : UKE_HTC_DEFAULT_CREDIT_SIZE;
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    creditAlloc = (htcReady->CreditCount != 0U)
        ? ((htcReady->CreditCount > 4U) ? 4U : (UINT32)htcReady->CreditCount)
        : 1U;
#else
    creditAlloc = (htcReady->CreditCount != 0U && htcReady->CreditCount <= 255U)
        ? (UINT32)htcReady->CreditCount
        : UKE_HTC_DEFAULT_CREDIT_COUNT;
#endif
    wmiConnFlags = (UINT16)((creditAlloc & 0xFFU) << 8U); /* 0x0100 for credit_count=1 */

    /* 1. HTT_DATA_MSG_SVC (0x0300, ConnectionFlags=0x0008, flow OFF) matching stock order */
    if (ctx->Ops.ConnectOptionalServices != 0U || ctx->Ops.ConnectHttService != 0U) {
        UINT8 httEp = 0U;
        UINT16 httMax = 0U;
        ctx->LastStep = UKE_WMI_STEP_HTC_CONNECT_HTT;
        rc = UkeWmiConnectService(
            ctx,
            UKE_HTC_SVC_HTT_DATA_MSG,
            UKE_HTC_CONN_FLAG_DISABLE_CRED_FLOW,
            &httEp,
            &httMax
        );
        if (rc == UKE_WMI_OK) {
            ctx->HttEpId       = httEp;
            ctx->HttMaxMsgSize = httMax;
        } else if (rc == UKE_WMI_ERR_WDOG_FIRED || ctx->Ops.ConnectHttService != 0U) {
            return rc;
        }
    }

    /* 2. Mandatory WMI_CONTROL_SVC (0x0100, ConnectionFlags=0x0200, credit flow ON) */
    ctx->LastStep = UKE_WMI_STEP_HTC_CONNECT_WMI;
    rc = UkeWmiConnectService(
        ctx,
        UKE_HTC_SVC_WMI_CONTROL,
        wmiConnFlags,
        &ctx->WmiEpId,
        &ctx->WmiMaxMsgSize
    );
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    ctx->InitialWmiCredits     = creditAlloc;
    ctx->WmiTxCredits          = creditAlloc;
    ctx->EpCredits[ctx->WmiEpId] = creditAlloc;
    ctx->WmiTxCreditsPerMaxMsg = ((UINT32)ctx->WmiMaxMsgSize + (UINT32)ctx->CreditSize - 1U) / (UINT32)ctx->CreditSize;
    if (ctx->WmiTxCreditsPerMaxMsg == 0U) {
        ctx->WmiTxCreditsPerMaxMsg = 1U;
    }

    /* 3. Optional WMI_CONTROL_SVC_WMAC (0x0107, ConnectionFlags=0x0000) if CE7 is initialized */
    if (ctx->Ops.ConnectOptionalServices != 0U &&
        ce->Pipes[7].PrimaryRing.NumEntries != 0U) {
        UINT8 wmacEp = 0U;
        UINT16 wmacMax = 0U;
        ctx->LastStep = UKE_WMI_STEP_HTC_CONNECT_WMAC;
        rc = UkeWmiConnectService(ctx, UKE_HTC_SVC_WMI_CONTROL_WMAC, 0x0000U, &wmacEp, &wmacMax);
        if (rc == UKE_WMI_OK) {
            ctx->WmacEpId = wmacEp;
        } else if (rc == UKE_WMI_ERR_WDOG_FIRED) {
            return rc;
        }
    }

    /* 3b. Optional pre-SETUP_COMPLETE hook (DP UMAC SRNG init matching cds_open -> dp_soc_init) */
    if (ctx->Ops.BeforeSetupComplete != 0) {
        ctx->LastStep = UKE_WMI_STEP_DP_UMAC_INIT;
        rc = ctx->Ops.BeforeSetupComplete(ctx->Ops.UserCtx, ctx);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }

    /* 4. HTC_MSG_SETUP_COMPLETE_EX_ID (0x0005, SetupFlags=0, MaxMsgsPerBundledRecv=0) */
    ctx->LastStep = UKE_WMI_STEP_HTC_SETUP_COMPLETE;
    rc = UkeWmiSendSetupCompleteEx(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    ctx->SetupCompleteSent = 1U;

    /* 5. Await WMI_SERVICE_READY_EVENTID (0x0001) */
    ctx->LastStep = UKE_WMI_STEP_WAIT_SVC_READY;
    rc = UkeWmiWaitForFlag(
        ctx,
        &ctx->ServiceReadyReceived,
        UKE_WMI_BOOT_EVENT_TIMEOUT_MS,
        UKE_WMI_ERR_SVC_READY_TIMEOUT
    );
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    /* 6. Await WMI_SERVICE_READY_EXT_EVENTID (0x4009) if wire svc 77 is set */
    if (ctx->SvcExtRequired != 0U) {
        ctx->LastStep = UKE_WMI_STEP_WAIT_SVC_READY_EXT;
        rc = UkeWmiWaitForFlag(
            ctx,
            &ctx->ServiceReadyExtReceived,
            UKE_WMI_BOOT_EVENT_TIMEOUT_MS,
            UKE_WMI_ERR_SVC_EXT_TIMEOUT
        );
        if (rc != UKE_WMI_OK) {
            return rc;
        }
    }

    /* 7. Await WMI_SERVICE_READY_EXT2_EVENTID (0x4022) if wire svc 220 is set */
    if (ctx->SvcExt2Required != 0U) {
        ctx->LastStep = UKE_WMI_STEP_WAIT_SVC_READY_EXT2;
        rc = UkeWmiWaitForFlag(
            ctx,
            &ctx->ServiceReadyExt2Received,
            UKE_WMI_BOOT_EVENT_TIMEOUT_MS,
            UKE_WMI_ERR_SVC_EXT2_TIMEOUT
        );
        if (rc != UKE_WMI_OK) {
            return rc;
        }
    }

    /* 8. Allocate & SMMU-map contiguous host memory chunks requested by firmware */
    ctx->LastStep = UKE_WMI_STEP_ALLOC_HOST_MEM;
    rc = UkeWmiAllocateHostMemChunks(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    /* 9. Send WMI_INIT_CMDID (0x0001) */
    ctx->LastStep = UKE_WMI_STEP_SEND_WMI_INIT;
    rc = UkeWmiSendInitCmd(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    ctx->WmiInitSent = 1U;

    /* 10. Await WMI_READY_EVENTID (0x0002) and verify status == 0 */
    ctx->LastStep = UKE_WMI_STEP_WAIT_WMI_READY;
    rc = UkeWmiWaitForFlag(
        ctx,
        &ctx->WmiReadyReceived,
        UKE_WMI_BOOT_EVENT_TIMEOUT_MS,
        UKE_WMI_ERR_WMI_READY_TIMEOUT
    );
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    if (ctx->FwReadyStatus != 0U) {
        return UKE_WMI_ERR_WMI_READY_STATUS;
    }

    /* 11. Drain async WMI_REG_CHAN_LIST_CC[_EXT] events & credit reports */
    ctx->LastStep = UKE_WMI_STEP_SET_REGDOMAIN;
    UkeWmiDrainForMs(ctx, UKE_WMI_REG_DRAIN_MS);
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    /* Only send 0x4001 if FW does NOT offload regdb (Spec 04 Sec.3.2 & Sec.4) */
    if (ctx->SvcRegdbOffload == 0U && ctx->RegChanListEvents == 0U) {
        rc = UkeWmiSendSetRegdomain(
            ctx,
            0x0074U, /* CN reg_dmn_pair */
            4U,      /* rd2g_idx */
            53U,     /* rd5g_idx */
            0x60U,   /* CTL_CHN 2G */
            0x60U,   /* CTL_CHN 5G */
            4U       /* DFS_CN */
        );
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        UkeWmiDrainForMs(ctx, 20U);
    }

    /* 11b. Optional post-WMI_READY hook (DP HTT attach target matching cds_enable -> dp_soc_attach_target_wifi3) */
    if (ctx->Ops.OnWmiReady != 0) {
        ctx->LastStep      = UKE_WMI_STEP_DP_HTT_ATTACH;
        ctx->PauseCe1Drain = 1U;
        rc = ctx->Ops.OnWmiReady(ctx->Ops.UserCtx, ctx);
        ctx->PauseCe1Drain = 0U;
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /* 11b2. Set base MAC address via WMI_PDEV_SET_BASE_MACADDR_CMDID (0x400D) before VDEV_CREATE */
    rc = UkeWmiSendBaseMacAddr(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    UkeWmiDrainForMs(ctx, 20U);
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }
#endif

    /* 11c. Pre-scan WMI_PDEV_SET_PARAM (0x4003) RF/chainmask/power/ANI/burst init (Spec 05 Sec.5.2) */
    {
        UINT32 chainMask = ((ctx->TxRxChainmask & 0x3U) != 0U) ? (ctx->TxRxChainmask & 0x3U) : 0x3U;
        static const UINT32 kPreScanParams[6][2] = {
            { UKE_WMI_PDEV_PARAM_TX_CHAIN_MASK,   0U     }, /* overridden by chainMask */
            { UKE_WMI_PDEV_PARAM_RX_CHAIN_MASK,   0U     }, /* overridden by chainMask */
            { UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT2G, 0x3FU  },
            { UKE_WMI_PDEV_PARAM_TXPOWER_LIMIT5G, 0x3FU  },
            { UKE_WMI_PDEV_PARAM_ANI_ENABLE,      1U     },
            { UKE_WMI_PDEV_PARAM_RTS_SIFS_BURST,  1U     }
        };
        UINT32 pIdx;
        ctx->LastStep = UKE_WMI_STEP_PDEV_SET_PARAM;
        for (pIdx = 0U; pIdx < 6U; ++pIdx) {
            UINT32 pid = kPreScanParams[pIdx][0];
            UINT32 pval = (pIdx < 2U) ? chainMask : kPreScanParams[pIdx][1];
            rc = UkeWmiSendPdevSetParam(ctx, pid, pval);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        UkeWmiDrainForMs(ctx, 20U);
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }

    /* Populate FW scan channel list table via WMI_SCAN_CHAN_LIST_CMDID (0x3003) before VDEV_CREATE */
    rc = UkeWmiSendScanChanList(ctx, 0, 0U);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    UkeWmiDrainForMs(ctx, 50U);
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    /* 12. Create STA VDEV 0 (88 B exact, pdev_id = 0) + mandatory self-peer (0x6001) */
    ctx->LastStep = UKE_WMI_STEP_VDEV_CREATE;
    rc = UkeWmiCreateStaVdev(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    UkeWmiDrainForMs(ctx, 150U);
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }

#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
    rc = UkeWmiCreateSelfPeer(ctx);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    UkeWmiDrainForMs(ctx, 50U);
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }
#endif

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /* 13. Live stock Android wire-level post-VDEV sequence (captured on Pad 7 qca_cld3_qca6750.ko):
     *     - NO WMI_PEER_CREATE (0x6001) self-peer for STA VDEV 0
     *     - WMI_PDEV_SET_PARAM (0x4003) 0x0C/0x0B + full WMI_VDEV_SET_PARAM (0x5008)
     *     - WMI_WLM_LATENCY_LEVEL (0x3C001, level=0, flags=0x64)
     *     - WMI_PDEV_SET_PARAM 0x98/0x9D/0x88/0xA0/0xC4/0xC3 + WMI_SET_SMPS_PARAMS (0x22002) x3
     *     - WMI_COEX_CONFIG_CMDID (0x29003) x8 + WMI_PDEV_SET_PARAM 0x97/0x34 + WMI_PDEV_CH_AVOID_UPDATE (0x29002)
     */
    {
        static const UINT32 kStockPrePostPdev[2][2] = {
            { 0x000CU, 0x00000010U },
            { 0x000BU, 0x00000010U }
        };
        static const UINT32 kStockPostVdevParams[24][2] = {
            { 0x00A7U, 0x00000001U },
            { 0x004CU, 0x000007FFU },
            { 0x004EU, 0x00000000U },
            { 0x004FU, 0x00000000U },
            { 0x0001U, 0x00100000U },
            { 0x0002U, 0x00001F40U },
            { 0x001EU, 0x00000001U },
            { 0x006FU, 0x00000000U },
            { 0x8002U, 0x00000037U },
            { 0x006CU, 0x00000001U },
            { 0x006DU, 0x00000000U },
            { 0x0072U, 0x0000000AU },
            { 0x0073U, 0x00000014U },
            { 0x0078U, 0x00000079U },
            { 0x0012U, 0x0000000AU },
            { 0x0013U, 0x00000014U },
            { 0x00BFU, 0x00000000U },
            { 0x00C0U, 0x00000000U },
            { 0x0030U, 0x00000001U },
            { 0x0081U, 0x00000001U },
            { 0x002CU, 0x00000021U },
            { 0x007DU, 0x00000000U },
            { 0x009AU, 0x00000001U },
            { 0x00BEU, 0x00000003U }
        };
        static const UINT32 kStockPostPdevParams[6][2] = {
            { 0x0098U, 0x00000001U },
            { 0x009DU, 0x00000005U },
            { 0x0088U, 0x00000000U },
            { 0x00A0U, 0x00000017U },
            { 0x00C4U, 0x00000000U },
            { 0x00C3U, 0x00000000U }
        };
        static const UINT32 kStockSmpsParams[3][2] = {
            { 0x0003U, 0x0000002EU },
            { 0x0004U, 0x0000001AU },
            { 0x0005U, 0x00000001U }
        };
        static const UINT32 kStockCoexCfg[8][7] = {
            { 0x0CU, 0x00000064U, 0U,          0U,          0U,          0U,          0U          },
            { 0x13U, 0xFFFFFFB0U, 0U,          0U,          0U,          0U,          0U          },
            { 0x18U, 0x00000000U, 0U,          0U,          0U,          0U,          0U          },
            { 0x19U, 0x00000019U, 0U,          0U,          0U,          0U,          0U          },
            { 0x1AU, 0xFFFFFFBFU, 0U,          0U,          0U,          0U,          0U          },
            { 0x1BU, 0xFFFFFFE7U, 0xFFFFFFEBU, 0xFFFFFFECU, 0xFFFFFFF0U, 0xFFFFFFF1U, 0xFFFFFFF5U },
            { 0x2AU, 0x00000001U, 0U,          0U,          0U,          0U,          0U          },
            { 0x30U, 0x00000000U, 0U,          0U,          0U,          0U,          0U          }
        };
        static const UINT32 kStockTailPdev[2][2] = {
            { 0x0097U, 0x00000000U },
            { 0x0034U, 0x00000001U }
        };
        UINT32 k;

        for (k = 0U; k < 2U; ++k) {
            rc = UkeWmiSendPdevSetParam(ctx, kStockPrePostPdev[k][0], kStockPrePostPdev[k][1]);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        for (k = 0U; k < 24U; ++k) {
            rc = UkeWmiSendVdevSetParam(ctx, 0U, kStockPostVdevParams[k][0], kStockPostVdevParams[k][1]);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        rc = UkeWmiSendWlmLatencyLevel(ctx, 0U, 0U, 0x00000064U);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        for (k = 0U; k < 6U; ++k) {
            rc = UkeWmiSendPdevSetParam(ctx, kStockPostPdevParams[k][0], kStockPostPdevParams[k][1]);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        for (k = 0U; k < 3U; ++k) {
            rc = UkeWmiSendSmpsParam(ctx, 0U, kStockSmpsParams[k][0], kStockSmpsParams[k][1]);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        for (k = 0U; k < 8U; ++k) {
            rc = UkeWmiSendCoexConfig(
                ctx, 0U,
                kStockCoexCfg[k][0],
                kStockCoexCfg[k][1], kStockCoexCfg[k][2], kStockCoexCfg[k][3],
                kStockCoexCfg[k][4], kStockCoexCfg[k][5], kStockCoexCfg[k][6]
            );
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        for (k = 0U; k < 2U; ++k) {
            rc = UkeWmiSendPdevSetParam(ctx, kStockTailPdev[k][0], kStockTailPdev[k][1]);
            if (rc != UKE_WMI_OK) {
                return rc;
            }
        }
        rc = UkeWmiSendChAvoidUpdate(ctx);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        UkeWmiDrainForMs(ctx, 40U);
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }
#endif

    ctx->LastStep = UKE_WMI_STEP_DONE;
    return UKE_WMI_OK;
}

/* =========================================================================
 * Gate F3 Active / Passive Wi-Fi Scan (Spec 04 Sec.3.4 - 3.7)
 * ========================================================================= */


UINT32 UkeWmiRunScan(
    UKE_WMI_CTX *ctx,
    const UINT32 *chanList,
    UINT32 chanCount,
    UINT32 passiveOnly,
    UINT32 timeoutMs
)
{
    UINT8 *buf;
    UINT32 pos = 0U;
    UINT32 i;
    UINT32 rc;
    UINT32 scanId;
    UINT32 scanReqId;
    UINT64 startUs;
    UINT64 deadlineUs;
    UINT32 maxIter;
    UINT32 iter;
    UINT32 customList;

    if (ctx == 0 || ctx->Ce == 0 || ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }

    if (UkeWmiScanQuiescing(ctx)) {
        return UKE_WMI_ERR_SCAN_QUIESCED;
    }
    customList = (chanList != 0 && chanCount != 0U) ? 1U : 0U;
    if (chanList == 0 || chanCount == 0U) {
        chanList  = g_UkeWmiDefaultScanChannels;
        chanCount = UKE_WMI_DEFAULT_SCAN_CHAN_COUNT;
    }
    if (chanCount > UKE_WMI_MAX_SCAN_CHANNELS) {
        chanCount = UKE_WMI_MAX_SCAN_CHANNELS;
    }
    if (timeoutMs == 0U) {
        timeoutMs = UKE_WMI_DEFAULT_SCAN_TIMEOUT_MS;
    }

    /* Ensure STA VDEV 0 exists */
    if (ctx->VdevCreated == 0U) {
        ctx->LastStep = UKE_WMI_STEP_VDEV_CREATE;
        rc = UkeWmiCreateStaVdev(ctx);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        UkeWmiDrainForMs(ctx, 150U);
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }

    /* Reset per-scan AP table & counters so repeated scans are completely clean */
    ctx->ScanSent            = 0U;
    ctx->ScanStarted         = 0U;
    ctx->ScanCompleted       = 0U;
    ctx->ScanStartFailed     = 0U;
    ctx->ScanTimedOut        = 0U;
    ctx->ScanStopped         = 0U;
    ctx->ScanEventsCount     = 0U;
    ctx->ScanEventMask       = 0U;
    ctx->ScanCompletedReason = 0xFFU;
    ctx->LastScanChannelFreq = 0U;
    ctx->MgmtRxCount         = 0U;
    ctx->MgmtRxDropCount     = 0U;
    ctx->RecentEventCount    = 0U;
    ctx->BeaconRxCount       = 0U;
    ctx->ProbeRespRxCount    = 0U;
    ctx->ApCount             = 0U;
    ctx->XiaomiF29fFound     = 0U;
    ctx->XiaomiF29fIndex     = 0xFFFFFFFFU;
    ctx->ScanDurationMs      = 0U;
    ctx->ChannelsRequested   = chanCount;
    UkeWmiZeroMem(ctx->RecentEventIds, (UINT32)sizeof(ctx->RecentEventIds));
    UkeWmiZeroMem(ctx->Aps, (UINT32)sizeof(ctx->Aps));

    if (ctx->ScanChanListSent == 0U || customList != 0U) {
        rc = UkeWmiSendScanChanList(ctx, chanList, chanCount);
        if (rc != UKE_WMI_OK) {
            return rc;
        }
        UkeWmiDrainForMs(ctx, 50U);
        if (UkeWmiWdogFired(ctx) != 0) {
            return UKE_WMI_ERR_WDOG_FIRED;
        }
    }

    /* Drain stale RX frames & pick up any pending credit reports */
    for (i = 0U; i < 32U; ++i) {
        if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
            break;
        }
    }
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    for (i = 0U; i < 16U; ++i) {
        UkeWmiDrainAuxPipe(ctx, 7U);
    }
    UkeWmiResetDbglogCapture(ctx);
#endif

    ctx->ScanSeq++;
    scanReqId            = 0x0000A000U;
    scanId               = 0x0000A000U + (ctx->ScanSeq & 0x0FFFU);
    ctx->ActiveScanReqId = scanReqId;
    ctx->ActiveScanId    = scanId;

    /* Build exact 9-TLV WMI_START_SCAN_CMDID (0x3001, Spec 04 Sec.3.4) */
    buf = ctx->CmdScratch;
    {
        UINT32 totalLen = 172U + (4U + (chanCount * 4U)) + (7U * 4U) + 12U;
        if (totalLen > UKE_WMI_CMD_SCRATCH_BYTES) {
            return UKE_WMI_ERR_PKT_TOO_LARGE;
        }
        UkeWmiZeroMem(buf, totalLen);
    }

    /* TLV [0]: wmi_start_scan_cmd_fixed_param (172 B, 0x004d00a8) -- NO pdev_id! */
    UkeWmiWriteLe32(buf + 0U,   UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_START_SCAN_FIXED, 168U));
    UkeWmiWriteLe32(buf + 4U,   scanId);
    UkeWmiWriteLe32(buf + 8U,   scanReqId);
    UkeWmiWriteLe32(buf + 12U,  0U);                              /* vdev_id = 0 */
    UkeWmiWriteLe32(buf + 16U,  1U);                              /* WMI_SCAN_PRIORITY_LOW */
    UkeWmiWriteLe32(buf + 20U,  UKE_WMI_SCAN_NOTIFY_ALL_BASE);    /* 0x000001FF */
    UkeWmiWriteLe32(buf + 24U,  65U);                             /* dwell_time_active (5G) */
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    UkeWmiWriteLe32(buf + 28U,  130U);                            /* dwell_time_passive (stock RoamScan_PassiveCH_DwellTime=130 ms > 102.4 ms DFS BI) */
    UkeWmiWriteLe32(buf + 32U,  50U);                             /* stock min_rest_time */
    UkeWmiWriteLe32(buf + 36U,  500U);                            /* stock max_rest_time */
    UkeWmiWriteLe32(buf + 40U,  (passiveOnly != 0U) ? 0U : 20U);  /* repeat_probe_time (stock gScanProbeRepeatTime=20 ms) */
    UkeWmiWriteLe32(buf + 44U,  0U);                              /* probe_spacing_time */
    UkeWmiWriteLe32(buf + 48U,  25U);                             /* stock idle_time */
    UkeWmiWriteLe32(buf + 52U,  30000U);                          /* max_scan_time */
    UkeWmiWriteLe32(buf + 56U,  0U);                              /* probe_delay */
    UkeWmiWriteLe32(buf + 60U,  (passiveOnly != 0U)
        ? 0x0000002DU
        : UKE_WMI_SCAN_CTRL_ACTIVE_BCAST);                        /* 0x0000002D passive without STRICT_PASSIVE */
#else
    UkeWmiWriteLe32(buf + 28U,  130U);                            /* dwell_time_passive (> 102.4 ms beacon interval) */
    UkeWmiWriteLe32(buf + 32U,  0U);                              /* min_rest_time */
    UkeWmiWriteLe32(buf + 36U,  0U);                              /* max_rest_time */
    UkeWmiWriteLe32(buf + 40U,  (passiveOnly != 0U) ? 0U : 20U);  /* repeat_probe_time */
    UkeWmiWriteLe32(buf + 44U,  0U);                              /* probe_spacing_time */
    UkeWmiWriteLe32(buf + 48U,  0U);                              /* idle_time */
    UkeWmiWriteLe32(buf + 52U,  30000U);                          /* max_scan_time */
    UkeWmiWriteLe32(buf + 56U,  0U);                              /* probe_delay */
    UkeWmiWriteLe32(buf + 60U,  (passiveOnly != 0U)
        ? UKE_WMI_SCAN_CTRL_PASSIVE
        : UKE_WMI_SCAN_CTRL_ACTIVE_BCAST);                        /* 0x0000002E active / 0x0001002D strict passive */
#endif
    UkeWmiWriteLe32(buf + 64U,  0U);                              /* burst_duration */
    UkeWmiWriteLe32(buf + 68U,  chanCount);                       /* num_chan */
    UkeWmiWriteLe32(buf + 72U,  0U);                              /* num_bssid = 0 (wildcard) */
    UkeWmiWriteLe32(buf + 76U,  0U);                              /* num_ssids = 0 (broadcast) */
    UkeWmiWriteLe32(buf + 80U,  10U);                             /* ie_len = QCN MCS12/13 IE */
    UkeWmiWriteLe32(buf + 84U,  (passiveOnly != 0U) ? 0U : 2U);   /* n_probes */
    UkeWmiWriteLe32(buf + 136U, 0U);                              /* num_ext_chan_hint = 0 */
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    UkeWmiWriteLe32(buf + 140U, 0U);                              /* Gate F3 Run 23: stock scan_ctrl_flags_ext = 0 */
#else
    UkeWmiWriteLe32(buf + 140U, (passiveOnly != 0U) ? UKE_WMI_SCAN_CTRL_EXT_PASSIVE : 0U);
#endif
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    UkeWmiWriteLe32(buf + 144U, 80U);                             /* stock active_max_channel_time_2g=80 ms */
#else
    UkeWmiWriteLe32(buf + 144U, 80U);                             /* dwell_time_active_2g */
#endif
    UkeWmiWriteLe32(buf + 148U, 60U);                             /* dwell_time_active_6g */
    UkeWmiWriteLe32(buf + 152U, 60U);                             /* dwell_time_passive_6g */
    UkeWmiWriteLe32(buf + 156U, 0U);                              /* scan_start_offset */
    UkeWmiWriteLe32(buf + 160U, 25U);                             /* min_dwell_time_6g */
    UkeWmiWriteLe32(buf + 164U, 0U);                              /* reserved */
    UkeWmiWriteLe32(buf + 168U, 0U);                              /* mld_id */
    pos = 172U;

    /* TLV [1]: chan_list[] (0x0010, ARRAY_UINT32, phymode=0 auto) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_UINT32, chanCount * 4U));
    pos += 4U;
    for (i = 0U; i < chanCount; ++i) {
        UkeWmiWriteLe32(buf + pos, chanList[i] & 0xFFFFFU);
        pos += 4U;
    }

    /* TLV [2]: ssid_list (0x0013, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_FIXED_STRUC, 0U));
    pos += 4U;
    /* TLV [3]: bssid_list (0x0013, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_FIXED_STRUC, 0U));
    pos += 4U;
    /* TLV [4]: ie_data (0x0011), 10 B QCN IE padded to 12 B for 4-byte TLV alignment */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, 12U));
    pos += 4U;
    UkeWmiCopyMem(buf + pos, g_UkeWmiQcnHeMcs13Ie, 10U);
    pos += 10U;
    UkeWmiWriteLe16(buf + pos, 0U);
    pos += 2U;
    /* TLV [5]: ext_chan_hint (0x0012, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    pos += 4U;
    /* TLV [6]: per-channel dwell mode bytes (0x0011, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, 0U));
    pos += 4U;
    /* TLV [7]: short SSID list (0x0013, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_FIXED_STRUC, 0U));
    pos += 4U;
    /* TLV [8]: 6 GHz RNR params (0x0013, empty) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_FIXED_STRUC, 0U));
    pos += 4U;

    ctx->LastStep = UKE_WMI_STEP_START_SCAN;
    if (UkeWmiScanQuiescing(ctx)) {
        return UKE_WMI_ERR_SCAN_QUIESCED;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }
    startUs = UkeWmiNowUs(ctx);
    rc = UkeWmiSendCmd(ctx, UKE_WMI_START_SCAN_CMDID, buf, pos);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    ctx->ScanSent   = 1U;
    ctx->ScanActive = 1U;

    /* Poll CE2 until SCAN_COMPLETED / START_FAILED or timeout */
    ctx->LastStep = UKE_WMI_STEP_POLL_SCAN;
    deadlineUs = startUs + ((UINT64)timeoutMs * 1000ULL);
    maxIter    = (timeoutMs * 2U) + 64U;

    for (iter = 0U; iter < maxIter; ++iter) {
        UINT32 burst;
        UINT32 cancel = ctx->Ops.ScanQuiescing ? ctx->Ops.ScanQuiescing(ctx->Ops.UserCtx) : 0U;
        if (cancel != 0U) {
            /* In D0 the worker owns STOP_ONE. During a power transition
             * F2B retains the outstanding ID and owns STOP_ALL instead. */
            UINT64 now = UkeWmiNowUs(ctx);
            ctx->ScanDurationMs = now >= startUs ? (UINT32)((now - startUs) / 1000ULL) : 0U;
            if (cancel == UKE_WMI_CANCEL_TASK) {
                rc = UkeWmiStopScan(ctx, 0U);
                if (rc != UKE_WMI_OK) {
                    return rc;
                }
            }
            return UKE_WMI_ERR_SCAN_QUIESCED;
        }
        for (burst = 0U; burst < 64U; ++burst) {
            if (UkeWmiPumpRxOnce(ctx) != UKE_CE_OK) {
                break;
            }
        }
        UkeWmiInvokePollTick(ctx);
        if (ctx->ScanCompleted != 0U || ctx->ScanStartFailed != 0U) {
            ctx->ScanActive = 0U;
            break;
        }
        if (UkeWmiWdogFired(ctx) != 0) {
            UINT64 endUs = UkeWmiNowUs(ctx);
            ctx->ScanActive     = 0U;
            ctx->ScanDurationMs = (endUs >= startUs) ? (UINT32)((endUs - startUs) / 1000ULL) : 0U;
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
            {
                UINT32 ce7Flush;
                for (ce7Flush = 0U; ce7Flush < 8U; ++ce7Flush) {
                    UkeWmiDrainAuxPipe(ctx, 7U);
                }
            }
#endif
            return UKE_WMI_ERR_WDOG_FIRED;
        }
        if (ctx->Ops.GetTimeUs != 0 && UkeWmiNowUs(ctx) >= deadlineUs) {
            ctx->ScanTimedOut = 1U;
            break;
        }
        UkeWmiDelayUs(ctx, 1000U);
    }

    /* Briefly drain trailing Beacon/ProbeResp frames queued around SCAN_COMPLETED */
    if (ctx->ScanCompleted != 0U) {
        UkeWmiDrainForMs(ctx, 30U);
    }

    /* If scan is still active on timeout/exit, issue WMI_STOP_SCAN_CMDID (0x3002) */
    if (ctx->ScanActive != 0U) {
        ctx->LastStep = UKE_WMI_STEP_STOP_SCAN;
        (void)UkeWmiStopScan(ctx, 0U);
        UkeWmiDrainForMs(ctx, 150U);
    }

    {
        UINT64 endUs = UkeWmiNowUs(ctx);
        if (endUs >= startUs) {
            ctx->ScanDurationMs = (UINT32)((endUs - startUs) / 1000ULL);
        }
    }

    if (ctx->ScanStartFailed != 0U) {
        return UKE_WMI_ERR_SCAN_START_FAILED;
    }
    if (ctx->ScanCompleted == 0U && ctx->ScanTimedOut != 0U) {
        return UKE_WMI_ERR_SCAN_TIMEOUT;
    }

    ctx->LastStep = UKE_WMI_STEP_DONE;
    return UKE_WMI_OK;
}

/* =========================================================================
 * Firmware WMI_DBGLOG_CFG_CMDID (0x0001D003) & Debug/Diag Capture Helpers
 * ========================================================================= */

void UkeWmiResetDbglogCapture(UKE_WMI_CTX *ctx)
{
    if (ctx == 0) {
        return;
    }
    ctx->DbgLogEventCount = 0U;
    ctx->DiagEventCount = 0U;
    ctx->Ce7CapturedCount = 0U;
    ctx->DbgLogDropCount = 0U;
    ctx->DbgLogBytesCaptured = 0U;
    UkeWmiZeroMem(ctx->DbgLogBuf, UKE_WMI_DBGLOG_BUF_BYTES);
}

UINT32 UkeWmiBuildDbglogCfgCmd(
    UINT8 *outBuf,
    UINT32 outBufLen,
    UINT32 param,
    UINT32 value,
    const UINT32 *args,
    UINT32 numArgs
)
{
    UINT32 i;

    if (outBuf == 0 ||
        outBufLen < UKE_WMI_DBGLOG_CFG_BODY_BYTES ||
        numArgs > UKE_WMI_DBGLOG_MAX_ARGS ||
        (numArgs > 0U && args == 0)) {
        return 0U;
    }

    UkeWmiZeroMem(outBuf, UKE_WMI_DBGLOG_CFG_BODY_BYTES);
    UkeWmiWriteLe32(outBuf + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_DBGLOG_CFG, 8U));
    UkeWmiWriteLe32(outBuf + 4U, param);
    UkeWmiWriteLe32(outBuf + 8U, value);
    UkeWmiWriteLe32(outBuf + 12U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_UINT32, UKE_WMI_DBGLOG_MAX_ARGS * 4U));
    for (i = 0U; i < numArgs; ++i) {
        UkeWmiWriteLe32(outBuf + 16U + (i * 4U), args[i]);
    }
    return UKE_WMI_DBGLOG_CFG_BODY_BYTES;
}

UINT32 UkeWmiSendDbglogCfg(
    UKE_WMI_CTX *ctx,
    UINT32 param,
    UINT32 value,
    const UINT32 *args,
    UINT32 numArgs
)
{
    UINT32 bodyLen;

    if (ctx == 0) {
        return UKE_WMI_ERR_NOT_READY;
    }

    bodyLen = UkeWmiBuildDbglogCfgCmd(
        ctx->CmdScratch,
        UKE_WMI_CMD_SCRATCH_BYTES,
        param,
        value,
        args,
        numArgs
    );
    if (bodyLen == 0U) {
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    return UkeWmiSendCmd(ctx, UKE_WMI_DBGLOG_CFG_CMDID, ctx->CmdScratch, bodyLen);
}

UINT32 UkeWmiEnableFwDbglog(
    UKE_WMI_CTX *ctx,
    UINT32 logLevel,
    UINT32 modBitmapLo,
    UINT32 modBitmapHi
)
{
    UINT32 rc;
    UINT32 modArgs[2];

    if (ctx == 0) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (modBitmapLo == 0U && modBitmapHi == 0U) {
        modBitmapLo = UKE_WMI_DBGLOG_DEFAULT_MOD_LO;
        modBitmapHi = UKE_WMI_DBGLOG_DEFAULT_MOD_HI;
    }

    /* 1. Enable reporting across all VDEVs (matches stock dbglog_report_enable) */
    rc = UkeWmiSendDbglogCfg(ctx, UKE_WMI_DBGLOG_PARAM_VDEV_ENABLE_BITMAP, 0x0000FFFFU, 0, 0U);
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    /* 2. Enable module bitmap across 37+ firmware modules */
    modArgs[0] = modBitmapLo;
    modArgs[1] = modBitmapHi;
    rc = UkeWmiSendDbglogCfg(ctx, UKE_WMI_DBGLOG_PARAM_MOD_ENABLE_BITMAP, 0U, modArgs, 2U);
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    /* 3. Set global log level (matches stock dbglog_set_log_lvl) */
    return UkeWmiSendDbglogCfg(
        ctx,
        UKE_WMI_DBGLOG_PARAM_LOG_LEVEL,
        (logLevel & 0xFFFFU) | 0xFFFF0000U,
        0,
        0U
    );
}

/* =========================================================================
 * Stage 1 STA Connect / Auth / Assoc / Key / Mgmt-TX WMI Primitives
 * Verified verbatim against stock Pad 7 qca_cld3_qca6750.ko.
 * ========================================================================= */

static void UkeWmiPackMac6Le(const UINT8 mac[6], UINT32 *outLo, UINT32 *outHi)
{
    *outLo = (UINT32)mac[0] |
             ((UINT32)mac[1] << 8U) |
             ((UINT32)mac[2] << 16U) |
             ((UINT32)mac[3] << 24U);
    *outHi = (UINT32)mac[4] |
             ((UINT32)mac[5] << 8U);
}

UINT32 UkeWmiSendVdevSetParamCmd(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 paramId,
    UINT32 paramValue
)
{
    UINT8 *buf;

    if (ctx == 0 || paramId == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 16U);
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_SET_PARAM_FIXED, 12U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  paramId);
    UkeWmiWriteLe32(buf + 12U, paramValue);
    return UkeWmiSendCmd(ctx, UKE_WMI_VDEV_SET_PARAM_CMDID, buf, 16U);
}

UINT32 UkeWmiSendPeerCreate(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6],
    UINT32 peerType
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0 || peerMac == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    UkeWmiPackMac6Le(peerMac, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 24U);

    /* Exact 24 B layout (send_peer_create_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_CREATE, 16U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  macLo);
    UkeWmiWriteLe32(buf + 12U, macHi);
    UkeWmiWriteLe32(buf + 16U, peerType);
    UkeWmiWriteLe32(buf + 20U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    return UkeWmiSendCmd(ctx, UKE_WMI_PEER_CREATE_CMDID, buf, 24U);
}

UINT32 UkeWmiSendPeerDelete(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6]
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0 || peerMac == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    UkeWmiPackMac6Le(peerMac, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 20U);

    /* Exact 20 B layout (send_peer_delete_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_DELETE, 12U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  macLo);
    UkeWmiWriteLe32(buf + 12U, macHi);
    UkeWmiWriteLe32(buf + 16U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    return UkeWmiSendCmd(ctx, UKE_WMI_PEER_DELETE_CMDID, buf, 20U);
}

UINT32 UkeWmiSendPeerSetParam(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 peerMac[6],
    UINT32 paramId,
    UINT32 paramValue
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0 || peerMac == 0 || paramId == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    UkeWmiPackMac6Le(peerMac, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 24U);

    /* Exact 24 B layout (send_peer_param_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_SET_PARAM, 20U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  macLo);
    UkeWmiWriteLe32(buf + 12U, macHi);
    UkeWmiWriteLe32(buf + 16U, paramId);
    UkeWmiWriteLe32(buf + 20U, paramValue);
    return UkeWmiSendCmd(ctx, UKE_WMI_PEER_SET_PARAM_CMDID, buf, 24U);
}

UINT32 UkeWmiSendVdevStart(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_VDEV_START_PARAMS *p
)
{
    UINT8 *buf;
    UINT32 totalLen;
    UINT32 cmdId;
    UINT32 center1;
    UINT32 chanInfo;
    UINT32 maxPwr;
    UINT32 regInfo1;
    UINT32 regInfo2;
    UINT32 ssidLen;

    if (ctx == 0 || p == 0 || p->ChanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    totalLen = (p->IsRestart != 0U) ? 164U : 168U;
    cmdId    = (p->IsRestart != 0U) ? UKE_WMI_VDEV_RESTART_REQUEST_CMDID : UKE_WMI_VDEV_START_REQUEST_CMDID;
    center1  = (p->CenterFreq1Mhz != 0U) ? p->CenterFreq1Mhz : p->ChanFreqMhz;
    maxPwr   = (p->MaxPowerDbm != 0U) ? (UINT32)p->MaxPowerDbm : ((p->ChanFreqMhz <= 2999U) ? 20U : 23U);
    ssidLen  = (p->SsidLen > 32U) ? 32U : (UINT32)p->SsidLen;

    chanInfo = (p->PhyMode & 0x3FU);
    if (p->IsDfs != 0U) {
        chanInfo |= UKE_WMI_CHAN_INFO_DFS;
    }
    regInfo1 = (maxPwr << 8U) | (maxPwr << 16U);
    regInfo2 = (maxPwr << 8U);

    ctx->VdevStartRespReceived = 0U;
    ctx->VdevStartRespStatus   = 0xFFFFFFFFU;

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, totalLen);

    /* TLV [0]: wmi_vdev_start_request_cmd_fixed_param (132 B, tag 0x0058, len 128) */
    UkeWmiWriteLe32(buf + 0U,   UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_START_REQ_FIXED, 128U));
    UkeWmiWriteLe32(buf + 4U,   p->VdevId);
    UkeWmiWriteLe32(buf + 12U,  (p->BeaconInterval != 0U) ? p->BeaconInterval : 100U);
    UkeWmiWriteLe32(buf + 16U,  (p->DtimPeriod != 0U) ? p->DtimPeriod : 1U);
    UkeWmiWriteLe32(buf + 20U,  p->Flags | 0x08U); /* stock send_vdev_start_cmd_tlv always sets bit 3 */
    if (ssidLen > 0U) {
        UkeWmiWriteLe32(buf + 24U, ssidLen);
        UkeWmiCopyMem(buf + 28U, p->Ssid, ssidLen);
    }
    UkeWmiWriteLe32(buf + 68U,  0U); /* num_noa_descriptors = 0 */
    if (p->IsRestart == 0U) {
        UkeWmiWriteLe32(buf + 100U, 2U); /* preferred_rx_streams */
        UkeWmiWriteLe32(buf + 104U, 2U); /* preferred_tx_streams */
    }
    if (p->HeOps != 0U) {
        UkeWmiWriteLe32(buf + 120U, p->HeOps); /* he_ops (send_vdev_start_cmd_tlv 0x11d36c: [x23, #120], NOT +116 disable_hw_ack!) */
    }

    /* TLV [1]: wmi_channel (28 B, tag 0x0050, len 24) */
    UkeWmiWriteLe32(buf + 132U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_CHANNEL, 24U));
    UkeWmiWriteLe32(buf + 136U, p->ChanFreqMhz);
    UkeWmiWriteLe32(buf + 140U, center1);
    UkeWmiWriteLe32(buf + 144U, p->CenterFreq2Mhz);
    UkeWmiWriteLe32(buf + 148U, chanInfo);
    UkeWmiWriteLe32(buf + 152U, regInfo1);
    UkeWmiWriteLe32(buf + 156U, regInfo2);

    /* TLV [2]: empty noa_descriptors ARRAY_STRUC (4 B) */
    UkeWmiWriteLe32(buf + 160U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    if (p->IsRestart == 0U) {
        /* TLV [3]: empty trailing ARRAY_STRUC (4 B, total 168 B) */
        UkeWmiWriteLe32(buf + 164U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    }

    return UkeWmiSendCmd(ctx, cmdId, buf, totalLen);
}

UINT32 UkeWmiWaitVdevStartResp(UKE_WMI_CTX *ctx, UINT32 timeoutMs)
{
    UINT32 rc;
    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (timeoutMs == 0U) {
        timeoutMs = 3000U;
    }
    rc = UkeWmiWaitForFlag(ctx, &ctx->VdevStartRespReceived, timeoutMs, UKE_WMI_ERR_VDEV_START_TIMEOUT);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    if (ctx->VdevStartRespStatus != 0U) {
        return UKE_WMI_ERR_VDEV_START_STATUS;
    }
    return UKE_WMI_OK;
}

UINT32 UkeWmiSendVdevUp(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT16 assocId,
    const UINT8 bssid[6]
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;

    if (ctx == 0 || bssid == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    UkeWmiPackMac6Le(bssid, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 40U);

    /* Exact 40 B layout (send_vdev_up_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_UP_FIXED, 36U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  (UINT32)(assocId & 0x3FFFU));
    UkeWmiWriteLe32(buf + 12U, macLo);
    UkeWmiWriteLe32(buf + 16U, macHi);
    return UkeWmiSendCmd(ctx, UKE_WMI_VDEV_UP_CMDID, buf, 40U);
}

UINT32 UkeWmiSendVdevDown(UKE_WMI_CTX *ctx, UINT32 vdevId)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 8U);

    /* Exact 8 B layout (send_vdev_down_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_DOWN_FIXED, 4U));
    UkeWmiWriteLe32(buf + 4U, vdevId);
    return UkeWmiSendCmd(ctx, UKE_WMI_VDEV_DOWN_CMDID, buf, 8U);
}

UINT32 UkeWmiSendVdevStop(UKE_WMI_CTX *ctx, UINT32 vdevId)
{
    UINT8 *buf;

    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    ctx->VdevStoppedReceived = 0U;

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, 12U);

    /* Exact 12 B layout (send_vdev_stop_cmd_tlv) */
    UkeWmiWriteLe32(buf + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_STOP_FIXED, 4U));
    UkeWmiWriteLe32(buf + 4U, vdevId);
    UkeWmiWriteLe32(buf + 8U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    return UkeWmiSendCmd(ctx, UKE_WMI_VDEV_STOP_CMDID, buf, 12U);
}

UINT32 UkeWmiWaitVdevStopped(UKE_WMI_CTX *ctx, UINT32 timeoutMs)
{
    if (ctx == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (timeoutMs == 0U) {
        timeoutMs = 2000U;
    }
    return UkeWmiWaitForFlag(ctx, &ctx->VdevStoppedReceived, timeoutMs, UKE_WMI_ERR_VDEV_STOP_TIMEOUT);
}

UINT32 UkeWmiSendPeerAssoc(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_PEER_ASSOC_PARAMS *p
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;
    UINT32 numLeg;
    UINT32 numHt;
    UINT32 padLeg;
    UINT32 padHt;
    UINT32 numHeMcs;
    UINT32 totalLen;
    UINT32 pos;
    UINT32 k;

    if (ctx == 0 || p == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    numLeg   = (p->NumLegacyRates > 16U) ? 16U : p->NumLegacyRates;
    numHt    = (p->NumHtRates > 16U) ? 16U : p->NumHtRates;
    padLeg   = UKE_WMITLV_ALIGN4(numLeg);
    padHt    = UKE_WMITLV_ALIGN4(numHt);
    numHeMcs = (p->HeValid != 0U && p->HeMcsCount > 0U)
        ? ((p->HeMcsCount > 3U) ? 3U : p->HeMcsCount)
        : 0U;
    totalLen = 0x12CU + padLeg + padHt + (numHeMcs * 12U); /* Exact send_peer_assoc_cmd_tlv formula (336 B for 5G HE80!) */
    if (totalLen > UKE_WMI_CMD_SCRATCH_BYTES) {
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    UkeWmiPackMac6Le(p->PeerMac, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, totalLen);

    /* TLV [0]: wmi_peer_assoc_complete_cmd_fixed_param (252 B, tag 0x0065, len 0xF8 = 248) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_ASSOC_FIXED, 0xF8U));
    UkeWmiWriteLe32(buf + 4U,  macLo);
    UkeWmiWriteLe32(buf + 8U,  macHi);
    UkeWmiWriteLe32(buf + 12U, p->VdevId);
    UkeWmiWriteLe32(buf + 16U, p->NewAssoc);
    UkeWmiWriteLe32(buf + 20U, (UINT32)(p->AssocId & 0x3FFFU));
    UkeWmiWriteLe32(buf + 24U, p->PeerFlags);
    UkeWmiWriteLe32(buf + 28U, p->PeerCaps);
    UkeWmiWriteLe32(buf + 32U, (p->ListenInterval != 0U) ? p->ListenInterval : 10U);
    UkeWmiWriteLe32(buf + 36U, p->HtCaps);
    UkeWmiWriteLe32(buf + 40U, (p->MaxMpdu != 0U) ? p->MaxMpdu : 3895U);
    UkeWmiWriteLe32(buf + 44U, p->MpduDensity);
    UkeWmiWriteLe32(buf + 48U, p->RateCaps);
    UkeWmiWriteLe32(buf + 52U, (p->Nss != 0U) ? p->Nss : 1U);
    UkeWmiWriteLe32(buf + 56U, p->VhtCaps);
    UkeWmiWriteLe32(buf + 60U, p->PhyMode);
    UkeWmiWriteLe32(buf + 72U, numLeg);
    UkeWmiWriteLe32(buf + 76U, numHt);
    if (p->HeValid != 0U) {
        /* Exact HE field offsets verified verbatim from qca_cld3_qca6750.ko send_peer_assoc_cmd_tlv */
        UkeWmiWriteLe32(buf + 124U, p->HeCapInfo);
        UkeWmiWriteLe32(buf + 128U, p->HeOps);
        UkeWmiWriteLe32(buf + 132U, p->HeCapPhyInfo[0]);
        UkeWmiWriteLe32(buf + 136U, p->HeCapPhyInfo[1]);
        UkeWmiWriteLe32(buf + 140U, p->HeCapPhyInfo[2]);
        UkeWmiWriteLe32(buf + 144U, numHeMcs);
        UkeWmiWriteLe32(buf + 148U, p->HeCapInfoExt);
        UkeWmiWriteLe32(buf + 156U, 1U);
    }
    pos = 252U;

    /* TLV [1]: peer_legacy_rates ARRAY_BYTE */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, padLeg));
    pos += 4U;
    if (numLeg > 0U) {
        UkeWmiCopyMem(buf + pos, p->LegacyRates, numLeg);
    }
    pos += padLeg;

    /* TLV [2]: peer_ht_rates ARRAY_BYTE */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, padHt));
    pos += 4U;
    if (numHt > 0U) {
        UkeWmiCopyMem(buf + pos, p->HtRates, numHt);
    }
    pos += padHt;

    /* TLV [3]: wmi_vht_rate_set (24 B, tag 0x0066, len 20) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VHT_RATE_SET, 20U));
    if (p->VhtValid != 0U) {
        UkeWmiWriteLe32(buf + pos + 4U,  p->VhtRxMaxRate);
        UkeWmiWriteLe32(buf + pos + 8U,  p->VhtRxMcsSet);
        UkeWmiWriteLe32(buf + pos + 12U, p->VhtTxMaxRate);
        UkeWmiWriteLe32(buf + pos + 16U, p->VhtTxMcsSet);
        UkeWmiWriteLe32(buf + pos + 20U, p->VhtTxMaxMcsNss);
    }
    pos += 24U;

    /* TLV [4]: peer_he_mcs ARRAY_STRUC (tag 0x0285, len 8 -> 12 B per entry) */
    UkeWmiWriteLe32(buf + pos, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, numHeMcs * 12U));
    pos += 4U;
    for (k = 0U; k < numHeMcs; ++k) {
        UINT32 rxMap = p->HeRxMcsMap;
        UINT32 txMap = p->HeTxMcsMap;
        if (k == 1U && p->HeRxMcsMap2 != 0U) {
            rxMap = p->HeRxMcsMap2;
        }
        if (k == 1U && p->HeTxMcsMap2 != 0U) {
            txMap = p->HeTxMcsMap2;
        }
        UkeWmiWriteLe32(buf + pos + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_PEER_HE_MCS, 8U));
        UkeWmiWriteLe32(buf + pos + 4U, (rxMap != 0U) ? rxMap : 0x0000FFFAU);
        UkeWmiWriteLe32(buf + pos + 8U, (txMap != 0U) ? txMap : 0x0000FFFAU);
        pos += 12U;
    }

    /* TLVs [5..7]: three empty trailing ARRAY_STRUC (12 B, exact send_peer_assoc_cmd_tlv) */
    UkeWmiWriteLe32(buf + pos + 0U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    UkeWmiWriteLe32(buf + pos + 4U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    UkeWmiWriteLe32(buf + pos + 8U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_STRUC, 0U));
    pos += 12U;

    return UkeWmiSendCmd(ctx, UKE_WMI_PEER_ASSOC_CMDID, buf, pos);
}

UINT32 UkeWmiSendInstallKey(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_INSTALL_KEY_PARAMS *p
)
{
    UINT8 *buf;
    UINT32 macLo;
    UINT32 macHi;
    UINT32 keyLen;
    UINT32 padKey;
    UINT32 totalLen;

    if (ctx == 0 || p == 0 || p->KeyLen > 64U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    keyLen   = (UINT32)p->KeyLen;
    padKey   = UKE_WMITLV_ALIGN4(keyLen);
    totalLen = 0x6CU + padKey; /* Exact send_setup_install_key_cmd_tlv: 108 + align4(keyLen) */

    UkeWmiPackMac6Le(p->PeerMac, &macLo, &macHi);
    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, totalLen);

    /* TLV [0]: wmi_vdev_install_key_cmd_fixed_param (104 B, tag 0x0060, len 100) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_VDEV_INSTALL_KEY, 100U));
    UkeWmiWriteLe32(buf + 4U,  p->VdevId);
    UkeWmiWriteLe32(buf + 8U,  macLo);
    UkeWmiWriteLe32(buf + 12U, macHi);
    UkeWmiWriteLe32(buf + 16U, p->KeyIndex);
    UkeWmiWriteLe32(buf + 20U, p->KeyFlags);
    UkeWmiWriteLe32(buf + 24U, p->KeyCipher);
    UkeWmiCopyMem(buf + 28U, p->KeyRsc, 8U);
    UkeWmiCopyMem(buf + 44U, p->KeyTsc, 8U);
    UkeWmiWriteLe32(buf + 84U, keyLen);
    if (p->KeyTxMicLen != 0U && p->KeyRxMicLen != 0U) {
        UkeWmiWriteLe32(buf + 88U, (UINT32)p->KeyTxMicLen);
        UkeWmiWriteLe32(buf + 92U, (UINT32)p->KeyRxMicLen);
    }

    /* TLV [1]: key_data ARRAY_BYTE (tag 0x0011, len align4(keyLen)) */
    UkeWmiWriteLe32(buf + 104U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, padKey));
    if (keyLen > 0U) {
        UkeWmiCopyMem(buf + 108U, p->KeyData, keyLen);
    }

    return UkeWmiSendCmd(ctx, UKE_WMI_VDEV_INSTALL_KEY_CMDID, buf, totalLen);
}

UINT32 UkeWmiSendMgmtTx(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 chanFreqMhz,
    const UINT8 *frame,
    UINT32 frameLen,
    UINT64 frameIova,
    UINT32 descId
)
{
    UINT8 *buf;
    UINT32 inlineLen;
    UINT32 padInline;
    UINT32 totalLen;
    UINT32 paddrLo;
    UINT32 paddrHi;

    if (ctx == 0 || frame == 0 || frameLen < 24U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    /* Exact send_mgmt_cmd_tlv: inlineLen = min(frameLen, 64), totalLen = 0x3C + align4(inlineLen) */
    inlineLen = (frameLen > 64U) ? 64U : frameLen;
    padInline = UKE_WMITLV_ALIGN4(inlineLen);
    totalLen  = 0x3CU + padInline;

    paddrLo = (UINT32)(frameIova & 0xFFFFFFFFULL);
    paddrHi = (UINT32)((frameIova >> 32U) & 0x1FU);

    buf = ctx->CmdScratch;
    UkeWmiZeroMem(buf, totalLen);

    /* TLV [0]: wmi_mgmt_tx_send_cmd_fixed_param (44 B, tag 0x01A6, len 40) */
    UkeWmiWriteLe32(buf + 0U,  UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_MGMT_TX_SEND_FIXED, 40U));
    UkeWmiWriteLe32(buf + 4U,  vdevId);
    UkeWmiWriteLe32(buf + 8U,  descId);
    UkeWmiWriteLe32(buf + 12U, chanFreqMhz);
    UkeWmiWriteLe32(buf + 16U, paddrLo);
    UkeWmiWriteLe32(buf + 20U, paddrHi);
    UkeWmiWriteLe32(buf + 24U, frameLen);
    UkeWmiWriteLe32(buf + 28U, inlineLen);
    UkeWmiWriteLe32(buf + 32U, 0U); /* tx_params_valid = 0 */
    UkeWmiWriteLe32(buf + 36U, 0U); /* tx_frame_type = 0 */
    UkeWmiWriteLe32(buf + 40U, 0U); /* tx_power = 0 */

    /* TLV [1]: inline frame prefix ARRAY_BYTE (tag 0x0011, len padInline) */
    UkeWmiWriteLe32(buf + 44U, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_ARRAY_BYTE, padInline));
    UkeWmiCopyMem(buf + 48U, frame, inlineLen);

    /* TLV [2]: wmi_mgmt_tx_send_params (12 B, tag 0x0284, len 8, zeroed) */
    UkeWmiWriteLe32(buf + 48U + padInline, UKE_WMITLV_SET_HDR(UKE_WMITLV_TAG_MGMT_TX_SEND_PARAMS, 8U));

    return UkeWmiSendCmd(ctx, UKE_WMI_MGMT_TX_SEND_CMDID, buf, totalLen);
}

UINT32 UkeWmiBuild80211AuthReq(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 authAlgo,
    UINT16 authSeq,
    UINT16 statusCode,
    const UINT8 *extraIes,
    UINT32 extraIeLen
)
{
    UINT32 totalLen = 30U + extraIeLen;

    if (outBuf == 0 || bssid == 0 || staMac == 0 || totalLen > outBufCap) {
        return 0U;
    }

    UkeWmiZeroMem(outBuf, 30U);
    UkeWmiWriteLe16(outBuf + 0U,  0x00B0U); /* Frame Control: Mgmt / Authentication */
    UkeWmiWriteLe16(outBuf + 2U,  0x0000U); /* Duration */
    UkeWmiCopyMem(outBuf + 4U,    bssid,  6U); /* Addr1 (DA = BSSID) */
    UkeWmiCopyMem(outBuf + 10U,   staMac, 6U); /* Addr2 (SA = STA MAC) */
    UkeWmiCopyMem(outBuf + 16U,   bssid,  6U); /* Addr3 (BSSID) */
    UkeWmiWriteLe16(outBuf + 22U, (UINT16)((seqNum & 0x0FFFU) << 4U));
    UkeWmiWriteLe16(outBuf + 24U, authAlgo);
    UkeWmiWriteLe16(outBuf + 26U, authSeq);
    UkeWmiWriteLe16(outBuf + 28U, statusCode);
    if (extraIeLen > 0U && extraIes != 0) {
        UkeWmiCopyMem(outBuf + 30U, extraIes, extraIeLen);
    }
    return totalLen;
}

static int UkeWmiFindIe(
    const UINT8 *ies,
    UINT32 iesLen,
    UINT8 elemId,
    UINT8 extId, /* 0 = regular IE, non-zero = elemId==255 Extension IE */
    const UINT8 **outVal,
    UINT32 *outValLen
)
{
    UINT32 off = 0U;
    if (outVal != 0) { *outVal = 0; }
    if (outValLen != 0) { *outValLen = 0U; }
    if (ies == 0 || iesLen < 2U) {
        return 0;
    }
    while (off + 2U <= iesLen) {
        UINT8 id = ies[off];
        UINT8 len = ies[off + 1U];
        if (off + 2U + (UINT32)len > iesLen) {
            break;
        }
        if (id == elemId) {
            if (elemId != 255U || extId == 0U) {
                if (outVal != 0) { *outVal = ies + off + 2U; }
                if (outValLen != 0) { *outValLen = (UINT32)len; }
                return 1;
            }
            if (len >= 1U && ies[off + 2U] == extId) {
                if (outVal != 0) { *outVal = ies + off + 3U; }
                if (outValLen != 0) { *outValLen = (UINT32)len - 1U; }
                return 1;
            }
        }
        off += 2U + (UINT32)len;
    }
    return 0;
}

static int UkeWmiParseQcnHeMcs13(
    const UINT8 *ies,
    UINT32 iesLen,
    UINT32 *outSupp80,
    UINT32 *outSupp160
)
{
    UINT32 off = 0U;

    if (outSupp80 != 0) { *outSupp80 = 0U; }
    if (outSupp160 != 0) { *outSupp160 = 0U; }
    if (ies == 0) {
        return 0;
    }
    while (off + 2U <= iesLen) {
        UINT8 id = ies[off];
        UINT8 len = ies[off + 1U];
        const UINT8 *val = ies + off + 2U;
        UINT32 q;

        if (off + 2U + (UINT32)len > iesLen) {
            break;
        }
        if (id == 221U && len >= 6U &&
            val[0] == 0x8CU && val[1] == 0xFDU &&
            val[2] == 0xF0U && val[3] == 0x01U) {
            q = 4U;
            while (q + 2U <= (UINT32)len) {
                UINT8 attrId = val[q];
                UINT8 attrLen = val[q + 1U];
                if (q + 2U + (UINT32)attrLen > (UINT32)len) {
                    break;
                }
                if (attrId == 9U && attrLen == 2U) {
                    if (outSupp80 != 0) { *outSupp80 = val[q + 2U]; }
                    if (outSupp160 != 0) { *outSupp160 = val[q + 3U]; }
                    return 1;
                }
                q += 2U + (UINT32)attrLen;
            }
        }
        off += 2U + (UINT32)len;
    }
    return 0;
}

static UINT32 UkeWmi5gCenter80ForFreq(UINT32 freqMhz)
{
    if (freqMhz >= 5180U && freqMhz <= 5240U) { return 5210U; }
    if (freqMhz >= 5260U && freqMhz <= 5320U) { return 5290U; }
    if (freqMhz >= 5500U && freqMhz <= 5560U) { return 5530U; }
    if (freqMhz >= 5580U && freqMhz <= 5640U) { return 5610U; }
    if (freqMhz >= 5660U && freqMhz <= 5720U) { return 5690U; }
    if (freqMhz >= 5745U && freqMhz <= 5805U) { return 5775U; }
    return 0U;
}

static UINT32 UkeWmi5gCenter160ForFreq(UINT32 freqMhz)
{
    /* 5 GHz contiguous 160 MHz blocks: ch36-64 (5250 MHz) and ch100-128 (5570 MHz). */
    if (freqMhz >= 5180U && freqMhz <= 5320U) { return 5250U; }
    if (freqMhz >= 5500U && freqMhz <= 5640U) { return 5570U; }
    return 0U;
}

static UINT32 UkeWmi5gSegFreq(UINT32 segIdx)
{
    if (segIdx >= 36U && segIdx <= 177U) {
        return 5000U + segIdx * 5U;
    }
    return 0U;
}

/*
 * Decode 5 GHz VHT Operation Information (VHT Operation IE 192, or the
 * conditional HE Operation VHT Operation Information at val[6..8]).
 * APs may encode a contiguous 160 MHz BSS either as:
 *   - width=1, CCFS0=primary 80 MHz center, CCFS1=160 MHz center, or
 *   - width=2, CCFS0=160 MHz center, CCFS1=0.
 * For 80 MHz: width=1 (or legacy width=2/3) with CCFS0=80 MHz center.
 */
static int UkeWmiDecode5gVhtOper(
    UINT32 chanFreqMhz,
    UINT8 width,
    UINT8 seg0,
    UINT8 seg1,
    UINT32 *outBwMhz,
    UINT32 *outCenter1Mhz,
    UINT32 *outCenter2Mhz
)
{
    UINT32 c80  = UkeWmi5gCenter80ForFreq(chanFreqMhz);
    UINT32 c160 = UkeWmi5gCenter160ForFreq(chanFreqMhz);
    UINT32 seg0Freq = UkeWmi5gSegFreq((UINT32)seg0);
    UINT32 seg1Freq = UkeWmi5gSegFreq((UINT32)seg1);

    if (outBwMhz != 0)      { *outBwMhz = 0U; }
    if (outCenter1Mhz != 0) { *outCenter1Mhz = chanFreqMhz; }
    if (outCenter2Mhz != 0) { *outCenter2Mhz = 0U; }
    if (c80 == 0U || width == 0U || width > 3U || seg0Freq == 0U) {
        return 0;
    }
    if (c160 != 0U && width <= 2U && (seg0Freq == c160 || seg1Freq == c160)) {
        if (outBwMhz != 0)      { *outBwMhz = 160U; }
        if (outCenter1Mhz != 0) { *outCenter1Mhz = c80; }
        if (outCenter2Mhz != 0) { *outCenter2Mhz = c160; }
        return 1;
    }
    if (seg0Freq == c80) {
        if (outBwMhz != 0)      { *outBwMhz = 80U; }
        if (outCenter1Mhz != 0) { *outCenter1Mhz = c80; }
        return 1;
    }
    return 0;
}

static UINT32 UkeWmiPhyModeToLinkSpeedKbps(UINT32 phyMode)
{
    switch (phyMode) {
    case UKE_WMI_PHYMODE_11AX_HE160:   return 2401000U; /* 2x2 160 MHz MCS 11 0.8us GI */
    case UKE_WMI_PHYMODE_11AX_HE80:    return 1201000U; /* 2x2 80 MHz MCS 11 0.8us GI */
    case UKE_WMI_PHYMODE_11AC_VHT160:  return 1733000U; /* 2x2 160 MHz MCS 9 SGI */
    case UKE_WMI_PHYMODE_11AC_VHT80:   return 866700U;  /* 2x2 80 MHz MCS 9 SGI */
    case UKE_WMI_PHYMODE_11AX_HE40:
    case UKE_WMI_PHYMODE_11AX_HE40_2G: return 573500U;  /* 2x2 40 MHz MCS 11 */
    case UKE_WMI_PHYMODE_11AC_VHT40:   return 400000U;
    case UKE_WMI_PHYMODE_11NA_HT40:
    case UKE_WMI_PHYMODE_11NG_HT40:    return 300000U;
    case UKE_WMI_PHYMODE_11AX_HE20:
    case UKE_WMI_PHYMODE_11AX_HE20_2G: return 286800U;  /* 2x2 20 MHz MCS 11 */
    case UKE_WMI_PHYMODE_11AC_VHT20:   return 173300U;
    default:                           return 150000U;  /* 2x2 20 MHz HT20 */
    }
}

static UINT32 UkeWmiPhyModeToLinkSpeedKbpsEx(UINT32 phyMode, UINT32 heMcs1213Map)
{
    if (heMcs1213Map != 0U) {
        if (phyMode == UKE_WMI_PHYMODE_11AX_HE160 &&
            (heMcs1213Map & 0xFF00U) != 0U) {
            return 2882300U; /* 2x2 160 MHz MCS13 0.8us GI (4096-QAM) */
        }
        if (phyMode == UKE_WMI_PHYMODE_11AX_HE80 &&
            (heMcs1213Map & 0x00FFU) != 0U) {
            return 1441100U; /* 2x2 80 MHz MCS13 0.8us GI (4096-QAM) */
        }
    }
    return UkeWmiPhyModeToLinkSpeedKbps(phyMode);
}

void UkeWmiPopulatePlanFromApIes(
    UINT32 chanFreqMhz,
    const UINT8 *ieStream,
    UINT32 ieStreamLen,
    UKE_WMI_STA_CONNECT_PARAMS *ioParams
)
{
    UINT32 is5g = (chanFreqMhz >= 4900U) ? 1U : 0U;
    UINT32 bwMhz = 20U;
    UINT32 center1 = chanFreqMhz;
    UINT32 center2 = 0U;
    const UINT8 *val = 0;
    UINT32 valLen = 0U;

    if (ioParams == 0 || chanFreqMhz == 0U) {
        return;
    }

    ioParams->ApHasVht       = 0U;
    ioParams->ApHasHe        = 0U;
    ioParams->ApBwMhz        = 20U;
    ioParams->CenterFreq1Mhz = chanFreqMhz;
    ioParams->CenterFreq2Mhz = 0U;
    ioParams->ApVhtCaps      = 0U;
    ioParams->ApHeMacInfo    = 0U;
    ioParams->ApHeMacInfoExt = 0U;
    ioParams->ApHePhyInfo[0] = 0U;
    ioParams->ApHePhyInfo[1] = 0U;
    ioParams->ApHePhyInfo[2] = 0U;
    ioParams->ApHeOps        = 0U;

    /* 1. IE 61: HT Operation -> check 40 MHz secondary channel offset */
    if (UkeWmiFindIe(ieStream, ieStreamLen, 61U, 0U, &val, &valLen) && valLen >= 2U) {
        UINT8 secOff = (UINT8)(val[1] & 0x03U);
        UINT8 staBw40 = (UINT8)((val[1] >> 2U) & 0x01U);
        if (staBw40 != 0U && secOff == 1U) {
            /* Secondary channel above primary */
            if (is5g != 0U || (chanFreqMhz + 20U) <= 2472U) {
                bwMhz = 40U;
                center1 = chanFreqMhz + 10U;
            }
        } else if (staBw40 != 0U && secOff == 3U) {
            /* Secondary channel below primary */
            if (is5g != 0U || chanFreqMhz >= 2432U) {
                bwMhz = 40U;
                center1 = chanFreqMhz - 10U;
            }
        }
    }

    /* 2. IE 191: VHT Capabilities (5 GHz) */
    if (is5g != 0U && UkeWmiFindIe(ieStream, ieStreamLen, 191U, 0U, &val, &valLen) && valLen >= 12U) {
        ioParams->ApHasVht = 1U;
        ioParams->ApVhtCaps = UkeWmiReadLe32(val);
    }

    /* 3. IE 192: VHT Operation (5 GHz 80 MHz center frequency) */
    if (is5g != 0U && UkeWmiFindIe(ieStream, ieStreamLen, 192U, 0U, &val, &valLen) && valLen >= 3U) {
        UINT32 vbw = 0U, vc1 = chanFreqMhz, vc2 = 0U;
        if (UkeWmiDecode5gVhtOper(chanFreqMhz, val[0], val[1], val[2], &vbw, &vc1, &vc2) &&
            vbw > bwMhz) {
            bwMhz = vbw;
            center1 = vc1;
            center2 = vc2;
        }
    }

    /* 4. Ext IE 255/35: HE Capabilities (2.4 GHz & 5 GHz Wi-Fi 6) */
    if (UkeWmiFindIe(ieStream, ieStreamLen, 255U, 35U, &val, &valLen) && valLen >= 17U) {
        ioParams->ApHasHe        = 1U;
        ioParams->ApHeMacInfo    = UkeWmiReadLe32(val + 0U);
        ioParams->ApHeMacInfoExt = (UINT32)UkeWmiReadLe16(val + 4U);
        ioParams->ApHePhyInfo[0] = UkeWmiReadLe32(val + 6U);
        ioParams->ApHePhyInfo[1] = UkeWmiReadLe32(val + 10U);
        ioParams->ApHePhyInfo[2] = (UINT32)val[14] | ((UINT32)val[15] << 8U) | ((UINT32)val[16] << 16U);
    }

    /* 5. Ext IE 255/36: HE Operation */
    if (UkeWmiFindIe(ieStream, ieStreamLen, 255U, 36U, &val, &valLen) && valLen >= 4U) {
        ioParams->ApHeOps = UkeWmiReadLe32(val + 0U);
        /* VHT Operation Information is present when HE Operation Parameters bit14 (0x4000) is set. */
        if (is5g != 0U && ioParams->ApHasHe != 0U && valLen >= 9U &&
            (ioParams->ApHeOps & 0x00004000U) != 0U) {
            UINT32 hbw = 0U, hc1 = chanFreqMhz, hc2 = 0U;
            if (UkeWmiDecode5gVhtOper(chanFreqMhz, val[6], val[7], val[8], &hbw, &hc1, &hc2) &&
                hbw > bwMhz) {
                bwMhz = hbw;
                center1 = hc1;
                center2 = hc2;
            }
        }
        if (is5g != 0U && ioParams->ApHasHe != 0U && bwMhz < 80U) {
            UINT32 c80 = UkeWmi5gCenter80ForFreq(chanFreqMhz);
            /* If AP HE PHY indicates 40/80 MHz on 5 GHz (bit 2 of phy[0]) and VHT Op didn't restrict to 20/40 */
            if (c80 != 0U && (ioParams->ApHePhyInfo[0] & 0x04U) != 0U && bwMhz == 40U) {
                bwMhz = 80U;
                center1 = c80;
            }
        }
    }

    /* Select exact QCA6750 WMI_CHAN_MODE_* phymode */
    if (is5g != 0U) {
        if (ioParams->ApHasHe != 0U) {
            ioParams->ApPhyMode = (bwMhz >= 160U) ? UKE_WMI_PHYMODE_11AX_HE160
                                : (bwMhz >= 80U) ? UKE_WMI_PHYMODE_11AX_HE80
                                : (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11AX_HE40
                                                 : UKE_WMI_PHYMODE_11AX_HE20;
        } else if (ioParams->ApHasVht != 0U) {
            ioParams->ApPhyMode = (bwMhz >= 160U) ? UKE_WMI_PHYMODE_11AC_VHT160
                                : (bwMhz >= 80U) ? UKE_WMI_PHYMODE_11AC_VHT80
                                : (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11AC_VHT40
                                                 : UKE_WMI_PHYMODE_11AC_VHT20;
        } else {
            ioParams->ApPhyMode = (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11NA_HT40 : UKE_WMI_PHYMODE_11NA_HT20;
        }
    } else {
        if (ioParams->ApHasHe != 0U) {
            ioParams->ApPhyMode = (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11AX_HE40_2G : UKE_WMI_PHYMODE_11AX_HE20_2G;
        } else {
            ioParams->ApPhyMode = (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11NG_HT40 : UKE_WMI_PHYMODE_11NG_HT20;
        }
    }
    ioParams->ApBwMhz        = (UINT8)bwMhz;
    ioParams->CenterFreq1Mhz = center1;
    ioParams->CenterFreq2Mhz = center2;
}

UINT32 UkeWmiBuild80211AssocReqEx(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 capInfo,
    UINT16 listenInterval,
    const UINT8 *ssid,
    UINT8 ssidLen,
    UINT32 is5Ghz,
    UINT32 enableVht,
    UINT32 enableHe,
    const UINT8 *rsnIe,
    UINT32 rsnIeLen,
    const UINT8 *extraIes,
    UINT32 extraIeLen
)
{
    static const UINT8 kRates2g[8]    = { 0x82U, 0x84U, 0x8BU, 0x96U, 0x0CU, 0x12U, 0x18U, 0x24U };
    static const UINT8 kExtRates2g[4] = { 0x30U, 0x48U, 0x60U, 0x6CU };
    static const UINT8 kRates5g[8]    = { 0x8CU, 0x12U, 0x98U, 0x24U, 0xB0U, 0x48U, 0x60U, 0x6CU };
    /* Standard 26-byte HT Capabilities IE (legacy HT20 default; upgraded to 0x09EF 20/40+LDPC+STBC when VHT/HE active) */
    static const UINT8 kHtCapsLegacy[26] = {
        0x2DU, 0x01U, 0x17U,
        0xFFU, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
    };
    static const UINT8 kHtCapsWide[26] = {
        0xEFU, 0x09U, 0x17U, /* Exact Pad 7 QCA6750 HT Caps (android_wmi_detail L46/L47: 0x09EF, ampdu=0x17) */
        0xFFU, 0xFFU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U
    };
    /* Exact Pad 7 QCA6750 5 GHz VHT Capabilities IE (android_wmi_detail L48: 12 bytes, 2x2 MCS 0-9, 80 MHz) */
    static const UINT8 kVhtCaps5g[12] = {
        0xF6U, 0xF9U, 0x91U, 0x33U,
        0xFAU, 0xFFU, 0x0CU, 0x03U,
        0xFAU, 0xFFU, 0x0CU, 0x23U
    };
    /* Exact Pad 7 QCA6750 5 GHz HE Capabilities Ext IE (android_wmi_detail L51: 33 bytes, ExtID 0x23, 2x2 MCS 0-11) */
    static const UINT8 kHeCaps5g[33] = {
        0x23U, 0x0BU, 0x09U, 0x10U, 0xDAU, 0x40U, 0x00U, 0x0CU,
        0x30U, 0x4CU, 0x89U, 0xFDU, 0xC9U, 0x83U, 0xC8U, 0x0EU,
        0x0CU, 0x00U, 0xFAU, 0xFFU, 0xFAU, 0xFFU, 0xFAU, 0xFFU,
        0xFAU, 0xFFU, 0x79U, 0x1CU, 0xC7U, 0x71U, 0x1CU, 0xC7U,
        0x71U
    };
    /* Exact Pad 7 QCA6750 2.4 GHz HE Capabilities Ext IE (android_wmi_detail L52: 26 bytes, ExtID 0x23, 2x2 MCS 0-11) */
    static const UINT8 kHeCaps2g[26] = {
        0x23U, 0x0BU, 0x09U, 0x10U, 0xC2U, 0x40U, 0x00U, 0x02U,
        0x30U, 0x0CU, 0x89U, 0x0DU, 0xC1U, 0x83U, 0x08U, 0x02U,
        0x0CU, 0x00U, 0xFAU, 0xFFU, 0xFAU, 0xFFU, 0x19U, 0x1CU,
        0xC7U, 0x71U
    };
    /* Standard 7-byte WMM/WME Info Element (OUI 00:50:F2:02 type=0 ver=1) */
    static const UINT8 kWmmInfo[7] = { 0x00U, 0x50U, 0xF2U, 0x02U, 0x00U, 0x01U, 0x00U };
    UINT32 pos = 0U;
    UINT32 vhtBytes = (is5Ghz != 0U && enableVht != 0U) ? 14U : 0U;
    UINT32 heBytes  = (enableHe != 0U) ? ((is5Ghz != 0U) ? 35U : 28U) : 0U;

    if (outBuf == 0 || bssid == 0 || staMac == 0 || ssidLen > 32U) {
        return 0U;
    }

    /* Fixed 24 B MAC header + 4 B Assoc Req fixed fields (capInfo + listenInterval) */
    if (outBufCap < (28U + 2U + (UINT32)ssidLen + 10U + 6U + 28U + vhtBytes + heBytes + 9U + rsnIeLen + extraIeLen +
        ((enableHe != 0U && is5Ghz != 0U) ? 10U : 0U))) {
        return 0U;
    }

    UkeWmiZeroMem(outBuf, 28U);
    UkeWmiWriteLe16(outBuf + 0U,  0x0000U); /* Frame Control: Mgmt / Association Request */
    UkeWmiWriteLe16(outBuf + 2U,  0x0000U);
    UkeWmiCopyMem(outBuf + 4U,    bssid,  6U);
    UkeWmiCopyMem(outBuf + 10U,   staMac, 6U);
    UkeWmiCopyMem(outBuf + 16U,   bssid,  6U);
    UkeWmiWriteLe16(outBuf + 22U, (UINT16)((seqNum & 0x0FFFU) << 4U));
    UkeWmiWriteLe16(outBuf + 24U, capInfo);
    UkeWmiWriteLe16(outBuf + 26U, (listenInterval != 0U) ? listenInterval : 10U);
    pos = 28U;

    /* IE 0: SSID */
    outBuf[pos++] = 0x00U;
    outBuf[pos++] = ssidLen;
    if (ssidLen > 0U && ssid != 0) {
        UkeWmiCopyMem(outBuf + pos, ssid, (UINT32)ssidLen);
        pos += (UINT32)ssidLen;
    }

    /* IE 1: Supported Rates */
    outBuf[pos++] = 0x01U;
    outBuf[pos++] = 8U;
    UkeWmiCopyMem(outBuf + pos, (is5Ghz != 0U) ? kRates5g : kRates2g, 8U);
    pos += 8U;

    /* IE 50: Extended Supported Rates (2.4 GHz only) */
    if (is5Ghz == 0U) {
        outBuf[pos++] = 0x32U;
        outBuf[pos++] = 4U;
        UkeWmiCopyMem(outBuf + pos, kExtRates2g, 4U);
        pos += 4U;
    }

    /* IE 45: HT Capabilities */
    outBuf[pos++] = 45U;
    outBuf[pos++] = 26U;
    UkeWmiCopyMem(outBuf + pos, (enableVht != 0U || enableHe != 0U) ? kHtCapsWide : kHtCapsLegacy, 26U);
    pos += 26U;

    /* IE 48: RSN IE (if provided) */
    if (rsnIe != 0 && rsnIeLen > 0U) {
        UkeWmiCopyMem(outBuf + pos, rsnIe, rsnIeLen);
        pos += rsnIeLen;
    }

    /* IE 191: VHT Capabilities (5 GHz Wi-Fi 5/6) */
    if (is5Ghz != 0U && enableVht != 0U) {
        outBuf[pos++] = 191U;
        outBuf[pos++] = 12U;
        UkeWmiCopyMem(outBuf + pos, kVhtCaps5g, 12U);
        pos += 12U;
    }

    /* IE 255 / Ext 35: HE Capabilities (Wi-Fi 6) */
    if (enableHe != 0U) {
        if (is5Ghz != 0U) {
            outBuf[pos++] = 255U;
            outBuf[pos++] = 33U;
            UkeWmiCopyMem(outBuf + pos, kHeCaps5g, 33U);
            pos += 33U;
        } else {
            outBuf[pos++] = 255U;
            outBuf[pos++] = 26U;
            UkeWmiCopyMem(outBuf + pos, kHeCaps2g, 26U);
            pos += 26U;
        }
    }

    /* IE 221: WMM Info */
    outBuf[pos++] = 221U;
    outBuf[pos++] = 7U;
    UkeWmiCopyMem(outBuf + pos, kWmmInfo, 7U);
    pos += 7U;

    /* Any caller-supplied extra IEs */
    if (extraIes != 0 && extraIeLen > 0U) {
        UkeWmiCopyMem(outBuf + pos, extraIes, extraIeLen);
        pos += extraIeLen;
    }
    if (enableHe != 0U && is5Ghz != 0U) {
        UkeWmiCopyMem(outBuf + pos, g_UkeWmiQcnHeMcs13Ie, 10U);
        pos += 10U;
    }

    return pos;
}

UINT32 UkeWmiBuild80211AssocReq(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 capInfo,
    UINT16 listenInterval,
    const UINT8 *ssid,
    UINT8 ssidLen,
    UINT32 is5Ghz,
    const UINT8 *rsnIe,
    UINT32 rsnIeLen,
    const UINT8 *extraIes,
    UINT32 extraIeLen
)
{
    return UkeWmiBuild80211AssocReqEx(
        outBuf, outBufCap, bssid, staMac, seqNum, capInfo, listenInterval,
        ssid, ssidLen, is5Ghz, 0U, 0U, rsnIe, rsnIeLen, extraIes, extraIeLen
    );
}

UINT32 UkeWmiBuild80211Deauth(
    UINT8 *outBuf,
    UINT32 outBufCap,
    const UINT8 bssid[6],
    const UINT8 staMac[6],
    UINT16 seqNum,
    UINT16 reasonCode
)
{
    if (outBuf == 0 || bssid == 0 || staMac == 0 || outBufCap < 26U) {
        return 0U;
    }

    UkeWmiZeroMem(outBuf, 26U);
    UkeWmiWriteLe16(outBuf + 0U,  0x00C0U); /* Frame Control: Mgmt / Deauthentication */
    UkeWmiWriteLe16(outBuf + 2U,  0x0000U);
    UkeWmiCopyMem(outBuf + 4U,    bssid,  6U);
    UkeWmiCopyMem(outBuf + 10U,   staMac, 6U);
    UkeWmiCopyMem(outBuf + 16U,   bssid,  6U);
    UkeWmiWriteLe16(outBuf + 22U, (UINT16)((seqNum & 0x0FFFU) << 4U));
    UkeWmiWriteLe16(outBuf + 24U, reasonCode);
    return 26U;
}

static UINT32 UkeWmiSendMgmtFrameViaOps(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 chanFreqMhz,
    const UINT8 *frame,
    UINT32 frameLen
)
{
    UINT64 dmaIova = 0ULL;
    UINT32 descId = 1U;
    UINT32 dmaAllocated = 0U;
    UINT32 rc;

    if (ctx->Ops.AllocMgmtTxDma != 0) {
        if (ctx->Ops.AllocMgmtTxDma(ctx->Ops.UserCtx, frame, frameLen, &dmaIova, &descId) != 0U) {
            return UKE_WMI_ERR_MGMT_TX_DMA;
        }
        dmaAllocated = 1U;
    }
    rc = UkeWmiSendMgmtTx(ctx, vdevId, chanFreqMhz, frame, frameLen, dmaIova, descId);
    if (rc != UKE_WMI_OK && dmaAllocated != 0U && ctx->Ops.FreeMgmtTxDma != 0) {
        ctx->Ops.FreeMgmtTxDma(ctx->Ops.UserCtx, descId, rc);
    }
    return rc;
}

int UkeWmiBuildSaeCommitPayload(
    UINT8 isH2e,
    UINT16 finiteCyclicGroup,
    const UINT8 *scalar,
    UINT32 scalarLen,
    const UINT8 *element,
    UINT32 elementLen,
    const UINT8 *antiCloggingToken,
    UINT32 antiCloggingTokenLen,
    const UINT8 *rejectedGroups,
    UINT32 rejectedGroupsLen,
    UINT8 *outBuf,
    UINT32 outCap,
    UINT32 *outLen
)
{
    UINT32 pos = 0U;
    UINT32 tokAlreadyWrapped = 0U;
    UINT32 rejAlreadyWrapped = 0U;
    UINT32 tokWireLen = 0U;
    UINT32 rejWireLen = 0U;
    UINT32 needed;

    if (outLen != 0) {
        *outLen = 0U;
    }
    if (outBuf == 0) {
        return 0;
    }
    if ((scalarLen > 0U && scalar == 0) ||
        (elementLen > 0U && element == 0) ||
        (antiCloggingTokenLen > 0U && antiCloggingToken == 0) ||
        (rejectedGroupsLen > 0U && rejectedGroups == 0)) {
        return 0;
    }

    if (antiCloggingTokenLen > 0U) {
        if (isH2e != 0U) {
            if (antiCloggingTokenLen >= 3U &&
                antiCloggingToken[0] == 0xFFU &&
                ((UINT32)antiCloggingToken[1] + 2U) == antiCloggingTokenLen &&
                antiCloggingToken[2] == 93U) {
                tokAlreadyWrapped = 1U;
                tokWireLen = antiCloggingTokenLen;
            } else {
                if (antiCloggingTokenLen > 254U) {
                    return 0;
                }
                tokWireLen = 3U + antiCloggingTokenLen;
            }
        } else {
            tokWireLen = antiCloggingTokenLen;
        }
    }

    if (rejectedGroupsLen > 0U) {
        if (rejectedGroupsLen >= 3U &&
            rejectedGroups[0] == 0xFFU &&
            ((UINT32)rejectedGroups[1] + 2U) == rejectedGroupsLen &&
            rejectedGroups[2] == 92U) {
            rejAlreadyWrapped = 1U;
            rejWireLen = rejectedGroupsLen;
        } else {
            if (rejectedGroupsLen > 254U) {
                return 0;
            }
            rejWireLen = 3U + rejectedGroupsLen;
        }
    }

    needed = 2U + scalarLen + elementLen + tokWireLen + rejWireLen;
    if (needed > outCap) {
        return 0;
    }

    UkeWmiWriteLe16(outBuf + pos, finiteCyclicGroup);
    pos += 2U;

    /* HnP places raw Anti-Clogging Token BEFORE Scalar & Element (IEEE 802.11 Table 9-36) */
    if (isH2e == 0U && antiCloggingTokenLen > 0U) {
        UkeWmiCopyMem(outBuf + pos, antiCloggingToken, antiCloggingTokenLen);
        pos += antiCloggingTokenLen;
    }

    if (scalarLen > 0U) {
        UkeWmiCopyMem(outBuf + pos, scalar, scalarLen);
        pos += scalarLen;
    }
    if (elementLen > 0U) {
        UkeWmiCopyMem(outBuf + pos, element, elementLen);
        pos += elementLen;
    }

    /* H2E places Anti-Clogging Token Container Ext IE (255/93) AFTER Scalar & Element */
    if (isH2e != 0U && antiCloggingTokenLen > 0U) {
        if (tokAlreadyWrapped != 0U) {
            UkeWmiCopyMem(outBuf + pos, antiCloggingToken, antiCloggingTokenLen);
            pos += antiCloggingTokenLen;
        } else {
            outBuf[pos++] = 0xFFU;
            outBuf[pos++] = (UINT8)(1U + antiCloggingTokenLen);
            outBuf[pos++] = 93U; /* Anti-Clogging Token Container Ext ID */
            UkeWmiCopyMem(outBuf + pos, antiCloggingToken, antiCloggingTokenLen);
            pos += antiCloggingTokenLen;
        }
    }

    /* Rejected Groups Ext IE (255/92) */
    if (rejectedGroupsLen > 0U) {
        if (rejAlreadyWrapped != 0U) {
            UkeWmiCopyMem(outBuf + pos, rejectedGroups, rejectedGroupsLen);
            pos += rejectedGroupsLen;
        } else {
            outBuf[pos++] = 0xFFU;
            outBuf[pos++] = (UINT8)(1U + rejectedGroupsLen);
            outBuf[pos++] = 92U; /* Rejected Groups Ext ID */
            UkeWmiCopyMem(outBuf + pos, rejectedGroups, rejectedGroupsLen);
            pos += rejectedGroupsLen;
        }
    }

    if (outLen != 0) {
        *outLen = pos;
    }
    return 1;
}

int UkeWmiBuildSaeConfirmPayload(
    UINT16 sendConfirm,
    const UINT8 *confirm,
    UINT32 confirmLen,
    UINT8 *outBuf,
    UINT32 outCap,
    UINT32 *outLen
)
{
    if (outLen != 0) {
        *outLen = 0U;
    }
    if (outBuf == 0 || (confirmLen > 0U && confirm == 0) || (2U + confirmLen) > outCap) {
        return 0;
    }
    UkeWmiWriteLe16(outBuf + 0U, sendConfirm);
    if (confirmLen > 0U) {
        UkeWmiCopyMem(outBuf + 2U, confirm, confirmLen);
    }
    if (outLen != 0) {
        *outLen = 2U + confirmLen;
    }
    return 1;
}

void UkeWmiStaCleanupFailedConnect(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 bssid[6],
    UINT32 vdevStarted
)
{
    if (ctx == 0) {
        return;
    }
    ctx->ConnectCaptureActive = 0U;
    if (UkeWmiWdogFired(ctx) == 0) {
        if (vdevStarted != 0U) {
            (void)UkeWmiSendVdevStop(ctx, vdevId);
            (void)UkeWmiWaitVdevStopped(ctx, 1000U);
        }
        if (bssid != 0) {
            (void)UkeWmiSendPeerDelete(ctx, vdevId, bssid);
        }
    }
}

UINT32 UkeWmiStaPrepareChannel(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *p,
    UINT32 *outStartPhyMode,
    UINT32 *outStartCenter1,
    UKE_WMI_STA_CONNECT_RESULT *outResult
)
{
    UKE_WMI_VDEV_START_PARAMS startP;
    UINT32 is5g;
    UINT32 timeoutMs;
    UINT32 reqPhy;
    UINT32 reqCenter1;
    UINT32 reqCenter2;
    UINT32 isDfs;
    UINT32 rc;

    if (ctx == 0 || p == 0 || p->ChanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U || ctx->VdevCreated == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }

    UkeWmiEnsureValidMac(ctx);
    is5g      = (p->ChanFreqMhz >= 4900U) ? 1U : 0U;
    timeoutMs = (p->TimeoutMs != 0U) ? p->TimeoutMs : 5000U;

    /* 1. Create AP BSS peer (triggers HTT PEER_MAP_V2 from FW) */
    if (outResult != 0) { outResult->ConnectStep = 1U; }
    rc = UkeWmiSendPeerCreate(ctx, p->VdevId, p->Bssid, UKE_WMI_PEER_TYPE_DEFAULT);
    if (rc != UKE_WMI_OK) {
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }
    UkeWmiDrainForMs(ctx, 20U);

    /* 2. Start STA VDEV on target AP channel & wait for WMI_VDEV_START_RESP_EVENTID */
    if (outResult != 0) { outResult->ConnectStep = 2U; }
    reqPhy     = (p->ApPhyMode != 0U) ? p->ApPhyMode
               : ((is5g != 0U) ? UKE_WMI_PHYMODE_11NA_HT20 : UKE_WMI_PHYMODE_11NG_HT20);
    reqCenter1 = (p->CenterFreq1Mhz != 0U) ? p->CenterFreq1Mhz : p->ChanFreqMhz;
    reqCenter2 = (reqPhy == UKE_WMI_PHYMODE_11AX_HE160 ||
                  reqPhy == UKE_WMI_PHYMODE_11AC_VHT160) ? p->CenterFreq2Mhz : 0U;
    isDfs      = ((p->ChanFreqMhz >= 5260U && p->ChanFreqMhz <= 5320U) ||
                  (p->ChanFreqMhz >= 5500U && p->ChanFreqMhz <= 5720U)) ? 1U : 0U;

    UkeWmiZeroMem(&startP, (UINT32)sizeof(startP));
    startP.VdevId         = p->VdevId;
    startP.IsRestart      = 0U;
    startP.ChanFreqMhz    = p->ChanFreqMhz;
    startP.CenterFreq1Mhz = reqCenter1;
    startP.CenterFreq2Mhz = reqCenter2;
    startP.PhyMode        = reqPhy;
    startP.BeaconInterval = (p->BeaconInterval != 0U) ? (UINT32)p->BeaconInterval : 100U;
    startP.DtimPeriod     = 1U;
    startP.Flags          = (p->IsMfp != 0U) ? 0x02U : 0U;
    startP.IsDfs          = isDfs;
    startP.HeOps          = (p->ApHasHe != 0U) ? p->ApHeOps : 0U;
    startP.MaxPowerDbm    = (is5g != 0U) ? 23U : 20U;
    startP.SsidLen        = (p->SsidLen > 32U) ? 32U : p->SsidLen;
    if (startP.SsidLen > 0U) {
        UkeWmiCopyMem(startP.Ssid, p->Ssid, (UINT32)startP.SsidLen);
    }

    rc = UkeWmiSendVdevStart(ctx, &startP);
    if (rc != UKE_WMI_OK) {
        UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 0U);
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }
    if (outResult != 0) { outResult->ConnectStep = 3U; }
    rc = UkeWmiWaitVdevStartResp(ctx, timeoutMs);
    if (rc == UKE_WMI_ERR_VDEV_START_STATUS &&
        reqPhy != UKE_WMI_PHYMODE_11NA_HT20 && reqPhy != UKE_WMI_PHYMODE_11NG_HT20) {
        startP.CenterFreq1Mhz = p->ChanFreqMhz;
        startP.CenterFreq2Mhz = 0U;
        startP.PhyMode        = (is5g != 0U) ? UKE_WMI_PHYMODE_11NA_HT20 : UKE_WMI_PHYMODE_11NG_HT20;
        startP.HeOps          = 0U;
        rc = UkeWmiSendVdevStart(ctx, &startP);
        if (rc != UKE_WMI_OK) {
            UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 0U);
            if (outResult != 0) { outResult->WmiError = rc; }
            return rc;
        }
        rc = UkeWmiWaitVdevStartResp(ctx, timeoutMs);
    }
    if (rc != UKE_WMI_OK) {
        UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 0U);
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }

    if (outStartPhyMode != 0) { *outStartPhyMode = startP.PhyMode; }
    if (outStartCenter1 != 0) { *outStartCenter1 = startP.CenterFreq1Mhz; }
    if (outResult != 0) {
        outResult->NegotiatedCenterFreq2Mhz = startP.CenterFreq2Mhz;
    }

    /* Arm Auth/Assoc RX capture for target BSSID */
    UkeWmiCopyMem(ctx->ConnectTargetBssid, p->Bssid, 6U);
    ctx->MgmtRxAuthReceived      = 0U;
    ctx->MgmtRxAuthStatus        = 0xFFFFU;
    ctx->MgmtRxAuthBodyLen       = 0U;
    ctx->MgmtRxAuthExpectedAlgo  = UKE_WMI_AUTH_ALGO_ANY;
    ctx->MgmtRxAuthExpectedSeq   = 0U;
    ctx->MgmtRxAssocRespReceived = 0U;
    ctx->MgmtRxAssocRespStatus   = 0xFFFFU;
    ctx->MgmtRxAssocRespAid      = 0U;
    ctx->MgmtRxAssocRespIeLen    = 0U;
    ctx->ConnectCaptureActive    = 1U;
    return UKE_WMI_OK;
}

UINT32 UkeWmiStaExchangeAuthFrame(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    UINT32 chanFreqMhz,
    const UINT8 bssid[6],
    UINT16 authAlgo,
    UINT16 txAuthSeq,
    UINT16 statusCode,
    const UINT8 *authPayload,
    UINT32 authPayloadLen,
    UINT16 expectedRxSeq,
    UINT32 timeoutMs,
    UKE_WMI_RX_AUTH_FRAME *outRxAuth
)
{
    UINT32 frameLen;
    UINT32 rc;

    if (outRxAuth != 0) {
        UkeWmiZeroMem(outRxAuth, (UINT32)sizeof(*outRxAuth));
    }
    if (ctx == 0 || bssid == 0 || chanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (timeoutMs == 0U) {
        timeoutMs = 3000U;
    }

    UkeWmiEnsureValidMac(ctx);
    UkeWmiCopyMem(ctx->ConnectTargetBssid, bssid, 6U);
    ctx->MgmtRxAuthExpectedAlgo = authAlgo;
    ctx->MgmtRxAuthExpectedSeq  = expectedRxSeq;
    ctx->MgmtRxAuthReceived     = 0U;
    ctx->MgmtRxAuthStatus       = 0xFFFFU;
    ctx->MgmtRxAuthBodyLen      = 0U;
    ctx->ConnectCaptureActive   = 1U;

    ctx->MgmtSeqNum = (UINT16)((ctx->MgmtSeqNum + 1U) & 0x0FFFU);
    frameLen = UkeWmiBuild80211AuthReq(
        ctx->MgmtFrameScratch, (UINT32)sizeof(ctx->MgmtFrameScratch),
        bssid, ctx->MacAddr, ctx->MgmtSeqNum,
        authAlgo, txAuthSeq, statusCode, authPayload, authPayloadLen
    );
    if (frameLen < 30U) {
        ctx->ConnectCaptureActive = 0U;
        return UKE_WMI_ERR_PKT_TOO_LARGE;
    }

    rc = UkeWmiSendMgmtFrameViaOps(ctx, vdevId, chanFreqMhz, ctx->MgmtFrameScratch, frameLen);
    if (rc != UKE_WMI_OK) {
        ctx->ConnectCaptureActive = 0U;
        return rc;
    }

    rc = UkeWmiWaitForFlag(ctx, &ctx->MgmtRxAuthReceived, timeoutMs, UKE_WMI_ERR_AUTH_TIMEOUT);
    ctx->ConnectCaptureActive = 0U;
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    if (outRxAuth != 0) {
        outRxAuth->AuthAlgo   = ctx->MgmtRxAuthAlgo;
        outRxAuth->AuthSeq    = ctx->MgmtRxAuthSeq;
        outRxAuth->StatusCode = ctx->MgmtRxAuthStatus;
        outRxAuth->BodyLen    = ctx->MgmtRxAuthBodyLen;
        if (ctx->MgmtRxAuthBodyLen > 0U && ctx->MgmtRxAuthBodyLen <= UKE_WMI_SAE_MAX_AUTH_BODY) {
            UkeWmiCopyMem(outRxAuth->Body, ctx->MgmtRxAuthBody, (UINT32)ctx->MgmtRxAuthBodyLen);
        }
    }
    return UKE_WMI_OK;
}

UINT32 UkeWmiStaAssocAndUp(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *p,
    UINT32 startPhyMode,
    UINT32 startCenter1,
    UKE_WMI_STA_CONNECT_RESULT *outResult
)
{
    static const UINT8 kLegRates2g[12] = { 2U, 4U, 11U, 22U, 12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U };
    static const UINT8 kLegRates5g[8]  = { 12U, 18U, 24U, 36U, 48U, 72U, 96U, 108U };
    static const UINT8 kHtMcsRates[16] = { 0U, 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U };
    UKE_WMI_PEER_ASSOC_PARAMS assocP;
    UINT32 is5g;
    UINT32 timeoutMs;
    UINT32 frameLen;
    UINT32 rc;

    if (ctx == 0 || p == 0 || p->ChanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    UkeWmiEnsureValidMac(ctx);
    is5g      = (p->ChanFreqMhz >= 4900U) ? 1U : 0U;
    timeoutMs = (p->TimeoutMs != 0U) ? p->TimeoutMs : 5000U;

    ctx->MgmtRxAssocRespReceived = 0U;
    ctx->MgmtRxAssocRespStatus   = 0xFFFFU;
    ctx->MgmtRxAssocRespAid      = 0U;
    ctx->MgmtRxAssocRespIeLen    = 0U;
    ctx->ConnectCaptureActive    = 1U;

    /* 4. 802.11 Association Request -> wait for Association Response */
    if (outResult != 0) { outResult->ConnectStep = 6U; }
    ctx->MgmtSeqNum = (UINT16)((ctx->MgmtSeqNum + 1U) & 0x0FFFU);
    {
        UINT16 cap = (p->CapInfo != 0U) ? p->CapInfo : (UINT16)(0x0421U | ((p->IsProtected != 0U) ? 0x0010U : 0U));
        UINT32 useReqVht = (is5g != 0U && (p->ApHasVht != 0U || p->ApHasHe != 0U) &&
                            startPhyMode >= UKE_WMI_PHYMODE_11AC_VHT20) ? 1U : 0U;
        UINT32 useReqHe  = (p->ApHasHe != 0U && startPhyMode >= UKE_WMI_PHYMODE_11AX_HE20) ? 1U : 0U;

        frameLen = UkeWmiBuild80211AssocReqEx(
            ctx->MgmtFrameScratch, (UINT32)sizeof(ctx->MgmtFrameScratch),
            p->Bssid, ctx->MacAddr, ctx->MgmtSeqNum,
            cap, 10U,
            p->Ssid, p->SsidLen, is5g,
            useReqVht, useReqHe,
            p->RsnIe, (UINT32)p->RsnIeLen,
            p->ExtraIes, (UINT32)p->ExtraIeLen
        );
        if (frameLen < 28U) {
            rc = UKE_WMI_ERR_PKT_TOO_LARGE;
            goto fail_started;
        }
        if (outResult != 0) {
            UINT32 reqIeLen = frameLen - 28U;
            if (reqIeLen > (UINT32)sizeof(outResult->AssocReqIes)) {
                reqIeLen = (UINT32)sizeof(outResult->AssocReqIes);
            }
            outResult->AssocReqIeLen = (UINT16)reqIeLen;
            UkeWmiCopyMem(outResult->AssocReqIes, ctx->MgmtFrameScratch + 28U, reqIeLen);
        }
    }
    rc = UkeWmiSendMgmtFrameViaOps(ctx, p->VdevId, p->ChanFreqMhz, ctx->MgmtFrameScratch, frameLen);
    if (rc != UKE_WMI_OK) {
        goto fail_started;
    }
    if (outResult != 0) { outResult->ConnectStep = 7U; }
    rc = UkeWmiWaitForFlag(ctx, &ctx->MgmtRxAssocRespReceived, timeoutMs, UKE_WMI_ERR_ASSOC_TIMEOUT);
    if (rc != UKE_WMI_OK) {
        goto fail_started;
    }
    if (outResult != 0) {
        outResult->AssocStatus      = ctx->MgmtRxAssocRespStatus;
        outResult->AssocId          = ctx->MgmtRxAssocRespAid;
        outResult->AssocRespCapInfo = ctx->MgmtRxAssocRespCapInfo;
        outResult->AssocRespIeLen   = ctx->MgmtRxAssocRespIeLen;
        if (ctx->MgmtRxAssocRespIeLen > 0U) {
            UkeWmiCopyMem(outResult->AssocRespIes, ctx->MgmtRxAssocRespIes, (UINT32)ctx->MgmtRxAssocRespIeLen);
        }
    }
    if (ctx->MgmtRxAssocRespStatus != 0U) {
        rc = UKE_WMI_ERR_ASSOC_REJECTED;
        goto fail_started;
    }
    ctx->ConnectCaptureActive = 0U;

    /* Qualcomm QCN IE in the AP Association Response advertises HE-MCS12/13
     * (4096-QAM).  supp80 is the <=80MHz map byte and supp160 the 160MHz map
     * byte.  The QCA6750 5GHz firmware capability mask is 0x0303. */
    ctx->AssocQcnPresent = 0U;
    ctx->AssocQcnHeMcs13Supp80 = 0U;
    ctx->AssocQcnHeMcs13Supp160 = 0U;
    ctx->AssocHeMcs1213Map = 0U;
    if (ctx->MgmtRxAssocRespIeLen > 0U &&
        UkeWmiParseQcnHeMcs13(ctx->MgmtRxAssocRespIes, ctx->MgmtRxAssocRespIeLen,
            &ctx->AssocQcnHeMcs13Supp80, &ctx->AssocQcnHeMcs13Supp160)) {
        ctx->AssocQcnPresent = 1U;
        ctx->AssocHeMcs1213Map =
            (ctx->AssocQcnHeMcs13Supp80 |
             (ctx->AssocQcnHeMcs13Supp160 << 8U)) & 0x0303U;
    }

    /* 5. Send WMI_PEER_ASSOC_CMDID (0x6005) using negotiated HT/VHT/HE capabilities */
    if (outResult != 0) { outResult->ConnectStep = 8U; }
    {
        const UINT8 *ieVal = 0;
        UINT32 ieValLen = 0U;
        UINT32 respHasVht = 0U;
        UINT32 respHasHe  = 0U;
        UINT32 negVhtCaps = (p->ApVhtCaps != 0U) ? p->ApVhtCaps : 0x338A59B2U;
        UINT32 negHeMac   = (p->ApHeMacInfo != 0U) ? p->ApHeMacInfo : 0x10090B00U;
        UINT32 negHeMacE  = p->ApHeMacInfoExt;
        UINT32 negHePhy0  = (p->ApHePhyInfo[0] != 0U) ? p->ApHePhyInfo[0] : ((is5g != 0U) ? 0x894C300CU : 0x890C3002U);
        UINT32 negHePhy1  = p->ApHePhyInfo[1];
        UINT32 negHePhy2  = p->ApHePhyInfo[2];
        UINT32 negHeOps   = p->ApHeOps;
        UINT32 negPhy     = startPhyMode;
        UINT32 bwMhz      = (p->ApBwMhz != 0U) ? (UINT32)p->ApBwMhz : 20U;
        UINT32 heMcs1213Map = 0U;

        if (ctx->MgmtRxAssocRespIeLen > 0U) {
            if (is5g != 0U && UkeWmiFindIe(ctx->MgmtRxAssocRespIes, ctx->MgmtRxAssocRespIeLen, 191U, 0U, &ieVal, &ieValLen) && ieValLen >= 12U) {
                respHasVht = 1U;
                negVhtCaps = UkeWmiReadLe32(ieVal);
            }
            if (UkeWmiFindIe(ctx->MgmtRxAssocRespIes, ctx->MgmtRxAssocRespIeLen, 255U, 35U, &ieVal, &ieValLen) && ieValLen >= 17U) {
                respHasHe = 1U;
                negHeMac  = UkeWmiReadLe32(ieVal + 0U);
                negHeMacE = (UINT32)UkeWmiReadLe16(ieVal + 4U);
                negHePhy0 = UkeWmiReadLe32(ieVal + 6U);
                negHePhy1 = UkeWmiReadLe32(ieVal + 10U);
                negHePhy2 = (UINT32)ieVal[14] | ((UINT32)ieVal[15] << 8U) | ((UINT32)ieVal[16] << 16U);
            }
            if (UkeWmiFindIe(ctx->MgmtRxAssocRespIes, ctx->MgmtRxAssocRespIeLen, 255U, 36U, &ieVal, &ieValLen) && ieValLen >= 4U) {
                negHeOps = UkeWmiReadLe32(ieVal);
            }
        } else {
            respHasVht = (is5g != 0U && p->ApHasVht != 0U) ? 1U : 0U;
            respHasHe  = p->ApHasHe;
        }

        if (negPhy >= UKE_WMI_PHYMODE_11AX_HE20 && respHasHe == 0U) {
            if (is5g != 0U && respHasVht != 0U) {
                negPhy = (bwMhz >= 160U) ? UKE_WMI_PHYMODE_11AC_VHT160
                       : (bwMhz >= 80U) ? UKE_WMI_PHYMODE_11AC_VHT80
                       : (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11AC_VHT40
                                        : UKE_WMI_PHYMODE_11AC_VHT20;
            } else {
                negPhy = (is5g != 0U)
                    ? ((bwMhz >= 40U) ? UKE_WMI_PHYMODE_11NA_HT40 : UKE_WMI_PHYMODE_11NA_HT20)
                    : ((bwMhz >= 40U) ? UKE_WMI_PHYMODE_11NG_HT40 : UKE_WMI_PHYMODE_11NG_HT20);
            }
        } else if (is5g != 0U && negPhy >= UKE_WMI_PHYMODE_11AC_VHT20 && negPhy < UKE_WMI_PHYMODE_11AX_HE20 && respHasVht == 0U) {
            negPhy = (bwMhz >= 40U) ? UKE_WMI_PHYMODE_11NA_HT40 : UKE_WMI_PHYMODE_11NA_HT20;
        }
        if (is5g != 0U && respHasHe != 0U &&
            (negPhy == UKE_WMI_PHYMODE_11AX_HE80 ||
             negPhy == UKE_WMI_PHYMODE_11AX_HE160) &&
            ctx->AssocHeMcs1213Map != 0U) {
            heMcs1213Map = ctx->AssocHeMcs1213Map;
        }

        UkeWmiZeroMem(&assocP, (UINT32)sizeof(assocP));
        assocP.VdevId         = p->VdevId;
        UkeWmiCopyMem(assocP.PeerMac, p->Bssid, 6U);
        assocP.AssocId        = ctx->MgmtRxAssocRespAid;
        assocP.NewAssoc       = 1U;
        assocP.PeerFlags      = UKE_WMI_PEER_FLAG_QOS | UKE_WMI_PEER_FLAG_HT |
                                ((p->IsProtected != 0U) ? UKE_WMI_PEER_FLAG_NEED_PTK_4_WAY : UKE_WMI_PEER_FLAG_AUTH) |
                                ((p->IsMfp != 0U) ? UKE_WMI_PEER_FLAG_PMF : 0U);
        if (negPhy >= UKE_WMI_PHYMODE_11NA_HT40 &&
            negPhy != UKE_WMI_PHYMODE_11AC_VHT20 && negPhy != UKE_WMI_PHYMODE_11AX_HE20 &&
            negPhy != UKE_WMI_PHYMODE_11AX_HE20_2G) {
            assocP.PeerFlags |= UKE_WMI_PEER_FLAG_40MHZ;
        }
        if (negPhy == UKE_WMI_PHYMODE_11AC_VHT80 || negPhy == UKE_WMI_PHYMODE_11AX_HE80) {
            assocP.PeerFlags |= UKE_WMI_PEER_FLAG_80MHZ;
        } else if (negPhy == UKE_WMI_PHYMODE_11AC_VHT160 || negPhy == UKE_WMI_PHYMODE_11AX_HE160) {
            assocP.PeerFlags |= (UKE_WMI_PEER_FLAG_80MHZ | UKE_WMI_PEER_FLAG_160MHZ);
        }
        if (is5g != 0U && (respHasVht != 0U || respHasHe != 0U) && negPhy >= UKE_WMI_PHYMODE_11AC_VHT20) {
            assocP.PeerFlags     |= (UKE_WMI_PEER_FLAG_VHT | UKE_WMI_PEER_FLAG_LDPC);
            assocP.VhtValid       = 1U;
            assocP.VhtCaps        = negVhtCaps & 0x3391F9F6U;
            assocP.VhtRxMaxRate   = 780U;
            assocP.VhtRxMcsSet    = 0x0000FFFAU;
            assocP.VhtTxMaxRate   = 780U;
            assocP.VhtTxMcsSet    = 0x0000FFFAU;
            assocP.VhtTxMaxMcsNss = 0U;
        }
        if (respHasHe != 0U && negPhy >= UKE_WMI_PHYMODE_11AX_HE20) {
            UINT32 heMap0 = 0x0000FFFAU;
            UINT32 heMap1 = 0x0000FFFAU;
            assocP.PeerFlags      |= (UKE_WMI_PEER_FLAG_HE | UKE_WMI_PEER_FLAG_LDPC);
            assocP.HeValid         = 1U;
            assocP.HeCapInfo       = negHeMac;
            assocP.HeCapInfoExt    = negHeMacE;
            assocP.HeCapPhyInfo[0] = negHePhy0;
            assocP.HeCapPhyInfo[1] = negHePhy1;
            assocP.HeCapPhyInfo[2] = negHePhy2;
            assocP.HeOps           = negHeOps;
            assocP.HeMcsCount      = (negPhy == UKE_WMI_PHYMODE_11AX_HE160) ? 2U : 1U;
            if (heMcs1213Map != 0U) {
                /* wma_he.c: <=80 map goes in bits16..23 of entry0, 160 map
                 * goes in bits16..23 of entry1 (low byte = supp80, high = supp160). */
                heMap0 |= (heMcs1213Map & 0xFFU) << 16U;
                heMap1 |= ((heMcs1213Map >> 8U) & 0xFFU) << 16U;
            }
            assocP.HeRxMcsMap      = heMap0;
            assocP.HeTxMcsMap      = heMap0;
            if (heMcs1213Map != 0U && negPhy == UKE_WMI_PHYMODE_11AX_HE160) {
                assocP.HeRxMcsMap2 = heMap1;
                assocP.HeTxMcsMap2 = heMap1;
            }
        }
        assocP.PeerCaps       = (UINT32)ctx->MgmtRxAssocRespCapInfo;
        assocP.ListenInterval = 10U;
        assocP.HtCaps         = (assocP.VhtValid != 0U || assocP.HeValid != 0U) ? 0x09EFU : 0x012DU;
        assocP.MaxMpdu        = (assocP.VhtValid != 0U || assocP.HeValid != 0U) ? 11454U : 3895U;
        assocP.MpduDensity    = 2U;
        assocP.RateCaps       = (assocP.VhtValid != 0U || assocP.HeValid != 0U) ? 0x0FU : 0U;
        assocP.Nss            = 2U;
        assocP.PhyMode        = negPhy;
        if (is5g != 0U) {
            assocP.NumLegacyRates = 8U;
            UkeWmiCopyMem(assocP.LegacyRates, kLegRates5g, 8U);
        } else {
            assocP.NumLegacyRates = 12U;
            UkeWmiCopyMem(assocP.LegacyRates, kLegRates2g, 12U);
        }
        assocP.NumHtRates = 16U;
        UkeWmiCopyMem(assocP.HtRates, kHtMcsRates, 16U);

        if (outResult != 0) {
            outResult->NegotiatedPhyMode       = negPhy;
            outResult->NegotiatedCenterFreq1Mhz = startCenter1;
            if (negPhy != UKE_WMI_PHYMODE_11AX_HE160 &&
                negPhy != UKE_WMI_PHYMODE_11AC_VHT160) {
                outResult->NegotiatedCenterFreq2Mhz = 0U;
            }
            outResult->NegotiatedHeMcs1213Map = heMcs1213Map;
            outResult->AssocQcnPresent = ctx->AssocQcnPresent;
            outResult->AssocQcnSupp80 = ctx->AssocQcnHeMcs13Supp80;
            outResult->AssocQcnSupp160 = ctx->AssocQcnHeMcs13Supp160;
            outResult->NegotiatedLinkSpeedKbps =
                UkeWmiPhyModeToLinkSpeedKbpsEx(negPhy, heMcs1213Map);
        }

        rc = UkeWmiSendPeerAssoc(ctx, &assocP);
        if (rc != UKE_WMI_OK) {
            goto fail_started;
        }
    }

    /* 6. Bring VDEV UP via WMI_VDEV_UP_CMDID (0x5005) */
    if (outResult != 0) { outResult->ConnectStep = 9U; }
    rc = UkeWmiSendVdevUp(ctx, p->VdevId, ctx->MgmtRxAssocRespAid, p->Bssid);
    if (rc != UKE_WMI_OK) {
        goto fail_started;
    }

    /* 7. Authorize peer immediately if Open network (WPA2/WPA3 authorizes after 4-way key install) */
    if (p->IsProtected == 0U) {
        (void)UkeWmiSendPeerSetParam(ctx, p->VdevId, p->Bssid, UKE_WMI_PEER_PARAM_AUTHORIZE, 1U);
    }
    UkeWmiDrainForMs(ctx, 20U);

    ctx->ConnectedChanFreqMhz = p->ChanFreqMhz;
    if (outResult != 0) {
        outResult->ConnectStep = 10U;
        outResult->WmiError = UKE_WMI_OK;
    }
    return UKE_WMI_OK;

fail_started:
    UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 1U);
    if (outResult != 0) {
        outResult->WmiError = rc;
    }
    return rc;
}

UINT32 UkeWmiConnectSta(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CONNECT_PARAMS *p,
    UKE_WMI_STA_CONNECT_RESULT *outResult
)
{
    UINT32 startPhy = 0U;
    UINT32 startCenter1 = 0U;
    UINT32 timeoutMs;
    UINT32 rc;

    if (outResult != 0) {
        UkeWmiZeroMem(outResult, (UINT32)sizeof(*outResult));
    }
    if (ctx == 0 || p == 0 || p->ChanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    timeoutMs = (p->TimeoutMs != 0U) ? p->TimeoutMs : 5000U;

    rc = UkeWmiStaPrepareChannel(ctx, p, &startPhy, &startCenter1, outResult);
    if (rc != UKE_WMI_OK) {
        return rc;
    }

    /* 3. 802.11 Open System Authentication (algo=0, seq=1 -> expect seq=2, status=0) */
    if (outResult != 0) { outResult->ConnectStep = 4U; }
    rc = UkeWmiStaExchangeAuthFrame(
        ctx, p->VdevId, p->ChanFreqMhz, p->Bssid,
        UKE_WMI_AUTH_ALGO_OPEN, 1U, UKE_WMI_AUTH_STATUS_SUCCESS,
        0, 0U, 2U, timeoutMs, 0
    );
    if (outResult != 0) {
        outResult->ConnectStep = 5U;
        outResult->AuthStatus  = ctx->MgmtRxAuthStatus;
    }
    if (rc != UKE_WMI_OK) {
        UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 1U);
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }
    if (ctx->MgmtRxAuthStatus != 0U) {
        rc = UKE_WMI_ERR_AUTH_REJECTED;
        UkeWmiStaCleanupFailedConnect(ctx, p->VdevId, p->Bssid, 1U);
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }

    return UkeWmiStaAssocAndUp(ctx, p, startPhy, startCenter1, outResult);
}

UINT32 UkeWmiStaChannelSwitch(
    UKE_WMI_CTX *ctx,
    const UKE_WMI_STA_CSA_PARAMS *p,
    UKE_WMI_STA_CSA_RESULT *outResult
)
{
    UKE_WMI_VDEV_START_PARAMS restartP;
    UINT32 is5g;
    UINT32 isDfs;
    UINT32 hasHe;
    UINT32 hasVht;
    UINT32 curBw;
    UINT32 reqBw;
    UINT32 targetPhy;
    UINT32 targetCenter1;
    UINT32 targetCenter2;
    UINT32 chWidth;
    UINT32 timeoutMs;
    UINT32 rc;

    if (outResult != 0) {
        UkeWmiZeroMem(outResult, (UINT32)sizeof(*outResult));
    }
    if (ctx == 0 || p == 0 || p->NewChanFreqMhz == 0U) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U || ctx->VdevCreated == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    is5g = (p->NewChanFreqMhz >= 4900U) ? 1U : 0U;
    isDfs = ((p->NewChanFreqMhz >= 5260U && p->NewChanFreqMhz <= 5320U) ||
             (p->NewChanFreqMhz >= 5500U && p->NewChanFreqMhz <= 5720U)) ? 1U : 0U;
    timeoutMs = (p->TimeoutMs != 0U) ? p->TimeoutMs : 3000U;

    hasHe = (p->CurrentPhyMode >= UKE_WMI_PHYMODE_11AX_HE20) ? 1U : 0U;
    hasVht = (p->CurrentPhyMode >= UKE_WMI_PHYMODE_11AC_VHT20 &&
              p->CurrentPhyMode <= UKE_WMI_PHYMODE_11AC_VHT160) ? 1U : 0U;

    if (p->CurrentPhyMode == UKE_WMI_PHYMODE_11AX_HE160 ||
        p->CurrentPhyMode == UKE_WMI_PHYMODE_11AC_VHT160) {
        curBw = 160U;
    } else if (p->CurrentPhyMode == UKE_WMI_PHYMODE_11AX_HE80 ||
               p->CurrentPhyMode == UKE_WMI_PHYMODE_11AC_VHT80) {
        curBw = 80U;
    } else if (p->CurrentPhyMode == UKE_WMI_PHYMODE_11AX_HE40 ||
               p->CurrentPhyMode == UKE_WMI_PHYMODE_11AX_HE40_2G ||
               p->CurrentPhyMode == UKE_WMI_PHYMODE_11AC_VHT40 ||
               p->CurrentPhyMode == UKE_WMI_PHYMODE_11NA_HT40 ||
               p->CurrentPhyMode == UKE_WMI_PHYMODE_11NG_HT40) {
        curBw = 40U;
    } else {
        curBw = 20U;
    }

    reqBw = (p->NewBwMhz != 0U) ? p->NewBwMhz : curBw;
    targetCenter1 = p->NewChanFreqMhz;
    targetCenter2 = 0U;
    chWidth = 0U;

    if (is5g != 0U) {
        UINT32 c80 = UkeWmi5gCenter80ForFreq(p->NewChanFreqMhz);
        UINT32 c160 = UkeWmi5gCenter160ForFreq(p->NewChanFreqMhz);
        if (reqBw >= 160U && c80 != 0U && c160 != 0U && (hasHe != 0U || hasVht != 0U)) {
            targetCenter1 = (p->NewCenter1Mhz != 0U) ? p->NewCenter1Mhz : c80;
            targetCenter2 = (p->NewCenter2Mhz != 0U) ? p->NewCenter2Mhz : c160;
            targetPhy = (hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE160 : UKE_WMI_PHYMODE_11AC_VHT160;
            chWidth = 3U; /* 160 MHz */
        } else if (reqBw >= 80U && c80 != 0U && (hasHe != 0U || hasVht != 0U)) {
            targetCenter1 = (p->NewCenter1Mhz != 0U) ? p->NewCenter1Mhz : c80;
            targetCenter2 = 0U;
            targetPhy = (hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE80 : UKE_WMI_PHYMODE_11AC_VHT80;
            chWidth = 2U; /* 80 MHz */
        } else if (reqBw >= 40U && p->NewCenter1Mhz != 0U && p->NewCenter1Mhz != p->NewChanFreqMhz) {
            targetCenter1 = p->NewCenter1Mhz;
            targetPhy = (hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE40
                      : (hasVht != 0U) ? UKE_WMI_PHYMODE_11AC_VHT40
                                       : UKE_WMI_PHYMODE_11NA_HT40;
            chWidth = 1U; /* 40 MHz */
        } else {
            targetCenter1 = p->NewChanFreqMhz;
            targetPhy = (hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE20
                      : (hasVht != 0U) ? UKE_WMI_PHYMODE_11AC_VHT20
                                       : UKE_WMI_PHYMODE_11NA_HT20;
            chWidth = 0U; /* 20 MHz */
        }
    } else {
        targetCenter1 = p->NewChanFreqMhz;
        targetPhy = (hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE20_2G : UKE_WMI_PHYMODE_11NG_HT20;
        chWidth = 0U;
    }

    /* 1. Issue WMI_VDEV_RESTART_REQUEST_CMDID (0x5004, IsRestart=1, exact 164 B TLV layout) */
    UkeWmiZeroMem(&restartP, (UINT32)sizeof(restartP));
    restartP.VdevId         = p->VdevId;
    restartP.IsRestart      = 1U;
    restartP.ChanFreqMhz    = p->NewChanFreqMhz;
    restartP.CenterFreq1Mhz = targetCenter1;
    restartP.CenterFreq2Mhz = targetCenter2;
    restartP.PhyMode        = targetPhy;
    restartP.BeaconInterval = (p->BeaconInterval != 0U) ? p->BeaconInterval : 100U;
    restartP.DtimPeriod     = 1U;
    restartP.Flags          = (p->IsMfp != 0U) ? 0x02U : 0U;
    restartP.IsDfs          = isDfs;
    restartP.HeOps          = (hasHe != 0U) ? p->HeOps : 0U;
    restartP.MaxPowerDbm    = (is5g != 0U) ? 23U : 20U;
    restartP.SsidLen        = (p->SsidLen > 32U) ? 32U : p->SsidLen;
    if (restartP.SsidLen > 0U) {
        UkeWmiCopyMem(restartP.Ssid, p->Ssid, (UINT32)restartP.SsidLen);
    }

    rc = UkeWmiSendVdevStart(ctx, &restartP);
    if (rc != UKE_WMI_OK) {
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }
    rc = UkeWmiWaitVdevStartResp(ctx, timeoutMs);
    if (rc == UKE_WMI_ERR_VDEV_START_STATUS && chWidth > 0U) {
        /* Fallback to 20 MHz on target channel if wide BW restart rejected by FW */
        targetCenter1           = p->NewChanFreqMhz;
        targetCenter2           = 0U;
        targetPhy               = (is5g != 0U)
            ? ((hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE20 : UKE_WMI_PHYMODE_11NA_HT20)
            : ((hasHe != 0U) ? UKE_WMI_PHYMODE_11AX_HE20_2G : UKE_WMI_PHYMODE_11NG_HT20);
        chWidth                 = 0U;
        restartP.CenterFreq1Mhz = targetCenter1;
        restartP.CenterFreq2Mhz = 0U;
        restartP.PhyMode        = targetPhy;
        rc = UkeWmiSendVdevStart(ctx, &restartP);
        if (rc == UKE_WMI_OK) {
            rc = UkeWmiWaitVdevStartResp(ctx, timeoutMs);
        }
    }
    if (rc != UKE_WMI_OK) {
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }

    /* 2. Update AP peer PHYMODE & CHWIDTH without touching installed PTK/GTK/IGTK keys */
    (void)UkeWmiSendPeerSetParam(ctx, p->VdevId, p->Bssid, UKE_WMI_PEER_PARAM_PHYMODE, targetPhy);
    (void)UkeWmiSendPeerSetParam(ctx, p->VdevId, p->Bssid, UKE_WMI_PEER_PARAM_CHWIDTH, chWidth);

    /* 3. Bring VDEV back UP on the new channel with the existing AssocId & BSSID */
    rc = UkeWmiSendVdevUp(ctx, p->VdevId, p->AssocId, p->Bssid);
    if (rc != UKE_WMI_OK) {
        if (outResult != 0) { outResult->WmiError = rc; }
        return rc;
    }

    UkeWmiDrainForMs(ctx, 20U);
    ctx->ConnectedChanFreqMhz = p->NewChanFreqMhz;
    ctx->CsaSwitchCount++;

    if (outResult != 0) {
        outResult->WmiError         = UKE_WMI_OK;
        outResult->NewChanFreqMhz   = p->NewChanFreqMhz;
        outResult->NewCenter1Mhz    = targetCenter1;
        outResult->NewCenter2Mhz    = targetCenter2;
        outResult->NewPhyMode       = targetPhy;
        outResult->NewLinkSpeedKbps =
            UkeWmiPhyModeToLinkSpeedKbpsEx(targetPhy, p->HeMcs1213Map);
    }
    return UKE_WMI_OK;
}

UINT32 UkeWmiDisconnectSta(
    UKE_WMI_CTX *ctx,
    UINT32 vdevId,
    const UINT8 bssid[6],
    UINT16 reasonCode
)
{
    UINT32 frameLen;
    UINT32 rc;

    if (ctx == 0 || bssid == 0) {
        return UKE_WMI_ERR_INVALID_ARG;
    }
    if (ctx->WmiReadyReceived == 0U) {
        return UKE_WMI_ERR_NOT_READY;
    }
    if (UkeWmiWdogFired(ctx) != 0) {
        ctx->ConnectCaptureActive = 0U;
        ctx->ConnectedChanFreqMhz = 0U;
        return UKE_WMI_ERR_WDOG_FIRED;
    }

    if (UkeWmiScanQuiescing(ctx)) {
        return UKE_WMI_ERR_SCAN_QUIESCED;
    }
    ctx->ConnectCaptureActive = 0U;
    UkeWmiEnsureValidMac(ctx);

    /* Best-effort 802.11 Deauthentication frame */
    ctx->MgmtSeqNum = (UINT16)((ctx->MgmtSeqNum + 1U) & 0x0FFFU);
    frameLen = UkeWmiBuild80211Deauth(
        ctx->MgmtFrameScratch, (UINT32)sizeof(ctx->MgmtFrameScratch),
        bssid, ctx->MacAddr, ctx->MgmtSeqNum,
        (reasonCode != 0U) ? reasonCode : 3U
    );
    if (frameLen >= 26U) {
        (void)UkeWmiSendMgmtFrameViaOps(ctx, vdevId, ctx->ConnectedChanFreqMhz, ctx->MgmtFrameScratch, frameLen);
        UkeWmiDrainForMs(ctx, 10U);
    }
    ctx->ConnectedChanFreqMhz = 0U;

    /* Stock wma_delete_peer_on_vdev_stop order: VDEV_STOP -> wait STOPPED -> PEER_DELETE -> wait PEER_DELETE_RESP (0x6003) -> VDEV_DOWN */
    if (UkeWmiScanQuiescing(ctx)) {
        return UKE_WMI_ERR_SCAN_QUIESCED;
    }
    rc = UkeWmiSendVdevStop(ctx, vdevId);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    rc = UkeWmiWaitVdevStopped(ctx, 1500U);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    ctx->PeerDeleteRespReceived = 0U;
    rc = UkeWmiSendPeerDelete(ctx, vdevId, bssid);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    /* PEER_DELETE_RESP is optional on this target. Cancellation is not. */
    rc = UkeWmiWaitForFlag(ctx, &ctx->PeerDeleteRespReceived, 150U, UKE_WMI_OK);
    if (rc != UKE_WMI_OK) {
        return rc;
    }
    UkeWmiDrainForMs(ctx, 20U);
    return UkeWmiScanQuiescing(ctx) ? UKE_WMI_ERR_SCAN_QUIESCED : UkeWmiSendVdevDown(ctx, vdevId);
}
