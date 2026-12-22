// SPDX-License-Identifier: MIT
#include "uke_epss_hw.h"

/* Fallback MHz tables matching live SM7675 EPSS LUT if raw MMIO LUT is invalid */
static const uke_u32 g_FallbackDomain0Mhz[] = {
    365U, 442U, 595U, 787U, 902U, 1018U, 1114U, 1229U,
    1344U, 1478U, 1594U, 1709U, 1843U, 1901U
};

static const uke_u32 g_FallbackDomain1Mhz[] = {
    480U, 634U, 787U, 941U, 1056U, 1190U, 1286U, 1402U,
    1498U, 1594U, 1709U, 1824U, 1920U, 2074U, 2189U, 2362U,
    2573U, 2611U
};

static const uke_u32 g_FallbackDomain2Mhz[] = {
    480U, 634U, 787U, 960U, 1094U, 1210U, 1325U, 1459U,
    1651U, 1766U, 1901U, 2150U, 2304U, 2458U, 2669U, 2803U
};

static void ZeroTable(UKE_EPSS_DOMAIN_TABLE *tbl)
{
    uke_size i;
    uke_u8 *p = (uke_u8 *)tbl;
    for (i = 0U; i < sizeof(*tbl); ++i) {
        p[i] = 0U;
    }
}

static uke_u16 ToUpperAscii16(uke_u16 ch)
{
    if (ch >= (uke_u16)'a' && ch <= (uke_u16)'z') {
        return (uke_u16)(ch - ((uke_u16)'a' - (uke_u16)'A'));
    }
    return ch;
}

static uke_bool MatchPrefixAscii16(
    const uke_u16 *chars,
    uke_size charCount,
    const char *ascii)
{
    uke_size i = 0U;
    while (ascii[i] != '\0') {
        if (i >= charCount) {
            return UKE_FALSE;
        }
        if (ToUpperAscii16(chars[i]) != (uke_u16)(uke_u8)ascii[i]) {
            return UKE_FALSE;
        }
        ++i;
    }
    return UKE_TRUE;
}

uke_u32 UkeEpssDomainForCpu(uke_u32 cpuIndex)
{
    if (cpuIndex <= 2U) {
        return 0U;
    }
    if (cpuIndex <= 6U) {
        return 1U;
    }
    if (cpuIndex == 7U) {
        return 2U;
    }
    return UKE_U32_MAX;
}

uke_u64 UkeEpssPhysBaseForDomain(uke_u32 domainId)
{
    switch (domainId) {
    case 0U:
        return UKE_EPSS_BASE_DOMAIN0;
    case 1U:
        return UKE_EPSS_BASE_DOMAIN1;
    case 2U:
        return UKE_EPSS_BASE_DOMAIN2;
    default:
        return 0ULL;
    }
}

uke_u32 UkeEpssMemberCountForDomain(uke_u32 domainId)
{
    switch (domainId) {
    case 0U:
        return 3U;
    case 1U:
        return 4U;
    case 2U:
        return 1U;
    default:
        return 0U;
    }
}

static uke_bool MatchProcessorPrefix(const uke_u16 *chars, uke_size len)
{
    static const char flat[] = "\\_SB.CPU";
    static const char cluster[] = "\\_SB.CLUS.CPU";
    static const char processor[] = "ACPI\\ACPI0007\\";
    static const char qualcomm[] = "ACPI\\QUALCOMM_-_ARMV8_";
    const uke_size modelStart = sizeof(qualcomm) - 1U;

    if ((len == sizeof(flat) - 1U && MatchPrefixAscii16(chars, len, flat)) ||
        (len == sizeof(cluster) - 1U && MatchPrefixAscii16(chars, len, cluster)) ||
        (len == sizeof(processor) - 1U && MatchPrefixAscii16(chars, len, processor))) {
        return UKE_TRUE;
    }

    /* Qualcomm IDs have one nonempty model/revision component before the UID. */
    if (len < modelStart + 2U || chars[len - 1U] != '\\' ||
        !MatchPrefixAscii16(chars, len, qualcomm)) {
        return UKE_FALSE;
    }
    for (uke_size pos = modelStart; pos < len - 1U; ++pos) {
        if (chars[pos] == 0U || chars[pos] == '\\') {
            return UKE_FALSE;
        }
    }
    return UKE_TRUE;
}

uke_bool UkeEpssParseDeviceIdCpuIndex(
    const uke_u16 *chars,
    uke_size charCount,
    uke_u32 *outCpuIndex)
{
    uke_size prefixLen;
    uke_u16 digit;

    if (outCpuIndex == NULL) {
        return UKE_FALSE;
    }
    *outCpuIndex = UKE_U32_MAX;
    if (chars == NULL) {
        return UKE_FALSE;
    }
    while (charCount != 0U && chars[charCount - 1U] == 0U) {
        --charCount;
    }
    if (charCount == 0U) {
        return UKE_FALSE;
    }

    /* Every supported form ends in exactly one ASCII CPU index. */
    prefixLen = charCount - 1U;
    digit = chars[prefixLen];
    if (digit < '0' || digit >= '0' + UKE_EPSS_CPU_COUNT) {
        return UKE_FALSE;
    }

    if (!MatchProcessorPrefix(chars, prefixLen)) {
        return UKE_FALSE;
    }

    *outCpuIndex = (uke_u32)(digit - '0');
    return UKE_TRUE;
}

uke_u32 UkeEpssDecodeLutFreqMhz(uke_u32 rawEntry)
{
    uke_u32 lVal = rawEntry & 0xFFU;
    if (lVal == 0U) {
        return 0U;
    }
    return (lVal * UKE_EPSS_XO_KHZ + 500U) / 1000U;
}

static void PopulateFallbackTable(uke_u32 domainId, UKE_EPSS_DOMAIN_TABLE *out)
{
    const uke_u32 *ascTable = g_FallbackDomain0Mhz;
    uke_u32 count = (uke_u32)(sizeof(g_FallbackDomain0Mhz) / sizeof(g_FallbackDomain0Mhz[0]));
    uke_u32 i;

    if (domainId == 1U) {
        ascTable = g_FallbackDomain1Mhz;
        count = (uke_u32)(sizeof(g_FallbackDomain1Mhz) / sizeof(g_FallbackDomain1Mhz[0]));
    } else if (domainId == 2U) {
        ascTable = g_FallbackDomain2Mhz;
        count = (uke_u32)(sizeof(g_FallbackDomain2Mhz) / sizeof(g_FallbackDomain2Mhz[0]));
    }

    ZeroTable(out);
    out->DomainId = domainId;
    out->MemberCount = UkeEpssMemberCountForDomain(domainId);
    out->Source = UKE_EPSS_LUT_SOURCE_FALLBACK;
    out->StateCount = count;
    out->MaxValidLutIndex = (count > 0U) ? (count - 1U) : 0U;

    /* States[] MUST be strictly descending for fxppm */
    for (i = 0U; i < count; ++i) {
        uke_u32 ascIdx = count - 1U - i;
        out->States[i].FreqMhz = ascTable[ascIdx];
        out->States[i].EpssIndex = ascIdx;
        out->States[i].RawLutEntry = 0U;
    }

    out->HighestFreqMhz = out->States[0].FreqMhz;
    out->NominalFreqMhz = out->States[0].FreqMhz;
    out->LowestFreqMhz = out->States[count - 1U].FreqMhz;
    out->LowestNonlinearFreqMhz = out->LowestFreqMhz;

    for (i = 0U; i < UKE_EPSS_LUT_TABLE_CAP; ++i) {
        if (i < count) {
            out->LutIndexToFreqMhz[i] = ascTable[i];
        } else {
            out->LutIndexToFreqMhz[i] = out->HighestFreqMhz;
        }
    }
}

void UkeEpssInitDomainFromRawLut(
    uke_u32 domainId,
    const uke_u32 *rawLut,
    uke_u32 rawCount,
    UKE_EPSS_DOMAIN_TABLE *out)
{
    UKE_EPSS_PERF_STATE ascStates[UKE_EPSS_MAX_LUT_ENTRIES];
    uke_u32 rawIdxFreq[UKE_EPSS_LUT_TABLE_CAP];
    uke_u32 ascCount = 0U;
    uke_u32 maxSeenRawIdx = 0U;
    uke_bool hasSeenRawIdx = UKE_FALSE;
    uke_u32 limit;
    uke_u32 i;

    if (out == NULL) {
        return;
    }
    if (domainId >= UKE_EPSS_DOMAIN_COUNT || rawLut == NULL || rawCount == 0U) {
        PopulateFallbackTable(domainId, out);
        return;
    }

    for (i = 0U; i < UKE_EPSS_LUT_TABLE_CAP; ++i) {
        rawIdxFreq[i] = 0U;
    }

    limit = (rawCount > UKE_EPSS_MAX_LUT_ENTRIES) ? UKE_EPSS_MAX_LUT_ENTRIES : rawCount;
    for (i = 0U; i < limit; ++i) {
        uke_u32 raw = rawLut[i];
        uke_u32 freqMhz;

        if (raw == 0U || (i > 0U && raw == rawLut[i - 1U])) {
            break;
        }

        freqMhz = UkeEpssDecodeLutFreqMhz(raw);
        if (freqMhz == 0U) {
            break;
        }

        if (i < UKE_EPSS_LUT_TABLE_CAP) {
            rawIdxFreq[i] = freqMhz;
            maxSeenRawIdx = i;
            hasSeenRawIdx = UKE_TRUE;
        }

        /* Maintain strictly ascending order before reversing, deduplicating equal frequencies */
        if (ascCount == 0U || freqMhz > ascStates[ascCount - 1U].FreqMhz) {
            ascStates[ascCount].FreqMhz = freqMhz;
            ascStates[ascCount].EpssIndex = i;
            ascStates[ascCount].RawLutEntry = raw;
            ++ascCount;
        } else if (freqMhz == ascStates[ascCount - 1U].FreqMhz) {
            ascStates[ascCount - 1U].EpssIndex = i;
            ascStates[ascCount - 1U].RawLutEntry = raw;
        } else {
            PopulateFallbackTable(domainId, out);
            return;
        }
    }

    if (!hasSeenRawIdx || ascCount < 2U) {
        PopulateFallbackTable(domainId, out);
        return;
    }

    {
        uke_u32 minFreq = ascStates[0].FreqMhz;
        uke_u32 maxFreq = ascStates[ascCount - 1U].FreqMhz;

        if (minFreq < 100U || maxFreq > 4500U || maxFreq <= minFreq) {
            PopulateFallbackTable(domainId, out);
            return;
        }

        ZeroTable(out);
        out->DomainId = domainId;
        out->MemberCount = UkeEpssMemberCountForDomain(domainId);
        out->Source = UKE_EPSS_LUT_SOURCE_HW;
        out->StateCount = ascCount;
        out->MaxValidLutIndex = maxSeenRawIdx;

        /* Reverse into strictly descending order for fxppm */
        for (i = 0U; i < ascCount; ++i) {
            out->States[i] = ascStates[ascCount - 1U - i];
        }

        out->HighestFreqMhz = out->States[0].FreqMhz;
        out->NominalFreqMhz = out->States[0].FreqMhz;
        out->LowestFreqMhz = out->States[ascCount - 1U].FreqMhz;
        out->LowestNonlinearFreqMhz = out->LowestFreqMhz;

        for (i = 0U; i < UKE_EPSS_LUT_TABLE_CAP; ++i) {
            if (i <= maxSeenRawIdx && rawIdxFreq[i] != 0U) {
                out->LutIndexToFreqMhz[i] = rawIdxFreq[i];
            } else {
                out->LutIndexToFreqMhz[i] = out->HighestFreqMhz;
            }
        }
    }
}

uke_bool UkeEpssSelectDiscreteState(
    const UKE_EPSS_DOMAIN_TABLE *tbl,
    uke_u8 minState,
    uke_u8 maxState,
    uke_u8 desiredState,
    uke_u32 *outEpssIdx,
    uke_u32 *outFreqMhz)
{
    uke_u32 count;
    uke_u32 minIdx;
    uke_u32 maxIdx;
    uke_u32 targetIdx;

    if (tbl == NULL || tbl->StateCount == 0U || tbl->StateCount > UKE_EPSS_MAX_LUT_ENTRIES) {
        return UKE_FALSE;
    }

    count = tbl->StateCount;
    minIdx = (minState < count) ? (uke_u32)minState : (count - 1U);
    maxIdx = (maxState < count) ? (uke_u32)maxState : (count - 1U);
    if (minIdx > maxIdx) {
        uke_u32 tmp = minIdx;
        minIdx = maxIdx;
        maxIdx = tmp;
    }

    if (desiredState == 0xFFU) {
        targetIdx = minIdx;
    } else {
        targetIdx = ((uke_u32)desiredState < count) ? (uke_u32)desiredState : (count - 1U);
        if (targetIdx < minIdx) {
            targetIdx = minIdx;
        } else if (targetIdx > maxIdx) {
            targetIdx = maxIdx;
        }
    }

    if (outEpssIdx != NULL) {
        *outEpssIdx = tbl->States[targetIdx].EpssIndex;
    }
    if (outFreqMhz != NULL) {
        *outFreqMhz = tbl->States[targetIdx].FreqMhz;
    }
    return UKE_TRUE;
}

uke_bool UkeEpssSelectPerformance(
    const UKE_EPSS_DOMAIN_TABLE *tbl,
    uke_u32 minPerf,
    uke_u32 maxPerf,
    uke_u32 desiredPerf,
    uke_u32 *outEpssIdx,
    uke_u32 *outFreqMhz)
{
    uke_u32 lo;
    uke_u32 hi;
    uke_u32 target;
    uke_u32 chosenState;
    uke_u32 i;

    if (tbl == NULL || tbl->StateCount == 0U || tbl->StateCount > UKE_EPSS_MAX_LUT_ENTRIES) {
        return UKE_FALSE;
    }

    lo = minPerf;
    hi = maxPerf;
    if (hi == 0U || hi > tbl->HighestFreqMhz) {
        hi = tbl->HighestFreqMhz;
    }
    if (lo > hi) {
        lo = hi;
    }

    target = desiredPerf;
    if (target < lo) {
        target = lo;
    } else if (target > hi) {
        target = hi;
    }

    chosenState = 0U;
    for (i = tbl->StateCount; i > 0U; --i) {
        uke_u32 idx = i - 1U;
        if (tbl->States[idx].FreqMhz >= target) {
            chosenState = idx;
            break;
        }
    }

    if (outEpssIdx != NULL) {
        *outEpssIdx = tbl->States[chosenState].EpssIndex;
    }
    if (outFreqMhz != NULL) {
        *outFreqMhz = tbl->States[chosenState].FreqMhz;
    }
    return UKE_TRUE;
}

uke_u32 UkeEpssFreqForRawPerfReg(
    const UKE_EPSS_DOMAIN_TABLE *tbl,
    uke_u32 rawReg320)
{
    uke_u32 idx;
    if (tbl == NULL || tbl->StateCount == 0U) {
        return 0U;
    }
    idx = rawReg320 & 0x3FU;
    return tbl->LutIndexToFreqMhz[idx];
}
