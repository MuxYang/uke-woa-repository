// SPDX-License-Identifier: MIT
#include "uke_battery_hw.h"

typedef struct _UKE_OCV_POINT {
    uke_u32 OcvMv;
    uke_u32 SocPct;
} UKE_OCV_POINT;

/*
 * 4.41 V HV Li-poly OCV->SOC fallback table (used only before ADSP PMIC GLINK attaches),
 * anchored to live Pad 7 OEM fuel-gauge readings: 3863 mV=41%, 3882 mV=49%, 4130 mV=85%.
 */
static const UKE_OCV_POINT g_UkeOcvTable[] = {
    { 3400U,   0U },
    { 3550U,   5U },
    { 3680U,  10U },
    { 3740U,  20U },
    { 3800U,  30U },
    { 3863U,  41U },
    { 3882U,  49U },
    { 3940U,  60U },
    { 4010U,  70U },
    { 4085U,  80U },
    { 4130U,  85U },
    { 4215U,  90U },
    { 4390U, 100U }
};

int UkeBclDecodeVbatMv(uke_u8 digMajor, const uke_u8 rawBytes[2], uke_u32 *outMv)
{
    if (rawBytes == 0 || outMv == 0) {
        return 0;
    }

    if (digMajor <= 4U) {
        uke_u32 raw8 = (uke_u32)rawBytes[0];
        if (raw8 == UKE_BCL_VBAT_INVALID_V4) {
            return 0;
        }
        *outMv = (raw8 * 49827U) / 1000U;
        return 1;
    } else {
        uke_u32 raw16 = ((uke_u32)rawBytes[0]) | (((uke_u32)rawBytes[1]) << 8U);
        if (raw16 == UKE_BCL_VBAT_INVALID_V5) {
            return 0;
        }
        *outMv = (uke_u32)(((uke_u64)raw16 * 194637ULL) / 1000000ULL);
        return 1;
    }
}

int UkeBclDecodeIbatMa(
    uke_u8 digMajor,
    uke_u8 subtype,
    uke_u32 ibatScaleFactor,
    const uke_u8 rawBytes[2],
    uke_i32 *outMa
)
{
    uke_i64 factor;

    if (rawBytes == 0 || outMa == 0) {
        return 0;
    }

    factor = (ibatScaleFactor != 0U) ? (uke_i64)ibatScaleFactor : (uke_i64)UKE_BCL_DEFAULT_IBAT_SCALE_FACTOR;

    if (digMajor >= 5U) {
        uke_u16 u16Val = (uke_u16)(((uke_u16)rawBytes[0]) | (((uke_u16)rawBytes[1]) << 8U));
        uke_i32 raw16 = (uke_i32)((uke_i64)(uke_i32)(signed short)u16Val);
        uke_i64 mult = (subtype >= 3U) ? 61037LL : 366220LL;
        if (raw16 == 0) {
            *outMa = 0;
            return 1;
        }
        *outMa = (uke_i32)(((uke_i64)raw16 * mult) / 1000000LL);
        return 1;
    } else {
        uke_i32 raw8 = (uke_i32)(signed char)rawBytes[0];
        uke_i64 mult = (digMajor == 4U) ? 93753LL : 78127LL;
        if (rawBytes[0] == 0U) {
            *outMa = 0;
            return 1;
        }
        *outMa = (uke_i32)(((uke_i64)raw8 * factor * mult) / 10000LL);
        return 1;
    }
}

uke_u32 UkeBattEstimateOcvMv(uke_u32 vbatMv, uke_i32 ibatMa)
{
    /*
     * BCL ibatMa convention (matches bcl_pmic5.ko):
     *   ibatMa < 0 -> charging (Vbat > Ocv, subtract |I|*Rint)
     *   ibatMa > 0 -> discharging (Vbat < Ocv, add I*Rint)
     */
    uke_i64 ocv = (uke_i64)vbatMv + (((uke_i64)ibatMa * (uke_i64)UKE_BATT_RINT_MOHM) / 1000LL);
    if (ocv < 3000LL) {
        ocv = 3000LL;
    } else if (ocv > 4500LL) {
        ocv = 4500LL;
    }
    return (uke_u32)ocv;
}

uke_u32 UkeBattOcvToSocPercent(uke_u32 ocvMv)
{
    const uke_u32 n = (uke_u32)(sizeof(g_UkeOcvTable) / sizeof(g_UkeOcvTable[0]));
    uke_u32 i;

    if (ocvMv <= g_UkeOcvTable[0].OcvMv) {
        return g_UkeOcvTable[0].SocPct;
    }
    if (ocvMv >= g_UkeOcvTable[n - 1U].OcvMv) {
        return g_UkeOcvTable[n - 1U].SocPct;
    }

    for (i = 0U; i + 1U < n; ++i) {
        uke_u32 v0 = g_UkeOcvTable[i].OcvMv;
        uke_u32 v1 = g_UkeOcvTable[i + 1U].OcvMv;
        if (ocvMv >= v0 && ocvMv <= v1) {
            uke_u32 s0 = g_UkeOcvTable[i].SocPct;
            uke_u32 s1 = g_UkeOcvTable[i + 1U].SocPct;
            uke_u32 dv = v1 - v0;
            if (dv == 0U) {
                return s0;
            }
            return s0 + (((ocvMv - v0) * (s1 - s0)) / dv);
        }
    }
    return 100U;
}

uke_u32 UkeBattCapacityMwh(uke_u32 fullMwh, uke_u32 socCentiPct)
{
    uke_u32 clampedSoc = (socCentiPct > 10000U) ? 10000U : socCentiPct;
    /* Round up at the mWh boundary so Windows' percentage truncation cannot
     * turn an exact gauge percentage into the preceding whole percent. */
    return (uke_u32)((((uke_u64)fullMwh * clampedSoc) + 9999ULL) / 10000ULL);
}

uke_u32 UkeBattNextPollDelayMs(uke_u64 ageMs, int coreRefreshPending)
{
    uke_u32 intervalMs = coreRefreshPending ? UKE_BATT_NOTIFY_MIN_MS : UKE_BATT_POLL_INTERVAL_MS;
    return ageMs < intervalMs ? intervalMs - (uke_u32)ageMs : 1U;
}

uke_u32 UkeBattEstimateRuntimeSeconds(
    uke_u32 capacityMwh, uke_u32 powerState, uke_i32 rateMw, uke_i32 atRateMw, uke_i32 gaugeSeconds)
{
    const uke_u32 unknown = 0xFFFFFFFFU; /* BATTERY_UNKNOWN_TIME */
    uke_i32 drainMw = atRateMw;
    uke_u64 seconds;

    if (atRateMw >= 0) {
        if (atRateMw != 0 || (powerState & UKE_BATT_DISCHARGING) == 0U) {
            return unknown;
        }
        drainMw = rateMw;
    }
    if (drainMw >= 0) {
        return gaugeSeconds > 0 ? (uke_u32)gaugeSeconds : unknown;
    }
    seconds = ((uke_u64)capacityMwh * 3600ULL) / (uke_u64)(-(uke_i64)drainMw);
    return seconds < unknown ? (uke_u32)seconds : unknown;
}

void UkeBattComputeWinStatus(
    uke_u32 vbatMv,
    uke_i32 ibatMa,
    uke_u32 socPct,
    uke_u32 *outPowerState,
    uke_u32 *outCapacityMwh,
    uke_i32 *outRateMw
)
{
    uke_u32 clampedSoc = (socPct > 100U) ? 100U : socPct;
    uke_u32 capMwh = UkeBattCapacityMwh(UKE_BATT_FULL_CAP_MWH, clampedSoc * 100U);
    /* Windows BATTERY_STATUS.Rate sign: >0 charging, <0 discharging (opposite of BCL ibatMa) */
    uke_i32 rateMw = (uke_i32)((-(uke_i64)ibatMa * (uke_i64)vbatMv) / 1000LL);
    uke_u32 state;

    if (ibatMa < -UKE_BATT_CHG_THRESHOLD_MA) {
        state = UKE_BATT_POWER_ON_LINE;
        if (clampedSoc < 100U) {
            state |= UKE_BATT_CHARGING;
        }
    } else if (ibatMa > UKE_BATT_CHG_THRESHOLD_MA) {
        state = UKE_BATT_DISCHARGING;
        if (clampedSoc <= 5U) {
            state |= UKE_BATT_CRITICAL;
        }
    } else {
        state = (vbatMv >= 4350U) ? UKE_BATT_POWER_ON_LINE : UKE_BATT_DISCHARGING;
    }

    if (outPowerState != 0) {
        *outPowerState = state;
    }
    if (outCapacityMwh != 0) {
        *outCapacityMwh = capMwh;
    }
    if (outRateMw != 0) {
        *outRateMw = rateMw;
    }
}

static uke_u32 UkeBattChargerPowerState(
    uke_u32 usbPresent,
    uke_u32 chargerActive,
    uke_u32 netDischarging,
    uke_u32 socPct
)
{
    if (usbPresent == 0U || netDischarging != 0U) {
        uke_u32 flags = UKE_BATT_DISCHARGING;
        if (usbPresent != 0U) {
            flags |= UKE_BATT_POWER_ON_LINE;
        }
        if (socPct <= 5U) {
            flags |= UKE_BATT_CRITICAL;
        }
        return flags;
    }
    if (chargerActive != 0U && socPct < 100U) {
        return UKE_BATT_POWER_ON_LINE | UKE_BATT_CHARGING;
    }
    return UKE_BATT_POWER_ON_LINE;
}

uke_u32 UkeBattLearnedCapacityMwh(uke_u32 learnedMwh, uke_u32 reportedMah)
{
    uke_u32 reportedMwh, difference;
    if (reportedMah < 2000U || reportedMah > 20000U) {
        return learnedMwh;
    }
    reportedMwh = (reportedMah * UKE_BATT_NOMINAL_MV + 500U) / 1000U;
    difference = reportedMwh > learnedMwh ? reportedMwh - learnedMwh : learnedMwh - reportedMwh;
    return difference >= (learnedMwh + 99U) / 100U ? reportedMwh : learnedMwh;
}

uke_u32 UkeBattTagForCapacity(
    uke_u32 tag, uke_u32 oldFull, uke_u32 oldDesign, uke_u32 full, uke_u32 design)
{
    if (full != oldFull || design != oldDesign) {
        if (++tag == 0U) {
            tag = 1U;
        }
    }
    return tag;
}

int UkeBattStatusOutsideLimits(
    uke_u32 power, uke_u32 capacity, uke_u32 wantedPower, uke_u32 low, uke_u32 high)
{
    return power != wantedPower || (capacity != 0xFFFFFFFFU && (capacity <= low || capacity >= high));
}

int UkeBattShouldNotify(
    uke_u32 tag, uke_u32 power, uke_u32 capacity,
    uke_u32 lastTag, uke_u32 lastPower, uke_u32 lastCapacity,
    int active, int pending, uke_u32 wantedPower, uke_u32 low, uke_u32 high)
{
    return tag != lastTag || power != lastPower ||
        ((capacity == 0xFFFFFFFFU) != (lastCapacity == 0xFFFFFFFFU)) ||
        (active && (pending || (capacity != lastCapacity &&
                               UkeBattStatusOutsideLimits(power, capacity, wantedPower, low, high))));
}

void UkeBattFilterAnchor(UKE_BATT_FILTER_STATE *state, uke_u32 socPct, uke_u32 powerState)
{
    UKE_BATT_FILTER_STATE aligned = { 0 };
    aligned.Initialized = 1U;
    aligned.StableSocPercent = socPct;
    aligned.StablePowerState = powerState;
    *state = aligned;
}

#define UKE_BATT_SOC_PPM_FULL          1000000U
#define UKE_BATT_COULOMB_MAX_GAP_MS     180000U
#define UKE_BATT_REST_MIN_MS             60000U
#define UKE_BATT_COULOMB_MAX_MA          20000

void UkeBattCoulombAnchor(UKE_BATT_COULOMB_STATE *state, uke_u32 socCentiPct,
    uke_u64 nowMs, uke_i32 ibatMa, int currentValid, int canCharge)
{
    UKE_BATT_COULOMB_STATE fresh = { 0 };

    fresh.SocPpm = socCentiPct <= 10000U ? socCentiPct * 100U : UKE_BATT_SOC_PPM_FULL;
    fresh.Anchored = 1;
    fresh.LastSampleMs = nowMs;
    fresh.LastValidMs = nowMs;
    fresh.PreviousMa = ibatMa < 0 && !canCharge ? 0 : ibatMa;
    fresh.HasCurrent = currentValid && ibatMa >= -UKE_BATT_COULOMB_MAX_MA &&
        ibatMa <= UKE_BATT_COULOMB_MAX_MA;
    *state = fresh;
}

uke_u32 UkeBattCoulombUpdate(UKE_BATT_COULOMB_STATE *state, uke_u32 fullMah, uke_u64 nowMs,
    uke_u32 vbatMv, uke_i32 ibatMa, int currentValid, int canCharge)
{
    uke_u64 gap = nowMs - state->LastSampleMs;
    uke_u32 elapsedMs = gap <= UKE_BATT_COULOMB_MAX_GAP_MS ? (uke_u32)gap : 0U;
    uke_i32 current = ibatMa < 0 && !canCharge ? 0 : ibatMa;
    uke_i64 soc = (uke_i64)state->SocPpm;
    int continuous;

    currentValid = currentValid && ibatMa >= -UKE_BATT_COULOMB_MAX_MA && ibatMa <= UKE_BATT_COULOMB_MAX_MA;
    continuous = currentValid && state->HasCurrent && elapsedMs != 0U;
    if (fullMah == 0U) {
        fullMah = UKE_BATT_FALLBACK_FULL_MAH;
    }
    if (fullMah != state->FullMah) {
        state->FullMah = fullMah;
        state->Remainder = 0;
    }
    if (continuous) {
        /* Trapezoidal integration of two valid signed BCL samples.
         * Keep the division remainder so short intervals retain their charge. */
        uke_i64 previous = state->PreviousMa < 0 && !canCharge ? 0 : state->PreviousMa;
        uke_i64 denominator = (uke_i64)fullMah * 7200000LL;
        uke_i64 delta = state->Remainder -
            (previous + current) * elapsedMs * UKE_BATT_SOC_PPM_FULL;
        soc += delta / denominator;
        state->Remainder = delta % denominator;
    }
    state->HasCurrent = currentValid;
    state->PreviousMa = current;
    state->LastSampleMs = nowMs;
    if (currentValid) {
        state->LastValidMs = nowMs;
    }

    if (continuous && vbatMv != 0U && ibatMa >= -150 && ibatMa <= 150) {
        if (state->RestMs < UKE_BATT_REST_MIN_MS) {
            state->RestMs += elapsedMs;
        } else {
            uke_i64 target = (uke_i64)UkeBattOcvToSocPercent(UkeBattEstimateOcvMv(vbatMv, ibatMa)) * 10000LL;
            uke_i64 step = (uke_i64)elapsedMs / 30LL; /* at most 0.2 percentage points per minute */
            if (target < soc) {
                soc = target > soc - step ? target : soc - step;
            } else if (canCharge && ibatMa < -UKE_BATT_CHG_THRESHOLD_MA) {
                soc = target < soc + step ? target : soc + step;
            }
        }
    } else {
        state->RestMs = 0U;
    }

    if (currentValid && ibatMa >= 0 && vbatMv != 0U && vbatMv <= 3200U &&
        UkeBattEstimateOcvMv(vbatMv, ibatMa) <= 3400U) {
        if (state->LowVoltageSamples < 2U) {
            ++state->LowVoltageSamples;
        }
        if (state->LowVoltageSamples >= 2U && soc > 50000LL) {
            soc = 50000LL;
            state->Remainder = 0;
        }
    } else {
        state->LowVoltageSamples = 0U;
    }
    if (soc <= 0 || soc >= UKE_BATT_SOC_PPM_FULL) {
        soc = soc <= 0 ? 0 : UKE_BATT_SOC_PPM_FULL;
        if ((soc == 0 && state->Remainder < 0) || (soc != 0 && state->Remainder > 0)) {
            state->Remainder = 0;
        }
    }
    state->SocPpm = (uke_u32)soc;
    return state->SocPpm / 100U;
}

static void UkeBattStepFallbackSoc(
    UKE_BATT_FILTER_STATE *state, uke_u32 targetSoc, uke_u32 rawOcv, int chargingConfirmed, uke_u32 elapsedMs)
{
    uke_i32 gap = (uke_i32)targetSoc - (uke_i32)state->StableSocPercent;
    uke_i32 direction = 0;
    uke_u32 periodMs = 24000U;

    if (gap < 0 && (state->StablePowerState & UKE_BATT_DISCHARGING) != 0U) {
        direction = -1;
        if ((gap <= -8 && UkeBattOcvToSocPercent(rawOcv) < targetSoc + 3U) ||
            (rawOcv <= 3450U && gap <= -3)) {
            periodMs = 6000U;
        }
    } else if (gap > 0 && chargingConfirmed &&
               (state->StablePowerState & (UKE_BATT_CHARGING | UKE_BATT_DISCHARGING)) == UKE_BATT_CHARGING) {
        direction = 1;
        periodMs = 18000U;
    }

    if (direction != state->SocStepDirection || direction == 0) {
        state->SocStepMs = 0U;
    }
    state->SocStepDirection = direction;
    if (direction != 0) {
        uke_u32 distance = (uke_u32)(gap * direction);
        uke_u32 steps;
        state->SocStepMs += elapsedMs;
        steps = state->SocStepMs / periodMs;
        if (steps >= distance) {
            state->StableSocPercent = targetSoc;
            state->SocStepMs = 0U;
        } else {
            state->StableSocPercent = (uke_u32)((uke_i32)state->StableSocPercent + direction * (uke_i32)steps);
            state->SocStepMs %= periodMs;
        }
    }
}

void UkeBattFilterUpdateElapsed(
    UKE_BATT_FILTER_STATE *state,
    uke_u32 vbatMv,
    uke_i32 ibatMa,
    uke_u32 hwChargerValid,
    uke_u32 hwUsbPresent,
    uke_u32 hwChgrActive,
    uke_u64 elapsedMs,
    uke_u32 *outOcvMv,
    uke_u32 *outSocPct,
    uke_u32 *outPowerState,
    uke_u32 *outCapacityMwh,
    uke_i32 *outRateMw
)
{
    uke_u32 rawOcv = UkeBattEstimateOcvMv(vbatMv, ibatMa);
    /* Bound the influence of an isolated sample after a long scheduling gap. */
    uke_u32 dt = elapsedMs > 60000ULL ? 60000U : (uke_u32)elapsedMs;
    uke_u32 filtOcv;
    uke_i32 filtIbat;
    uke_u32 targetSoc;
    uke_u32 capMwh;
    uke_i32 rateMw;

    if (state == 0) {
        uke_u32 rawSoc = UkeBattOcvToSocPercent(rawOcv);
        if (outOcvMv != 0) {
            *outOcvMv = rawOcv;
        }
        if (outSocPct != 0) {
            *outSocPct = rawSoc;
        }
        UkeBattComputeWinStatus(vbatMv, ibatMa, rawSoc, outPowerState, outCapacityMwh, outRateMw);
        return;
    }

    if (state->HasHistory == 0U) {
        state->FilteredOcvMv16 = rawOcv * 16U;
        state->FilteredIbatMa16 = ibatMa * 16;
        if (state->Initialized == 0U) {
            state->StableSocPercent = UkeBattOcvToSocPercent(rawOcv);
        }
        if (hwChargerValid != 0U) {
            state->StablePowerState = UkeBattChargerPowerState(
                hwUsbPresent, hwChgrActive != 0U || ibatMa < -50, ibatMa > 150, state->StableSocPercent);
        } else {
            UkeBattComputeWinStatus(vbatMv, ibatMa, state->StableSocPercent, &state->StablePowerState, 0, 0);
        }
        state->ConsecChgSamples = 0U;
        state->ConsecDischgSamples = 0U;
        state->HasHistory = 1U;
        state->Initialized = 1U;
        filtOcv = rawOcv;
        filtIbat = ibatMa;
    } else {
        /* Nominal 3s samples retain the original 1/8 OCV and 1/4 IBAT weights. */
        state->FilteredOcvMv16 = (uke_u32)(((uke_u64)state->FilteredOcvMv16 * 21000U +
            (uke_u64)rawOcv * 16U * dt + (21000U + dt) / 2U) / (21000U + dt));
        state->FilteredIbatMa16 = (uke_i32)(((uke_i64)state->FilteredIbatMa16 * 9000 +
            (uke_i64)ibatMa * 16 * dt) / (uke_i64)(9000U + dt));
        filtOcv = (state->FilteredOcvMv16 + 8U) / 16U;
        filtIbat = state->FilteredIbatMa16 / 16;

        if (ibatMa < -150) {
            if (state->ConsecChgSamples < 2U) ++state->ConsecChgSamples;
            state->ConsecDischgSamples = 0U;
        } else if (ibatMa > 150) {
            if (state->ConsecDischgSamples < 2U) ++state->ConsecDischgSamples;
            state->ConsecChgSamples = 0U;
        } else {
            state->ConsecChgSamples = 0U;
            state->ConsecDischgSamples = 0U;
        }

        if (hwChargerValid != 0U) {
            state->StablePowerState = UkeBattChargerPowerState(
                hwUsbPresent, hwChgrActive != 0U || filtIbat < -50,
                state->ConsecDischgSamples >= 2U && filtIbat > 50, state->StableSocPercent);
        } else {
            /* Fallback hysteresis on IBAT when hardware charger registers are unavailable. */
            if (filtIbat < -150 || state->ConsecChgSamples >= 2U) {
                state->StablePowerState = UKE_BATT_POWER_ON_LINE;
                if (state->StableSocPercent < 100U) {
                    state->StablePowerState |= UKE_BATT_CHARGING;
                }
            } else if (filtIbat > 150 || state->ConsecDischgSamples >= 2U) {
                state->StablePowerState = UKE_BATT_DISCHARGING;
                if (state->StableSocPercent <= 5U) {
                    state->StablePowerState |= UKE_BATT_CRITICAL;
                }
            } else if ((state->StablePowerState & UKE_BATT_POWER_ON_LINE) != 0U) {
                state->StablePowerState = UKE_BATT_POWER_ON_LINE;
                if (state->StableSocPercent < 100U && filtIbat < -50) {
                    state->StablePowerState |= UKE_BATT_CHARGING;
                }
            } else {
                state->StablePowerState = UKE_BATT_DISCHARGING;
                if (state->StableSocPercent <= 5U) {
                    state->StablePowerState |= UKE_BATT_CRITICAL;
                }
            }
        }

        targetSoc = UkeBattOcvToSocPercent(filtOcv);
        UkeBattStepFallbackSoc(state, targetSoc, rawOcv,
            ibatMa < (hwChargerValid != 0U ? -50 : -150), dt);
    }
    if ((state->StablePowerState & UKE_BATT_DISCHARGING) != 0U && state->StableSocPercent <= 5U) {
        state->StablePowerState |= UKE_BATT_CRITICAL;
    } else {
        state->StablePowerState &= ~UKE_BATT_CRITICAL;
    }
    if (state->StableSocPercent >= 100U) {
        state->StablePowerState &= ~UKE_BATT_CHARGING;
    }

    capMwh = UkeBattCapacityMwh(UKE_BATT_FULL_CAP_MWH, state->StableSocPercent * 100U);
    rateMw = (uke_i32)((-(uke_i64)filtIbat * (uke_i64)vbatMv) / 1000LL);
    if ((state->StablePowerState & UKE_BATT_CHARGING) != 0U && rateMw < 0) {
        rateMw = 0; /* Keep Windows BATTERY_STATUS.Rate non-negative while actively charging */
    }

    if (outOcvMv != 0) {
        *outOcvMv = filtOcv;
    }
    if (outSocPct != 0) {
        *outSocPct = state->StableSocPercent;
    }
    if (outPowerState != 0) {
        *outPowerState = state->StablePowerState;
    }
    if (outCapacityMwh != 0) {
        *outCapacityMwh = capMwh;
    }
    if (outRateMw != 0) {
        *outRateMw = rateMw;
    }
}


void UkeBattFilterUpdate(
    UKE_BATT_FILTER_STATE *state,
    uke_u32 vbatMv,
    uke_i32 ibatMa,
    uke_u32 hwChargerValid,
    uke_u32 hwUsbPresent,
    uke_u32 hwChgrActive,
    uke_u32 *outOcvMv,
    uke_u32 *outSocPct,
    uke_u32 *outPowerState,
    uke_u32 *outCapacityMwh,
    uke_i32 *outRateMw
)
{
    UkeBattFilterUpdateElapsed(state, vbatMv, ibatMa, hwChargerValid, hwUsbPresent,
        hwChgrActive, 3000U, outOcvMv, outSocPct, outPowerState, outCapacityMwh, outRateMw);
}
