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
typedef WCHAR  uke_wchar;
#else
#include <stdint.h>
#include <wchar.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
typedef int32_t  uke_i32;
typedef int64_t  uke_i64;
typedef wchar_t  uke_wchar;
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Qualcomm PMIC GLINK Battery Manager (PMIC_RTR_ADSP_APPS, owner 32778) & PAN Alt-Mode (owner 32780) */
#define UKE_PMIC_GLINK_OWNER_BATTMGR        32778U
#define UKE_PMIC_GLINK_OWNER_USBC           32779U
#define UKE_PMIC_GLINK_OWNER_PAN            32780U
#define UKE_PMIC_GLINK_TYPE_REQ             1U
#define UKE_PMIC_GLINK_TYPE_NOTIFY          2U

#define UKE_PMIC_PAN_OP_WRITE               0x15U
#define UKE_PMIC_PAN_OP_NOTIFY              0x16U
#define UKE_PMIC_PAN_CMD_ENABLE             0x10U
#define UKE_PMIC_PAN_CMD_ACK                0x11U
#define UKE_PMIC_PAN_SVID_DP                0xFF01U
#define UKE_PMIC_PAN_REQ_BYTES              24U
#define UKE_PMIC_PAN_NOTIFY_BYTES           32U
#define UKE_DP_ALTMODE_MAGIC                0x5AU
#define UKE_DP_ALTMODE_REQ_RESYNC           0x5A000001U

/* PMIC GLINK UCSI (PMIC_RTR_ADSP_APPS, owner 32779) */
#define UKE_PMIC_UCSI_OP_READ               0x11U
#define UKE_PMIC_UCSI_OP_WRITE              0x12U
#define UKE_PMIC_UCSI_OP_NOTIFY             0x13U
#define UKE_PMIC_UCSI_BUF_V1                48U
#define UKE_PMIC_UCSI_BUF_V2                528U
#define UKE_PMIC_UCSI_READ_REQ_BYTES        12U
#define UKE_PMIC_UCSI_MAX_MSG_BYTES         (12U + UKE_PMIC_UCSI_BUF_V2 + 4U)

#define UKE_UCSI_CCI_RESET_COMPLETE         (1U << 27U)
#define UKE_UCSI_CCI_BUSY                   (1U << 28U)
#define UKE_UCSI_CCI_ACK_COMPLETE           (1U << 29U)
#define UKE_UCSI_CCI_ERROR                  (1U << 30U)
#define UKE_UCSI_CCI_CMD_COMPLETE           (1U << 31U)
#define UKE_UCSI_CCI_DATA_LEN(c)            (((c) >> 8U) & 0xFFU)
#define UKE_UCSI_CCI_CONN_CHG(c)            (((c) >> 1U) & 0x7FU)

#define UKE_UCSI_CMD_PPM_RESET              0x01ULL
#define UKE_UCSI_CMD_CLEAR_RESET            0x05ULL
#define UKE_UCSI_CMD_ENABLE_ALL             (0x05ULL | 0xDBE70000ULL)
#define UKE_UCSI_CMD_ACK_CMD                (0x04ULL | (1ULL << 17))
#define UKE_UCSI_CMD_ACK_CHG                (0x04ULL | (1ULL << 16))
#define UKE_UCSI_CMD_GET_ALTMODES_SOP       (0x0CULL | (1ULL << 16) | (1ULL << 24) | (1ULL << 40))
#define UKE_UCSI_CMD_GET_CURRENT_CAM        (0x0EULL | (1ULL << 16))
#define UKE_UCSI_CMD_GET_CONN_STATUS        (0x12ULL | (1ULL << 16))

#define UKE_PMIC_OP_ENABLE_NOTIFY           0x04U
#define UKE_PMIC_OP_NOTIFICATION            0x07U
#define UKE_PMIC_OP_BATTERY_GET             0x30U
#define UKE_PMIC_OP_BATTERY_SET             0x31U
#define UKE_PMIC_OP_USB_GET                 0x32U
#define UKE_PMIC_OP_USB_SET                 0x33U
#define UKE_PMIC_OP_XM_GET                  0x50U   /* Xiaomi Pad 7 OEM fast-charge & FG props */
#define UKE_PMIC_OP_XM_SET                  0x51U

/* Battery property IDs verified live on SM7675 / Xiaomi Pad 7 (qti_battery_charger.ko) */
#define UKE_PMIC_BATT_PROP_STATUS           0U
#define UKE_PMIC_BATT_PROP_HEALTH           1U
#define UKE_PMIC_BATT_PROP_PRESENT          2U
#define UKE_PMIC_BATT_PROP_CHARGE_TYPE      3U      /* 1=None, 2=Trickle, 3=Fast, 4=Standard, 5=Adaptive */
#define UKE_PMIC_BATT_PROP_CAPACITY         4U      /* 0..10000, whole-percent steps on Pad 7 */
#define UKE_PMIC_BATT_PROP_SOH              5U      /* 0..100 (%) */
#define UKE_PMIC_BATT_PROP_VOLTAGE_OCV      6U      /* uV */
#define UKE_PMIC_BATT_PROP_VOLTAGE_NOW      7U      /* uV */
#define UKE_PMIC_BATT_PROP_CURRENT_NOW      9U      /* uA (signed, discharge-positive) */
#define UKE_PMIC_BATT_PROP_THERMAL_LEVEL    10U     /* 0..15 OEM mi,thermal index (0=8200 mA max) */
#define UKE_PMIC_BATT_PROP_CHG_CTRL_LIM     11U     /* uA active charge current limit */
#define UKE_PMIC_BATT_PROP_CHG_CTRL_LIM_MAX 12U     /* uA max charge current */
#define UKE_PMIC_BATT_PROP_TEMP             13U     /* 0.01 C (signed) */
#define UKE_PMIC_BATT_PROP_CHARGE_COUNTER   15U     /* mAh (<100000) or uAh */
#define UKE_PMIC_BATT_PROP_CYCLE_COUNT      16U
#define UKE_PMIC_BATT_PROP_FULL_DESIGN      17U     /* uAh (8850000 = 8850 mAh) */
#define UKE_PMIC_BATT_PROP_FULL_CHARGE      18U     /* uAh (e.g. 8635000 = 8635 mAh) */
#define UKE_PMIC_BATT_PROP_TIME_TO_FULL     20U     /* seconds (-1 if n/a) */
#define UKE_PMIC_BATT_PROP_TIME_TO_EMPTY    21U     /* seconds (-1 if n/a) */

/* USB property IDs verified live on SM7675 / Xiaomi Pad 7 */
#define UKE_PMIC_USB_PROP_ONLINE            0U
#define UKE_PMIC_USB_PROP_VOLTAGE_NOW       1U      /* uV */
#define UKE_PMIC_USB_PROP_VOLTAGE_MAX       2U      /* uV */
#define UKE_PMIC_USB_PROP_CURRENT_NOW       3U      /* uA */
#define UKE_PMIC_USB_PROP_CURRENT_MAX       4U      /* uA */
#define UKE_PMIC_USB_PROP_INPUT_CURR_LIMIT  5U      /* uA */
#define UKE_PMIC_USB_PROP_TYPE              6U      /* 1=SDP,2=DCP,3=CDP,5=C,6=PD,7=PD_DRP,8=PD_PPS */
#define UKE_PMIC_USB_PROP_ADAP_TYPE         7U
#define UKE_PMIC_USB_PROP_REAL_TYPE         11U     /* 0..9 + 0x80=HVDCP,0x81=HVDCP_3,0x82=HVDCP_3P5,0x83=FLOAT */
#define UKE_PMIC_USB_PROP_TYPEC_COMPLIANT   12U

/* Xiaomi OEM XM_PROP IDs (op=0x50 GET / 0x51 SET, verified from Pad 7 qti_battery_charger.ko) */
#define UKE_PMIC_XM_PROP_AUTHENTIC          0x04U
#define UKE_PMIC_XM_PROP_REAL_TYPE          0x08U   /* Xiaomi real_type */
#define UKE_PMIC_XM_PROP_THERMAL_SCENE      0x0AU
#define UKE_PMIC_XM_PROP_VERIFY_PROCESS     0x13U   /* MI FC2.0 verify_process */
#define UKE_PMIC_XM_PROP_CHARGE_CONTROL_EN  0x19U   /* 1=charging enabled, 0=paused (bypass) */
#define UKE_PMIC_XM_PROP_CURRENT_STATE      0x1CU   /* PD/UVDM state machine state */
#define UKE_PMIC_XM_PROP_ADAPTER_ID         0x1DU   /* Xiaomi adapter hardware ID */
#define UKE_PMIC_XM_PROP_ADAPTER_SVID       0x1EU   /* USB PD SVID (0x2717 = Xiaomi) */
#define UKE_PMIC_XM_PROP_PD_VERIFED         0x1FU
#define UKE_PMIC_XM_PROP_PDO2               0x20U
#define UKE_PMIC_XM_PROP_CP_MODE            0x23U
#define UKE_PMIC_XM_PROP_CP_BUS_CURRENT     0x26U
#define UKE_PMIC_XM_PROP_CP_SLAVE_CURRENT   0x27U
#define UKE_PMIC_XM_PROP_CP_BUS_VOLTAGE     0x29U
#define UKE_PMIC_XM_PROP_CC_ORIENTATION     0x34U   /* 0=none, 1=CC1, 2=CC2 */
#define UKE_PMIC_XM_PROP_INPUT_SUSPEND      0x35U   /* 0=normal, 1=USB input suspended */
#define UKE_PMIC_XM_PROP_FASTCHG_MODE       0x36U   /* 0=std, 1=fast, 2=turbo */
#define UKE_PMIC_XM_PROP_NIGHT_CHARGING     0x37U   /* 0=off, 1=OEM 80% protection mode */
#define UKE_PMIC_XM_PROP_SOC_DECIMAL        0x39U   /* 0..99 decimal part of UI SoC */
#define UKE_PMIC_XM_PROP_SOC_DECIMAL_RATE   0x3AU   /* 10s ramp delta (0.01% units) */
#define UKE_PMIC_XM_PROP_APDO_MAX           0x3CU   /* max negotiated PPS wattage (W) */
#define UKE_PMIC_XM_PROP_SHUTDOWN_DELAY     0x6EU   /* OEM ADSP shutdown-delay state */
#define UKE_PMIC_XM_PROP_THERMAL_REMOVE     0x70U
#define UKE_PMIC_XM_PROP_BATT_TEMP          0x73U   /* 0.1 C */
#define UKE_PMIC_XM_PROP_FB_BLANK           0x74U   /* 0 = screen ON (unblank), 1 = screen OFF (blank) */
#define UKE_PMIC_XM_PROP_FG1_FASTCHARGE     0xBBU   /* FFC high-voltage fast-charge active */
#define UKE_PMIC_XM_PROP_FG1_RSOC           0xC2U   /* raw fuel-gauge RSOC (0.01%) */

/* User-selectable charging thermal profiles */
#define UKE_CHG_SPEED_COOL                  0U      /* Low-heat / longevity (<= 4400 mA) */
#define UKE_CHG_SPEED_OEM                   1U      /* Stock Pad 7 OEM thermal curve */
#define UKE_CHG_SPEED_TURBO                 2U      /* Relaxed ceiling (still protected >= 45.5 C) */
#define UKE_PMIC_FALLBACK_VBAT_MV           3700U   /* OEM AP fallback if voltage_now fails during timeout guard */

/* Pen dock/identity XM_GET (0x50) properties verified from Pad 7 qti_battery_charger.ko
 * and live pen-pmic-attached.json capture. */
#define UKE_PMIC_XM_PROP_PEN_MAC_LO         0x5FU   /* bits 31..0 of 48-bit pen BLE address */
#define UKE_PMIC_XM_PROP_PEN_MAC_HI         0x60U   /* bits 47..32 of 48-bit pen BLE address */
#define UKE_PMIC_XM_PROP_PEN_TX_CURRENT     0x61U   /* wireless TX current (signed) */
#define UKE_PMIC_XM_PROP_PEN_TX_VOLTAGE     0x62U   /* wireless TX voltage */
#define UKE_PMIC_XM_PROP_PEN_SOC            0x63U   /* 0..100 % */
#define UKE_PMIC_XM_PROP_PEN_HALL3          0x64U   /* 0/1 (attached = 0) */
#define UKE_PMIC_XM_PROP_PEN_HALL4          0x65U   /* 0/1 (attached = 1) */
#define UKE_PMIC_XM_PROP_PEN_TX_STATE       0x6AU   /* 0=off, 201=active wireless TX */
#define UKE_PMIC_XM_PROP_PEN_PLACE_ERR      0x6BU   /* raw placement error, Xiaomi uke-v-oss */
#define UKE_PMIC_PEN_TX_STATE_CHARGING      201U

#define UKE_PEN_VALID_MAC_LO                0x01U
#define UKE_PEN_VALID_MAC_HI                0x02U
#define UKE_PEN_VALID_SOC                   0x04U
#define UKE_PEN_VALID_HALL3                 0x08U
#define UKE_PEN_VALID_HALL4                 0x10U
#define UKE_PEN_VALID_MAC                   (UKE_PEN_VALID_MAC_LO | UKE_PEN_VALID_MAC_HI)
#define UKE_PEN_VALID_ALL                   0x1FU

#define UKE_PEN_VALID_TX_CURRENT            0x20U
#define UKE_PEN_VALID_TX_VOLTAGE            0x40U
#define UKE_PEN_VALID_TX_STATE              0x80U

/* Atomic v1 volatile dock snapshot contract (PEN-DOCK-2026-12-02.md / UkePenAutoPair 1.2.3). */
#define UKE_PEN_DOCK_PUBLISHER_VERSION      1U
#define UKE_PEN_DOCK_SNAPSHOT_BYTES         48U
#define UKE_PEN_DOCK_MAX_AGE_100NS          100000000ULL /* 10 seconds in 100 ns interrupt time */

/* USB real type fast-charge protocol codes */
#define UKE_USB_REAL_TYPE_UNKNOWN           0U
#define UKE_USB_REAL_TYPE_SDP               1U
#define UKE_USB_REAL_TYPE_DCP               2U
#define UKE_USB_REAL_TYPE_CDP               3U
#define UKE_USB_REAL_TYPE_USB_C             5U
#define UKE_USB_REAL_TYPE_PD                6U
#define UKE_USB_REAL_TYPE_PD_DRP            7U
#define UKE_USB_REAL_TYPE_PD_PPS            8U
#define UKE_USB_REAL_TYPE_HVDCP             0x80U
#define UKE_USB_REAL_TYPE_HVDCP_3           0x81U
#define UKE_USB_REAL_TYPE_HVDCP_3P5         0x82U
#define UKE_USB_REAL_TYPE_FLOAT             0x83U

/* OEM shutdown-voltage guard from Pad 7 DTS (3150 mV + 50 mV margin in battery_psy_get_prop) */
#define UKE_PMIC_SHUTDOWN_VOLT_MV           3150U
#define UKE_PMIC_SHUTDOWN_GUARD_MV          3200U

#define UKE_PMIC_REQ_BYTES                  24U
#define UKE_PMIC_NOTIFY_REQ_BYTES           28U

#define UKE_PMIC_VALID_STATUS       (1U << 0)
#define UKE_PMIC_VALID_CAPACITY     (1U << 2)
#define UKE_PMIC_VALID_VOLTAGE      (1U << 3)
#define UKE_PMIC_VALID_CURRENT      (1U << 4)
#define UKE_PMIC_VALID_TEMP         (1U << 5)
#define UKE_PMIC_VALID_DESIGN       (1U << 8)
#define UKE_PMIC_VALID_FULL         (1U << 9)
#define UKE_PMIC_VALID_USB_ONLINE   (1U << 12)
#define UKE_PMIC_VALID_OCV          (1U << 17)
#define UKE_PMIC_VALID_SOC_DECIMAL  (1U << 29)
#define UKE_PMIC_CORE_MASK          (UKE_PMIC_VALID_STATUS | UKE_PMIC_VALID_CAPACITY | \
    UKE_PMIC_VALID_VOLTAGE | UKE_PMIC_VALID_CURRENT | UKE_PMIC_VALID_TEMP | \
    UKE_PMIC_VALID_DESIGN | UKE_PMIC_VALID_FULL | UKE_PMIC_VALID_USB_ONLINE | \
    UKE_PMIC_VALID_OCV | UKE_PMIC_VALID_SOC_DECIMAL)

#define UKE_PMIC_CAPACITY_GRACE_ROUNDS 3U
#define UKE_PMIC_CAPACITY_GRACE_MS     15000U
#define UKE_SOC_AGE_UNKNOWN            0xFFFFFFFFU

#define UKE_PMIC_FG_KICK_ACTIVE_MS     10000U
#define UKE_PMIC_FG_KICK_IDLE_MS       30000U
#define UKE_PMIC_FG_KICK_LOW_SOC_PCT   10U

uke_u32 UkePmicFgKickIntervalMs(uke_u32 displayOff, uke_u32 socPct);
int UkePmicShouldKickFgMonitor(
    uke_u32 usbOnline, uke_u32 usbValid, uke_u64 nowMs, uke_u64 lastKickMs,
    uke_u32 displayOff, uke_u32 socPct);

typedef struct _UKE_PMIC_PROBE_BACKOFF {
    uke_u64 ProbeAfterMs;
    uke_u32 DelayMs;
} UKE_PMIC_PROBE_BACKOFF;

void UkePmicDelayNextProbe(UKE_PMIC_PROBE_BACKOFF *backoff, uke_u64 nowMs);

typedef enum _UKE_SOC_SOURCE {
    UKE_SOC_NONE, UKE_SOC_GLINK_FRESH, UKE_SOC_GLINK_CACHED, UKE_SOC_SPMI_FALLBACK
} UKE_SOC_SOURCE;

typedef enum _UKE_PMIC_CAP_RESULT {
    UKE_PMIC_CAP_MISSING, UKE_PMIC_CAP_TIMEOUT, UKE_PMIC_CAP_RECEIVED
} UKE_PMIC_CAP_RESULT;

typedef struct _UKE_PMIC_SOC_CACHE {
    uke_u64 GlinkGen;
    uke_u64 LastFreshCapacityMs;
    uke_u32 HasFreshCapacity;
    uke_u32 LastFreshRaw;
    uke_u32 LastNonZeroSoc;
    uke_u32 CapacityMissStreak;
    uke_u32 CapFreshCount;
    uke_u32 CapMissCount;
    uke_i32 LastRawCap;
} UKE_PMIC_SOC_CACHE;

typedef enum _UKE_PMIC_RX_ROUTE {
    UKE_PMIC_RX_UNRELATED, UKE_PMIC_RX_REPLY, UKE_PMIC_RX_BC_NOTIFY,
    UKE_PMIC_RX_PAN, UKE_PMIC_RX_UCSI, UKE_PMIC_RX_BC_CONTROL
} UKE_PMIC_RX_ROUTE;

#define UKE_PMIC_RX_PROP_MISMATCH_BUDGET 6U
#define UKE_PMIC_RX_NO_PROPERTY          0xFFFFFFFFU

UKE_PMIC_RX_ROUTE UkePmicRouteRx(
    const uke_u8 *buf, uke_u32 len, uke_u32 owner, uke_u32 opcode, uke_u32 property);
uke_u32 UkePmicRxConsumesSlot(UKE_PMIC_RX_ROUTE route);
void UkePmicAdvanceGlinkGen(UKE_PMIC_SOC_CACHE *cache);
uke_u32 UkePmicCapacityAgeMs(const UKE_PMIC_SOC_CACHE *cache, uke_u64 nowMs);

typedef struct _UKE_PMIC_BATT_DATA {
    uke_u32 ValidMask;
    uke_u32 Status;             /* 1=charging, 2=discharging, 3=not charging, 4=full */
    uke_u32 Present;
    uke_u32 ChargeType;         /* 1=None, 2=Trickle, 3=Fast */
    uke_u32 SocPercent;         /* 0..100 exact OEM truncated UI SoC with 3200 mV guard */
    uke_u32 SocCentiPct;        /* Raw BATT_PROP_CAPACITY in 0.01% units */
    uke_u32 LastNonZeroSoc;     /* cached >0% OEM UI SoC for shutdown-voltage guard */
    uke_u32 SohPercent;         /* 0..100% battery state of health */
    uke_u32 OcvMv;              /* open-circuit voltage mV */
    uke_u32 VoltageMv;
    uke_i32 CurrentMa;          /* positive = charging, negative = discharging */
    uke_i32 TempCentiC;         /* e.g. 3400 = 34.00 C */
    uke_u32 TempValid;
    uke_u32 ChargeMah;
    uke_u32 FullMah;
    uke_u32 DesignMah;
    uke_u32 Cycles;
    uke_i32 TimeToEmptySec;
    uke_i32 TimeToFullSec;
    uke_u32 ThermalLevel;       /* active OEM mi,thermal index (0=8200 mA) */
    uke_u32 ChgCtrlLimMa;       /* active charge current limit (mA) */
    uke_u32 UsbOnline;
    uke_u32 UsbType;
    uke_u32 UsbRealType;        /* USB_PROP_REAL_TYPE (PD/PPS/HVDCP_3/SDP/DCP) */
    uke_u32 AdapterMv;
    uke_u32 AdapterMa;
    uke_u32 AdapterMaxMv;
    uke_u32 AdapterMaxMa;
    uke_u32 InputLimitMa;
    uke_u32 AdapterWatts;
    /* Xiaomi OEM fast-charge & FG telemetry (op=0x50) */
    uke_u32 FastchgMode;        /* 0=std, 1=fast, 2=turbo */
    uke_u32 ApdoMaxWatts;       /* negotiated PPS APDO max watts (up to 45 W) */
    uke_u32 PdVerified;         /* Mi PD VDM verification flag */
    uke_u32 Fg1Fastcharge;      /* FFC high-voltage taper mode active */
    uke_u32 Fg1RsocCentiPct;    /* raw FG RSOC in 0.01% */
    uke_u32 SocDecimal;         /* 0..99 OEM decimal SoC */
    uke_u32 SocDecimalRate;     /* OEM 10s decimal animation rate */
    uke_u32 Pdo2;               /* negotiated PDO2 profile */
    /* Extended OEM fast-charge handshake & protection telemetry */
    uke_u32 ExtValidMask;
    uke_u32 ShutdownDelay;      /* XM_PROP 0x6E */
    uke_u32 CcOrientation;      /* XM_PROP 0x34 (0=none, 1=CC1, 2=CC2) */
    uke_u32 AdapterSvid;        /* XM_PROP 0x1E (0x2717 = Xiaomi) */
    uke_u32 AdapterId;          /* XM_PROP 0x1D */
    uke_u32 CurrentState;       /* XM_PROP 0x1C */
    uke_u32 NightCharging;      /* XM_PROP 0x37 */
    uke_u32 InputSuspend;       /* XM_PROP 0x35 */
    uke_u32 ChargeControlEn;    /* XM_PROP 0x19 */
    uke_u32 XmRealType;         /* XM_PROP 0x08 */
    /* Charge-pump values published without unit conversion until checked on the board. */
    uke_u32 ChargePumpValidMask;
    uke_u32 ChargePumpMode;
    uke_u32 ChargePumpMainCurrentRaw;
    uke_u32 ChargePumpSlaveCurrentRaw;
    uke_u32 ChargePumpBusVoltageRaw;
    /* Read-only pen charger/identification telemetry (XM_GET 0x5F/0x60/0x61/0x62/0x63/0x64/0x65/0x6A). */
    uke_u32 PenMacLo;
    uke_u32 PenMacHi;
    uke_u32 PenSoc;
    uke_u32 PenHall3;
    uke_u32 PenHall4;
    uke_u32 PenValidMask;
    uke_i32 PenTxCurrent;
    uke_u32 PenTxVoltage;
    uke_u32 PenTxState;
    uke_u8  PenCharging;
    uke_u32 PenTxValidMask;
    uke_i32 PenPlaceErr;
    uke_u8  PenPlaceErrValid;
} UKE_PMIC_BATT_DATA;

/* Exact 48-byte REG_BINARY written atomically to Parameters\PenDockLive\PenDockSnapshot. */
typedef struct _UKE_PEN_DOCK_SNAPSHOT {
    uke_u32 Version;
    uke_u32 Size;
    uke_u32 ValidMask;
    uke_u32 MacLo;
    uke_u32 MacHi;
    uke_u32 Soc;
    uke_u32 Hall3;
    uke_u32 Hall4;
    uke_u64 Sequence;
    uke_u64 InterruptTime100ns;
} UKE_PEN_DOCK_SNAPSHOT;

#ifdef UKE_KERNEL_BUILD
C_ASSERT(sizeof(UKE_PEN_DOCK_SNAPSHOT) == UKE_PEN_DOCK_SNAPSHOT_BYTES);
C_ASSERT(FIELD_OFFSET(UKE_PEN_DOCK_SNAPSHOT, Sequence) == 32U);
C_ASSERT(FIELD_OFFSET(UKE_PEN_DOCK_SNAPSHOT, InterruptTime100ns) == 40U);
#endif

typedef struct _UKE_PMIC_PAN_EVENT {
    uke_u16 svid;
    uke_u8  rawOrient;
    uke_u8  mux;
    uke_u8  pin;
    uke_u8  hpd;
    uke_u8  irq;
} UKE_PMIC_PAN_EVENT;

uke_u32 UkePmicBuildGetPropReq(uke_u32 opcode, uke_u32 propId, uke_u8 outBuf[UKE_PMIC_REQ_BYTES]);
uke_u32 UkePmicBuildSetPropReq(uke_u32 opcode, uke_u32 propId, uke_u32 value, uke_u8 outBuf[UKE_PMIC_REQ_BYTES]);
uke_u32 UkePmicBuildEnableNotifyReq(uke_u8 outBuf[UKE_PMIC_NOTIFY_REQ_BYTES]);
uke_u32 UkePmicBuildPanReq(uke_u32 cmd, uke_u8 outBuf[UKE_PMIC_PAN_REQ_BYTES]);
int UkePmicParsePanNotify(const uke_u8 *buf, uke_u32 len, UKE_PMIC_PAN_EVENT *out);
uke_u32 UkePmicPackDpAltModeEvent(const UKE_PMIC_PAN_EVENT *ev);
uke_u32 UkePmicBuildUcsiReadReq(uke_u8 outBuf[UKE_PMIC_UCSI_READ_REQ_BYTES]);
uke_u32 UkePmicBuildUcsiWriteReq(uke_u32 bufBytes, uke_u64 control, uke_u8 *outBuf);
int UkePmicParseUcsiReadRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 *outBufBytes,
    uke_u32 *outVersion,
    uke_u32 *outCci,
    uke_u8 outMsgIn[16]
);
int UkePmicParseUcsiWriteRsp(const uke_u8 *buf, uke_u32 len, uke_u32 *outRc);
int UkePmicIsUcsiNotify(const uke_u8 *buf, uke_u32 len, uke_u32 *outCci);
int UkePmicParsePropRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 expectOpcode,
    uke_u32 expectProp,
    uke_i32 *outValue
);
int UkePmicParseSetRsp(
    const uke_u8 *buf,
    uke_u32 len,
    uke_u32 expectOpcode,
    uke_u32 expectProp
);
UKE_SOC_SOURCE UkePmicResolveCapacity(
    UKE_PMIC_SOC_CACHE *cache, UKE_PMIC_BATT_DATA *sample, UKE_PMIC_CAP_RESULT result,
    uke_i32 wireValue, uke_u64 receivedMs, uke_u64 nowMs);
void UkePmicApplyPropValue(UKE_PMIC_BATT_DATA *data, uke_u32 opcode, uke_u32 propId, uke_i32 val);
uke_u32 UkePmicComputeOemSocPercent(uke_u32 rawCentiPct, uke_u32 voltageMv, uke_u32 lastNonZeroSoc);
uke_u32 UkePmicComputeOemSocPercentEx(
    uke_u32 rawCentiPct,
    uke_u32 voltageMv,
    uke_u32 lastNonZeroSoc,
    uke_u32 capacityTimedOut
);
uke_u32 UkePmicSelectThermalLevel(uke_i32 tempCentiC, uke_u32 tempValid);
uke_u32 UkePmicSelectThermalLevelEx(uke_i32 tempCentiC, uke_u32 tempValid, uke_u32 speedMode);
void UkePmicComputeChargeLimitAction(
    uke_u32 usbOnline,
    uke_u32 socPct,
    uke_u32 limitPct,
    uke_u32 prevPaused,
    uke_u32 *outPauseCharging,
    uke_u32 *outNightCharging
);
uke_u32 UkePmicGetAdapterInputMw(const UKE_PMIC_BATT_DATA *data);
uke_u32 UkePmicIsFastChargeActive(const UKE_PMIC_BATT_DATA *data);
uke_u32 UkePmicCentiCToTenthsKelvin(uke_i32 centiC);
int UkePmicCombinePenMac(uke_u32 macLo, uke_u32 macHi16, uke_u64 *outMac);
int UkePmicIsValidPenMac(uke_u64 mac);
int UkePmicFormatPenMac(uke_u64 mac, uke_wchar out[18]);
int UkePmicGetPenMac(const UKE_PMIC_BATT_DATA *data, uke_u64 *outMac);
uke_u32 UkePmicIsPenCharging(const UKE_PMIC_BATT_DATA *data);
void UkePmicBuildPenDockSnapshot(
    const UKE_PMIC_BATT_DATA *data,
    uke_u64 *inoutSequence,
    uke_u64 interruptTime100ns,
    UKE_PEN_DOCK_SNAPSHOT *out
);
void UkePmicClearPenDockSnapshot(UKE_PEN_DOCK_SNAPSHOT *out);
int UkePmicValidatePenDockSnapshot(const UKE_PEN_DOCK_SNAPSHOT *snap, uke_u64 now100ns);

#ifdef __cplusplus
}
#endif
