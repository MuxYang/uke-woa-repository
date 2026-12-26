// SPDX-License-Identifier: MIT
#include "uke_wpss_wifi_util.h"
#include "uke_wpss_dp.h"
#include "uke_wpss_wmi.h"

static void UkeWifiZeroMem(void *Dst, UINT32 Len)
{
    UINT8 *p = (UINT8 *)Dst;
    UINT32 i;
    for (i = 0U; i < Len; ++i) {
        p[i] = 0U;
    }
}

static void UkeWifiCopyMem(void *Dst, const void *Src, UINT32 Len)
{
    UINT8 *d = (UINT8 *)Dst;
    const UINT8 *s = (const UINT8 *)Src;
    UINT32 i;
    for (i = 0U; i < Len; ++i) {
        d[i] = s[i];
    }
}

static int UkeWifiEqMem(const void *A, const void *B, UINT32 Len)
{
    const UINT8 *pa = (const UINT8 *)A;
    const UINT8 *pb = (const UINT8 *)B;
    UINT32 i;
    for (i = 0U; i < Len; ++i) {
        if (pa[i] != pb[i]) {
            return 0;
        }
    }
    return 1;
}

static UINT16 UkeWifiReadLe16(const UINT8 *P)
{
    return (UINT16)((UINT16)P[0] | ((UINT16)P[1] << 8U));
}

static UINT16 UkeWifiReadBe16(const UINT8 *P)
{
    return (UINT16)(((UINT16)P[0] << 8U) | (UINT16)P[1]);
}

int UkeWifiFreqToChannelAndBand(UINT32 FreqMhz, UINT32 *OutChannel, UINT32 *OutBandId)
{
    UINT32 ch = 0U;
    UINT32 band = UKE_WIFI_BAND_ID_UNKNOWN;

    if (FreqMhz == 2484U) {
        ch = 14U;
        band = UKE_WIFI_BAND_ID_2400;
    } else if (FreqMhz >= 2412U && FreqMhz <= 2472U && ((FreqMhz - 2407U) % 5U) == 0U) {
        ch = (FreqMhz - 2407U) / 5U;
        band = UKE_WIFI_BAND_ID_2400;
    } else if (FreqMhz >= 5180U && FreqMhz <= 5885U && ((FreqMhz - 5000U) % 5U) == 0U) {
        ch = (FreqMhz - 5000U) / 5U;
        band = UKE_WIFI_BAND_ID_5000;
    } else {
        if (OutChannel != 0) {
            *OutChannel = 0U;
        }
        if (OutBandId != 0) {
            *OutBandId = UKE_WIFI_BAND_ID_UNKNOWN;
        }
        return 0;
    }

    if (OutChannel != 0) {
        *OutChannel = ch;
    }
    if (OutBandId != 0) {
        *OutBandId = band;
    }
    return 1;
}

UINT32 UkeWifiChannelToFreq(UINT32 BandId, UINT32 Channel)
{
    if (BandId == UKE_WIFI_BAND_ID_2400) {
        if (Channel >= 1U && Channel <= 13U) {
            return 2407U + Channel * 5U;
        }
        if (Channel == 14U) {
            return 2484U;
        }
        return 0U;
    }
    if (BandId == UKE_WIFI_BAND_ID_5000) {
        if (Channel >= 36U && Channel <= 177U) {
            return 5000U + Channel * 5U;
        }
        return 0U;
    }
    return 0U;
}

int UkeWifiIsDfsFreqMhz(UINT32 FreqMhz)
{
    /* IEEE 802.11 5 GHz UNII-2A (ch 52..64: 5260..5320) & UNII-2C (ch 100..144: 5500..5720) */
    if ((FreqMhz >= 5260U && FreqMhz <= 5320U) ||
        (FreqMhz >= 5500U && FreqMhz <= 5720U)) {
        return 1;
    }
    return 0;
}

UINT32 UkeWifiRssiToLinkQuality(INT32 RssiDbm)
{
    if (RssiDbm <= -100) {
        return 0U;
    }
    if (RssiDbm >= -50) {
        return 100U;
    }
    return (UINT32)((RssiDbm + 100) * 2);
}

UINT32 UkeWifiBssTrimToValidIeBoundary(const UINT8 *Body, UINT32 BodyLen)
{
    UINT32 limit;
    UINT32 off;

    if (Body == 0 || BodyLen < UKE_WIFI_BEACON_FIXED_LEN) {
        return 0U;
    }

    /* Always cap at the cached body size, even when the frame is short: the
     * WDI BeaconFrame/ProbeResponseFrame TLV is consumed as a raw 802.11 body
     * and every IE length must stay inside the forwarded bytes. */
    limit = (BodyLen > UKE_WIFI_BSS_MAX_BODY_BYTES) ? UKE_WIFI_BSS_MAX_BODY_BYTES : BodyLen;
    off = UKE_WIFI_BEACON_FIXED_LEN;
    while (off + 2U <= limit) {
        UINT32 ieTotal = 2U + (UINT32)Body[off + 1U];
        if (off + ieTotal > limit) {
            break; /* truncated/overlong IE tail: never forward it */
        }
        off += ieTotal;
    }
    return off;
}

int UkeWifiBssChannelBandValid(UINT32 Channel, UINT32 BandId)
{
    if (BandId == UKE_WIFI_BAND_ID_2400) {
        return (Channel >= 1U && Channel <= 14U) ? 1 : 0;
    }
    if (BandId == UKE_WIFI_BAND_ID_5000) {
        return (Channel >= 36U && Channel <= 177U) ? 1 : 0;
    }
    return 0;
}

int UkeWifiBssBssidIsUnicast(const UINT8 Bssid[6])
{
    UINT32 i;
    UINT32 orAll = 0U;

    if (Bssid == 0) {
        return 0;
    }
    for (i = 0U; i < 6U; ++i) {
        orAll |= Bssid[i];
    }
    if (orAll == 0U) {
        return 0; /* all-zero is not a valid BSSID */
    }
    if ((Bssid[0] & 1U) != 0U) {
        return 0; /* group bit set: multicast/broadcast */
    }
    return 1;
}

INT32 UkeWifiBssClampRssi(INT32 RssiDbm)
{
    /* WDI_SIGNAL_INFO.RSSI is a dBm value; keep it inside the Windows
     * convention of -127..0 so a bogus positive firmware value can never
     * become the "strongest" BSS entry. */
    if (RssiDbm > 0) {
        return 0;
    }
    if (RssiDbm < -127) {
        return -127;
    }
    return RssiDbm;
}

int UkeWifiFindIeInStream(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT8 TargetId,
    const UINT8 **OutIePtr,
    UINT32 *OutIeTotalLen
)
{
    UINT32 off = 0U;

    if (OutIePtr != 0) {
        *OutIePtr = 0;
    }
    if (OutIeTotalLen != 0) {
        *OutIeTotalLen = 0U;
    }
    if (IeStream == 0 || IeStreamLen < 2U) {
        return 0;
    }

    while (off + 2U <= IeStreamLen) {
        UINT8 id = IeStream[off];
        UINT8 len = IeStream[off + 1U];
        UINT32 total = 2U + (UINT32)len;
        if (off + total > IeStreamLen) {
            break;
        }
        if (id == TargetId) {
            if (OutIePtr != 0) {
                *OutIePtr = IeStream + off;
            }
            if (OutIeTotalLen != 0) {
                *OutIeTotalLen = total;
            }
            return 1;
        }
        off += total;
    }
    return 0;
}

int UkeWifiExtractPrimaryFreqFromIes(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT32 RxFreqMhz,
    UINT32 *OutPrimaryFreqMhz
)
{
    UINT32 rxCh = 0U;
    UINT32 rxBand = UKE_WIFI_BAND_ID_UNKNOWN;
    const UINT8 *iePtr = 0;
    UINT32 ieLen = 0U;

    if (OutPrimaryFreqMhz != 0) {
        *OutPrimaryFreqMhz = RxFreqMhz;
    }
    if (IeStream == 0 || IeStreamLen < 3U) {
        return 0;
    }

    if (RxFreqMhz != 0U) {
        (void)UkeWifiFreqToChannelAndBand(RxFreqMhz, &rxCh, &rxBand);
    }

    /* 1. DS Parameter Set IE (tag 3, len 1): authoritative for 2.4 GHz (ch 1..14) */
    if ((rxBand == UKE_WIFI_BAND_ID_2400 || rxBand == UKE_WIFI_BAND_ID_UNKNOWN) &&
        UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_DS_PARAMS, &iePtr, &ieLen) &&
        ieLen == 3U) {
        UINT32 dsChan = (UINT32)iePtr[2];
        UINT32 dsFreq = UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, dsChan);
        if (dsFreq != 0U) {
            if (OutPrimaryFreqMhz != 0) {
                *OutPrimaryFreqMhz = dsFreq;
            }
            return 1;
        }
    }

    /* 2. HT Operation IE (tag 61, len >= 1, byte 0 = primary channel): authoritative for 5 GHz & 2.4 GHz fallback */
    if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_HT_OPERATION, &iePtr, &ieLen) &&
        ieLen >= 3U) {
        UINT32 htChan = (UINT32)iePtr[2];
        UINT32 htFreq = 0U;
        if (rxBand == UKE_WIFI_BAND_ID_5000 ||
            (rxBand == UKE_WIFI_BAND_ID_UNKNOWN && htChan >= 36U && htChan <= 177U)) {
            htFreq = UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, htChan);
        } else if (rxBand == UKE_WIFI_BAND_ID_2400 ||
                   (rxBand == UKE_WIFI_BAND_ID_UNKNOWN && htChan >= 1U && htChan <= 14U)) {
            htFreq = UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, htChan);
        }
        if (htFreq != 0U) {
            if (OutPrimaryFreqMhz != 0) {
                *OutPrimaryFreqMhz = htFreq;
            }
            return 1;
        }
    }

    return 0;
}

UINT32 UkeWifiCsaChannelToFreq(UINT8 OpClass, UINT8 NewChannel, UINT32 CurrentFreqMhz)
{
    UINT32 ch = (UINT32)NewChannel;
    (void)CurrentFreqMhz;

    if (OpClass != 0U) {
        /* IEEE 802.11 Annex E Global Operating Classes */
        if (OpClass >= 81U && OpClass <= 84U) {
            return UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, ch);
        }
        if (OpClass >= 115U && OpClass <= 130U) {
            return UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, ch);
        }
        if (OpClass >= 131U && OpClass <= 137U) {
            return 0U; /* 6 GHz not advertised in driver band caps */
        }
    }

    if (ch >= 1U && ch <= 14U) {
        return UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_2400, ch);
    }
    if (ch >= 36U && ch <= 177U) {
        return UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, ch);
    }
    return 0U;
}

static void UkeWifiParseCsaWidthHint(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UKE_WIFI_CSA_INFO *IoCsa
)
{
    const UINT8 *iePtr = 0;
    UINT32 ieLen = 0U;
    const UINT8 *wbcs = 0;
    UINT32 wbcsLen = 0U;

    if (IeStream == 0 || IeStreamLen < 2U || IoCsa == 0 || IoCsa->NewFreqMhz == 0U) {
        return;
    }

    /* Check Secondary Channel Offset IE (tag 62, len 1): 1=above (+10 MHz), 3=below (-10 MHz) */
    if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_SECONDARY_CHAN_OFFSET, &iePtr, &ieLen) &&
        ieLen >= 3U) {
        UINT8 secOff = iePtr[2];
        if (secOff == 1U) {
            IoCsa->NewBwMhz = 40U;
            IoCsa->NewCenter1Mhz = IoCsa->NewFreqMhz + 10U;
        } else if (secOff == 3U && IoCsa->NewFreqMhz >= 2422U) {
            IoCsa->NewBwMhz = 40U;
            IoCsa->NewCenter1Mhz = IoCsa->NewFreqMhz - 10U;
        }
    }

    /* Check Wide Bandwidth Channel Switch IE (tag 194, len 3) directly or inside CS Wrapper IE (tag 196) */
    if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_WBCS, &iePtr, &ieLen) && ieLen >= 5U) {
        wbcs = iePtr + 2U;
        wbcsLen = ieLen - 2U;
    } else if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_CS_WRAPPER, &iePtr, &ieLen) && ieLen >= 7U) {
        const UINT8 *inner = 0;
        UINT32 innerLen = 0U;
        if (UkeWifiFindIeInStream(iePtr + 2U, ieLen - 2U, UKE_WIFI_IE_WBCS, &inner, &innerLen) && innerLen >= 5U) {
            wbcs = inner + 2U;
            wbcsLen = innerLen - 2U;
        }
    }

    if (wbcs != 0 && wbcsLen >= 3U && IoCsa->NewFreqMhz >= 4900U) {
        UINT8 width = wbcs[0];
        UINT8 seg0  = wbcs[1];
        UINT8 seg1  = wbcs[2];
        if (width >= 1U && seg0 >= 36U && seg0 <= 177U) {
            UINT32 seg0Freq = UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, (UINT32)seg0);
            UINT32 seg1Freq = (seg1 >= 36U && seg1 <= 177U)
                ? UkeWifiChannelToFreq(UKE_WIFI_BAND_ID_5000, (UINT32)seg1) : 0U;
            UINT32 c160 = 0U;
            if (IoCsa->NewFreqMhz >= 5180U && IoCsa->NewFreqMhz <= 5320U) { c160 = 5250U; }
            else if (IoCsa->NewFreqMhz >= 5500U && IoCsa->NewFreqMhz <= 5640U) { c160 = 5570U; }
            if (c160 != 0U && width <= 2U && (seg0Freq == c160 || seg1Freq == c160)) {
                IoCsa->NewBwMhz      = 160U;
                IoCsa->NewCenter1Mhz = 0U; /* resolved by WMI from target primary channel */
                IoCsa->NewCenter2Mhz = c160;
            } else if (seg0Freq != 0U) {
                IoCsa->NewBwMhz = 80U;
                IoCsa->NewCenter1Mhz = seg0Freq;
            }
        } else if (width == 0U && IoCsa->NewBwMhz == 0U) {
            IoCsa->NewBwMhz = 20U;
            IoCsa->NewCenter1Mhz = IoCsa->NewFreqMhz;
        }
    }
}

int UkeWifiParseCsaFromIeStream(
    const UINT8 *IeStream,
    UINT32 IeStreamLen,
    UINT32 CurrentFreqMhz,
    UKE_WIFI_CSA_INFO *OutCsa
)
{
    const UINT8 *iePtr = 0;
    UINT32 ieLen = 0U;

    if (OutCsa != 0) {
        UkeWifiZeroMem(OutCsa, (UINT32)sizeof(*OutCsa));
    }
    if (IeStream == 0 || OutCsa == 0 || IeStreamLen < 5U) {
        return 0;
    }

    /* Prefer Extended CSA IE (tag 60, len 4: [mode, op_class, new_chan, count]) if present */
    if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_ECSA, &iePtr, &ieLen) &&
        ieLen >= 6U) {
        UINT8 mode    = iePtr[2];
        UINT8 opClass = iePtr[3];
        UINT8 newCh   = iePtr[4];
        UINT8 count   = iePtr[5];
        UINT32 freq   = UkeWifiCsaChannelToFreq(opClass, newCh, CurrentFreqMhz);
        if (mode <= 1U && freq != 0U) {
            OutCsa->Valid          = 1U;
            OutCsa->IsExtended     = 1U;
            OutCsa->Mode           = mode;
            OutCsa->OperatingClass = opClass;
            OutCsa->NewChannel     = newCh;
            OutCsa->Count          = count;
            OutCsa->NewFreqMhz     = freq;
            UkeWifiParseCsaWidthHint(IeStream, IeStreamLen, OutCsa);
            return 1;
        }
    }

    /* Legacy 802.11h CSA IE (tag 37, len 3: [mode, new_chan, count]) */
    if (UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_CSA, &iePtr, &ieLen) &&
        ieLen >= 5U) {
        UINT8 mode  = iePtr[2];
        UINT8 newCh = iePtr[3];
        UINT8 count = iePtr[4];
        UINT32 freq = UkeWifiCsaChannelToFreq(0U, newCh, CurrentFreqMhz);
        if (mode <= 1U && freq != 0U) {
            OutCsa->Valid          = 1U;
            OutCsa->IsExtended     = 0U;
            OutCsa->Mode           = mode;
            OutCsa->OperatingClass = 0U;
            OutCsa->NewChannel     = newCh;
            OutCsa->Count          = count;
            OutCsa->NewFreqMhz     = freq;
            UkeWifiParseCsaWidthHint(IeStream, IeStreamLen, OutCsa);
            return 1;
        }
    }

    return 0;
}

int UkeWifiParseCsaFromMgmtFrame(
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 CurrentFreqMhz,
    UKE_WIFI_CSA_INFO *OutCsa
)
{
    UINT16 fc;
    UINT8 ftype;
    UINT8 subtype;

    if (OutCsa != 0) {
        UkeWifiZeroMem(OutCsa, (UINT32)sizeof(*OutCsa));
    }
    if (MgmtFrame == 0 || OutCsa == 0 || FrameLen < (UKE_WIFI_MGMT_HDR_LEN + 2U)) {
        return 0;
    }

    fc      = UkeWifiReadLe16(MgmtFrame);
    ftype   = (UINT8)((fc >> 2U) & 0x03U);
    subtype = (UINT8)((fc >> 4U) & 0x0FU);
    if (ftype != 0U) {
        return 0;
    }

    /* Beacon (8) or Probe Response (5) */
    if (subtype == 8U || subtype == 5U) {
        if (FrameLen <= (UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN)) {
            return 0;
        }
        return UkeWifiParseCsaFromIeStream(
            MgmtFrame + UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN,
            FrameLen - (UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN),
            CurrentFreqMhz,
            OutCsa
        );
    }

    /* Action (13) or Action No Ack (14) */
    if (subtype == 13U || subtype == 14U) {
        UINT8 category = MgmtFrame[UKE_WIFI_MGMT_HDR_LEN + 0U];
        UINT8 action   = MgmtFrame[UKE_WIFI_MGMT_HDR_LEN + 1U];
        UINT32 bodyOff = UKE_WIFI_MGMT_HDR_LEN + 2U;
        UINT32 bodyLen = FrameLen - bodyOff;

        /* Spectrum Management Action (Category 0, Action 4): contains CSA IE (tag 37) + optional IEs */
        if (category == 0U && action == 4U) {
            return UkeWifiParseCsaFromIeStream(MgmtFrame + bodyOff, bodyLen, CurrentFreqMhz, OutCsa);
        }

        /* Public Action Extended CSA (Category 4, Action 4): fixed 4 bytes [mode, op_class, new_chan, count] + optional IEs */
        if (category == 4U && action == 4U && bodyLen >= 4U) {
            if (MgmtFrame[bodyOff] <= 1U) {
                UINT8 mode    = MgmtFrame[bodyOff + 0U];
                UINT8 opClass = MgmtFrame[bodyOff + 1U];
                UINT8 newCh   = MgmtFrame[bodyOff + 2U];
                UINT8 count   = MgmtFrame[bodyOff + 3U];
                UINT32 freq   = UkeWifiCsaChannelToFreq(opClass, newCh, CurrentFreqMhz);
                if (freq != 0U) {
                    OutCsa->Valid          = 1U;
                    OutCsa->IsExtended     = 1U;
                    OutCsa->Mode           = mode;
                    OutCsa->OperatingClass = opClass;
                    OutCsa->NewChannel     = newCh;
                    OutCsa->Count          = count;
                    OutCsa->NewFreqMhz     = freq;
                    if (bodyLen > 4U) {
                        UkeWifiParseCsaWidthHint(MgmtFrame + bodyOff + 4U, bodyLen - 4U, OutCsa);
                    }
                    return 1;
                }
            } else if (MgmtFrame[bodyOff] == UKE_WIFI_IE_ECSA) {
                return UkeWifiParseCsaFromIeStream(MgmtFrame + bodyOff, bodyLen, CurrentFreqMhz, OutCsa);
            }
        }
    }

    return 0;
}

int UkeWifiEvalConnectedScanMiss(
    UINT32 ConnectedFreqMhz,
    UINT8 SeenInScan,
    UINT64 NowUs,
    UINT64 LastActivityUs,
    UINT32 *IoMissedScans,
    UINT32 *IoMissedScansMax
)
{
    UINT32 missed;
    UINT32 threshold;
    UINT64 idleUs;

    if (IoMissedScans == 0) {
        return 0;
    }

    if (SeenInScan != 0U) {
        *IoMissedScans = 0U;
        return 0;
    }

    missed = *IoMissedScans + 1U;
    *IoMissedScans = missed;
    if (IoMissedScansMax != 0 && missed > *IoMissedScansMax) {
        *IoMissedScansMax = missed;
    }

    idleUs = (NowUs >= LastActivityUs) ? (NowUs - LastActivityUs) : 0ULL;
    threshold = UkeWifiIsDfsFreqMhz(ConnectedFreqMhz)
        ? UKE_WIFI_CONN_MAX_MISSED_SCANS_DFS
        : UKE_WIFI_CONN_MAX_MISSED_SCANS_NON_DFS;

    if (missed >= threshold && idleUs >= UKE_WIFI_CONN_IDLE_LOSS_US) {
        return 1;
    }
    return 0;
}

static void UkeWifiWriteLe16(UINT8 *P, UINT16 Val)
{
    P[0] = (UINT8)(Val & 0xFFU);
    P[1] = (UINT8)((Val >> 8U) & 0xFFU);
}

static UINT8 UkeWifiWdiCipherToRsnSuite(UINT32 WdiCipher)
{
    switch (WdiCipher) {
    case UKE_WIFI_WDI_CIPHER_TKIP: return UKE_WIFI_RSN_CIPHER_TKIP;
    case UKE_WIFI_WDI_CIPHER_CCMP: return UKE_WIFI_RSN_CIPHER_CCMP;
    case UKE_WIFI_WDI_CIPHER_BIP:  return UKE_WIFI_RSN_CIPHER_BIP_CMAC_128;
    case UKE_WIFI_WDI_CIPHER_GCMP: return UKE_WIFI_RSN_CIPHER_GCMP_128;
    default:                       return UKE_WIFI_RSN_CIPHER_NONE;
    }
}

static UINT32 UkeWifiRsnSuiteToWdiCipher(UINT8 RsnCipher)
{
    switch (RsnCipher) {
    case UKE_WIFI_RSN_CIPHER_TKIP:         return UKE_WIFI_WDI_CIPHER_TKIP;
    case UKE_WIFI_RSN_CIPHER_CCMP:         return UKE_WIFI_WDI_CIPHER_CCMP;
    case UKE_WIFI_RSN_CIPHER_BIP_CMAC_128: return UKE_WIFI_WDI_CIPHER_BIP;
    case UKE_WIFI_RSN_CIPHER_GCMP_128:     return UKE_WIFI_WDI_CIPHER_GCMP;
    default:                               return UKE_WIFI_WDI_CIPHER_NONE;
    }
}

int UkeWifiParseRsnIe(
    const UINT8 *RsnIe,
    UINT32 RsnIeTotalLen,
    UKE_WIFI_RSN_INFO *OutInfo
)
{
    UINT32 ieEnd;
    UINT32 off;
    UINT16 ver;
    UINT16 pwCount;
    UINT16 akmCount;
    UINT16 pmkidCount;
    UINT16 i;

    if (OutInfo != 0) {
        UkeWifiZeroMem(OutInfo, (UINT32)sizeof(*OutInfo));
    }
    if (RsnIe == 0 || OutInfo == 0 || RsnIeTotalLen < 10U) {
        return 0;
    }
    if (RsnIe[0] != UKE_WIFI_IE_RSN) {
        return 0;
    }
    ieEnd = 2U + (UINT32)RsnIe[1];
    if (ieEnd > RsnIeTotalLen || ieEnd < 8U) {
        return 0;
    }

    ver = UkeWifiReadLe16(RsnIe + 2U);
    if (ver != 1U) {
        return 0;
    }

    if (RsnIe[4] == 0x00U && RsnIe[5] == 0x0FU && RsnIe[6] == 0xACU) {
        OutInfo->GroupDataCipher = RsnIe[7];
    }

    OutInfo->Valid = 1U;
    off = 8U;
    if (off + 2U > ieEnd) {
        return 1;
    }

    pwCount = UkeWifiReadLe16(RsnIe + off);
    off += 2U;
    for (i = 0U; i < pwCount && off + 4U <= ieEnd; ++i) {
        if (RsnIe[off] == 0x00U && RsnIe[off + 1U] == 0x0FU && RsnIe[off + 2U] == 0xACU) {
            UINT8 suite = RsnIe[off + 3U];
            if (suite == UKE_WIFI_RSN_CIPHER_TKIP) {
                OutInfo->PairwiseCipherMask |= UKE_WIFI_RSN_CIPHER_MASK_TKIP;
            } else if (suite == UKE_WIFI_RSN_CIPHER_CCMP) {
                OutInfo->PairwiseCipherMask |= UKE_WIFI_RSN_CIPHER_MASK_CCMP;
            } else if (suite == UKE_WIFI_RSN_CIPHER_GCMP_128) {
                OutInfo->PairwiseCipherMask |= UKE_WIFI_RSN_CIPHER_MASK_GCMP;
            }
        }
        off += 4U;
    }
    if (i < pwCount) {
        return 1;
    }

    if (off + 2U > ieEnd) {
        return 1;
    }
    akmCount = UkeWifiReadLe16(RsnIe + off);
    off += 2U;
    for (i = 0U; i < akmCount && off + 4U <= ieEnd; ++i) {
        if (RsnIe[off] == 0x00U && RsnIe[off + 1U] == 0x0FU && RsnIe[off + 2U] == 0xACU) {
            UINT8 akm = RsnIe[off + 3U];
            if (akm == UKE_WIFI_RSN_AKM_1X_SHA1) {
                OutInfo->AkmMask |= UKE_WIFI_RSN_AKM_MASK_1X_SHA1;
            } else if (akm == UKE_WIFI_RSN_AKM_PSK) {
                OutInfo->AkmMask |= UKE_WIFI_RSN_AKM_MASK_PSK;
            } else if (akm == UKE_WIFI_RSN_AKM_1X_SHA256) {
                OutInfo->AkmMask |= UKE_WIFI_RSN_AKM_MASK_1X_SHA256;
            } else if (akm == UKE_WIFI_RSN_AKM_PSK_SHA256) {
                OutInfo->AkmMask |= UKE_WIFI_RSN_AKM_MASK_PSK_SHA256;
            } else if (akm == UKE_WIFI_RSN_AKM_SAE) {
                OutInfo->AkmMask |= UKE_WIFI_RSN_AKM_MASK_SAE;
            }
        }
        off += 4U;
    }
    if (i < akmCount) {
        return 1;
    }

    if (off + 2U <= ieEnd) {
        OutInfo->RsnCaps = UkeWifiReadLe16(RsnIe + off);
        off += 2U;
    }

    if (off + 2U <= ieEnd) {
        UINT32 pmkidBytes;
        pmkidCount = UkeWifiReadLe16(RsnIe + off);
        off += 2U;
        if (pmkidCount <= 16U) {
            pmkidBytes = (UINT32)pmkidCount * 16U;
            if (off + pmkidBytes <= ieEnd) {
                off += pmkidBytes;
                if (off + 4U <= ieEnd &&
                    RsnIe[off] == 0x00U && RsnIe[off + 1U] == 0x0FU && RsnIe[off + 2U] == 0xACU) {
                    OutInfo->GroupMgmtCipher = RsnIe[off + 3U];
                }
            }
        }
    }

    if (OutInfo->GroupMgmtCipher == 0U && (OutInfo->RsnCaps & 0x0080U) != 0U) {
        OutInfo->GroupMgmtCipher = UKE_WIFI_RSN_CIPHER_BIP_CMAC_128;
    }
    return 1;
}

int UkeWifiParseRsnxeH2e(const UINT8 *IeStream, UINT32 IeStreamLen)
{
    const UINT8 *iePtr = 0;
    UINT32 ieLen = 0U;

    if (!UkeWifiFindIeInStream(IeStream, IeStreamLen, UKE_WIFI_IE_RSNXE, &iePtr, &ieLen)) {
        return 0;
    }
    if (ieLen < 3U) {
        return 0;
    }
    return ((iePtr[2] & UKE_WIFI_RSNXE_CAP_SAE_H2E) != 0U) ? 1 : 0;
}

int UkeWifiBuildRsnIe(
    const UKE_WIFI_RSN_BUILD_PARAMS *Params,
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
)
{
    UINT8 groupCipher;
    UINT8 pairwiseCipher;
    UINT8 akmType;
    UINT16 rsnCaps = 0U;
    UINT32 includeMgmt;
    UINT32 needTail;
    UINT32 totalLen;
    UINT32 pos = 0U;

    if (OutLen != 0) {
        *OutLen = 0U;
    }
    if (Params == 0 || OutBuf == 0) {
        return 0;
    }

    groupCipher    = (Params->GroupDataCipher != 0U) ? Params->GroupDataCipher : UKE_WIFI_RSN_CIPHER_CCMP;
    pairwiseCipher = (Params->PairwiseCipher != 0U)  ? Params->PairwiseCipher  : UKE_WIFI_RSN_CIPHER_CCMP;
    akmType        = (Params->AkmType != 0U)         ? Params->AkmType         : UKE_WIFI_RSN_AKM_PSK;

    if (Params->MfpCapable != 0U || Params->MfpRequired != 0U) {
        rsnCaps |= 0x0080U; /* MFPC */
    }
    if (Params->MfpRequired != 0U) {
        rsnCaps |= 0x0040U; /* MFPR */
    }

    includeMgmt = ((rsnCaps & 0x0080U) != 0U && Params->GroupMgmtCipher != 0U) ? 1U : 0U;
    needTail    = (Params->HasPmkid != 0U || includeMgmt != 0U) ? 1U : 0U;

    totalLen = 22U;
    if (needTail != 0U) {
        totalLen += 2U; /* PMKID count */
        if (Params->HasPmkid != 0U) {
            totalLen += 16U;
        }
        if (includeMgmt != 0U) {
            totalLen += 4U;
        }
    }

    if (totalLen > BufCap || totalLen > 257U) {
        return 0;
    }

    OutBuf[pos++] = UKE_WIFI_IE_RSN;
    OutBuf[pos++] = (UINT8)(totalLen - 2U);
    UkeWifiWriteLe16(OutBuf + pos, 1U); /* Version = 1 */
    pos += 2U;

    /* Group Data Cipher Suite */
    OutBuf[pos++] = 0x00U; OutBuf[pos++] = 0x0FU; OutBuf[pos++] = 0xACU; OutBuf[pos++] = groupCipher;

    /* Pairwise Cipher Suite Count = 1 + Suite */
    UkeWifiWriteLe16(OutBuf + pos, 1U);
    pos += 2U;
    OutBuf[pos++] = 0x00U; OutBuf[pos++] = 0x0FU; OutBuf[pos++] = 0xACU; OutBuf[pos++] = pairwiseCipher;

    /* AKM Suite Count = 1 + Suite */
    UkeWifiWriteLe16(OutBuf + pos, 1U);
    pos += 2U;
    OutBuf[pos++] = 0x00U; OutBuf[pos++] = 0x0FU; OutBuf[pos++] = 0xACU; OutBuf[pos++] = akmType;

    /* RSN Capabilities */
    UkeWifiWriteLe16(OutBuf + pos, rsnCaps);
    pos += 2U;

    if (needTail != 0U) {
        UkeWifiWriteLe16(OutBuf + pos, (Params->HasPmkid != 0U) ? 1U : 0U);
        pos += 2U;
        if (Params->HasPmkid != 0U) {
            UkeWifiCopyMem(OutBuf + pos, Params->Pmkid, 16U);
            pos += 16U;
        }
        if (includeMgmt != 0U) {
            OutBuf[pos++] = 0x00U; OutBuf[pos++] = 0x0FU; OutBuf[pos++] = 0xACU;
            OutBuf[pos++] = Params->GroupMgmtCipher;
        }
    }

    if (OutLen != 0) {
        *OutLen = pos;
    }
    return 1;
}

int UkeWifiBuildRsnxeH2eIe(
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
)
{
    if (OutLen != 0) {
        *OutLen = 0U;
    }
    if (OutBuf == 0 || BufCap < 3U) {
        return 0;
    }
    OutBuf[0] = UKE_WIFI_IE_RSNXE;
    OutBuf[1] = 1U;
    OutBuf[2] = UKE_WIFI_RSNXE_CAP_SAE_H2E;
    if (OutLen != 0) {
        *OutLen = 3U;
    }
    return 1;
}

int UkeWifiBuildWpa2CcmpRsnIe(
    UINT8 MfpCapable,
    UINT8 *OutBuf,
    UINT32 BufCap,
    UINT32 *OutLen
)
{
    UKE_WIFI_RSN_BUILD_PARAMS p;
    UkeWifiZeroMem(&p, (UINT32)sizeof(p));
    p.GroupDataCipher = UKE_WIFI_RSN_CIPHER_CCMP;
    p.PairwiseCipher  = UKE_WIFI_RSN_CIPHER_CCMP;
    p.AkmType         = UKE_WIFI_RSN_AKM_PSK;
    p.MfpCapable      = (MfpCapable != 0U) ? 1U : 0U;
    return UkeWifiBuildRsnIe(&p, OutBuf, BufCap, OutLen);
}

UINT32 UkeWifiParseRsnSecFlags(const UINT8 *RsnIe, UINT32 RsnIeTotalLen)
{
    UKE_WIFI_RSN_INFO info;
    UINT32 flags = 0U;

    if (!UkeWifiParseRsnIe(RsnIe, RsnIeTotalLen, &info) || info.Valid == 0U) {
        return 0U;
    }

    if ((info.PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_CCMP) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_CCMP;
    }
    if ((info.PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_GCMP) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_GCMP;
    }
    if ((info.PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_TKIP) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_TKIP;
    }
    if ((info.AkmMask & (UKE_WIFI_RSN_AKM_MASK_PSK | UKE_WIFI_RSN_AKM_MASK_PSK_SHA256)) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_PSK;
    }
    if ((info.AkmMask & UKE_WIFI_RSN_AKM_MASK_PSK_SHA256) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_PSK_SHA256;
    }
    if ((info.AkmMask & UKE_WIFI_RSN_AKM_MASK_SAE) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_SAE;
    }
    if ((info.AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA1) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_1X;
    }
    if ((info.AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_1X_SHA256;
    }
    if ((info.RsnCaps & 0x0080U) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_MFP_CAP;
    }
    if ((info.RsnCaps & 0x0040U) != 0U) {
        flags |= UKE_WIFI_BSS_SEC_RSN_MFP_REQ;
    }

    return flags;
}

static int UkeWifiAuthMatchesApRsn(UINT32 WdiAuth, const UKE_WIFI_RSN_INFO *ApRsn)
{
    if (ApRsn == 0 || ApRsn->Valid == 0U) {
        return (WdiAuth == UKE_WIFI_WDI_AUTH_OPEN) ? 1 : 0;
    }
    switch (WdiAuth) {
    case UKE_WIFI_WDI_AUTH_WPA3_SAE:
        return ((ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_SAE) != 0U) ? 1 : 0;
    case UKE_WIFI_WDI_AUTH_WPA3_ENT:
    case UKE_WIFI_WDI_AUTH_RSNA:
        return ((ApRsn->AkmMask & (UKE_WIFI_RSN_AKM_MASK_1X_SHA1 | UKE_WIFI_RSN_AKM_MASK_1X_SHA256)) != 0U) ? 1 : 0;
    case UKE_WIFI_WDI_AUTH_RSNA_PSK:
        return ((ApRsn->AkmMask & (UKE_WIFI_RSN_AKM_MASK_PSK | UKE_WIFI_RSN_AKM_MASK_PSK_SHA256)) != 0U) ? 1 : 0;
    default:
        return 0;
    }
}

int UkeWifiSelectSecurityPlan(
    const UINT32 *AuthAlgos,
    UINT32 AuthCount,
    const UINT32 *UnicastAlgos,
    UINT32 UnicastCount,
    const UINT32 *MulticastAlgos,
    UINT32 MulticastCount,
    UINT8 OsMfpEnabled,
    const UKE_WIFI_RSN_INFO *ApRsn,
    UKE_WIFI_SECURITY_PLAN *OutPlan
)
{
    UINT32 i;
    UINT32 selAuth = UKE_WIFI_WDI_AUTH_OPEN;
    UINT32 selUni  = UKE_WIFI_WDI_CIPHER_NONE;
    UINT32 selMulti = UKE_WIFI_WDI_CIPHER_NONE;
    int matchedAuth = 0;
    int hasApRsn = (ApRsn != 0 && ApRsn->Valid != 0U) ? 1 : 0;
    int apMfpc = (hasApRsn && ((ApRsn->RsnCaps & 0x0080U) != 0U)) ? 1 : 0;
    int apMfpr = (hasApRsn && ((ApRsn->RsnCaps & 0x0040U) != 0U)) ? 1 : 0;

    if (OutPlan == 0) {
        return 0;
    }
    UkeWifiZeroMem(OutPlan, (UINT32)sizeof(*OutPlan));

    /* 1. Pick first OS-requested auth algorithm that intersects AP's RSN IE */
    if (AuthAlgos != 0 && AuthCount > 0U) {
        if (hasApRsn) {
            for (i = 0U; i < AuthCount; ++i) {
                if (UkeWifiAuthMatchesApRsn(AuthAlgos[i], ApRsn)) {
                    selAuth = AuthAlgos[i];
                    matchedAuth = 1;
                    break;
                }
            }
        }
        if (!matchedAuth) {
            for (i = 0U; i < AuthCount; ++i) {
                UINT32 a = AuthAlgos[i];
                if (a == UKE_WIFI_WDI_AUTH_WPA3_SAE ||
                    a == UKE_WIFI_WDI_AUTH_WPA3_ENT ||
                    a == UKE_WIFI_WDI_AUTH_RSNA ||
                    a == UKE_WIFI_WDI_AUTH_RSNA_PSK ||
                    a == UKE_WIFI_WDI_AUTH_WPA_PSK) {
                    selAuth = a;
                    matchedAuth = 1;
                    break;
                }
                selAuth = a;
            }
        }
    }

    OutPlan->WdiAuth = selAuth;
    if (selAuth == UKE_WIFI_WDI_AUTH_OPEN) {
        OutPlan->WdiUnicastCipher   = UKE_WIFI_WDI_CIPHER_NONE;
        OutPlan->WdiMulticastCipher = UKE_WIFI_WDI_CIPHER_NONE;
        OutPlan->WdiMgmtCipher      = UKE_WIFI_WDI_CIPHER_NONE;
        OutPlan->IsProtected        = 0U;
        return 1;
    }

    OutPlan->IsProtected = 1U;

    /* 2. Select pairwise cipher intersecting OS UnicastAlgos and AP PairwiseCipherMask */
    if (UnicastAlgos != 0 && UnicastCount > 0U) {
        for (i = 0U; i < UnicastCount; ++i) {
            UINT32 c = UnicastAlgos[i];
            if (c == UKE_WIFI_WDI_CIPHER_CCMP &&
                (!hasApRsn || (ApRsn->PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_CCMP) != 0U)) {
                selUni = c;
                break;
            }
            if (c == UKE_WIFI_WDI_CIPHER_GCMP &&
                (!hasApRsn || (ApRsn->PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_GCMP) != 0U)) {
                selUni = c;
                break;
            }
        }
        if (selUni == UKE_WIFI_WDI_CIPHER_NONE) {
            for (i = 0U; i < UnicastCount; ++i) {
                UINT32 c = UnicastAlgos[i];
                if (c == UKE_WIFI_WDI_CIPHER_CCMP || c == UKE_WIFI_WDI_CIPHER_GCMP || c == UKE_WIFI_WDI_CIPHER_TKIP) {
                    selUni = c;
                    break;
                }
            }
        }
    }
    if (selUni == UKE_WIFI_WDI_CIPHER_NONE) {
        if (hasApRsn && (ApRsn->PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_GCMP) != 0U &&
            (ApRsn->PairwiseCipherMask & UKE_WIFI_RSN_CIPHER_MASK_CCMP) == 0U) {
            selUni = UKE_WIFI_WDI_CIPHER_GCMP;
        } else {
            selUni = UKE_WIFI_WDI_CIPHER_CCMP;
        }
    }

    /* 3. Group Data Cipher MUST match AP's Group Data Cipher when AP RSN IE is known */
    if (hasApRsn && ApRsn->GroupDataCipher != 0U) {
        UINT32 apGroupWdi = UkeWifiRsnSuiteToWdiCipher(ApRsn->GroupDataCipher);
        if (apGroupWdi != UKE_WIFI_WDI_CIPHER_NONE) {
            selMulti = apGroupWdi;
        }
    }
    if (selMulti == UKE_WIFI_WDI_CIPHER_NONE && MulticastAlgos != 0 && MulticastCount > 0U) {
        for (i = 0U; i < MulticastCount; ++i) {
            UINT32 c = MulticastAlgos[i];
            if (c == UKE_WIFI_WDI_CIPHER_CCMP || c == UKE_WIFI_WDI_CIPHER_GCMP || c == UKE_WIFI_WDI_CIPHER_TKIP) {
                selMulti = c;
                break;
            }
        }
    }
    if (selMulti == UKE_WIFI_WDI_CIPHER_NONE) {
        selMulti = selUni;
    }

    OutPlan->WdiUnicastCipher   = selUni;
    OutPlan->WdiMulticastCipher = selMulti;
    OutPlan->PairwiseCipher     = UkeWifiWdiCipherToRsnSuite(selUni);
    OutPlan->GroupDataCipher    = UkeWifiWdiCipherToRsnSuite(selMulti);

    /* 4. AKM Suite + PMF (802.11w) negotiation */
    if (selAuth == UKE_WIFI_WDI_AUTH_WPA3_SAE) {
        OutPlan->UseSae        = 1U;
        OutPlan->AkmType       = UKE_WIFI_RSN_AKM_SAE;
        OutPlan->MfpCapable    = 1U;
        OutPlan->MfpRequired   = 1U;
        OutPlan->WdiMgmtCipher = UKE_WIFI_WDI_CIPHER_BIP;
    } else if (selAuth == UKE_WIFI_WDI_AUTH_WPA3_ENT) {
        OutPlan->MfpCapable    = 1U;
        OutPlan->MfpRequired   = 1U;
        OutPlan->WdiMgmtCipher = UKE_WIFI_WDI_CIPHER_BIP;
        if (hasApRsn && (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U) {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA256;
        } else if (hasApRsn && (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA1) != 0U) {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA1;
        } else {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA256;
        }
    } else if (selAuth == UKE_WIFI_WDI_AUTH_RSNA) {
        int mfp = hasApRsn ? (apMfpc && (OsMfpEnabled != 0U || apMfpr)) : (OsMfpEnabled != 0U);
        if (hasApRsn && (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U &&
            (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA1) == 0U) {
            /* AP exclusively requires 802.1X SHA-256 (PMF mandatory) */
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA256;
            mfp = 1;
        } else if (mfp && hasApRsn && (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_1X_SHA256) != 0U) {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA256;
        } else {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_1X_SHA1;
        }
        OutPlan->MfpCapable    = mfp ? 1U : 0U;
        OutPlan->MfpRequired   = (mfp && apMfpr) ? 1U : 0U;
        OutPlan->WdiMgmtCipher = mfp ? UKE_WIFI_WDI_CIPHER_BIP : UKE_WIFI_WDI_CIPHER_NONE;
    } else {
        /* WPA2-PSK / WPA-PSK */
        int mfp = hasApRsn ? (apMfpc && (OsMfpEnabled != 0U || apMfpr)) : (OsMfpEnabled != 0U);
        if (hasApRsn && (ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_PSK_SHA256) != 0U &&
            ((ApRsn->AkmMask & UKE_WIFI_RSN_AKM_MASK_PSK) == 0U || (mfp && apMfpr))) {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_PSK_SHA256;
            mfp = 1;
        } else {
            OutPlan->AkmType = UKE_WIFI_RSN_AKM_PSK;
        }
        OutPlan->MfpCapable    = mfp ? 1U : 0U;
        OutPlan->MfpRequired   = (mfp && apMfpr) ? 1U : 0U;
        OutPlan->WdiMgmtCipher = mfp ? UKE_WIFI_WDI_CIPHER_BIP : UKE_WIFI_WDI_CIPHER_NONE;
    }

    return 1;
}

void UkeWifiBssCacheReset(UKE_WIFI_BSS_CACHE *Cache)
{
    if (Cache == 0) {
        return;
    }
    UkeWifiZeroMem(Cache, (UINT32)sizeof(*Cache));
}

UINT32 UkeWifiBssCacheBeginFullScan(UKE_WIFI_BSS_CACHE *Cache)
{
    if (Cache == 0) {
        return 0U;
    }
    Cache->ScanGen++;
    if (Cache->ScanGen == 0U) {
        Cache->ScanGen = 1U;
    }
    return Cache->ScanGen;
}

int UkeWifiBssCacheUpsertEx(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    UINT64 NowUs,
    UINT64 HostTime100ns
)
{
    UINT16 fc;
    UINT8 frameType;
    UINT8 subtype;
    const UINT8 *bssid;
    const UINT8 *body;
    UINT32 bodyLen;
    UINT32 ch = 0U;
    UINT32 band = UKE_WIFI_BAND_ID_UNKNOWN;
    UINT32 primaryFreq = 0U;
    UINT32 effectiveFreq = FreqMhz;
    int isOffChannelLeak = 0;
    int isExistingEntry = 0;
    UINT32 idx = UKE_WIFI_BSS_MAX_ENTRIES;
    UINT32 i;
    UKE_WIFI_BSS_ENTRY *entry;
    const UINT8 *iePtr = 0;
    UINT32 ieLen = 0U;
    UINT16 capInfo;

    if (Cache == 0 || MgmtFrame == 0 || FrameLen < (UKE_WIFI_MGMT_HDR_LEN + UKE_WIFI_BEACON_FIXED_LEN)) {
        return 0;
    }

    fc = UkeWifiReadLe16(MgmtFrame);
    frameType = (UINT8)((fc >> 2U) & 0x03U);
    subtype = (UINT8)((fc >> 4U) & 0x0FU);
    if (frameType != 0U || (subtype != 8U && subtype != 5U)) {
        return 0;
    }

    bssid = MgmtFrame + 16U;
    if (!UkeWifiBssBssidIsUnicast(bssid)) {
        return 0;
    }
    body = MgmtFrame + UKE_WIFI_MGMT_HDR_LEN;
    /* Always clamp to a validated 802.11 IE boundary (not only when the body
     * is larger than the cache array): a truncated/overlong tail copied into
     * WDI_TLV_BEACON_FRAME/WDI_TLV_PROBE_RESPONSE_FRAME would be walked by
     * the OS using attacker/firmware-controlled IE length bytes. */
    bodyLen = UkeWifiBssTrimToValidIeBoundary(body, FrameLen - UKE_WIFI_MGMT_HDR_LEN);
    if (bodyLen < UKE_WIFI_BEACON_FIXED_LEN) {
        return 0;
    }

    /* Resolve true AP primary channel from DS Parameter Set (IE 3) / HT Operation (IE 61)
     * so adjacent-channel leakage (e.g. ch 64 RX of a ch 52 HE80 AP) NEVER overwrites
     * the AP's true primary channel or clobbers its on-channel RSSI! */
    if (bodyLen > UKE_WIFI_BEACON_FIXED_LEN) {
        const UINT8 *ies = body + UKE_WIFI_BEACON_FIXED_LEN;
        UINT32 iesLen = bodyLen - UKE_WIFI_BEACON_FIXED_LEN;
        if (UkeWifiExtractPrimaryFreqFromIes(ies, iesLen, FreqMhz, &primaryFreq) && primaryFreq != 0U) {
            if (FreqMhz != 0U && primaryFreq != FreqMhz) {
                isOffChannelLeak = 1;
            }
            effectiveFreq = primaryFreq;
        }
    }

    if (!UkeWifiFreqToChannelAndBand(effectiveFreq, &ch, &band)) {
        return 0;
    }

    for (i = 0U; i < Cache->Count && i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
        if (Cache->Entries[i].Valid != 0U && UkeWifiEqMem(Cache->Entries[i].Bssid, bssid, 6U)) {
            idx = i;
            isExistingEntry = 1;
            break;
        }
    }

    if (idx == UKE_WIFI_BSS_MAX_ENTRIES) {
        if (Cache->Count < UKE_WIFI_BSS_MAX_ENTRIES) {
            idx = Cache->Count++;
        } else {
            /* Evict the oldest unseen entry first; break ties by weakest RSSI
             * so a departed strong-RSSI AP never pins out live nearby APs. */
            UINT32 evict = 0U;
            for (i = 1U; i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
                if (Cache->Entries[i].LastSeenUs < Cache->Entries[evict].LastSeenUs ||
                    (Cache->Entries[i].LastSeenUs == Cache->Entries[evict].LastSeenUs &&
                     Cache->Entries[i].RssiDbm < Cache->Entries[evict].RssiDbm)) {
                    evict = i;
                }
            }
            idx = evict;
        }
        UkeWifiZeroMem(&Cache->Entries[idx], (UINT32)sizeof(Cache->Entries[idx]));
        Cache->Entries[idx].Valid = 1U;
        UkeWifiCopyMem(Cache->Entries[idx].Bssid, bssid, 6U);
    }

    entry = &Cache->Entries[idx];
    entry->FreqMhz = effectiveFreq;
    entry->Channel = ch;
    entry->BandId  = band;
    /* Reject off-channel leakage RSSI overwrite when an existing on-channel entry already exists */
    if (!isExistingEntry || !isOffChannelLeak) {
        entry->RssiDbm     = UkeWifiBssClampRssi(RssiDbm);
        entry->LinkQuality = UkeWifiRssiToLinkQuality(entry->RssiDbm);
    }
    entry->LastSeenUs       = NowUs;
    entry->LastSeenHostTime = HostTime100ns;
    entry->LastScanGen      = Cache->ScanGen;
    entry->MissedScans      = 0U;

    if (subtype == 8U) {
        UkeWifiCopyMem(entry->BeaconBody, body, bodyLen);
        entry->BeaconBodyLen = (UINT16)bodyLen;
    } else {
        UkeWifiCopyMem(entry->ProbeRespBody, body, bodyLen);
        entry->ProbeRespBodyLen = (UINT16)bodyLen;
    }

    capInfo = UkeWifiReadLe16(body + 10U);
    if ((capInfo & 0x0010U) != 0U) {
        entry->SecFlags |= UKE_WIFI_BSS_SEC_PRIVACY;
    }

    if (bodyLen > UKE_WIFI_BEACON_FIXED_LEN) {
        const UINT8 *ies = body + UKE_WIFI_BEACON_FIXED_LEN;
        UINT32 iesLen = bodyLen - UKE_WIFI_BEACON_FIXED_LEN;
        if (UkeWifiFindIeInStream(ies, iesLen, UKE_WIFI_IE_SSID, &iePtr, &ieLen)) {
            UINT32 slen = ieLen - 2U;
            if (slen > 0U && slen <= UKE_WIFI_BSS_MAX_SSID_LEN) {
                UkeWifiCopyMem(entry->Ssid, iePtr + 2U, slen);
                entry->SsidLen = (UINT8)slen;
            }
        }
        if (UkeWifiFindIeInStream(ies, iesLen, UKE_WIFI_IE_RSN, &iePtr, &ieLen)) {
            entry->SecFlags |= UkeWifiParseRsnSecFlags(iePtr, ieLen);
        }
        if (UkeWifiParseRsnxeH2e(ies, iesLen)) {
            entry->SecFlags |= UKE_WIFI_BSS_SEC_RSNXE_H2E;
        }
    }

    return 1;
}

int UkeWifiBssCacheUpsertFromMgmtRx(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *MgmtFrame,
    UINT32 FrameLen,
    UINT32 FreqMhz,
    INT32 RssiDbm,
    UINT64 NowUs
)
{
    return UkeWifiBssCacheUpsertEx(
        Cache, MgmtFrame, FrameLen, FreqMhz, RssiDbm, NowUs, NowUs * 10ULL
    );
}

UINT32 UkeWifiBssCachePruneStale(
    UKE_WIFI_BSS_CACHE *Cache,
    UINT64 NowUs,
    UINT64 TtlUs,
    UINT32 IsFullScan,
    UINT32 MaxMissedScans,
    const UINT8 *ProtectedBssid
)
{
    UINT32 i;
    UINT32 writeIdx = 0U;
    UINT32 evicted = 0U;
    UINT32 count;

    if (Cache == 0) {
        return 0U;
    }

    count = (Cache->Count > UKE_WIFI_BSS_MAX_ENTRIES) ? UKE_WIFI_BSS_MAX_ENTRIES : Cache->Count;
    for (i = 0U; i < count; ++i) {
        UKE_WIFI_BSS_ENTRY *e = &Cache->Entries[i];
        int isProtected = 0;
        int expired = 0;

        if (e->Valid == 0U) {
            evicted++;
            continue;
        }

        if (ProtectedBssid != 0 && UkeWifiEqMem(e->Bssid, ProtectedBssid, 6U)) {
            isProtected = 1;
        }

        if (!isProtected) {
            if (TtlUs > 0ULL && NowUs >= e->LastSeenUs && (NowUs - e->LastSeenUs) > TtlUs) {
                expired = 1;
            }
            if (!expired && IsFullScan != 0U && e->LastScanGen != Cache->ScanGen) {
                if (e->MissedScans < 255U) {
                    e->MissedScans++;
                }
                if (MaxMissedScans > 0U && (UINT32)e->MissedScans >= MaxMissedScans) {
                    expired = 1;
                }
            }
        }

        if (expired) {
            evicted++;
            continue;
        }

        if (writeIdx != i) {
            Cache->Entries[writeIdx] = *e;
        }
        writeIdx++;
    }

    for (i = writeIdx; i < count; ++i) {
        UkeWifiZeroMem(&Cache->Entries[i], (UINT32)sizeof(Cache->Entries[i]));
    }
    Cache->Count = writeIdx;
    return evicted;
}

int UkeWifiBssCacheUpdateChannel(
    UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 Bssid[6],
    UINT32 NewFreqMhz,
    UINT64 NowUs,
    UINT64 HostTime100ns
)
{
    UINT32 ch = 0U;
    UINT32 band = UKE_WIFI_BAND_ID_UNKNOWN;
    UINT32 i;

    if (Cache == 0 || Bssid == 0 || !UkeWifiFreqToChannelAndBand(NewFreqMhz, &ch, &band)) {
        return 0;
    }

    for (i = 0U; i < Cache->Count && i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
        UKE_WIFI_BSS_ENTRY *e = &Cache->Entries[i];
        if (e->Valid != 0U && UkeWifiEqMem(e->Bssid, Bssid, 6U)) {
            e->FreqMhz          = NewFreqMhz;
            e->Channel          = ch;
            e->BandId           = band;
            e->LastSeenUs       = NowUs;
            e->LastSeenHostTime = HostTime100ns;
            e->LastScanGen      = Cache->ScanGen;
            e->MissedScans      = 0U;
            return 1;
        }
    }
    return 0;
}

static int UkeWifiIsBroadcastMac(const UINT8 Mac[6])
{
    UINT32 i;
    for (i = 0U; i < 6U; ++i) {
        if (Mac[i] != 0xFFU) {
            return 0;
        }
    }
    return 1;
}

static int UkeWifiIsZeroMac(const UINT8 Mac[6])
{
    UINT32 i;
    for (i = 0U; i < 6U; ++i) {
        if (Mac[i] != 0x00U) {
            return 0;
        }
    }
    return 1;
}

const UKE_WIFI_BSS_ENTRY *UkeWifiBssCacheFindBest(
    const UKE_WIFI_BSS_CACHE *Cache,
    const UINT8 *Ssid,
    UINT32 SsidLen,
    const UINT8 (*AllowedBssids)[6],
    UINT32 AllowedCount
)
{
    const UKE_WIFI_BSS_ENTRY *best = 0;
    UINT32 i;
    UINT32 j;
    int hasSpecificAllowed = 0;

    if (Cache == 0) {
        return 0;
    }

    if (AllowedBssids != 0 && AllowedCount > 0U) {
        for (j = 0U; j < AllowedCount; ++j) {
            if (!UkeWifiIsBroadcastMac(AllowedBssids[j]) && !UkeWifiIsZeroMac(AllowedBssids[j])) {
                hasSpecificAllowed = 1;
                break;
            }
        }
    }

    for (i = 0U; i < Cache->Count && i < UKE_WIFI_BSS_MAX_ENTRIES; ++i) {
        const UKE_WIFI_BSS_ENTRY *e = &Cache->Entries[i];
        if (e->Valid == 0U) {
            continue;
        }
        if (Ssid != 0 && SsidLen > 0U) {
            if ((UINT32)e->SsidLen != SsidLen || !UkeWifiEqMem(e->Ssid, Ssid, SsidLen)) {
                continue;
            }
        }
        if (hasSpecificAllowed) {
            int allowed = 0;
            for (j = 0U; j < AllowedCount; ++j) {
                if (UkeWifiEqMem(e->Bssid, AllowedBssids[j], 6U)) {
                    allowed = 1;
                    break;
                }
            }
            if (!allowed) {
                continue;
            }
        }
        {
            /* Prefer 5 GHz over 2.4 GHz on dual-band APs when 5 GHz signal is strong (>= -72 dBm) */
            INT32 eScore = e->RssiDbm + ((e->BandId == UKE_WIFI_BAND_ID_5000 && e->RssiDbm >= -72) ? 15 : 0);
            INT32 bestScore = (best != 0)
                ? (best->RssiDbm + ((best->BandId == UKE_WIFI_BAND_ID_5000 && best->RssiDbm >= -72) ? 15 : 0))
                : -9999;
            if (best == 0 || eScore > bestScore) {
                best = e;
            }
        }
    }
    return best;
}

void UkeWifiRxRingReset(UKE_WIFI_RX_RING *Ring)
{
    if (Ring == 0) {
        return;
    }
    Ring->Head = 0U;
    Ring->Tail = 0U;
    Ring->PushCount = 0U;
    Ring->PopCount = 0U;
    Ring->DropCount = 0U;
}

UINT32 UkeWifiRxRingCount(const UKE_WIFI_RX_RING *Ring)
{
    if (Ring == 0) {
        return 0U;
    }
    return (Ring->Tail - Ring->Head) & UKE_WIFI_RX_RING_MASK;
}

int UkeWifiRxRingPush(UKE_WIFI_RX_RING *Ring, const UINT8 *EthFrame, UINT32 FrameLen)
{
    UINT32 nextTail;

    if (Ring == 0 || EthFrame == 0 || FrameLen < 14U || FrameLen > UKE_WIFI_RX_MAX_FRAME_BYTES) {
        return 0;
    }
    nextTail = (Ring->Tail + 1U) & UKE_WIFI_RX_RING_MASK;
    if (nextTail == Ring->Head) {
        Ring->DropCount++;
        return 0;
    }
    UkeWifiCopyMem(Ring->Slots[Ring->Tail].Frame, EthFrame, FrameLen);
    Ring->Slots[Ring->Tail].FrameLen = (UINT16)FrameLen;
    Ring->Slots[Ring->Tail].Reserved = 0U;
    Ring->Tail = nextTail;
    Ring->PushCount++;
    return 1;
}

int UkeWifiRxRingPop(UKE_WIFI_RX_RING *Ring, UINT8 *OutBuf, UINT32 BufCap, UINT32 *OutLen)
{
    UINT32 flen;

    if (OutLen != 0) {
        *OutLen = 0U;
    }
    if (Ring == 0 || OutBuf == 0) {
        return 0;
    }
    if (Ring->Head == Ring->Tail) {
        return 0;
    }
    flen = (UINT32)Ring->Slots[Ring->Head].FrameLen;
    if (flen > BufCap) {
        Ring->Head = (Ring->Head + 1U) & UKE_WIFI_RX_RING_MASK;
        Ring->DropCount++;
        return 0;
    }
    UkeWifiCopyMem(OutBuf, Ring->Slots[Ring->Head].Frame, flen);
    Ring->Head = (Ring->Head + 1U) & UKE_WIFI_RX_RING_MASK;
    Ring->PopCount++;
    if (OutLen != 0) {
        *OutLen = flen;
    }
    return 1;
}

int UkeWifiEthTo80211Data(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    const UINT8 Bssid[6],
    UINT16 SeqNum,
    UINT8 *Out80211,
    UINT32 OutCap,
    UINT32 *OutLen
)
{
    UINT32 payloadLen;
    UINT32 totalLen;
    UINT16 ethType;
    UINT16 seqCtrl;

    if (OutLen != 0) {
        *OutLen = 0U;
    }
    if (EthFrame == 0 || Bssid == 0 || Out80211 == 0 || EthLen < 14U) {
        return 0;
    }

    payloadLen = EthLen - 14U;
    totalLen = 24U + 8U + payloadLen; /* 24B 802.11 Data hdr + 8B LLC/SNAP + payload */
    if (totalLen > OutCap) {
        return 0;
    }

    ethType = UkeWifiReadBe16(EthFrame + 12U);
    seqCtrl = (UINT16)((SeqNum & 0x0FFFU) << 4U);

    /* 802.11 MAC Header: Data (Type=2, Subtype=0), FromDS=1, ToDS=0, Protected=0 */
    Out80211[0]  = 0x08U;
    Out80211[1]  = 0x02U;
    Out80211[2]  = 0x00U; /* Duration */
    Out80211[3]  = 0x00U;
    UkeWifiCopyMem(Out80211 + 4U,  EthFrame + 0U, 6U); /* Addr1 = DA */
    UkeWifiCopyMem(Out80211 + 10U, Bssid,         6U); /* Addr2 = BSSID (verified by nwifi ExtSTAReceiveDataPacket) */
    UkeWifiCopyMem(Out80211 + 16U, EthFrame + 6U, 6U); /* Addr3 = SA */
    Out80211[22] = (UINT8)(seqCtrl & 0xFFU);
    Out80211[23] = (UINT8)((seqCtrl >> 8U) & 0xFFU);

    /* 8-byte LLC/SNAP header (RFC 1042 OUI 00:00:00, or 802.1H Bridge Tunnel 00:00:F8 for 0x80F3/0x8137) */
    Out80211[24] = 0xAAU;
    Out80211[25] = 0xAAU;
    Out80211[26] = 0x03U;
    Out80211[27] = 0x00U;
    Out80211[28] = 0x00U;
    Out80211[29] = (ethType == 0x80F3U || ethType == 0x8137U) ? 0xF8U : 0x00U;
    Out80211[30] = EthFrame[12];
    Out80211[31] = EthFrame[13];

    if (payloadLen > 0U) {
        UkeWifiCopyMem(Out80211 + 32U, EthFrame + 14U, payloadLen);
    }

    if (OutLen != 0) {
        *OutLen = totalLen;
    }
    return 1;
}

int UkeWifi80211DataToEth(
    const UINT8 *Frame80211,
    UINT32 FrameLen,
    UINT8 *OutEth,
    UINT32 OutCap,
    UINT32 *OutLen
)
{
    UINT8 fc0;
    UINT8 fc1;
    UINT8 version;
    UINT8 frameType;
    UINT8 subtype;
    UINT8 ds;
    UINT32 hdrLen = 24U;
    const UINT8 *da;
    const UINT8 *sa;
    const UINT8 *llc;
    UINT32 payloadLen;
    UINT32 ethLen;

    if (OutLen != 0) {
        *OutLen = 0U;
    }
    if (Frame80211 == 0 || OutEth == 0 || FrameLen < 32U) {
        return 0;
    }

    fc0 = Frame80211[0];
    fc1 = Frame80211[1];
    version   = (UINT8)(fc0 & 0x03U);
    frameType = (UINT8)((fc0 >> 2U) & 0x03U);
    subtype   = (UINT8)((fc0 >> 4U) & 0x0FU);
    ds        = (UINT8)(fc1 & 0x03U);

    /* Require valid 802.11 Data frame (Version=0, Type=2) and non-Null subtype (bit 2 == 0) */
    if (version != 0U || frameType != 2U || (subtype & 0x04U) != 0U) {
        return 0;
    }

    if (ds == 0x03U) {
        hdrLen += 6U; /* 4-address WDS header */
    }
    if ((subtype & 0x08U) != 0U) {
        hdrLen += 2U; /* QoS Control */
    }
    if ((fc1 & 0x80U) != 0U) {
        hdrLen += 4U; /* Order / HT Control */
    }

    if (hdrLen + 8U > FrameLen) {
        return 0;
    }

    llc = Frame80211 + hdrLen;
    if (llc[0] != 0xAAU || llc[1] != 0xAAU || llc[2] != 0x03U) {
        return 0;
    }

    if (ds == 0x01U) {
        /* ToDS=1, FromDS=0 (standard STA TX): Addr1=BSSID, Addr2=SA, Addr3=DA */
        da = Frame80211 + 16U;
        sa = Frame80211 + 10U;
    } else if (ds == 0x00U) {
        /* ToDS=0, FromDS=0 (IBSS): Addr1=DA, Addr2=SA, Addr3=BSSID */
        da = Frame80211 + 4U;
        sa = Frame80211 + 10U;
    } else if (ds == 0x02U) {
        /* ToDS=0, FromDS=1 (AP -> STA): Addr1=DA, Addr2=BSSID, Addr3=SA */
        da = Frame80211 + 4U;
        sa = Frame80211 + 16U;
    } else {
        /* ToDS=1, FromDS=1 (WDS): Addr3=DA, Addr4=SA */
        da = Frame80211 + 16U;
        sa = Frame80211 + 24U;
    }

    payloadLen = FrameLen - (hdrLen + 8U);
    ethLen = 14U + payloadLen;
    if (ethLen > OutCap) {
        return 0;
    }

    UkeWifiCopyMem(OutEth + 0U, da, 6U);
    UkeWifiCopyMem(OutEth + 6U, sa, 6U);
    OutEth[12] = llc[6];
    OutEth[13] = llc[7];
    if (payloadLen > 0U) {
        UkeWifiCopyMem(OutEth + 14U, llc + 8U, payloadLen);
    }

    if (OutLen != 0) {
        *OutLen = ethLen;
    }
    return 1;
}

UINT8 UkeWifiSelectTxEncryptTypeEx(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    UINT8 PtkInstalled,
    UINT8 InstalledHwEncryptType,
    UINT8 WdiExemptionAction,
    const UKE_WIFI_EXEMPTION_ENTRY *ExemptList,
    UINT32 ExemptCount
)
{
    if (PtkInstalled == 0U || InstalledHwEncryptType == UKE_DP_TX_ENC_NO_CIPHER) {
        return UKE_DP_TX_ENC_NO_CIPHER;
    }

    if (WdiExemptionAction == UKE_WIFI_EXEMPT_ALWAYS) {
        return UKE_DP_TX_ENC_NO_CIPHER;
    }

    if (ExemptList != 0 && ExemptCount > 0U && EthFrame != 0 && EthLen >= 14U) {
        /* WDI specifies EtherType in big-endian byte order inside UINT16 */
        UINT16 frameEtherBe = (UINT16)((UINT16)EthFrame[12] | ((UINT16)EthFrame[13] << 8U));
        UINT8 isMcast = (UINT8)((EthFrame[0] & 0x01U) != 0U ? 1U : 0U);
        UINT32 i;
        for (i = 0U; i < ExemptCount; ++i) {
            const UKE_WIFI_EXEMPTION_ENTRY *e = &ExemptList[i];
            int pktMatch = (e->PacketType == UKE_WIFI_EXEMPT_PKT_BOTH) ||
                           (e->PacketType == UKE_WIFI_EXEMPT_PKT_UNICAST && isMcast == 0U) ||
                           (e->PacketType == UKE_WIFI_EXEMPT_PKT_MULTICAST && isMcast != 0U);
            if (pktMatch && e->EtherTypeBe == frameEtherBe) {
                if (e->ActionType == UKE_WIFI_EXEMPT_ALWAYS) {
                    return UKE_DP_TX_ENC_NO_CIPHER;
                }
                break;
            }
        }
    }

    return InstalledHwEncryptType;
}

UINT8 UkeWifiSelectTxEncryptType(
    const UINT8 *EthFrame,
    UINT32 EthLen,
    UINT8 PtkInstalled,
    UINT8 InstalledHwEncryptType,
    UINT8 WdiExemptionAction
)
{
    return UkeWifiSelectTxEncryptTypeEx(
        EthFrame,
        EthLen,
        PtkInstalled,
        InstalledHwEncryptType,
        WdiExemptionAction,
        0,
        0U
    );
}

UINT32 UkeWifiWdiCipherToWmi(UINT32 WdiCipherAlgo)
{
    switch (WdiCipherAlgo) {
    case 0x00U: /* WDI_CIPHER_ALGO_NONE */
        return UKE_WMI_CIPHER_NONE;
    case 0x02U: /* WDI_CIPHER_ALGO_TKIP */
        return UKE_WMI_CIPHER_TKIP;
    case 0x04U: /* WDI_CIPHER_ALGO_CCMP */
        return UKE_WMI_CIPHER_AES_CCM;
    case 0x06U: /* WDI_CIPHER_ALGO_BIP */
        return UKE_WMI_CIPHER_AES_CMAC;
    case 0x08U: /* WDI_CIPHER_ALGO_GCMP */
        return UKE_WMI_CIPHER_AES_GCM;
    default:
        return UKE_WMI_CIPHER_NONE;
    }
}

UINT8 UkeWifiWdiCipherToHwEncType(UINT32 WdiCipherAlgo)
{
    switch (WdiCipherAlgo) {
    case 0x02U: /* WDI_CIPHER_ALGO_TKIP */
        return UKE_DP_TX_ENC_TKIP_WITH_MIC;
    case 0x04U: /* WDI_CIPHER_ALGO_CCMP */
        return UKE_DP_TX_ENC_AES_CCMP_128;
    case 0x08U: /* WDI_CIPHER_ALGO_GCMP */
        return UKE_DP_TX_ENC_AES_GCMP_128;
    default:
        return UKE_DP_TX_ENC_NO_CIPHER;
    }
}
