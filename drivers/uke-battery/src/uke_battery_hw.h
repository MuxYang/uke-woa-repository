/* SPDX-License-Identifier: MIT */

#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
typedef INT32  uke_i32;
typedef INT64  uke_i64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
typedef int32_t  uke_i32;
typedef int64_t  uke_i64;
#endif

/*
 * Qualcomm SM7675 / PM7550BA BCL-v5 SPMI Fuel-Gauge / VBAT / IBAT Monitor
 * Backed by Pad 7 bcl_pmic5.ko disassembly (bcl_probe, bcl_read_vbat_tz, bcl_read_ibat)
 * and live Pad 7 thermal_zone38/39 + power_supply/battery/uevent measurements.
 */
#define UKE_BCL_SID                         7U
#define UKE_BCL_PERIPH                      0x47U
#define UKE_BCL_PPID                        0x0747U

/* PM7550BA SCPQ Charger peripherals on SPMI SID 7 (verified from live SPMI APID scan) */
#define UKE_SCPQ_CHGR_PERIPH                0x26U
#define UKE_SCPQ_USBIN_PERIPH               0x29U
#define UKE_SCPQ_TYPEC_PERIPH               0x2BU
#define UKE_SCPQ_CHGR_REG_STS1              0x06U
#define UKE_SCPQ_USBIN_REG_INT_RT_STS       0x10U
#define UKE_SCPQ_TYPEC_REG_SNK_STS          0x06U
#define UKE_SCPQ_TYPEC_REG_MISC_STS         0x0BU
#define UKE_SCPQ_TYPEC_SNK_ATTACHED_MASK    0x0EU /* RP_STD(0x08) | RP_1P5(0x04) | RP_3P0(0x02) */
#define UKE_SCPQ_USBIN_PLUGIN_BIT           0x01U

/* PMIC peripheral revision & BCL parameter registers (bcl_probe 0x1e0..0x2b0) */
#define UKE_BCL_REG_DIG_MINOR               0x00U
#define UKE_BCL_REG_DIG_MAJOR               0x01U
#define UKE_BCL_REG_SUBTYPE                 0x03U
#define UKE_BCL_REG_PARAM_1                 0x0EU
#define UKE_BCL_REG_PARAM_2                 0x0FU
#define UKE_BCL_PARAM1_VBAT_PRESENT         (1U << 0)

/* BCL ADC reading registers (bcl_read_vbat_tz 0x93c..0xa38, bcl_read_ibat 0xd08..0xed4) */
#define UKE_BCL_REG_VBAT_ADC                0x76U
#define UKE_BCL_REG_IBAT_ADC                0x86U
#define UKE_BCL_VBAT_INVALID_V4             0x7FU
#define UKE_BCL_VBAT_INVALID_V5             0x7FFFU
#define UKE_BCL_DEFAULT_IBAT_SCALE_FACTOR   10U

/* Live-verified Xiaomi Pad 7 O82_8850mah_45w Li-poly pack specifications (3.89 V nominal) */
#define UKE_BATT_NOMINAL_MV                 3890U
#define UKE_BATT_DESIGN_CAP_MWH             34427U  /* 8850 mAh * 3.89 V nominal */
#define UKE_BATT_FULL_CAP_MWH               33590U  /* 8635 mAh * 3.89 V learned */
#define UKE_BATT_FALLBACK_FULL_MAH          8593U
#define UKE_BATT_ALERT1_MWH                 1680U   /* ~5% */
#define UKE_BATT_ALERT2_MWH                 3360U   /* ~10% */
#define UKE_BATT_CYCLE_COUNT                119U
#define UKE_BATT_DEFAULT_VBAT_MV            3890U
#define UKE_BATT_RINT_MOHM                  70      /* 70 mOhm IR compensation */
#define UKE_BATT_CHG_THRESHOLD_MA           50

/* Matches Windows <poclass.h> BATTERY_STATUS PowerState flags */
#define UKE_BATT_POWER_ON_LINE              0x00000001U
#define UKE_BATT_DISCHARGING                0x00000002U
#define UKE_BATT_CHARGING                   0x00000004U
#define UKE_BATT_CRITICAL                   0x00000008U

#define UKE_BATT_POLL_INTERVAL_MS           3000U
#define UKE_BATT_NOTIFY_MIN_MS              500U

#define UKE_BATTERY_DIAG_VERSION            1U

#ifdef CTL_CODE
#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN                 0x00000022U
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED                     0U
#endif
#ifndef FILE_READ_DATA
#define FILE_READ_DATA                      0x0001U
#endif
#ifndef FILE_WRITE_DATA
#define FILE_WRITE_DATA                     0x0002U
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS                     0x0000U
#endif
#define IOCTL_UKE_BATTERY_GET_DIAG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802U, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_BATTERY_SET_POLICY \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803U, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_BATTERY_GET_POLICY \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804U, METHOD_BUFFERED, FILE_READ_DATA)
#endif

typedef struct _UKE_BATTERY_POLICY {
    uke_u32 Version;         /* 1 */
    uke_u32 ChargeSpeedMode; /* 0=cool, 1=OEM smart, 2=turbo */
    uke_u32 ChargeLimitPct;  /* 0=off (100%), or 60..95 (e.g. 80, 90) */
    uke_u32 LimitPaused;     /* read-only: 1 if charging currently paused by limit */
} UKE_BATTERY_POLICY;

typedef struct _UKE_BATTERY_DIAG {
    uke_u32 Version;
    uke_u32 BclApid;
    uke_u32 BclOwner;
    uke_u32 DigMajor;
    uke_u32 DigMinor;
    uke_u32 Subtype;
    uke_u32 Param1;
    uke_u32 Param2;
    uke_u32 RawVbat;
    uke_i32 RawIbat;
    uke_u32 VbatMv;
    uke_i32 IbatMa;
    uke_u32 OcvMv;
    uke_u32 SocPercent;
    uke_u32 PowerState;
    uke_u32 CapacityMwh;
    uke_i32 RateMw;
    uke_u32 PollCount;
    uke_u32 ReadErrors;
    uke_u32 BattcReady;
    uke_u32 WmiRegistered;
    uke_u32 TypecSnkSts;
    uke_u32 TypecMiscSts;
    uke_u32 UsbinRtSts;
    uke_u32 ChgrSts1;
    uke_u32 UsbPresent;
} UKE_BATTERY_DIAG;

typedef struct _UKE_BATT_FILTER_STATE {
    uke_u32 Initialized;
    uke_u32 FilteredOcvMv16;
    uke_i32 FilteredIbatMa16;
    uke_u32 StableSocPercent;
    uke_u32 StablePowerState;
    uke_u32 ConsecChgSamples;
    uke_u32 ConsecDischgSamples;
    uke_u32 HasHistory;
    uke_u32 SocStepMs;
    uke_i32 SocStepDirection;
} UKE_BATT_FILTER_STATE;

typedef struct _UKE_BATT_COULOMB_STATE {
    uke_u32 SocPpm;
    uke_u32 FullMah;
    uke_i64 Remainder;
    uke_u64 LastSampleMs;
    uke_u64 LastValidMs;
    uke_i32 PreviousMa;
    uke_u32 RestMs;
    uke_u32 LowVoltageSamples;
    int Anchored;
    int HasCurrent;
} UKE_BATT_COULOMB_STATE;

int UkeBclDecodeVbatMv(uke_u8 digMajor, const uke_u8 rawBytes[2], uke_u32 *outMv);
int UkeBclDecodeIbatMa(
    uke_u8 digMajor,
    uke_u8 subtype,
    uke_u32 ibatScaleFactor,
    const uke_u8 rawBytes[2],
    uke_i32 *outMa
);
uke_u32 UkeBattEstimateOcvMv(uke_u32 vbatMv, uke_i32 ibatMa);
uke_u32 UkeBattOcvToSocPercent(uke_u32 ocvMv);
uke_u32 UkeBattCapacityMwh(uke_u32 fullMwh, uke_u32 socCentiPct);
uke_u32 UkeBattNextPollDelayMs(uke_u64 ageMs, int coreRefreshPending);
uke_u32 UkeBattEstimateRuntimeSeconds(
    uke_u32 capacityMwh, uke_u32 powerState, uke_i32 rateMw, uke_i32 atRateMw, uke_i32 gaugeSeconds);
void UkeBattComputeWinStatus(
    uke_u32 vbatMv,
    uke_i32 ibatMa,
    uke_u32 socPct,
    uke_u32 *outPowerState,
    uke_u32 *outCapacityMwh,
    uke_i32 *outRateMw
);
void UkeBattFilterAnchor(UKE_BATT_FILTER_STATE *state, uke_u32 socPct, uke_u32 powerState);
void UkeBattCoulombAnchor(UKE_BATT_COULOMB_STATE *state, uke_u32 socCentiPct,
    uke_u64 nowMs, uke_i32 ibatMa, int currentValid, int canCharge);
uke_u32 UkeBattCoulombUpdate(UKE_BATT_COULOMB_STATE *state, uke_u32 fullMah, uke_u64 nowMs,
    uke_u32 vbatMv, uke_i32 ibatMa, int currentValid, int canCharge);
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
);
uke_u32 UkeBattLearnedCapacityMwh(uke_u32 learnedMwh, uke_u32 reportedMah);
uke_u32 UkeBattTagForCapacity(
    uke_u32 tag, uke_u32 oldFull, uke_u32 oldDesign, uke_u32 full, uke_u32 design);
int UkeBattStatusOutsideLimits(
    uke_u32 power, uke_u32 capacity, uke_u32 wantedPower, uke_u32 low, uke_u32 high);
int UkeBattShouldNotify(
    uke_u32 tag, uke_u32 power, uke_u32 capacity,
    uke_u32 lastTag, uke_u32 lastPower, uke_u32 lastCapacity,
    int active, int pending, uke_u32 wantedPower, uke_u32 low, uke_u32 high);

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
);
