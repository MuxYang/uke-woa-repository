/* SPDX-License-Identifier: MIT */

#include "uke_batt_glink.h"

static void PutLe32(uke_u8 *p, uke_u32 v)
{
    p[0] = (uke_u8)(v & 0xFFU);
    p[1] = (uke_u8)((v >> 8U) & 0xFFU);
    p[2] = (uke_u8)((v >> 16U) & 0xFFU);
    p[3] = (uke_u8)((v >> 24U) & 0xFFU);
}

static uke_u32 GetLe32(const uke_u8 *p)
{
    return ((uke_u32)p[0]) | (((uke_u32)p[1]) << 8U) |
           (((uke_u32)p[2]) << 16U) | (((uke_u32)p[3]) << 24U);
}

UKE_PMIC_RX_ROUTE UkePmicRouteRx(
    const uke_u8 *buf, uke_u32 len, uke_u32 owner, uke_u32 opcode, uke_u32 property)
{
    uke_u32 rxOwner, rxType, rxOpcode;

    if (buf == 0 || len < 12U) {
        return UKE_PMIC_RX_UNRELATED;
    }
    rxOwner = GetLe32(buf);
    rxType = GetLe32(buf + 4U);
    rxOpcode = GetLe32(buf + 8U);
    if (rxOwner == owner && rxType == UKE_PMIC_GLINK_TYPE_REQ && rxOpcode == opcode &&
        (property == UKE_PMIC_RX_NO_PROPERTY ||
         (len >= 24U && GetLe32(buf + 12U) == property) ||
         (len == 16U && (opcode == UKE_PMIC_OP_BATTERY_SET || opcode == UKE_PMIC_OP_XM_SET ||
                        opcode == UKE_PMIC_OP_USB_SET)))) {
        return UKE_PMIC_RX_REPLY;
    }
    if (rxOwner == UKE_PMIC_GLINK_OWNER_PAN) {
        return UKE_PMIC_RX_PAN;
    }
    if (rxOwner == UKE_PMIC_GLINK_OWNER_USBC) {
        return UKE_PMIC_RX_UCSI;
    }
    if (rxOwner == UKE_PMIC_GLINK_OWNER_BATTMGR) {
        if (rxType == UKE_PMIC_GLINK_TYPE_NOTIFY && rxOpcode == UKE_PMIC_OP_NOTIFICATION) {
            return UKE_PMIC_RX_BC_NOTIFY;
        }
        if (rxOpcode == UKE_PMIC_OP_ENABLE_NOTIFY) {
            return UKE_PMIC_RX_BC_CONTROL;
        }
    }
    return UKE_PMIC_RX_UNRELATED;
}

uke_u32 UkePmicRxConsumesSlot(UKE_PMIC_RX_ROUTE route)
{
    return route == UKE_PMIC_RX_UNRELATED;
}

void UkePmicDelayNextProbe(UKE_PMIC_PROBE_BACKOFF *backoff, uke_u64 nowMs)
{
    if (backoff->DelayMs == 0U) {
        backoff->DelayMs = 500U;
    } else if (backoff->DelayMs < 8000U) {
        backoff->DelayMs *= 2U;
    }
    backoff->ProbeAfterMs = nowMs + backoff->DelayMs;
}

void UkePmicAdvanceGlinkGen(UKE_PMIC_SOC_CACHE *cache)
{
    ++cache->GlinkGen;
    cache->LastFreshCapacityMs = 0U;
    cache->HasFreshCapacity = 0U;
    cache->LastFreshRaw = 0U;
    cache->LastNonZeroSoc = 0U;
    cache->CapacityMissStreak = 0U;
    cache->LastRawCap = -1;
}

uke_u32 UkePmicCapacityAgeMs(const UKE_PMIC_SOC_CACHE *cache, uke_u64 nowMs)
{
    uke_u64 age;
    if (cache->HasFreshCapacity == 0U || nowMs < cache->LastFreshCapacityMs) {
        return UKE_SOC_AGE_UNKNOWN;
    }
    age = nowMs - cache->LastFreshCapacityMs;
    return age < UKE_SOC_AGE_UNKNOWN ? (uke_u32)age : UKE_SOC_AGE_UNKNOWN;
}

UKE_SOC_SOURCE UkePmicResolveCapacity(
    UKE_PMIC_SOC_CACHE *cache, UKE_PMIC_BATT_DATA *sample, UKE_PMIC_CAP_RESULT result,
    uke_i32 wireValue, uke_u64 receivedMs, uke_u64 nowMs)
{
    sample->ValidMask &= ~UKE_PMIC_VALID_CAPACITY;
    sample->SocCentiPct = 0U;
    sample->SocPercent = 0U;
    if (result == UKE_PMIC_CAP_RECEIVED) {
        cache->LastRawCap = wireValue;
        sample->LastNonZeroSoc = cache->LastNonZeroSoc;
        UkePmicApplyPropValue(sample, UKE_PMIC_OP_BATTERY_GET, UKE_PMIC_BATT_PROP_CAPACITY, wireValue);
        if ((sample->ValidMask & UKE_PMIC_VALID_CAPACITY) != 0U) {
            cache->LastFreshCapacityMs = receivedMs;
            cache->HasFreshCapacity = 1U;
            cache->LastFreshRaw = sample->SocCentiPct;
            cache->LastNonZeroSoc = sample->LastNonZeroSoc;
            cache->CapacityMissStreak = 0U;
            ++cache->CapFreshCount;
            return UKE_SOC_GLINK_FRESH;
        }
    }
    ++cache->CapMissCount;
    if (cache->CapacityMissStreak < UKE_SOC_AGE_UNKNOWN) {
        ++cache->CapacityMissStreak;
    }
    if (cache->CapacityMissStreak > UKE_PMIC_CAPACITY_GRACE_ROUNDS ||
        UkePmicCapacityAgeMs(cache, nowMs) > UKE_PMIC_CAPACITY_GRACE_MS) {
        return UKE_SOC_NONE;
    }
    sample->SocCentiPct = cache->LastFreshRaw;
    sample->SocPercent = UkePmicComputeOemSocPercentEx(
        cache->LastFreshRaw, sample->VoltageMv, cache->LastNonZeroSoc,
        result == UKE_PMIC_CAP_TIMEOUT);
    /* A transport failure cannot reverse a zero already confirmed by the gauge. */
    if (cache->LastFreshRaw < 100U) {
        sample->SocPercent = 0U;
    }
    sample->ValidMask |= UKE_PMIC_VALID_CAPACITY;
    return UKE_SOC_GLINK_CACHED;
}

uke_u32 UkePmicBuildGetPropReq(uke_u32 opcode, uke_u32 propId, uke_u8 outBuf[UKE_PMIC_REQ_BYTES])
{
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_BATTMGR);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutLe32(outBuf + 8U, opcode);
    PutLe32(outBuf + 12U, 0U);      /* battery_id = 0 */
    PutLe32(outBuf + 16U, propId);
    PutLe32(outBuf + 20U, 0U);
    return UKE_PMIC_REQ_BYTES;
}

uke_u32 UkePmicBuildSetPropReq(uke_u32 opcode, uke_u32 propId, uke_u32 value, uke_u8 outBuf[UKE_PMIC_REQ_BYTES])
{
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_BATTMGR);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutLe32(outBuf + 8U, opcode);
    PutLe32(outBuf + 12U, 0U);      /* battery_id = 0 */
    PutLe32(outBuf + 16U, propId);
    PutLe32(outBuf + 20U, value);
    return UKE_PMIC_REQ_BYTES;
}

/* Matches Pad 7 qti_battery_charger.ko battery_chg_notify_enable byte-for-byte */
uke_u32 UkePmicBuildEnableNotifyReq(uke_u8 outBuf[UKE_PMIC_NOTIFY_REQ_BYTES])
{
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_BATTMGR);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_NOTIFY);
    PutLe32(outBuf + 8U, UKE_PMIC_OP_ENABLE_NOTIFY);
    PutLe32(outBuf + 12U, 0U);
    PutLe32(outBuf + 16U, 0U);
    PutLe32(outBuf + 20U, 0U);
    PutLe32(outBuf + 24U, 0U);
    return UKE_PMIC_NOTIFY_REQ_BYTES;
}

uke_u32 UkePmicBuildPanReq(uke_u32 cmd, uke_u8 outBuf[UKE_PMIC_PAN_REQ_BYTES])
{
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_PAN);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutLe32(outBuf + 8U, UKE_PMIC_PAN_OP_WRITE);
    PutLe32(outBuf + 12U, cmd);
    PutLe32(outBuf + 16U, 0U); /* PAN port 0 */
    PutLe32(outBuf + 20U, 0U);
    return UKE_PMIC_PAN_REQ_BYTES;
}

int UkePmicParsePanNotify(const uke_u8 *buf, uke_u32 len, UKE_PMIC_PAN_EVENT *out)
{
    uke_u32 owner, type, opcode;
    if (buf == 0 || out == 0 || len != UKE_PMIC_PAN_NOTIFY_BYTES) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    type   = GetLe32(buf + 4U);
    opcode = GetLe32(buf + 8U);
    if (owner != UKE_PMIC_GLINK_OWNER_PAN ||
        (type != UKE_PMIC_GLINK_TYPE_REQ && type != UKE_PMIC_GLINK_TYPE_NOTIFY) ||
        (opcode & 0xFFFFU) != UKE_PMIC_PAN_OP_NOTIFY ||
        buf[12] != 0U) {
        return 0;
    }
    out->svid      = (uke_u16)(opcode >> 16U);
    out->rawOrient = buf[13];
    out->mux       = buf[14];
    if (out->svid == UKE_PMIC_PAN_SVID_DP) {
        uke_u8 dp = buf[20];
        out->pin = (uke_u8)(dp & 0x3FU);
        out->hpd = (uke_u8)((dp & 0x40U) != 0U ? 1U : 0U);
        out->irq = (uke_u8)((dp & 0x80U) != 0U ? 1U : 0U);
    } else {
        out->pin = 0U;
        out->hpd = 0U;
        out->irq = 0U;
    }
    return 1;
}

uke_u32 UkePmicPackDpAltModeEvent(const UKE_PMIC_PAN_EVENT *ev)
{
    uke_u32 orient;
    uke_u32 pin = 0U;
    uke_u32 hpd = 0U;
    uke_u32 irq = 0U;
    if (ev == 0) {
        return 0U;
    }
    if (ev->rawOrient == 0U) {
        orient = 1U; /* Normal (CC1) */
    } else if (ev->rawOrient == 1U) {
        orient = 2U; /* Reverse (CC2) */
    } else {
        orient = 0U; /* None / Disconnected */
    }
    if (ev->svid == UKE_PMIC_PAN_SVID_DP) {
        pin = (uke_u32)(ev->pin & 0x3FU);
        hpd = ev->hpd ? 1U : 0U;
        irq = ev->irq ? 1U : 0U;
    }
    return ((uke_u32)UKE_DP_ALTMODE_MAGIC << 24U) |
           ((irq & 1U) << 17U) |
           ((hpd & 1U) << 16U) |
           ((pin & 0x3FU) << 10U) |
           (((uke_u32)ev->mux & 0x0FU) << 6U) |
           ((orient & 0x03U) << 4U) |
           0U; /* port 0 */
}

uke_u32 UkePmicBuildUcsiReadReq(uke_u8 outBuf[UKE_PMIC_UCSI_READ_REQ_BYTES])
{
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_USBC);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutLe32(outBuf + 8U, UKE_PMIC_UCSI_OP_READ);
    return UKE_PMIC_UCSI_READ_REQ_BYTES;
}

uke_u32 UkePmicBuildUcsiWriteReq(uke_u32 bufBytes, uke_u64 control, uke_u8 *outBuf)
{
    uke_u32 total;
    uke_u32 i;

    if (outBuf == 0 || (bufBytes != UKE_PMIC_UCSI_BUF_V1 && bufBytes != UKE_PMIC_UCSI_BUF_V2)) {
        return 0U;
    }
    total = 12U + bufBytes + 4U;
    for (i = 0U; i < total; ++i) {
        outBuf[i] = 0U;
    }
    PutLe32(outBuf + 0U, UKE_PMIC_GLINK_OWNER_USBC);
    PutLe32(outBuf + 4U, UKE_PMIC_GLINK_TYPE_REQ);
    PutLe32(outBuf + 8U, UKE_PMIC_UCSI_OP_WRITE);
    PutLe32(outBuf + 12U + 8U, (uke_u32)(control & 0xFFFFFFFFULL));
    PutLe32(outBuf + 12U + 12U, (uke_u32)(control >> 32ULL));
    return total;
}

int UkePmicParseUcsiReadRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 *outBufBytes,
    uke_u32 *outVersion,
    uke_u32 *outCci,
    uke_u8 outMsgIn[16]
)
{
    uke_u32 owner, type, opcode, bytes, rc, i;

    if (buf == 0 || (len != (12U + UKE_PMIC_UCSI_BUF_V1 + 4U) &&
                     len != (12U + UKE_PMIC_UCSI_BUF_V2 + 4U))) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    type   = GetLe32(buf + 4U);
    opcode = GetLe32(buf + 8U);
    if (owner != UKE_PMIC_GLINK_OWNER_USBC || type != UKE_PMIC_GLINK_TYPE_REQ ||
        opcode != UKE_PMIC_UCSI_OP_READ) {
        return 0;
    }
    bytes = len - 16U;
    rc = GetLe32(buf + 12U + bytes);
    if (rc != 0U) {
        return 0;
    }
    if (outBufBytes != 0) {
        *outBufBytes = bytes;
    }
    if (outVersion != 0) {
        *outVersion = GetLe32(buf + 12U) & 0xFFFFU;
    }
    if (outCci != 0) {
        *outCci = GetLe32(buf + 16U);
    }
    if (outMsgIn != 0) {
        for (i = 0U; i < 16U; ++i) {
            outMsgIn[i] = buf[28U + i];
        }
    }
    return 1;
}

int UkePmicParseUcsiWriteRsp(const uke_u8 *buf, uke_u32 len, uke_u32 *outRc)
{
    uke_u32 owner, type, opcode, rc;

    if (buf == 0 || len != 16U) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    type   = GetLe32(buf + 4U);
    opcode = GetLe32(buf + 8U);
    if (owner != UKE_PMIC_GLINK_OWNER_USBC || type != UKE_PMIC_GLINK_TYPE_REQ ||
        opcode != UKE_PMIC_UCSI_OP_WRITE) {
        return 0;
    }
    rc = GetLe32(buf + 12U);
    if (outRc != 0) {
        *outRc = rc;
    }
    return 1;
}

int UkePmicIsUcsiNotify(const uke_u8 *buf, uke_u32 len, uke_u32 *outCci)
{
    uke_u32 owner, type, opcode;

    if (buf == 0 || len < 16U) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    opcode = GetLe32(buf + 8U);
    type   = GetLe32(buf + 4U);
    if (owner != UKE_PMIC_GLINK_OWNER_USBC || opcode != UKE_PMIC_UCSI_OP_NOTIFY ||
        (type != UKE_PMIC_GLINK_TYPE_REQ && type != UKE_PMIC_GLINK_TYPE_NOTIFY)) {
        return 0;
    }
    if (outCci != 0) {
        *outCci = GetLe32(buf + 12U);
    }
    return 1;
}

int UkePmicParsePropRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 expectOpcode,
    uke_u32 expectProp,
    uke_i32 *outValue
)
{
    uke_u32 owner, type, opcode, prop, val, rc;

    if (buf == 0 || outValue == 0 || len < 24U) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    type   = GetLe32(buf + 4U);
    opcode = GetLe32(buf + 8U);
    prop   = GetLe32(buf + 12U);
    val    = GetLe32(buf + 16U);
    rc     = GetLe32(buf + 20U);

    if (owner != UKE_PMIC_GLINK_OWNER_BATTMGR || type != UKE_PMIC_GLINK_TYPE_REQ ||
        opcode != expectOpcode || prop != expectProp || rc != 0U) {
        return 0;
    }
    *outValue = (uke_i32)val;
    return 1;
}

int UkePmicParseSetRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 expectOpcode,
    uke_u32 expectProp
)
{
    uke_u32 owner, type, opcode, prop, rc;

    if (buf == 0 || len < 16U) {
        return 0;
    }
    owner  = GetLe32(buf + 0U);
    type   = GetLe32(buf + 4U);
    opcode = GetLe32(buf + 8U);
    if (owner != UKE_PMIC_GLINK_OWNER_BATTMGR || type != UKE_PMIC_GLINK_TYPE_REQ ||
        opcode != expectOpcode) {
        return 0;
    }
    if (len >= 24U) {
        prop = GetLe32(buf + 12U);
        rc   = GetLe32(buf + 20U);
        return (prop == expectProp && rc == 0U) ? 1 : 0;
    }
    rc = GetLe32(buf + 12U);
    return (rc == 0U) ? 1 : 0;
}

/*
 * Exact Xiaomi Pad 7 OEM UI SoC algorithm (verified against ARM64 qti_battery_charger.ko
 * battery_psy_get_prop + 13 ap-capacity-vectors.json cases):
 *   1. Integer truncation of ADSP 0.01% BATT_PROP_CAPACITY: pct = raw / 100 (no rounding).
 *   2. Timeout-gated shutdown-voltage guard (qcom,shutdown-voltage=3150 mV + 50 mV = 3200 mV):
 *      ONLY when the capacity GLINK request timed out (capacityTimedOut != 0) AND cached
 *      pct == 0 AND effective Vbat (falling back to 3700 mV if unavailable) > 3200 mV,
 *      hold lastNonZeroSoc (or 1%). Fresh raw < 100 reports 0% directly because ADSP
 *      already enforces battmngr_plat_xiaomi_check_shutdown_delay (3.100 V / 3.250 V).
 */
uke_u32 UkePmicComputeOemSocPercentEx(
    uke_u32 rawCentiPct,
    uke_u32 voltageMv,
    uke_u32 lastNonZeroSoc,
    uke_u32 capacityTimedOut
)
{
    uke_u32 pct;
    uke_u32 effVbatMv;

    if (rawCentiPct > 10000U) {
        rawCentiPct = 10000U;
    }
    pct = rawCentiPct / 100U;
    if (pct == 0U && capacityTimedOut != 0U) {
        effVbatMv = (voltageMv != 0U) ? voltageMv : UKE_PMIC_FALLBACK_VBAT_MV;
        if (effVbatMv > UKE_PMIC_SHUTDOWN_GUARD_MV) {
            return (lastNonZeroSoc > 0U && lastNonZeroSoc <= 100U) ? lastNonZeroSoc : 1U;
        }
    }
    return pct;
}

uke_u32 UkePmicComputeOemSocPercent(uke_u32 rawCentiPct, uke_u32 voltageMv, uke_u32 lastNonZeroSoc)
{
    return UkePmicComputeOemSocPercentEx(rawCentiPct, voltageMv, lastNonZeroSoc, 1U);
}

/*
 * Safe OEM mi,thermal charge-current mitigation table for Pad 7 45W dual-SMB1393 charging:
 *   mi,thermal = "8200,7200,6800,6400,6000,5600,5200,4800,4400,3300,2600,2200,1800,..." (mA)
 *   UKE_CHG_SPEED_COOL  (0): low-heat longevity cap (L8 4400 mA -> L10 2600 mA -> L12 1800 mA)
 *   UKE_CHG_SPEED_OEM   (1): stock Pad 7 curve (<40C L0, 40-42C L2, 42-44C L6, >=44C L10)
 *   UKE_CHG_SPEED_TURBO (2): relaxed thermal ceiling (<42C L0, 42-44C L2, 44-45.5C L6, >=45.5C L10)
 */
uke_u32 UkePmicSelectThermalLevelEx(uke_i32 tempCentiC, uke_u32 tempValid, uke_u32 speedMode)
{
    if (speedMode == UKE_CHG_SPEED_COOL) {
        if (tempValid == 0U || tempCentiC < 3800) {
            return 8U;
        }
        if (tempCentiC < 4100) {
            return 10U;
        }
        return 12U;
    }
    if (speedMode == UKE_CHG_SPEED_TURBO) {
        if (tempValid == 0U || tempCentiC < 4200) {
            return 0U;
        }
        if (tempCentiC < 4400) {
            return 2U;
        }
        if (tempCentiC < 4550) {
            return 6U;
        }
        return 10U;
    }
    if (tempValid == 0U || tempCentiC < 4000) {
        return 0U;
    }
    if (tempCentiC < 4200) {
        return 2U;
    }
    if (tempCentiC < 4400) {
        return 6U;
    }
    return 10U;
}

uke_u32 UkePmicSelectThermalLevel(uke_i32 tempCentiC, uke_u32 tempValid)
{
    return UkePmicSelectThermalLevelEx(tempCentiC, tempValid, UKE_CHG_SPEED_OEM);
}

/*
 * Battery health charge-limit policy with 3% hysteresis:
 *   - limitPct == 0 (or >= 100) or USB offline: charging enabled, night_charging cleared.
 *   - limitPct in [60..95]: pause charging (CHARGE_CONTROL_EN=0) when socPct >= limitPct;
 *     resume when socPct <= limitPct - 3. For limitPct == 80, also engage OEM NIGHT_CHARGING (0x37).
 */
void UkePmicComputeChargeLimitAction(
    uke_u32 usbOnline,
    uke_u32 socPct,
    uke_u32 limitPct,
    uke_u32 prevPaused,
    uke_u32 *outPauseCharging,
    uke_u32 *outNightCharging
)
{
    uke_u32 pause = 0U;
    uke_u32 night = 0U;

    if (usbOnline != 0U && limitPct >= 60U && limitPct <= 95U) {
        uke_u32 resumeSoc = (limitPct > 3U) ? (limitPct - 3U) : 0U;
        if (socPct >= limitPct) {
            pause = 1U;
        } else if (prevPaused != 0U && socPct > resumeSoc) {
            pause = 1U;
        }
        if (limitPct == 80U) {
            night = 1U;
        }
    }
    if (outPauseCharging != 0) {
        *outPauseCharging = pause;
    }
    if (outNightCharging != 0) {
        *outNightCharging = night;
    }
}

uke_u32 UkePmicIsFastChargeActive(const UKE_PMIC_BATT_DATA *d)
{
    if (d == 0 || d->UsbOnline == 0U) {
        return 0U;
    }
    if (d->FastchgMode > 0U || d->ApdoMaxWatts >= 18U || d->AdapterWatts >= 15U ||
        d->AdapterMv >= 8000U) {
        return 1U;
    }
    if (d->UsbRealType == UKE_USB_REAL_TYPE_PD ||
        d->UsbRealType == UKE_USB_REAL_TYPE_PD_DRP ||
        d->UsbRealType == UKE_USB_REAL_TYPE_PD_PPS ||
        d->UsbRealType == UKE_USB_REAL_TYPE_HVDCP ||
        d->UsbRealType == UKE_USB_REAL_TYPE_HVDCP_3 ||
        d->UsbRealType == UKE_USB_REAL_TYPE_HVDCP_3P5) {
        return 1U;
    }
    return 0U;
}

uke_u32 UkePmicGetAdapterInputMw(const UKE_PMIC_BATT_DATA *d)
{
    const uke_u32 needed = (1U << 12) | (1U << 13) | (1U << 14);
    if (d == 0 || d->UsbOnline == 0U || (d->ValidMask & needed) != needed) {
        return 0U;
    }
    return (uke_u32)(((uke_u64)d->AdapterMv * d->AdapterMa + 500ULL) / 1000ULL);
}

void UkePmicApplyPropValue(UKE_PMIC_BATT_DATA *d, uke_u32 opcode, uke_u32 propId, uke_i32 val)
{
    if (d == 0) {
        return;
    }
    if (opcode == UKE_PMIC_OP_BATTERY_GET) {
        switch (propId) {
        case UKE_PMIC_BATT_PROP_STATUS:
            if (val >= 0 && val <= 4) { d->Status = (uke_u32)val; d->ValidMask |= UKE_PMIC_VALID_STATUS; }
            break;
        case UKE_PMIC_BATT_PROP_PRESENT:
            d->Present = (val != 0) ? 1U : 0U;
            d->ValidMask |= (1U << 1);
            break;
        case UKE_PMIC_BATT_PROP_CHARGE_TYPE:
            if (val >= 0 && val <= 8) { d->ChargeType = (uke_u32)val; d->ValidMask |= (1U << 18); }
            break;
        case UKE_PMIC_BATT_PROP_CAPACITY:
            if (val >= 0 && val <= 10000) {
                uke_u32 vbat = ((d->ValidMask & UKE_PMIC_VALID_VOLTAGE) != 0U) ? d->VoltageMv : 0U;
                uke_u32 pct = UkePmicComputeOemSocPercentEx((uke_u32)val, vbat, d->LastNonZeroSoc, 0U);
                d->SocCentiPct = (uke_u32)val;
                d->SocPercent = pct;
                if ((uke_u32)val >= 100U && pct > 0U) {
                    d->LastNonZeroSoc = pct;
                }
                d->ValidMask |= UKE_PMIC_VALID_CAPACITY;
            }
            break;
        case UKE_PMIC_BATT_PROP_SOH:
            if (val >= 0 && val <= 100) {
                d->SohPercent = (uke_u32)val;
                d->ValidMask |= (1U << 16);
            }
            break;
        case UKE_PMIC_BATT_PROP_VOLTAGE_OCV:
            if (val >= 2500000 && val <= 5500000) {
                d->OcvMv = (uke_u32)(val / 1000);
                d->ValidMask |= UKE_PMIC_VALID_OCV;
            }
            break;
        case UKE_PMIC_BATT_PROP_VOLTAGE_NOW:
            if (val >= 2500000 && val <= 5500000) {
                d->VoltageMv = (uke_u32)(val / 1000);
                d->ValidMask |= UKE_PMIC_VALID_VOLTAGE;
            }
            break;
        case UKE_PMIC_BATT_PROP_CURRENT_NOW:
            if (val >= -20000000 && val <= 20000000) {
                /* Firmware reports discharge-positive uA; convert to charge-positive mA */
                d->CurrentMa = (uke_i32)(-((uke_i64)val) / 1000LL);
                d->ValidMask |= UKE_PMIC_VALID_CURRENT;
            }
            break;
        case UKE_PMIC_BATT_PROP_THERMAL_LEVEL:
            if (val >= 0 && val <= 32) {
                d->ThermalLevel = (uke_u32)val;
                d->ValidMask |= (1U << 19);
            }
            break;
        case UKE_PMIC_BATT_PROP_CHG_CTRL_LIM:
            if (val >= 0) {
                d->ChgCtrlLimMa = (val >= 100000) ? (uke_u32)(val / 1000) : (uke_u32)val;
                d->ValidMask |= (1U << 20);
            }
            break;
        case UKE_PMIC_BATT_PROP_TEMP:
            if (val >= -4000 && val <= 9000) {
                d->TempCentiC = val;
                d->TempValid = 1U;
                d->ValidMask |= UKE_PMIC_VALID_TEMP;
            }
            break;
        case UKE_PMIC_BATT_PROP_CHARGE_COUNTER:
            if (val >= 0) {
                /* SM7675 ADSP reports remaining mAh directly (<100000), or uAh on older targets */
                d->ChargeMah = (val >= 100000) ? (uke_u32)(val / 1000) : (uke_u32)val;
                d->ValidMask |= (1U << 6);
            }
            break;
        case UKE_PMIC_BATT_PROP_CYCLE_COUNT:
            if (val >= 0 && val < 100000) { d->Cycles = (uke_u32)val; d->ValidMask |= (1U << 7); }
            break;
        case UKE_PMIC_BATT_PROP_FULL_DESIGN:
            if (val >= 2000000 && val <= 20000000) { d->DesignMah = (uke_u32)(val / 1000); d->ValidMask |= UKE_PMIC_VALID_DESIGN; }
            break;
        case UKE_PMIC_BATT_PROP_FULL_CHARGE:
            if (val >= 2000000 && val <= 20000000) { d->FullMah = (uke_u32)(val / 1000); d->ValidMask |= UKE_PMIC_VALID_FULL; }
            break;
        case UKE_PMIC_BATT_PROP_TIME_TO_EMPTY:
            d->TimeToEmptySec = (val > 0 && val < 360000) ? val : -1;
            d->ValidMask |= (1U << 10);
            break;
        case UKE_PMIC_BATT_PROP_TIME_TO_FULL:
            d->TimeToFullSec = (val > 0 && val < 360000) ? val : -1;
            d->ValidMask |= (1U << 11);
            break;
        default:
            break;
        }
    } else if (opcode == UKE_PMIC_OP_USB_GET) {
        switch (propId) {
        case UKE_PMIC_USB_PROP_ONLINE:
            if (val == 0 || val == 1) {
                d->UsbOnline = (uke_u32)val;
                d->ValidMask |= UKE_PMIC_VALID_USB_ONLINE;
            }
            break;
        case UKE_PMIC_USB_PROP_VOLTAGE_NOW:
            d->AdapterMv = (val > 0) ? (uke_u32)(val / 1000) : 0U;
            d->ValidMask |= (1U << 13);
            break;
        case UKE_PMIC_USB_PROP_VOLTAGE_MAX:
            d->AdapterMaxMv = (val > 0) ? (uke_u32)(val / 1000) : 0U;
            d->ValidMask |= (1U << 21);
            break;
        case UKE_PMIC_USB_PROP_CURRENT_NOW:
            if (val >= -20000000 && val <= 20000000) {
                d->AdapterMa = (uke_u32)((val < 0 ? -val : val) / 1000);
                d->ValidMask |= (1U << 14);
            }
            break;
        case UKE_PMIC_USB_PROP_CURRENT_MAX:
            if (val >= 0) {
                d->AdapterMaxMa = (uke_u32)(val / 1000);
                d->ValidMask |= (1U << 22);
            }
            break;
        case UKE_PMIC_USB_PROP_INPUT_CURR_LIMIT:
            if (val >= 0) {
                d->InputLimitMa = (uke_u32)(val / 1000);
                d->ValidMask |= (1U << 31);
            }
            break;
        case UKE_PMIC_USB_PROP_TYPE:
            d->UsbType = (val >= 0) ? (uke_u32)val : 0U;
            d->ValidMask |= (1U << 15);
            break;
        case UKE_PMIC_USB_PROP_REAL_TYPE:
            d->UsbRealType = (val >= 0) ? (uke_u32)val : 0U;
            d->ValidMask |= (1U << 23);
            break;
        default:
            break;
        }
        d->AdapterWatts = (UkePmicGetAdapterInputMw(d) + 500U) / 1000U;
    } else if (opcode == UKE_PMIC_OP_XM_GET) {
        switch (propId) {
        case UKE_PMIC_XM_PROP_FASTCHG_MODE:
            if (val >= 0) { d->FastchgMode = (uke_u32)val; d->ValidMask |= (1U << 24); }
            break;
        case UKE_PMIC_XM_PROP_APDO_MAX:
            if (val >= 0) { d->ApdoMaxWatts = (uke_u32)val; d->ValidMask |= (1U << 25); }
            break;
        case UKE_PMIC_XM_PROP_PD_VERIFED:
            d->PdVerified = (val != 0) ? 1U : 0U;
            d->ValidMask |= (1U << 26);
            break;
        case UKE_PMIC_XM_PROP_FG1_FASTCHARGE:
            d->Fg1Fastcharge = (val != 0) ? 1U : 0U;
            d->ValidMask |= (1U << 27);
            break;
        case UKE_PMIC_XM_PROP_FG1_RSOC:
            if (val >= 0 && val <= 10000) { d->Fg1RsocCentiPct = (uke_u32)val; d->ValidMask |= (1U << 28); }
            break;
        case UKE_PMIC_XM_PROP_SOC_DECIMAL:
            if (val >= 0 && val < 100) { d->SocDecimal = (uke_u32)val; d->ValidMask |= (1U << 29); }
            break;
        case UKE_PMIC_XM_PROP_SOC_DECIMAL_RATE:
            if (val >= 0 && val <= 1000) { d->SocDecimalRate = (uke_u32)val; d->ExtValidMask |= (1U << 0); }
            break;
        case UKE_PMIC_XM_PROP_SHUTDOWN_DELAY:
            if (val >= 0) { d->ShutdownDelay = (uke_u32)val; d->ExtValidMask |= (1U << 1); }
            break;
        case UKE_PMIC_XM_PROP_CC_ORIENTATION:
            if (val >= 0 && val <= 4) { d->CcOrientation = (uke_u32)val; d->ExtValidMask |= (1U << 2); }
            break;
        case UKE_PMIC_XM_PROP_ADAPTER_SVID:
            d->AdapterSvid = (uke_u32)val;
            d->ExtValidMask |= (1U << 3);
            break;
        case UKE_PMIC_XM_PROP_ADAPTER_ID:
            d->AdapterId = (uke_u32)val;
            d->ExtValidMask |= (1U << 4);
            break;
        case UKE_PMIC_XM_PROP_CURRENT_STATE:
            d->CurrentState = (uke_u32)val;
            d->ExtValidMask |= (1U << 5);
            break;
        case UKE_PMIC_XM_PROP_NIGHT_CHARGING:
            d->NightCharging = (val != 0) ? 1U : 0U;
            d->ExtValidMask |= (1U << 6);
            break;
        case UKE_PMIC_XM_PROP_INPUT_SUSPEND:
            d->InputSuspend = (val != 0) ? 1U : 0U;
            d->ExtValidMask |= (1U << 7);
            break;
        case UKE_PMIC_XM_PROP_CHARGE_CONTROL_EN:
            d->ChargeControlEn = (val != 0) ? 1U : 0U;
            d->ExtValidMask |= (1U << 8);
            break;
        case UKE_PMIC_XM_PROP_REAL_TYPE:
            if (val >= 0) { d->XmRealType = (uke_u32)val; d->ExtValidMask |= (1U << 9); }
            break;
        case UKE_PMIC_XM_PROP_PDO2:
            d->Pdo2 = (uke_u32)val;
            d->ValidMask |= (1U << 30);
            break;
        case UKE_PMIC_XM_PROP_CP_MODE:
            d->ChargePumpMode = (uke_u32)val;
            d->ChargePumpValidMask |= 1U << 0;
            break;
        case UKE_PMIC_XM_PROP_CP_BUS_CURRENT:
            d->ChargePumpMainCurrentRaw = (uke_u32)val;
            d->ChargePumpValidMask |= 1U << 1;
            break;
        case UKE_PMIC_XM_PROP_CP_SLAVE_CURRENT:
            d->ChargePumpSlaveCurrentRaw = (uke_u32)val;
            d->ChargePumpValidMask |= 1U << 2;
            break;
        case UKE_PMIC_XM_PROP_CP_BUS_VOLTAGE:
            d->ChargePumpBusVoltageRaw = (uke_u32)val;
            d->ChargePumpValidMask |= 1U << 3;
            break;
        case UKE_PMIC_XM_PROP_PEN_MAC_LO:
            d->PenMacLo = (uke_u32)val;
            d->PenValidMask |= UKE_PEN_VALID_MAC_LO;
            break;
        case UKE_PMIC_XM_PROP_PEN_MAC_HI:
            if (val >= 0 && val <= (uke_i32)0xFFFF) {
                d->PenMacHi = (uke_u32)val;
                d->PenValidMask |= UKE_PEN_VALID_MAC_HI;
            }
            break;
        case UKE_PMIC_XM_PROP_PEN_SOC:
            if (val >= 0 && val <= 100) {
                d->PenSoc = (uke_u32)val;
                d->PenValidMask |= UKE_PEN_VALID_SOC;
            }
            break;
        case UKE_PMIC_XM_PROP_PEN_HALL3:
            if (val == 0 || val == 1) {
                d->PenHall3 = (uke_u32)val;
                d->PenValidMask |= UKE_PEN_VALID_HALL3;
                if (val == 1) {
                    /* Dock MAC rearm: clear cached MAC on physical detach so the next
                     * attach always fetches a fresh MAC from PMIC. */
                    d->PenValidMask &= ~UKE_PEN_VALID_MAC;
                    d->PenMacLo = 0U;
                    d->PenMacHi = 0U;
                    d->PenCharging = 0U;
                }
            }
            break;
        case UKE_PMIC_XM_PROP_PEN_HALL4:
            if (val == 0 || val == 1) {
                d->PenHall4 = (uke_u32)val;
                d->PenValidMask |= UKE_PEN_VALID_HALL4;
            }
            break;
        case UKE_PMIC_XM_PROP_PEN_TX_CURRENT:
            d->PenTxCurrent = val;
            d->PenTxValidMask |= UKE_PEN_VALID_TX_CURRENT;
            break;
        case UKE_PMIC_XM_PROP_PEN_TX_VOLTAGE:
            if (val >= 0) {
                d->PenTxVoltage = (uke_u32)val;
                d->PenTxValidMask |= UKE_PEN_VALID_TX_VOLTAGE;
            }
            break;
        case UKE_PMIC_XM_PROP_PEN_TX_STATE:
            if (val >= 0) {
                d->PenTxState = (uke_u32)val;
                d->PenTxValidMask |= UKE_PEN_VALID_TX_STATE;
            }
            break;
        default:
            break;
        }
    }
}

/* Matches qti_battery_charger.ko battery_psy_get_prop signed 0.1 C rounding -> tenths of Kelvin */
uke_u32 UkePmicCentiCToTenthsKelvin(uke_i32 centiC)
{
    uke_i32 roundBias = (centiC > 0) ? 5 : ((centiC < 0) ? -5 : 0);
    uke_i32 tenthsC = (centiC + roundBias) / 10;
    uke_i32 tenthsK = tenthsC + 2732;
    return (tenthsK > 0) ? (uke_u32)tenthsK : 2732U;
}

int UkePmicCombinePenMac(uke_u32 macLo, uke_u32 macHi16, uke_u64 *outMac)
{
    if (outMac == 0 || macHi16 > 0xFFFFU) {
        return 0;
    }
    *outMac = ((uke_u64)macHi16 << 32) | (uke_u64)macLo;
    return 1;
}

int UkePmicIsValidPenMac(uke_u64 mac)
{
    if (mac == 0ULL || mac == 0xFFFFFFFFFFFFULL) {
        return 0;
    }
    if (((mac >> 24) & 0xFFFFFFULL) == 0xFFFFFFULL) {
        return 0;
    }
    return 1;
}

int UkePmicFormatPenMac(uke_u64 mac, uke_wchar out[18])
{
    static const uke_wchar hex[] = L"0123456789ABCDEF";
    int pos = 0;
    int shift;

    if (out == 0 || UkePmicIsValidPenMac(mac) == 0) {
        return 0;
    }
    for (shift = 40; shift >= 0; shift -= 8) {
        uke_u32 byte = (uke_u32)((mac >> (uke_u32)shift) & 0xFFULL);
        out[pos++] = hex[(byte >> 4) & 0xFU];
        out[pos++] = hex[byte & 0xFU];
        if (shift != 0) {
            out[pos++] = L':';
        }
    }
    out[pos] = L'\0';
    return pos;
}

int UkePmicGetPenMac(const UKE_PMIC_BATT_DATA *data, uke_u64 *outMac)
{
    uke_u64 mac = 0ULL;

    if (data == 0 || outMac == 0 ||
        (data->PenValidMask & UKE_PEN_VALID_MAC) != UKE_PEN_VALID_MAC) {
        return 0;
    }
    if (UkePmicCombinePenMac(data->PenMacLo, data->PenMacHi, &mac) == 0 ||
        UkePmicIsValidPenMac(mac) == 0) {
        return 0;
    }
    *outMac = mac;
    return 1;
}

uke_u32 UkePmicIsPenCharging(const UKE_PMIC_BATT_DATA *data)
{
    if (data == 0 ||
        (data->PenValidMask & UKE_PEN_VALID_HALL3) == 0U ||
        data->PenHall3 != 0U) {
        return 0U;
    }
    if ((data->PenTxValidMask & UKE_PEN_VALID_TX_STATE) == 0U ||
        data->PenTxState != UKE_PMIC_PEN_TX_STATE_CHARGING) {
        return 0U;
    }
    if ((data->PenTxValidMask & UKE_PEN_VALID_TX_VOLTAGE) == 0U ||
        data->PenTxVoltage == 0U ||
        (data->PenTxValidMask & UKE_PEN_VALID_TX_CURRENT) == 0U ||
        data->PenTxCurrent <= 0) {
        return 0U;
    }
    return 1U;
}

void UkePmicClearPenDockSnapshot(UKE_PEN_DOCK_SNAPSHOT *out)
{
    if (out == 0) {
        return;
    }
    out->Version = UKE_PEN_DOCK_PUBLISHER_VERSION;
    out->Size = UKE_PEN_DOCK_SNAPSHOT_BYTES;
    out->ValidMask = 0U;
    out->MacLo = 0U;
    out->MacHi = 0U;
    out->Soc = 0U;
    out->Hall3 = 0U;
    out->Hall4 = 0U;
    out->Sequence = 0ULL;
    out->InterruptTime100ns = 0ULL;
}

void UkePmicBuildPenDockSnapshot(
    const UKE_PMIC_BATT_DATA *data,
    uke_u64 *inoutSequence,
    uke_u64 interruptTime100ns,
    UKE_PEN_DOCK_SNAPSHOT *out
)
{
    uke_u64 seq = 1ULL;

    if (out == 0) {
        return;
    }
    UkePmicClearPenDockSnapshot(out);
    if (data == 0 || interruptTime100ns == 0ULL) {
        return;
    }
    if (inoutSequence != 0) {
        seq = *inoutSequence + 1ULL;
        if (seq == 0ULL) {
            seq = 1ULL;
        }
        *inoutSequence = seq;
    }

    out->ValidMask = data->PenValidMask & UKE_PEN_VALID_ALL;
    out->MacLo = (out->ValidMask & UKE_PEN_VALID_MAC_LO) ? data->PenMacLo : 0U;
    out->MacHi = (out->ValidMask & UKE_PEN_VALID_MAC_HI) ? data->PenMacHi : 0U;
    out->Soc = (out->ValidMask & UKE_PEN_VALID_SOC) ? data->PenSoc : 0U;
    out->Hall3 = (out->ValidMask & UKE_PEN_VALID_HALL3) ? data->PenHall3 : 0U;
    out->Hall4 = (out->ValidMask & UKE_PEN_VALID_HALL4) ? data->PenHall4 : 0U;
    out->Sequence = seq;
    out->InterruptTime100ns = interruptTime100ns;
}

int UkePmicValidatePenDockSnapshot(const UKE_PEN_DOCK_SNAPSHOT *snap, uke_u64 now100ns)
{
    if (snap == 0 ||
        snap->Version != UKE_PEN_DOCK_PUBLISHER_VERSION ||
        snap->Size != UKE_PEN_DOCK_SNAPSHOT_BYTES ||
        snap->Sequence == 0ULL ||
        snap->InterruptTime100ns == 0ULL) {
        return 0;
    }
    if (snap->InterruptTime100ns > now100ns ||
        (now100ns - snap->InterruptTime100ns) > UKE_PEN_DOCK_MAX_AGE_100NS) {
        return 0;
    }
    return 1;
}
