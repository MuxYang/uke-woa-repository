/* SPDX-License-Identifier: MIT */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "uke_battery_hw.h"
#include "uke_batt_glink.h"

static int g_AssertCount = 0;

#define CHECK(cond, msg) do { \
    g_AssertCount++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL (%d): %s\n", __LINE__, (msg)); \
        exit(1); \
    } \
} while (0)

static void PutWire32(uke_u8 *p, uke_u32 value)
{
    unsigned i;
    for (i = 0; i < 4U; ++i) {
        p[i] = (uke_u8)(value >> (8U * i));
    }
}

static void TestCapacityFreshness(void)
{
    UKE_PMIC_SOC_CACHE cache = { 0 };
    UKE_PMIC_BATT_DATA sample = { 0 };
    uke_u32 round;

    UkePmicAdvanceGlinkGen(&cache);
    CHECK(UkePmicCapacityAgeMs(&cache, 500U) == UKE_SOC_AGE_UNKNOWN, "initial capacity has no timestamp");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 8379, 500U, 520U) == UKE_SOC_GLINK_FRESH,
          "first valid wire capacity is fresh");
    CHECK(cache.GlinkGen == 1U && cache.LastFreshCapacityMs == 500U &&
          cache.CapFreshCount == 1U && sample.SocPercent == 83U, "record decode time and truncate OEM capacity");
    CHECK(UkePmicCapacityAgeMs(&cache, 520U) == 20U, "age starts at decode, before publication");

    for (round = 1U; round <= 30U; ++round) {
        UKE_PMIC_CAP_RESULT result = round % 2U ? UKE_PMIC_CAP_TIMEOUT : UKE_PMIC_CAP_MISSING;
        uke_u64 now = 500U + round * 3000U;
        UKE_SOC_SOURCE source;
        memset(&sample, 0, sizeof(sample));
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_STATUS, 2);
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_VOLTAGE_NOW, 3863000);
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CURRENT_NOW, 600000);
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_ONLINE, 0);
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_FG1_RSOC, 9000);
        UkePmicApplyPropValue(&sample, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_SOC, 70);

        source = UkePmicResolveCapacity(&cache, &sample, result, 0, 0U, now);
        if (round <= 3U) {
            CHECK(source == UKE_SOC_GLINK_CACHED && sample.SocPercent == 83U &&
                  (sample.ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U, "three missed capacity rounds may use the cache");
        } else {
            CHECK(source == UKE_SOC_NONE && (sample.ValidMask & UKE_PMIC_VALID_CAPACITY) == 0U,
                  "non-capacity property replies cannot keep the gauge SOC alive");
        }
        CHECK(cache.LastFreshCapacityMs == 500U && UkePmicCapacityAgeMs(&cache, now) == round * 3000U &&
              cache.CapacityMissStreak == round, "each miss advances age/streak without changing fresh timestamp");
    }
    CHECK(cache.CapFreshCount == 1U && cache.CapMissCount == 30U, "counters separate good capacity from thirty misses");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 7300, 100000U, 100000U) == UKE_SOC_GLINK_FRESH &&
          cache.CapacityMissStreak == 0U, "valid capacity arrives again and clears misses");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_TIMEOUT, 0, 0U, 115000U) == UKE_SOC_GLINK_CACHED,
          "capacity grace includes exactly 15 seconds");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_TIMEOUT, 0, 0U, 115001U) == UKE_SOC_NONE,
          "time grace expires even with consecutive misses below the round limit");

    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 99, 116000U, 116000U) == UKE_SOC_GLINK_FRESH &&
          sample.SocCentiPct == 99U && sample.SocPercent == 0U &&
          UkeBattCapacityMwh(UKE_BATT_FULL_CAP_MWH, sample.SocPercent * 100U) == 0U,
          "fresh fractional zero is published as exactly 0 mWh");
    CHECK(cache.LastNonZeroSoc == 73U, "the preceding nonzero value is available to catch accidental backfill");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, -1, 116010U, 116010U) == UKE_SOC_GLINK_CACHED &&
          cache.LastRawCap == -1 && sample.SocPercent == 0U, "wire -1 is invalid and cannot resurrect 73 percent");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 10001, 116020U, 116020U) == UKE_SOC_GLINK_CACHED &&
          cache.LastRawCap == 10001 && sample.SocPercent == 0U, "10001 is invalid and cannot become 100 or 73 percent");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_TIMEOUT, 0, 0U, 116030U) == UKE_SOC_GLINK_CACHED &&
          sample.SocPercent == 0U && cache.LastFreshCapacityMs == 116000U, "timeout also preserves a confirmed zero");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 10000, 118000U, 118000U) == UKE_SOC_GLINK_FRESH &&
          sample.SocPercent == 100U, "accept the inclusive upper capacity bound");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 0, 120000U, 120000U) == UKE_SOC_GLINK_FRESH &&
          sample.SocPercent == 0U, "accept the inclusive lower capacity bound");
}

static void TestTimedFallbackAndGlinkGeneration(void)
{
    const uke_u64 irregularMs[] = { 2000U, 13000U, 1000U, 15000U };
    UKE_BATT_FILTER_STATE filter = { 0 }, rapid = { 0 };
    UKE_PMIC_SOC_CACHE cache = { 0 };
    UKE_PMIC_BATT_DATA sample = { 0 };
    uke_u32 soc, ocv, power;
    unsigned i;

    UkeBattFilterUpdateElapsed(&filter, 3863U, 0, 1U, 0U, 0U, 0U,
                               &ocv, &soc, &power, NULL, NULL);
    CHECK(soc == 41U && power == UKE_BATT_DISCHARGING, "3.863 V discharging starting point");
    for (i = 0U; i < 30U; ++i) {
        UkeBattFilterUpdateElapsed(&filter, i % 2U ? 3882U : 3900U, 0, 1U, 0U, 0U,
                                   6000U, &ocv, &soc, &power, NULL, NULL);
        CHECK(soc == 41U && power == UKE_BATT_DISCHARGING, "BCL unplugged OCV rebound cannot raise SOC");
    }
    CHECK(ocv >= 3882U, "OCV really rebounded while published SOC stayed flat");

    UkeBattFilterAnchor(&filter, 80U, UKE_BATT_DISCHARGING);
    UkeBattFilterAnchor(&rapid, 80U, UKE_BATT_DISCHARGING);
    UkeBattFilterUpdateElapsed(&filter, 3600U, 0, 1U, 0U, 0U, 0U, NULL, &soc, NULL, NULL, NULL);
    UkeBattFilterUpdateElapsed(&rapid, 3600U, 0, 1U, 0U, 0U, 0U, NULL, NULL, NULL, NULL, NULL);
    CHECK(soc == 80U, "first fallback sample seeds filter without stepping the gauge anchor");
    for (i = 0U; i < sizeof(irregularMs) / sizeof(irregularMs[0]); ++i) {
        UkeBattFilterUpdateElapsed(&filter, 3600U, 0, 1U, 0U, 0U, irregularMs[i],
                                   NULL, &soc, NULL, NULL, NULL);
        UkeBattFilterUpdateElapsed(&rapid, 3600U, 0, 1U, 0U, 0U, 1000U,
                                   NULL, NULL, NULL, NULL, NULL);
    }
    CHECK(soc == 75U && rapid.StableSocPercent == 80U, "31 seconds converge by 5 points; four rapid polls do not");

    UkeBattFilterAnchor(&filter, 41U, UKE_BATT_DISCHARGING);
    UkeBattFilterUpdateElapsed(&filter, 3882U, 0, 1U, 1U, 0U, 0U, NULL, NULL, NULL, NULL, NULL);
    UkeBattFilterUpdateElapsed(&filter, 3910U, 0, 1U, 1U, 0U, 30000U, NULL, &soc, &power, NULL, NULL);
    CHECK(soc == 41U && power == UKE_BATT_POWER_ON_LINE, "USB online without charging is not allowed to raise SOC");
    UkeBattFilterUpdateElapsed(&filter, 3960U, -500, 1U, 1U, 1U, 18000U, NULL, &soc, &power, NULL, NULL);
    CHECK(soc == 42U && (power & UKE_BATT_CHARGING) != 0U, "confirmed charge permits upward timed step");

    UkePmicAdvanceGlinkGen(&cache);
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 4187, 1000U, 1100U) == UKE_SOC_GLINK_FRESH,
          "valid gauge takes precedence over fallback");
    UkeBattFilterAnchor(&filter, sample.SocPercent, UKE_BATT_DISCHARGING);
    CHECK(filter.StableSocPercent == 41U && filter.HasHistory == 0U && filter.SocStepMs == 0U &&
          filter.FilteredOcvMv16 == 0U && filter.FilteredIbatMa16 == 0, "gauge anchor clears EMA and step credit");
    UkePmicAdvanceGlinkGen(&cache);
    CHECK(cache.GlinkGen == 2U && cache.LastFreshCapacityMs == 0U && cache.LastNonZeroSoc == 0U &&
          cache.CapacityMissStreak == 0U && cache.CapFreshCount == 1U, "target close resets state, retaining cumulative diagnostics");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_TIMEOUT, 0, 0U, 2000U) == UKE_SOC_NONE &&
          (sample.ValidMask & UKE_PMIC_VALID_CAPACITY) == 0U, "closed generation cannot reuse its previous gauge sample");
    UkeBattFilterUpdateElapsed(&filter, 3882U, 0, 1U, 0U, 0U, 30000U, &ocv, &soc, &power, NULL, NULL);
    CHECK(soc == 41U && ocv == 3882U, "first SPMI snapshot preserves gauge SOC and uses its own new OCV");
    UkePmicAdvanceGlinkGen(&cache);
    CHECK(cache.GlinkGen == 3U && cache.CapacityMissStreak == 0U && UkePmicCapacityAgeMs(&cache, 2500U) == UKE_SOC_AGE_UNKNOWN,
          "reopened target starts a new generation with unknown age");
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 4100, 3000U, 3020U) == UKE_SOC_GLINK_FRESH &&
          sample.SocPercent == soc && UkePmicCapacityAgeMs(&cache, 3020U) == 20U,
          "reopened gauge can publish a fresh continuous SOC");
}

static void TestWarmBclAfterGlinkStall(void)
{
    UKE_PMIC_SOC_CACHE cache = { 0 };
    UKE_PMIC_BATT_DATA sample = { 0 };
    UKE_BATT_COULOMB_STATE coulomb = { 0 };
    UKE_PMIC_PROBE_BACKOFF backoff = { 0 };
    uke_u64 now = 0U;
    uke_u32 round, soc = 0U;
    UKE_SOC_SOURCE source = UKE_SOC_NONE;

    UkePmicAdvanceGlinkGen(&cache);
    for (round = 1U; round <= 27U; ++round) {
        now = round * 3000U;
        source = UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 2300, now, now);
        UkeBattCoulombAnchor(&coulomb, sample.SocCentiPct, now, 2437, 1, 0);
    }
    CHECK(source == UKE_SOC_GLINK_FRESH && cache.CapFreshCount == 27U, "27 gauge polls establish the anchor");
    CHECK(UkeBattOcvToSocPercent(UkeBattEstimateOcvMv(3637U, 2437)) == 31U,
          "Pad 7 raw OCV target stays above the 23 percent anchor");
    for (round = 1U; round <= 42U; ++round) {
        now += 3000U;
        source = UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_TIMEOUT, 0, 0U, now);
        if (round == 3U) {
            CHECK(source == UKE_SOC_GLINK_CACHED && sample.SocCentiPct == 2300U, "short grace keeps gauge display");
        } else if (round == 4U) {
            CHECK(source == UKE_SOC_NONE, "the fourth miss hands SOC to the BCL estimate");
        }
        soc = UkeBattCoulombUpdate(&coulomb, 0U, now, 3637U, 2437, 1, 0);
    }
    CHECK(soc == 2200U && source == UKE_SOC_NONE && cache.CapacityMissStreak == 42U,
          "discharge integrates across the grace period and outages even above the OCV anchor");
    now += 1000U;
    soc = UkeBattCoulombUpdate(&coulomb, 8593U, now, 3637U, 2437, 1, 0);
    CHECK(soc == 2199U, "about one percentage point per 127 seconds at 2437 mA and 8593 mAh");
    (void)UkeBattCoulombUpdate(&coulomb, 8593U, now, 4000U, -2437, 1, 1);
    now += 127000U;
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now, 4000U, -2437, 1, 1) == 2300U,
          "signed charging reverses discharge without losing fractional charge");
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 60000U, 3800U, 0, 0, 0) == 2300U &&
          coulomb.LastValidMs == now, "invalid current leaves the estimate and its age intact");

    now += 63000U;
    CHECK(UkePmicResolveCapacity(&cache, &sample, UKE_PMIC_CAP_RECEIVED, 2173, now, now) == UKE_SOC_GLINK_FRESH &&
          sample.SocCentiPct == 2173U && cache.CapacityMissStreak == 0U, "first fresh gauge result wins immediately");
    UkeBattCoulombAnchor(&coulomb, sample.SocCentiPct, now, 2437, 1, 0);
    CHECK(coulomb.SocPpm == 217300U && coulomb.Remainder == 0, "re-lock replaces the estimate at gauge precision");
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 3600000U, 3637U, 2437, 1, 0) == 2173U,
          "one resumed sample cannot charge a scheduling gap to the battery");

    UkeBattCoulombAnchor(&coulomb, 2300U, now, 0, 1, 0);
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 60000U, 3700U, 0, 1, 0) == 2300U,
          "near-rest OCV must dwell before correction");
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 120000U, 3700U, 0, 1, 0) == 2280U,
          "near-rest downward correction limited to 0.2 points per minute");
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 180000U, 3882U, 0, 1, 0) == 2280U,
          "unplugged rebound cannot raise SOC");
    (void)UkeBattCoulombUpdate(&coulomb, 8593U, now + 183000U, 3190U, 1000, 1, 0);
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 186000U, 3190U, 1000, 1, 0) == 500U,
          "confirmed low voltage limits capacity to the critical threshold");
    UkeBattCoulombAnchor(&coulomb, 0U, now, 0, 1, 0);
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 120000U, 3882U, -100, 1, 0) == 0U,
          "unplugged negative current and voltage rebound cannot undo confirmed zero");
    CHECK(UkeBattCoulombUpdate(&coulomb, 8593U, now + 123000U, 3882U, -2147483647, 1, 1) == 0U &&
          !coulomb.HasCurrent, "out-of-range current cannot move the integrator");

    UkePmicDelayNextProbe(&backoff, now);
    CHECK(backoff.ProbeAfterMs == now + 500U, "transport failure starts with a short probe delay");
    for (round = 0U; round < 8U; ++round) {
        now = backoff.ProbeAfterMs;
        UkePmicDelayNextProbe(&backoff, now);
    }
    CHECK(backoff.DelayMs == 8000U && backoff.ProbeAfterMs == now + 8000U,
          "repeated fatal status probes stay bounded");
}

static void TestSharedChannelDispatch(void)
{
    uke_u8 pan[32] = { 0 }, ucsi[16] = { 0 }, notify[16] = { 0 }, control[16] = { 0 };
    uke_u8 stale[24] = { 0 }, capacity[24] = { 0 };
    const uke_u8 *frames[] = { pan, ucsi, notify, stale, pan, notify, ucsi, stale,
                               control, pan, ucsi, notify, capacity };
    const uke_u32 lengths[] = { 32U, 16U, 16U, 24U, 32U, 16U, 16U, 24U, 16U, 32U, 16U, 16U, 24U };
    uke_u32 slots = 0U, panCount = 0U, ucsiCount = 0U, notifyCount = 0U;
    uke_i32 raw = -1;
    unsigned i;

    PutWire32(pan, UKE_PMIC_GLINK_OWNER_PAN);
    PutWire32(pan + 4U, UKE_PMIC_GLINK_TYPE_NOTIFY);
    PutWire32(pan + 8U, (UKE_PMIC_PAN_SVID_DP << 16U) | UKE_PMIC_PAN_OP_NOTIFY);
    pan[20] = 0x44U;
    PutWire32(ucsi, UKE_PMIC_GLINK_OWNER_USBC);
    PutWire32(ucsi + 4U, UKE_PMIC_GLINK_TYPE_NOTIFY);
    PutWire32(ucsi + 8U, UKE_PMIC_UCSI_OP_NOTIFY);
    PutWire32(ucsi + 12U, 2U);
    PutWire32(notify, UKE_PMIC_GLINK_OWNER_BATTMGR);
    PutWire32(notify + 4U, UKE_PMIC_GLINK_TYPE_NOTIFY);
    PutWire32(notify + 8U, UKE_PMIC_OP_NOTIFICATION);
    memcpy(control, notify, sizeof(control));
    PutWire32(control + 8U, UKE_PMIC_OP_ENABLE_NOTIFY);
    PutWire32(capacity, UKE_PMIC_GLINK_OWNER_BATTMGR);
    PutWire32(capacity + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutWire32(capacity + 8U, UKE_PMIC_OP_BATTERY_GET);
    PutWire32(capacity + 12U, UKE_PMIC_BATT_PROP_CAPACITY);
    PutWire32(capacity + 16U, 6378U);
    memcpy(stale, capacity, sizeof(stale));
    PutWire32(stale + 12U, UKE_PMIC_BATT_PROP_STATUS);

    for (i = 0U; i < sizeof(frames) / sizeof(frames[0]) && slots < UKE_PMIC_RX_PROP_MISMATCH_BUDGET; ++i) {
        UKE_PMIC_RX_ROUTE route = UkePmicRouteRx(frames[i], lengths[i], UKE_PMIC_GLINK_OWNER_BATTMGR,
                                                UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY);
        slots += UkePmicRxConsumesSlot(route);
        if (route == UKE_PMIC_RX_REPLY) {
            CHECK(UkePmicParsePropRsp(frames[i], lengths[i], UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY, &raw),
                  "routed reply decodes capacity");
            break;
        }
        if (route == UKE_PMIC_RX_PAN) {
            UKE_PMIC_PAN_EVENT ev;
            CHECK(UkePmicParsePanNotify(frames[i], lengths[i], &ev) &&
                  UkePmicPackDpAltModeEvent(&ev) == 0x5A011010U, "PAN continues to dispatch original DP packed event");
            ++panCount;
        }
        if (route == UKE_PMIC_RX_UCSI) {
            uke_u32 cci;
            CHECK(UkePmicIsUcsiNotify(frames[i], lengths[i], &cci) && UKE_UCSI_CCI_CONN_CHG(cci) == 1U,
                  "UCSI connector-change notification is preserved");
            ++ucsiCount;
        }
        if (route == UKE_PMIC_RX_BC_NOTIFY) {
            ++notifyCount;
        }
    }
    CHECK(i == 12U && raw == 6378 && slots == 2U, "capacity survives 10 sideband messages and two wrong properties");
    CHECK(panCount == 3U && ucsiCount == 3U && notifyCount == 3U, "each notification owner reached its handler");
    CHECK(UkePmicRouteRx(control, sizeof(control), UKE_PMIC_GLINK_OWNER_BATTMGR,
                         UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY) == UKE_PMIC_RX_BC_CONTROL,
          "battery notify registration response is separate from refresh notification");
    PutWire32(capacity + 4U, UKE_PMIC_GLINK_TYPE_NOTIFY);
    CHECK(UkePmicRouteRx(capacity, sizeof(capacity), UKE_PMIC_GLINK_OWNER_BATTMGR,
                         UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY) == UKE_PMIC_RX_UNRELATED,
          "same property with wrong type cannot be mistaken for the awaited reply");
}

static void TestCapacityTagAndNotify(void)
{
    uke_u32 full = UkeBattLearnedCapacityMwh(0U, 8635U);
    uke_u32 design = UkeBattLearnedCapacityMwh(0U, 8850U);
    uke_u32 tag = 7U;
    uke_u32 soc = 41U;
    uke_u32 remaining = UkeBattCapacityMwh(full, soc * 100U);
    uke_u32 power = UKE_BATT_DISCHARGING;
    int pending;
    unsigned i;

    CHECK(full == 33590U && design == 34427U, "first valid full and design are learned immediately");
    for (i = 0U; i < 24U; ++i) {
        uke_u32 nextFull = UkeBattLearnedCapacityMwh(full, i % 2U ? 8670U : 8590U);
        uke_u32 nextDesign = UkeBattLearnedCapacityMwh(design, i % 2U ? 8860U : 8820U);
        tag = UkeBattTagForCapacity(tag, full, design, nextFull, nextDesign);
        CHECK(tag == 7U && nextFull == full && nextDesign == design,
              "small design/full jitter leaves mWh denominator and tag unchanged");
    }
    CHECK(UkeBattLearnedCapacityMwh(full, 100U) == full, "invalid learned capacity is ignored");
    CHECK(UkeBattTagForCapacity(tag, full, design, UkeBattLearnedCapacityMwh(full, 8500U), design) == 8U,
          "material learned full capacity change increments the tag");
    CHECK(UkeBattTagForCapacity(0xFFFFFFFFU, full, design, full, design + 400U) == 1U,
          "tag increment skips invalid zero");
    CHECK(remaining * 100U / full == soc, "atomic snapshot's numerator and denominator encode the displayed SOC");
    for (i = 0U; i <= 100U; ++i) {
        CHECK(UkeBattCapacityMwh(full, i * 100U) * 100U / full == i,
              "each truncated OEM percent survives the Windows mWh representation");
    }

    CHECK(!UkeBattShouldNotify(tag, power, remaining, tag, power, remaining, 1, 0, power, 0U, remaining + 1U),
          "unchanged sample within subscribed bounds does not notify");
    pending = UkeBattStatusOutsideLimits(power, remaining, power, 0U, remaining);
    CHECK(pending, "new subscription whose capacity is already at its upper bound queues notification");
    CHECK(UkeBattShouldNotify(tag, power, remaining, tag, power, remaining, 1, pending, power, 0U, remaining),
          "pending subscription notifies even when capacity equals last notified capacity");
    CHECK(!UkeBattShouldNotify(tag, power, remaining, tag, power, remaining, 1, 0, power, 0U, remaining),
          "same capacity does not repeatedly notify once delivered");
    CHECK(UkeBattShouldNotify(tag, power, remaining - 2U, tag, power, remaining, 1, 0, power, remaining - 1U, full),
          "a later capacity crossing still compares against the last actually notified capacity");
    CHECK(!UkeBattStatusOutsideLimits(power, 0xFFFFFFFFU, power, 0U, full),
          "unknown capacity does not look like an upper bound crossing");
    CHECK(UkeBattShouldNotify(tag, power, 0xFFFFFFFFU, tag, power, remaining, 0, 0, power, 0U, full),
          "capacity loss independently notifies the class");
    CHECK(UkeBattShouldNotify(tag, power, remaining, tag, power, 0xFFFFFFFFU, 0, 0, power, 0U, full),
          "capacity recovery independently notifies the class");
}

static void TestOneShotPollDelay(void)
{
    CHECK(UkeBattNextPollDelayMs(0U, 0) == 3000U, "idle core polling uses a 3 second interval");
    CHECK(UkeBattNextPollDelayMs(1200U, 0) == 1800U, "idle timer subtracts time spent in the core round");
    CHECK(UkeBattNextPollDelayMs(500U, 0) == 2500U, "no queued BC notification means no 500 ms wake");
    CHECK(UkeBattNextPollDelayMs(0U, 1) == 500U, "pending BC notification is throttled to 500 ms");
    CHECK(UkeBattNextPollDelayMs(375U, 1) == 125U, "pending notification uses the remaining throttle time");
    CHECK(UkeBattNextPollDelayMs(500U, 1) == 1U, "notification deadline at expiry uses a nonzero relative timer");
    CHECK(UkeBattNextPollDelayMs(3000U, 0) == 1U, "core deadline at expiry uses the minimum delay");
    CHECK(UkeBattNextPollDelayMs(12000U, 0) == 1U, "long work round schedules the next sample immediately");
}

int main(void)
{
    uke_u8 raw2[2] = { 0, 0 };
    uke_u32 mv = 0;
    uke_i32 ma = 0;
    uke_u32 ocv = 0;
    uke_u32 soc = 0;
    uke_u32 st = 0;
    uke_u32 cap = 0;
    uke_i32 rate = 0;

    /* 1. VBAT v4 (live match: raw 78 -> 3886 mV, 0x7F -> invalid) */
    raw2[0] = 78U; raw2[1] = 0U;
    CHECK(UkeBclDecodeVbatMv(4U, raw2, &mv) == 1, "v4 vbat decode");
    CHECK(mv == 3886U, "v4 vbat 78 == 3886 mV");
    raw2[0] = 0x7FU;
    CHECK(UkeBclDecodeVbatMv(4U, raw2, &mv) == 0, "v4 vbat 0x7F invalid");

    /* 2. VBAT v5 (20000 -> 3892 mV, 0x7FFF -> invalid) */
    raw2[0] = (uke_u8)(20000U & 0xFFU);
    raw2[1] = (uke_u8)(20000U >> 8U);
    CHECK(UkeBclDecodeVbatMv(5U, raw2, &mv) == 1, "v5 vbat decode");
    CHECK(mv == 3892U, "v5 vbat 20000 == 3892 mV");
    raw2[0] = 0xFFU; raw2[1] = 0x7FU;
    CHECK(UkeBclDecodeVbatMv(5U, raw2, &mv) == 0, "v5 vbat 0x7FFF invalid");

    /* 3. IBAT v4 (live matches: -5 -> -468 mA, -10 -> -937 mA, +10 -> +937 mA) */
    raw2[0] = (uke_u8)(signed char)(-5); raw2[1] = 0U;
    CHECK(UkeBclDecodeIbatMa(4U, 0U, 10U, raw2, &ma) == 1, "v4 ibat -5");
    CHECK(ma == -468, "v4 ibat -5 == -468 mA");
    raw2[0] = (uke_u8)(signed char)(-10);
    CHECK(UkeBclDecodeIbatMa(4U, 0U, 10U, raw2, &ma) == 1, "v4 ibat -10");
    CHECK(ma == -937, "v4 ibat -10 == -937 mA");
    raw2[0] = 10U;
    CHECK(UkeBclDecodeIbatMa(4U, 0U, 10U, raw2, &ma) == 1, "v4 ibat +10");
    CHECK(ma == 937, "v4 ibat +10 == +937 mA");

    /* 4. IBAT v3 & v5 (subtype < 3 vs >= 3) */
    raw2[0] = 10U;
    CHECK(UkeBclDecodeIbatMa(3U, 0U, 10U, raw2, &ma) == 1, "v3 ibat +10");
    CHECK(ma == 781, "v3 ibat +10 == 781 mA");
    raw2[0] = (uke_u8)(10000U & 0xFFU);
    raw2[1] = (uke_u8)(10000U >> 8U);
    CHECK(UkeBclDecodeIbatMa(5U, 2U, 10U, raw2, &ma) == 1, "v5 sub2");
    CHECK(ma == 3662, "v5 sub<3 scaling 366220");
    CHECK(UkeBclDecodeIbatMa(5U, 3U, 10U, raw2, &ma) == 1, "v5 sub3");
    CHECK(ma == 610, "v5 sub>=3 scaling 61037");

    /* 5. OCV IR compensation (live match: 3927 mV / -929 mA charging -> 3862 mV) */
    ocv = UkeBattEstimateOcvMv(3927U, -929);
    CHECK(ocv == 3862U, "charging OCV IR compensation == 3862 mV");
    ocv = UkeBattEstimateOcvMv(3750U, 1000);
    CHECK(ocv == 3820U, "discharging OCV IR compensation == 3820 mV");

    /* 6. OCV->SOC monotonicity and anchor points */
    CHECK(UkeBattOcvToSocPercent(3300U) == 0U, "low clamp 0%");
    CHECK(UkeBattOcvToSocPercent(3400U) == 0U, "3400 mV == 0%");
    CHECK(UkeBattOcvToSocPercent(3863U) == 41U, "3863 mV == 41%");
    CHECK(UkeBattOcvToSocPercent(3882U) == 49U, "3882 mV == 49%");
    CHECK(UkeBattOcvToSocPercent(4430U) == 100U, "4430 mV == 100%");
    CHECK(UkeBattOcvToSocPercent(4500U) == 100U, "high clamp 100%");
    {
        uke_u32 prev = 0U;
        uke_u32 v;
        for (v = 3400U; v <= 4450U; v += 5U) {
            soc = UkeBattOcvToSocPercent(v);
            CHECK(soc >= prev && soc <= 100U, "OCV->SOC monotonic");
            prev = soc;
        }
    }

    /* 7. Windows BATTERY_STATUS sign inversion and mutually exclusive flags */
    UkeBattComputeWinStatus(3916U, -468, 49U, &st, &cap, &rate);
    CHECK((st & UKE_BATT_POWER_ON_LINE) != 0U && (st & UKE_BATT_CHARGING) != 0U, "charging flags");
    CHECK((st & UKE_BATT_DISCHARGING) == 0U, "not discharging while charging");
    CHECK(rate > 0, "positive Rate when charging");
    CHECK(cap == (49U * UKE_BATT_FULL_CAP_MWH + 99U) / 100U, "capacity mWh match");
    CHECK(UkeBattCapacityMwh(33590U, 8400U) * 100U / 33590U == 84U,
          "Windows truncation preserves the gauge's whole-percent capacity");
    CHECK(UkeBattCapacityMwh(33000U, 8925U) == 29453U, "capacity includes fuel gauge sub-percent changes");
    CHECK(UkeBattCapacityMwh(33000U, 10001U) == 33000U, "capacity cannot exceed the learned full charge");
    CHECK(UkeBattEstimateRuntimeSeconds(28000U, UKE_BATT_DISCHARGING, -4000, 0, 36000) == 25200U,
          "runtime uses current capacity and net discharge rate");
    CHECK(UkeBattEstimateRuntimeSeconds(27000U, UKE_BATT_POWER_ON_LINE | UKE_BATT_DISCHARGING, -3000, 0, 36000) == 32400U,
          "runtime follows the net battery draw after connecting weak USB");
    CHECK(UkeBattEstimateRuntimeSeconds(27000U, UKE_BATT_POWER_ON_LINE | UKE_BATT_CHARGING, 8000, 0, 36000) == 0xFFFFFFFFU,
          "positive charging has no default time-to-empty estimate");
    CHECK(UkeBattEstimateRuntimeSeconds(27000U, UKE_BATT_POWER_ON_LINE | UKE_BATT_CHARGING, 8000, -6000, 36000) == 16200U,
          "a caller may query a hypothetical discharge rate while charging");

    UkeBattComputeWinStatus(3780U, 800, 35U, &st, &cap, &rate);
    CHECK((st & UKE_BATT_DISCHARGING) != 0U && (st & UKE_BATT_CHARGING) == 0U, "discharging flags");
    CHECK((st & UKE_BATT_POWER_ON_LINE) == 0U && rate < 0, "negative Rate when discharging");

    UkeBattComputeWinStatus(3420U, 300, 3U, &st, &cap, &rate);
    CHECK((st & UKE_BATT_CRITICAL) != 0U, "critical flag <= 5%");

    /* 8. EMA filter + PowerState hysteresis + SOC deadband */
    {
        UKE_BATT_FILTER_STATE fs;
        uke_u32 fOcv = 0, fSoc = 0, fSt = 0, fCap = 0;
        uke_i32 fRate = 0;
        int k;
        for (k = 0; k < (int)sizeof(fs); ++k) ((unsigned char *)&fs)[k] = 0;

        /* Initial discharging sample: 4285 mV, +468 mA -> OCV 4317 mV -> 95% on calibrated 4.41V HV curve */
        UkeBattFilterUpdate(&fs, 4285U, 468, 0U, 0U, 0U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK(fSoc == 95U, "initial filter SOC == 95%");
        CHECK((fSt & UKE_BATT_DISCHARGING) != 0U, "initial discharging");

        /* Transient 1-sample current dip to -20 mA at 4360 mV must NOT flip to POWER_ON_LINE or jump SOC */
        UkeBattFilterUpdate(&fs, 4360U, -20, 0U, 0U, 0U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK((fSt & UKE_BATT_DISCHARGING) != 0U, "deadband preserves discharging");
        CHECK(fSoc == 95U, "1-sample spike does not bounce SOC");

        /* Sustained charging (-900 mA for 2 samples) flips cleanly to CHARGING */
        UkeBattFilterUpdate(&fs, 4360U, -900, 0U, 0U, 0U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        UkeBattFilterUpdate(&fs, 4360U, -900, 0U, 0U, 0U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK((fSt & UKE_BATT_POWER_ON_LINE) != 0U && (fSt & UKE_BATT_CHARGING) != 0U, "sustained charge flips state");

        /* Authoritative PM7550BA USB-C charger present + active overrides noisy BCL IBAT */
        UkeBattFilterUpdate(&fs, 4235U, 1200, 1U, 1U, 1U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK((fSt & UKE_BATT_POWER_ON_LINE) != 0U && (fSt & UKE_BATT_CHARGING) != 0U, "hw charger online+charging");
        CHECK(fRate >= 0, "charging rate non-negative");

        /* A weak source can leave the charger online while the pack supplies the deficit. */
        UkeBattFilterUpdate(&fs, 4235U, 1200, 1U, 1U, 1U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK((fSt & UKE_BATT_POWER_ON_LINE) != 0U && (fSt & UKE_BATT_DISCHARGING) != 0U &&
              (fSt & UKE_BATT_CHARGING) == 0U && fRate < 0, "weak USB reports net battery discharge");

        /* Hardware unplug immediately returns to discharging */
        UkeBattFilterUpdate(&fs, 4235U, 500, 1U, 0U, 0U, &fOcv, &fSoc, &fSt, &fCap, &fRate);
        CHECK((fSt & UKE_BATT_DISCHARGING) != 0U && (fSt & UKE_BATT_POWER_ON_LINE) == 0U, "hw unplug discharging");
    }

    /* 9. PMIC GLINK PMIC_RTR_ADSP_APPS battery & USB PD codec */
    {
        uke_u8 req[UKE_PMIC_REQ_BYTES];
        uke_u8 enReq[UKE_PMIC_NOTIFY_REQ_BYTES];
        uke_u8 rsp[24];
        uke_i32 val = 0;
        UKE_PMIC_BATT_DATA pd;

        memset(&pd, 0, sizeof(pd));
        CHECK(UkePmicBuildGetPropReq(UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY, req) == 24U, "pmic req len");
        CHECK(UkePmicBuildEnableNotifyReq(enReq) == 28U, "pmic enable notify len");

        /* Mock response: owner=32778, type=1, op=0x30, prop=4 (capacity), val=8350 (83.50% -> OEM truncated 83%), rc=0 */
        memset(rsp, 0, sizeof(rsp));
        rsp[0] = (uke_u8)(UKE_PMIC_GLINK_OWNER_BATTMGR & 0xFFU);
        rsp[1] = (uke_u8)((UKE_PMIC_GLINK_OWNER_BATTMGR >> 8U) & 0xFFU);
        rsp[4] = 1U;
        rsp[8] = UKE_PMIC_OP_BATTERY_GET;
        rsp[12] = UKE_PMIC_BATT_PROP_CAPACITY;
        rsp[16] = (uke_u8)(8350U & 0xFFU);
        rsp[17] = (uke_u8)((8350U >> 8U) & 0xFFU);
        CHECK(UkePmicParsePropRsp(rsp, sizeof(rsp), UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY, &val) == 1, "parse pmic cap rsp");
        CHECK(val == 8350, "pmic cap raw 8350");

        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_VOLTAGE_NOW, 4125000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY, val);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CURRENT_NOW, -2500000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_TEMP, 3126);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CHARGE_COUNTER, 6911);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_FULL_DESIGN, 8850000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_FULL_CHARGE, 8635000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_ONLINE, 1);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_VOLTAGE_NOW, 9000000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_CURRENT_NOW, 3000000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_REAL_TYPE, UKE_USB_REAL_TYPE_PD_PPS);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_FASTCHG_MODE, 2);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_APDO_MAX, 45);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_FG1_RSOC, 7905);
        CHECK(pd.SocPercent == 83U && pd.SocCentiPct == 8350U, "OEM truncated UI SoC == 83%");
        CHECK(pd.VoltageMv == 4125U && pd.CurrentMa == 2500, "pmic volt/curr");
        CHECK(pd.ChargeMah == 6911U && pd.DesignMah == 8850U && pd.FullMah == 8635U, "pmic mAh fields");
        CHECK(pd.TempValid == 1U && UkePmicCentiCToTenthsKelvin(pd.TempCentiC) == 3045U, "OEM rounded temp K/10");
        CHECK(pd.AdapterMv == 9000U && pd.AdapterMa == 3000U && pd.AdapterWatts == 27U, "pmic PD 27W");
        CHECK(UkePmicIsFastChargeActive(&pd) == 1U && pd.ApdoMaxWatts == 45U && pd.Fg1RsocCentiPct == 7905U, "fastchg PPS 45W");
        CHECK(pd.ChargePumpValidMask == 0U, "missing charge-pump replies are distinguishable from zero values");
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CP_MODE, 1);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CP_BUS_CURRENT, 1234);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CP_SLAVE_CURRENT, 0);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CP_BUS_VOLTAGE, 8900);
        CHECK(pd.ChargePumpValidMask == 15U && pd.ChargePumpMode == 1U &&
              pd.ChargePumpMainCurrentRaw == 1234U && pd.ChargePumpSlaveCurrentRaw == 0U &&
              pd.ChargePumpBusVoltageRaw == 8900U, "raw charge-pump telemetry and validity");

        memset(&pd, 0, sizeof(pd));
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_ONLINE, 1);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_VOLTAGE_NOW, 5035000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_CURRENT_NOW, (-2147483647 - 1));
        CHECK(pd.AdapterMa == 0U && (pd.ValidMask & (1U << 14)) == 0U, "reject invalid USB current sample");
        CHECK(UkePmicGetAdapterInputMw(&pd) == 0U, "input power requires a valid current sample");
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_CURRENT_NOW, 356000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_INPUT_CURR_LIMIT, 500000);
        CHECK(UkePmicGetAdapterInputMw(&pd) == 1792U, "report 5.035 V x 356 mA precisely");
        CHECK(pd.InputLimitMa == 500U && (pd.ValidMask & (1U << 31)) != 0U, "USB input limit is separate from measured current");
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_USB_GET, UKE_PMIC_USB_PROP_ONLINE, 0);
        CHECK(UkePmicGetAdapterInputMw(&pd) == 0U, "disconnected input power is zero");

        /* OEM 3200 mV shutdown-voltage guard (exact ARM64 battery_psy_get_prop semantics):
         * fresh raw < 100 reports 0%; timed-out raw < 100 holds last SOC iff Vbat > 3200 mV (fallback 3700 mV). */
        CHECK(UkePmicComputeOemSocPercent(50U, 3450U, 2U) == 2U, "shutdown guard holds last SOC above 3200 mV");
        CHECK(UkePmicComputeOemSocPercent(50U, 3120U, 2U) == 0U, "allows 0% below 3200 mV");
        CHECK(UkePmicComputeOemSocPercentEx(50U, 3450U, 2U, 0U) == 0U, "fresh raw < 100 reports 0% directly");
        CHECK(UkePmicComputeOemSocPercentEx(50U, 3200U, 2U, 1U) == 0U, "strictly > 3200 mV required (3200 -> 0%)");
        CHECK(UkePmicComputeOemSocPercentEx(50U, 3201U, 2U, 1U) == 2U, "3201 mV holds last SOC on timeout");
        CHECK(UkePmicComputeOemSocPercentEx(50U, 0U, 3U, 1U) == 3U, "voltage read fallback 3700 mV holds last SOC");

        /* OEM mi,thermal fast-charge current tier selection across all 3 speed modes */
        CHECK(UkePmicSelectThermalLevel(3400, 1U) == 0U, "cool -> level 0 (8200 mA)");
        CHECK(UkePmicSelectThermalLevel(4100, 1U) == 2U, "warm -> level 2 (6800 mA)");
        CHECK(UkePmicSelectThermalLevel(4300, 1U) == 6U, "hot -> level 6 (5200 mA)");
        CHECK(UkePmicSelectThermalLevel(4550, 1U) == 10U, "very hot -> level 10 (2600 mA)");
        CHECK(UkePmicSelectThermalLevelEx(3400, 1U, UKE_CHG_SPEED_COOL) == 8U, "cool mode caps at level 8");
        CHECK(UkePmicSelectThermalLevelEx(3900, 1U, UKE_CHG_SPEED_COOL) == 10U, "cool mode warm -> level 10");
        CHECK(UkePmicSelectThermalLevelEx(4100, 1U, UKE_CHG_SPEED_TURBO) == 0U, "turbo mode keeps level 0 at 41C");
        CHECK(UkePmicSelectThermalLevelEx(4560, 1U, UKE_CHG_SPEED_TURBO) == 10U, "turbo mode hard ceiling >=45.5C");

        /* Charge limit hysteresis & unplug safety */
        {
            uke_u32 pause = 9U, night = 9U;
            UkePmicComputeChargeLimitAction(1U, 79U, 80U, 0U, &pause, &night);
            CHECK(pause == 0U && night == 1U, "79% < 80% keeps charging with OEM night_charging");
            UkePmicComputeChargeLimitAction(1U, 80U, 80U, 0U, &pause, &night);
            CHECK(pause == 1U && night == 1U, "80% hits limit and pauses charging");
            UkePmicComputeChargeLimitAction(1U, 78U, 80U, 1U, &pause, &night);
            CHECK(pause == 1U && night == 1U, "78% stays paused within 3% hysteresis");
            UkePmicComputeChargeLimitAction(1U, 77U, 80U, 1U, &pause, &night);
            CHECK(pause == 0U && night == 1U, "77% resumes charging cleanly");
            UkePmicComputeChargeLimitAction(0U, 85U, 80U, 1U, &pause, &night);
            CHECK(pause == 0U && night == 0U, "unplugging clears pause and night_charging");
            UkePmicComputeChargeLimitAction(1U, 95U, 0U, 1U, &pause, &night);
            CHECK(pause == 0U && night == 0U, "limit off clears pause and night_charging");
        }

        /* Extended OEM fast-charge & handshake properties */
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_SOC_DECIMAL_RATE, 33);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CC_ORIENTATION, 2);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_ADAPTER_SVID, 0x2717);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_NIGHT_CHARGING, 1);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_CHARGE_CONTROL_EN, 1);
        CHECK(pd.SocDecimalRate == 33U && pd.CcOrientation == 2U && pd.AdapterSvid == 0x2717U &&
              pd.NightCharging == 1U && pd.ChargeControlEn == 1U, "extended XM_GET props");

        /* SET_PROPERTY builder & parser */
        CHECK(UkePmicBuildSetPropReq(UKE_PMIC_OP_BATTERY_SET, UKE_PMIC_BATT_PROP_THERMAL_LEVEL, 0U, req) == 24U, "set req len");
        memset(rsp, 0, sizeof(rsp));
        rsp[0] = (uke_u8)(UKE_PMIC_GLINK_OWNER_BATTMGR & 0xFFU);
        rsp[1] = (uke_u8)((UKE_PMIC_GLINK_OWNER_BATTMGR >> 8U) & 0xFFU);
        rsp[4] = 1U;
        rsp[8] = UKE_PMIC_OP_BATTERY_SET;
        rsp[12] = UKE_PMIC_BATT_PROP_THERMAL_LEVEL;
        CHECK(UkePmicParseSetRsp(rsp, sizeof(rsp), UKE_PMIC_OP_BATTERY_SET, UKE_PMIC_BATT_PROP_THERMAL_LEVEL) == 1, "parse set rsp");
    }

    /* 10. Pen dock XM_GET (0x50) properties & atomic 48B v1 volatile dock snapshot */
    {
        UKE_PMIC_BATT_DATA pd;
        UKE_PEN_DOCK_SNAPSHOT snap;
        uke_u64 seq = 0ULL;
        uke_u64 mac = 0ULL;
        uke_wchar macText[18];
        /* Exact 16-byte stray notification captured in pen-pmic-attached.json */
        const uke_u8 stray16[16] = {
            0x0AU, 0x80U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x00U,
            0x07U, 0x00U, 0x00U, 0x00U, 0x50U, 0x00U, 0x00U, 0x00U
        };
        /* Exact 24-byte PEN_MAC_LO response captured in pen-pmic-attached.json */
        const uke_u8 macLoRsp[24] = {
            0x0AU, 0x80U, 0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x00U,
            0x50U, 0x00U, 0x00U, 0x00U, 0x5FU, 0x00U, 0x00U, 0x00U,
            0x32U, 0x50U, 0xDDU, 0xEEU, 0x00U, 0x00U, 0x00U, 0x00U
        };
        uke_i32 val = 0;

        CHECK(sizeof(UKE_PEN_DOCK_SNAPSHOT) == UKE_PEN_DOCK_SNAPSHOT_BYTES, "dock snapshot is exactly 48 bytes");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Version) == 0U, "snap Version @ 0");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Size) == 4U, "snap Size @ 4");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, ValidMask) == 8U, "snap ValidMask @ 8");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, MacLo) == 12U, "snap MacLo @ 12");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, MacHi) == 16U, "snap MacHi @ 16");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Soc) == 20U, "snap Soc @ 20");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Hall3) == 24U, "snap Hall3 @ 24");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Hall4) == 28U, "snap Hall4 @ 28");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, Sequence) == 32U, "snap Sequence @ 32");
        CHECK(offsetof(UKE_PEN_DOCK_SNAPSHOT, InterruptTime100ns) == 40U, "snap InterruptTime100ns @ 40");

        /* Stray 16B notification rejected; real 24B PEN_MAC_LO response accepted */
        CHECK(UkePmicParsePropRsp(stray16, sizeof(stray16), UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_LO, &val) == 0,
              "reject 16B stray notification");
        CHECK(UkePmicParsePropRsp(macLoRsp, sizeof(macLoRsp), UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_LO, &val) == 1,
              "accept live PEN_MAC_LO response");
        CHECK((uke_u32)val == 0xEEDD5032U, "live PEN_MAC_LO == 0xEEDD5032");

        /* Apply all 5 attached-pen properties from pen-pmic-attached.json */
        memset(&pd, 0, sizeof(pd));
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_LO, (uke_i32)0xEEDD5032U);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_HI, 0x7061);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_SOC, 97);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL3, 0);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL4, 1);
        CHECK(pd.PenValidMask == UKE_PEN_VALID_ALL, "all 5 pen props valid");
        CHECK(UkePmicGetPenMac(&pd, &mac) == 1 && mac == 0x7061EEDD5032ULL, "combined pen MAC");
        CHECK(UkePmicFormatPenMac(mac, macText) == 17 && wcscmp(macText, L"70:61:EE:DD:50:32") == 0, "canonical MAC format");

        /* Build atomic 48B snapshot & verify freshness bounds (10s window) */
        UkePmicBuildPenDockSnapshot(&pd, &seq, 500000000ULL, &snap);
        CHECK(snap.Version == 1U && snap.Size == 48U && snap.ValidMask == UKE_PEN_VALID_ALL, "snap header");
        CHECK(snap.MacLo == 0xEEDD5032U && snap.MacHi == 0x7061U && snap.Soc == 97U && snap.Hall3 == 0U && snap.Hall4 == 1U, "snap payload");
        CHECK(snap.Sequence == 1ULL && seq == 1ULL && snap.InterruptTime100ns == 500000000ULL, "snap seq & time");
        CHECK(UkePmicValidatePenDockSnapshot(&snap, 500000000ULL) == 1, "fresh at t=0");
        CHECK(UkePmicValidatePenDockSnapshot(&snap, 500000000ULL + UKE_PEN_DOCK_MAX_AGE_100NS) == 1, "fresh at exact 10s");
        CHECK(UkePmicValidatePenDockSnapshot(&snap, 500000000ULL + UKE_PEN_DOCK_MAX_AGE_100NS + 1ULL) == 0, "stale at 10s+100ns");
        CHECK(UkePmicValidatePenDockSnapshot(&snap, 499999999ULL) == 0, "future timestamp rejected");

        /* Sequence wrap skips 0 */
        seq = 0xFFFFFFFFFFFFFFFFULL;
        UkePmicBuildPenDockSnapshot(&pd, &seq, 600000000ULL, &snap);
        CHECK(snap.Sequence == 1ULL && seq == 1ULL, "64-bit wrap skips zero sequence");

        /* D0Exit/ReleaseHardware cleared snapshot has sequence=0 and fails validation */
        UkePmicClearPenDockSnapshot(&snap);
        CHECK(snap.Version == 1U && snap.Size == 48U && snap.Sequence == 0ULL && snap.ValidMask == 0U, "cleared snap");
        CHECK(UkePmicValidatePenDockSnapshot(&snap, 600000000ULL) == 0, "cleared snap invalid");

        /* Out-of-range pen properties are rejected and never set their valid bit */
        memset(&pd, 0, sizeof(pd));
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_HI, 0x10000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_SOC, 101);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL3, 2);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL4, -1);
        CHECK(pd.PenValidMask == 0U, "out-of-range pen props rejected");
        CHECK(UkePmicIsValidPenMac(0ULL) == 0 && UkePmicIsValidPenMac(0xFFFFFF123456ULL) == 0, "placeholder MACs rejected");

        /* Wireless TX charging detection & dock MAC rearm on Hall3 detach */
        memset(&pd, 0, sizeof(pd));
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_LO, (uke_i32)0xEEDD5032U);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_MAC_HI, 0x7061);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL3, 0);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_TX_STATE, (uke_i32)UKE_PMIC_PEN_TX_STATE_CHARGING);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_TX_VOLTAGE, 5000);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_TX_CURRENT, 120);
        CHECK(UkePmicIsPenCharging(&pd) == 1U, "docked + TX 201 + V>0 + I>0 => charging=1");
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_TX_CURRENT, 0);
        CHECK(UkePmicIsPenCharging(&pd) == 0U, "zero TX current => charging=0");
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_TX_CURRENT, 120);
        UkePmicApplyPropValue(&pd, UKE_PMIC_OP_XM_GET, UKE_PMIC_XM_PROP_PEN_HALL3, 1);
        CHECK(UkePmicIsPenCharging(&pd) == 0U, "detached Hall3=1 => charging=0");
        CHECK((pd.PenValidMask & UKE_PEN_VALID_MAC) == 0U && pd.PenMacLo == 0U && pd.PenMacHi == 0U,
              "Hall3=1 detach clears cached MAC for dock rearm");
    }

    /* PMIC GLINK PAN Alt-Mode protocol (owner 32780 -> A740_DP_ALTMODE_EVENT) */
    {
        uke_u8 req[UKE_PMIC_PAN_REQ_BYTES];
        uke_u8 notif[UKE_PMIC_PAN_NOTIFY_BYTES];
        UKE_PMIC_PAN_EVENT pev;
        uke_u32 packed;

        CHECK(UkePmicBuildPanReq(UKE_PMIC_PAN_CMD_ENABLE, req) == 24U, "PAN enable req 24B");
        CHECK(req[0] == (32780U & 0xFFU) && req[8] == 0x15U && req[12] == 0x10U && req[16] == 0U, "PAN enable wire bytes");
        CHECK(UkePmicBuildPanReq(UKE_PMIC_PAN_CMD_ACK, req) == 24U && req[12] == 0x11U, "PAN ack req bytes");

        /* Normal CC1, 2-lane DP Pin D (4), HPD=1 */
        memset(notif, 0, sizeof(notif));
        notif[0] = (32780U & 0xFFU); notif[1] = (32780U >> 8U) & 0xFFU;
        notif[4] = 2U; /* kNotification */
        notif[8] = 0x16U; notif[9] = 0x00U; notif[10] = 0x01U; notif[11] = 0xFFU; /* (0xFF01<<16)|0x16 */
        notif[12] = 0U; notif[13] = 0U; notif[14] = 3U; notif[20] = 0x44U; /* HPD=1 | pin=4 */
        CHECK(UkePmicParsePanNotify(notif, sizeof(notif), &pev) == 1, "parse DP 2-lane normal");
        CHECK(pev.svid == 0xFF01U && pev.rawOrient == 0U && pev.mux == 3U && pev.pin == 4U && pev.hpd == 1U && pev.irq == 0U, "PAN 2-lane fields");
        packed = UkePmicPackDpAltModeEvent(&pev);
        CHECK(((packed >> 24U) & 0xFFU) == 0x5AU && ((packed >> 4U) & 3U) == 1U && ((packed >> 6U) & 0xFU) == 3U &&
              ((packed >> 10U) & 0x3FU) == 4U && ((packed >> 16U) & 1U) == 1U && ((packed >> 17U) & 1U) == 0U, "packed DP normal");

        /* Reverse CC2, 4-lane DP Pin C (3), short HPD IRQ=1 */
        notif[13] = 1U; notif[14] = 2U; notif[20] = 0xC3U; /* IRQ|HPD|pin=3 */
        CHECK(UkePmicParsePanNotify(notif, sizeof(notif), &pev) == 1, "parse DP 4-lane reverse irq");
        packed = UkePmicPackDpAltModeEvent(&pev);
        CHECK(((packed >> 4U) & 3U) == 2U && ((packed >> 6U) & 0xFU) == 2U && ((packed >> 10U) & 0x3FU) == 3U &&
              ((packed >> 16U) & 1U) == 1U && ((packed >> 17U) & 1U) == 1U, "packed DP reverse irq");

        /* USB-only disconnect (non-DP SVID, orient=2, mux=1) */
        notif[10] = 0U; notif[11] = 0U; notif[13] = 2U; notif[14] = 1U; notif[20] = 0xFFU;
        CHECK(UkePmicParsePanNotify(notif, sizeof(notif), &pev) == 1 && pev.pin == 0U && pev.hpd == 0U, "parse USB-only clears DP fields");
        packed = UkePmicPackDpAltModeEvent(&pev);
        CHECK(((packed >> 4U) & 3U) == 0U && ((packed >> 6U) & 0xFU) == 1U && ((packed >> 16U) & 1U) == 0U, "packed disconnect");
    }

    /* 11. PMIC GLINK UCSI (owner 32779) builder & parser */
    {
        uke_u8 ucsiReadReq[UKE_PMIC_UCSI_READ_REQ_BYTES];
        uke_u8 ucsiMsg[UKE_PMIC_UCSI_MAX_MSG_BYTES];
        uke_u8 msgIn[16];
        uke_u32 bufBytes = 0U, ver = 0U, cci = 0U, rc = 99U;

        CHECK(UkePmicBuildUcsiReadReq(ucsiReadReq) == 12U, "UCSI read req 12B");
        CHECK(ucsiReadReq[0] == (32779U & 0xFFU) && ucsiReadReq[1] == ((32779U >> 8U) & 0xFFU) &&
              ucsiReadReq[4] == 1U && ucsiReadReq[8] == 0x11U, "UCSI read req wire bytes");

        CHECK(UkePmicBuildUcsiWriteReq(32U, UKE_UCSI_CMD_PPM_RESET, ucsiMsg) == 0U, "UCSI reject invalid bufBytes");
        CHECK(UkePmicBuildUcsiWriteReq(UKE_PMIC_UCSI_BUF_V1, UKE_UCSI_CMD_ENABLE_ALL, ucsiMsg) == 64U, "UCSI v1 write 64B");
        CHECK(ucsiMsg[0] == (32779U & 0xFFU) && ucsiMsg[8] == 0x12U &&
              ucsiMsg[20] == 0x05U && ucsiMsg[22] == 0xE7U && ucsiMsg[23] == 0xDBU, "UCSI v1 write enable_all control");

        CHECK(UkePmicBuildUcsiWriteReq(UKE_PMIC_UCSI_BUF_V2, UKE_UCSI_CMD_GET_ALTMODES_SOP, ucsiMsg) == 544U, "UCSI v2 write 544B");
        CHECK(ucsiMsg[20] == 0x0CU && ucsiMsg[22] == 0x01U && ucsiMsg[23] == 0x01U && ucsiMsg[25] == 0x01U, "UCSI v2 write altmodes control");

        /* Parse 64B read response */
        memset(ucsiMsg, 0, sizeof(ucsiMsg));
        ucsiMsg[0] = (32779U & 0xFFU); ucsiMsg[1] = (32779U >> 8U) & 0xFFU;
        ucsiMsg[4] = 1U; ucsiMsg[8] = 0x11U;
        ucsiMsg[12] = 0x20U; ucsiMsg[13] = 0x01U; /* version 0x0120 */
        ucsiMsg[16] = 0x02U; ucsiMsg[19] = 0x80U; /* CCI = 0x80000002 */
        ucsiMsg[28] = 0xAAU; ucsiMsg[43] = 0x55U; /* msgIn[0], msgIn[15] */
        CHECK(UkePmicParseUcsiReadRsp(ucsiMsg, 64U, &bufBytes, &ver, &cci, msgIn) == 1, "UCSI v1 read rsp ok");
        CHECK(bufBytes == 48U && ver == 0x0120U && cci == 0x80000002U && msgIn[0] == 0xAAU && msgIn[15] == 0x55U, "UCSI v1 read rsp fields");

        /* rc != 0 rejected */
        ucsiMsg[60] = 1U;
        CHECK(UkePmicParseUcsiReadRsp(ucsiMsg, 64U, &bufBytes, &ver, &cci, msgIn) == 0, "UCSI v1 rc!=0 rejected");

        /* Parse 544B read response */
        memset(ucsiMsg, 0, sizeof(ucsiMsg));
        ucsiMsg[0] = (32779U & 0xFFU); ucsiMsg[1] = (32779U >> 8U) & 0xFFU;
        ucsiMsg[4] = 1U; ucsiMsg[8] = 0x11U;
        ucsiMsg[12] = 0x00U; ucsiMsg[13] = 0x02U; /* version 0x0200 */
        ucsiMsg[19] = 0x20U; /* CCI = 0x20000000 (ACK_COMPLETE) */
        ucsiMsg[28] = 0x04U;
        CHECK(UkePmicParseUcsiReadRsp(ucsiMsg, 544U, &bufBytes, &ver, &cci, msgIn) == 1, "UCSI v2 read rsp ok");
        CHECK(bufBytes == 528U && ver == 0x0200U && cci == 0x20000000U && msgIn[0] == 0x04U, "UCSI v2 read rsp fields");

        /* Write response */
        memset(ucsiMsg, 0, 16U);
        ucsiMsg[0] = (32779U & 0xFFU); ucsiMsg[1] = (32779U >> 8U) & 0xFFU;
        ucsiMsg[4] = 1U; ucsiMsg[8] = 0x12U; ucsiMsg[12] = 0U;
        CHECK(UkePmicParseUcsiWriteRsp(ucsiMsg, 16U, &rc) == 1 && rc == 0U, "UCSI write rsp rc=0");
        ucsiMsg[12] = 5U;
        CHECK(UkePmicParseUcsiWriteRsp(ucsiMsg, 16U, &rc) == 1 && rc == 5U, "UCSI write rsp rc=5");

        /* Notify */
        memset(ucsiMsg, 0, 24U);
        ucsiMsg[0] = (32779U & 0xFFU); ucsiMsg[1] = (32779U >> 8U) & 0xFFU;
        ucsiMsg[4] = 2U; ucsiMsg[8] = 0x13U;
        ucsiMsg[12] = 0x02U; ucsiMsg[15] = 0x80U;
        CHECK(UkePmicIsUcsiNotify(ucsiMsg, 24U, &cci) == 1 && cci == 0x80000002U, "UCSI notify parsed");
    }

    TestCapacityFreshness();
    TestTimedFallbackAndGlinkGeneration();
    TestWarmBclAfterGlinkStall();
    TestSharedChannelDispatch();
    TestCapacityTagAndNotify();
    TestOneShotPollDelay();

    printf("UKE_BATTERY_HOST_TEST=PASS (%d assertions passed)\n", g_AssertCount);
    return 0;
}
