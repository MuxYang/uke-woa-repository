/* SPDX-License-Identifier: MIT */
#pragma once

/*
 * uke_pen_proto.h - board pen fusion core for Xiaomi Pad 7 (uke).
 *
 * Sources:
 *  - NativeFocusPenPro b946ec01745f4888020339f2137a634339b9443f
 *      UkePenBle.h, UkePenReports.cpp, UkePenStroke.h (BSD-2-Clause-Patent).
 *    Only report sizing, pressure field position and timing constants were
 *    re-derived; no Apple-platform code is included.
 *  - uke-touch-hid HID report layout (report id 1, 6 bytes per contact).
 *
 * The Focus Pen Pro (VID 0x0022 / PID 0x5081) advertises a HID report map
 * with report ids 1 (mouse), 2 (1-byte body/key gesture), 5 (14-byte vendor
 * pressure frame) and 6 (20-byte motion frame).  The standard Focus Pen
 * (VID 0x0022 / PID 0x4D80) exposes ids 1, 2 and 5 only; its vendor
 * top-level collection stays on usage page 0x07 (Generic Desktop) usage
 * 0x57, with report id 5 carrying 14 data bytes.  Windows opens the mouse
 * and keyboard collections exclusively, so only the vendor collection is
 * readable.  Only report 5 is used for pressure; ids 2 and 6 are accepted
 * for timing/diagnostics but never turned into HID fields.
 */

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
typedef INT8   uke_i8;
typedef INT32  uke_i32;
typedef INT64  uke_i64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
typedef int8_t   uke_i8;
typedef int32_t  uke_i32;
typedef int64_t  uke_i64;
#endif

/* Panel logical range is identical to the touch digitizer descriptor. */
#define UKE_PEN_X_MAX                 31999U
#define UKE_PEN_Y_MAX                 21359U

/* Report ids observed in the P81c report map. */
#define UKE_PEN_BLE_ID_MOUSE          1U
#define UKE_PEN_BLE_ID_BODY           2U
#define UKE_PEN_BLE_ID_PRESSURE       5U
#define UKE_PEN_BLE_ID_MOTION         6U

#define UKE_PEN_BLE_BODY_LEN_BODY     1U
#define UKE_PEN_BLE_BODY_LEN_PRESSURE 14U
#define UKE_PEN_BLE_BODY_LEN_MOTION   20U

/* Raw pressure ranges (verified from libtouchreport.so 0xbd8a8 + o82_nova_thp_config.ini).
 * M80p (Focus Pen PID 0x4D80) raw BLE pressure is 0..8191 (0x1FFF).
 * P81c (Focus Pen Pro PID 0x5081) raw BLE pressure is 0..16383 (0x3FFF).
 * Legacy bridge scaling uses UKE_PEN_PRESSURE_RAW_MAX (0x4000).
 * All scale into the HID logical range 0..16383. */
#define UKE_PEN_PRESSURE_RAW_MAX      0x4000U
#define UKE_PEN_PRESSURE_M80P_RAW_MAX 8191U
#define UKE_PEN_PRESSURE_P81C_RAW_MAX 16383U
#define UKE_PEN_PRESSURE_HID_MAX      16383U

/* Android libtouchreport.so BLE pressure FIFO capacity (0xbd8a8). */
#define UKE_PEN_BLE_FIFO_CAP          10U

/* Optional pen model hint in UKE_PEN_SUBMIT.Reserved (ABI v2 compatible). */
#define UKE_PEN_MODEL_DEFAULT         0U
#define UKE_PEN_MODEL_M80P            1U  /* Focus Pen 0x4D80 (max 8191) */
#define UKE_PEN_MODEL_P81C            2U  /* Focus Pen Pro 0x5081 (max 16383) */

/* Tilt is reported in whole degrees (legacy ABI) and centi-degrees (HID report). */
#define UKE_PEN_TILT_MAX              60
#define UKE_PEN_TILT_MIN              (-UKE_PEN_TILT_MAX)
#define UKE_PEN_TILT_CENTI_MAX        7000
#define UKE_PEN_TILT_CENTI_MIN        (-UKE_PEN_TILT_CENTI_MAX)

/* PenPanelSource registry values.  Only an explicit 1 selects the kernel
 * touch-interface poller; every other value keeps the user-mode bridge
 * submit path (historical default 0). */
#define UKE_PEN_PANEL_SOURCE_BRIDGE   0U
#define UKE_PEN_PANEL_SOURCE_TOUCH    1U

/* Timing constants re-derived from UkePenStroke.h. */
#define UKE_PEN_MS                    10000ULL      /* 100 ns units */
#define UKE_PEN_PRESSURE_INPUT_MAX_AGE (120ULL * UKE_PEN_MS)
#define UKE_PEN_PRESSURE_MAX_AGE       (240ULL * UKE_PEN_MS)
#define UKE_PEN_PRESSURE_LEAD          (8ULL * UKE_PEN_MS)
#define UKE_PEN_PRESSURE_START_WAIT    (16ULL * UKE_PEN_MS)
#define UKE_PEN_LIFT_CONFIRM           (16ULL * UKE_PEN_MS)
#define UKE_PEN_EDGE_LIFT_CONFIRM      (32ULL * UKE_PEN_MS)
#define UKE_PEN_PANEL_TIMEOUT          (50ULL * UKE_PEN_MS)
#define UKE_PEN_HOVER_MAX_AGE          (100ULL * UKE_PEN_MS)
#define UKE_PEN_HAPTIC_COOLDOWN        (60ULL * UKE_PEN_MS)
#define UKE_PEN_HAPTIC_EXPIRE          (125ULL * UKE_PEN_MS)
#define UKE_PEN_SQUEEZE_TIMEOUT        (5000ULL * UKE_PEN_MS)
#define UKE_PEN_SECONDARY_BUTTON_TIMEOUT (100ULL * UKE_PEN_MS)
#define UKE_PEN_TOUCH_RENEW_INTERVAL   (75ULL * UKE_PEN_MS)
#define UKE_PEN_BLE_HISTORY_CAP        32U
#define UKE_PEN_AUX_QUEUE_CAP          16U
#define UKE_PEN_HAPTIC_QUEUE_CAP       8U
#define UKE_PEN_EDGE_INSET_PX          48U

/* The kernel poller releases a contact when no new producer Sequence arrived
 * within this window.  It matches the bridge panel timeout so both sources
 * age out identically. */
#define UKE_PEN_PANEL_SOURCE_STALE     UKE_PEN_PANEL_TIMEOUT

/* HID report IDs & lengths exposed by uke_pen VHF device. */
#define UKE_PEN_REPORT_ID             1U
#define UKE_PEN_REPORT_LEN            23U
#define UKE_PEN_KEY_REPORT_ID         2U
#define UKE_PEN_KEY_REPORT_LEN        3U
#define UKE_PEN_RADIAL_REPORT_ID      3U
#define UKE_PEN_RADIAL_REPORT_LEN     3U
#define UKE_PEN_HAPTICS_CAPS_REPORT_ID 4U
#define UKE_PEN_HAPTICS_CAPS_LEN      51U
#define UKE_PEN_HAPTICS_OUT_REPORT_ID 5U
#define UKE_PEN_HAPTICS_OUT_LEN       7U
#define UKE_PEN_DESC_LEN              469U

/* Default Xiaomi VID and P81c vendor product id for Transducer Vendor ID. */
#define UKE_PEN_VENDOR_ID_XIAOMI      0x2717U

/* Bit order follows the descriptor's usage order: In Range bit0,
 * Tip Switch bit1, Barrel bit2, Invert bit3, Eraser bit4, SecondaryBarrel bit5. */
#define UKE_PEN_FLAG_INRANGE          0x01U
#define UKE_PEN_FLAG_TIP              0x02U
#define UKE_PEN_FLAG_BARREL           0x04U
#define UKE_PEN_FLAG_INVERT           0x08U
#define UKE_PEN_FLAG_ERASER           0x10U
#define UKE_PEN_FLAG_SECONDARY_BARREL 0x20U

/* Gesture & native feature modes (matches registry PenDoubleTapMode / PenSlideMode / PenTwistMode). */
#define UKE_PEN_DOUBLE_TAP_ERASER     0U
#define UKE_PEN_DOUBLE_TAP_SECONDARY  1U
#define UKE_PEN_DOUBLE_TAP_DISABLED   2U

#define UKE_PEN_HAPTIC_DOUBLE_TAP     0x17U /* Reserved internal bridge tag. */

#define UKE_PEN_SLIDE_RADIAL          0U
#define UKE_PEN_SLIDE_ZOOM            1U
#define UKE_PEN_SLIDE_UNDO_REDO       2U
#define UKE_PEN_SLIDE_PAGE_NAV        3U
#define UKE_PEN_SLIDE_DISABLED        4U

#define UKE_PEN_TWIST_DEFAULT         0U
#define UKE_PEN_TWIST_IMU             1U

/* Aux report packet queued for VHF submission (Keyboard Report 2 or Radial Report 3). */
typedef struct _UKE_PEN_AUX_REPORT {
    uke_u8 Data[UKE_PEN_KEY_REPORT_LEN];
    uke_u8 Len;
} UKE_PEN_AUX_REPORT;

/* Active pen suppression is a renewable lease at the touch driver. */
typedef struct _UKE_PEN_TOUCH_SYNC {
    uke_u64 NextAttempt;
    uke_u8 LastAttemptInRange;
    uke_u8 SyncedInRange;
} UKE_PEN_TOUCH_SYNC;

int UkePenTouchSyncDue(const UKE_PEN_TOUCH_SYNC *sync, uke_u8 inRange, uke_u64 now);
void UkePenTouchSyncComplete(UKE_PEN_TOUCH_SYNC *sync, uke_u8 inRange, int success, uke_u64 now);

/* Coalesced outgoing FE11 haptic request for ProRadio/FE11 sender. */
typedef struct _UKE_PEN_HAPTIC_ITEM {
    uke_u64 QueuedTime;
    uke_u64 ExpireTime;
    uke_u16 Waveform;
    uke_u8  Intensity;
    uke_u8  RepeatCount;
    uke_u16 RetriggerMs;
    uke_u8  Fe11Texture;
} UKE_PEN_HAPTIC_ITEM;

typedef struct _UKE_PEN_BLE_HIST_ENTRY {
    uke_u64 Time;
    uke_u16 Pressure;
    uke_u8  Valid;
} UKE_PEN_BLE_HIST_ENTRY;

/* Status counters exposed through the driver IOCTL and registry telemetry. */
typedef struct _UKE_PEN_STATE {
    /* Panel side. */
    uke_u64 PanelSamples;
    uke_u64 PanelTimeouts;
    uke_u64 PanelClamped;
    uke_u64 PanelLastTime;
    uke_u16 PanelX;
    uke_u16 PanelY;
    uke_u16 PanelPressure;
    uke_i32 PanelTiltX;
    uke_i32 PanelTiltY;
    uke_i32 PanelTiltXCenti;
    uke_i32 PanelTiltYCenti;
    uke_u16 PanelTwist;
    uke_u8  PanelTip;
    uke_u8  PanelHover;
    uke_u8  PanelValid;
    uke_u8  PanelPressureSeen;

    /* BLE pressure side. */
    uke_u64 BleSamples;
    uke_u64 BlePressureSamples;
    uke_u64 BleBodySamples;
    uke_u64 BleMotionSamples;
    uke_u64 BleRejectedLength;
    uke_u64 BleRejectedReplay;
    uke_u64 BleDisconnects;
    uke_u64 BleLastTime[3];
    uke_u16 BleLastRaw;
    uke_u64 BleLastRawTime;
    uke_u8  BlePressureSeen;
    uke_u8  BleConnected;

    /* Android pressure FIFO deque (cap 10, zero-flush on lift) & Report 5 diagnostics. */
    uke_u16 BleFifoRaw[UKE_PEN_BLE_FIFO_CAP];
    uke_u64 BleFifoTime[UKE_PEN_BLE_FIFO_CAP];
    uke_u8  BleFifoHead;
    uke_u8  BleFifoCount;
    uke_u16 BleLastPushed;
    uke_u16 BleCurPressure;
    uke_u64 BleCurPressureTime;
    uke_u16 BlePressureRawMax;
    uke_u16 BleLastTx1Freq;
    uke_u16 BleLastTx2Freq;
    uke_u32 BleLastPenTickMs;
    uke_u8  BarrelPressed;
    uke_u8  HandFusionActive;

    /* Stroke continuity & 32-entry BLE pressure history (NativeFocusPenPro). */
    UKE_PEN_BLE_HIST_ENTRY BleHist[UKE_PEN_BLE_HISTORY_CAP];
    uke_u8  BleHistHead;
    uke_u64 BleZeroStartTime;
    uke_u64 EdgeHoverStartTime;
    uke_u16 LastContactX;
    uke_u16 LastContactY;
    uke_u16 PanelMaxX;
    uke_u16 PanelMaxY;
    uke_u8  EdgeStrokeActive;
    uke_u8  OnsetWaitEnabled;
    uke_u8  OnsetPending;

    /* Gesture state & configuration. */
    uke_u8  SqueezeDown;
    /* Former squeeze shortcut fields, retained for the GET_STATUS ABI. */
    uke_u8  ReservedSqueeze[2];
    uke_u8  LastBodyCode;
    uke_u8  BleModel;
    uke_u64 SqueezePressTime;
    uke_u8  EraserMode;
    uke_u8  SecondaryBarrel;
    uke_u8  DoubleTapMode;
    uke_u8  SlideMode;
    uke_u8  HapticsEnabled;
    uke_u8  TwistMode;

    /* Metadata & telemetry reported in Report 1 and Report 6 motion cache. */
    uke_u8  BatteryPct;
    uke_u8  BatteryCharging;
    uke_u8  Docked;
    uke_u32 TransducerSerial;
    uke_u16 TransducerVendorId;
    uke_u8  LastMotionReport[UKE_PEN_BLE_BODY_LEN_MOTION];
    uke_u8  MotionValid;

    /* Queues for native shortcuts/radial dial and haptics feedback. */
    UKE_PEN_AUX_REPORT AuxQueue[UKE_PEN_AUX_QUEUE_CAP];
    uke_u8  AuxHead;
    uke_u8  AuxCount;
    UKE_PEN_HAPTIC_ITEM HapticQueue[UKE_PEN_HAPTIC_QUEUE_CAP];
    uke_u8  HapticHead;
    uke_u8  HapticCount;
    uke_u64 LastHapticTickTime;

    /* Fusion state. */
    uke_u64 StrokeStart;
    uke_u64 StrokeLastContact;
    uke_u64 LiftTime;
    uke_u64 LastEmitTime;
    uke_u16 EmitPressure;
    uke_u8  WasTip;
    uke_u8  LiftPending;

    /* Output counters. */
    uke_u64 ReportsEmitted;
    uke_u64 ReportsDropped;
    uke_u64 LastTickStatus;

    /* Last emitted report for replay checks. */
    uke_u8  LastReport[UKE_PEN_REPORT_LEN];
} UKE_PEN_STATE;

typedef struct _UKE_PEN_REPORT {
    uke_u64 Time;
    uke_u16 X;
    uke_u16 Y;
    uke_u16 Pressure;
    uke_u8  Tip;
    uke_u8  InRange;
    uke_u8  Barrel;
    uke_u8  Invert;
    uke_u8  Eraser;
    uke_u8  SecondaryBarrel;
    uke_u8  Changed;
    uke_i32 TiltX;
    uke_i32 TiltY;
    uke_i32 TiltXCenti;
    uke_i32 TiltYCenti;
    uke_u16 Twist;
    uke_u16 ScanTime;
    uke_u32 TransducerSerial;
    uke_u16 TransducerVendorId;
    uke_u8  BatteryStrength;
} UKE_PEN_REPORT;

typedef struct _UKE_PEN_BLE_FRAME {
    uke_u8  ReportId;
    uke_u8  Body[UKE_PEN_BLE_BODY_LEN_MOTION];
    uke_u32 BodyLen;
    uke_u64 Time;
} UKE_PEN_BLE_FRAME;

/* Kernel panel source sample (PenPanelSource=1).  Pressure is already scaled
 * into the HID logical range; tilt is in whole degrees.  Tip/InRange are
 * explicit so the caller can map a producer frame without the fusion core
 * knowing the producer ABI. */
typedef struct _UKE_PEN_PEN_SAMPLE {
    uke_u16 X;
    uke_u16 Y;
    uke_u16 Pressure;
    uke_i32 TiltX;
    uke_i32 TiltY;
    uke_u8  Tip;
    uke_u8  InRange;
} UKE_PEN_PEN_SAMPLE;

/* Sequence dedup and staleness state for the kernel panel poller.  The
 * producer increments Sequence on every publish, so an identical Sequence
 * means the frame was already consumed and must not refresh the sample time. */
typedef struct _UKE_PEN_PANEL_POLL {
    uke_u32 LastSequence;
    uke_u32 FramesAccepted;
    uke_u32 FramesDuplicate;
    uke_u32 StaleReleases;
    uke_u64 LastFrameTime;
    uke_u8  SequenceValid;
    uke_u8  FrameSeen;
} UKE_PEN_PANEL_POLL;

void UkePenReset(UKE_PEN_STATE *state);

/* Returns 1 when the frame was accepted, 0 when rejected.  body excludes the
 * HID report id, which is passed separately. */
int UkePenBleAccept(
    UKE_PEN_STATE *state,
    uke_u8 reportId,
    const uke_u8 *body,
    uke_u32 bodyLen,
    uke_u64 now100ns
);

/* Panel sample. tip=1 while the digitizer reports contact; hover=1 when the
 * panel reports proximity without contact.  Coordinates are passed through
 * unchanged so Windows applies exactly the same mapping as the touch device. */
int UkePenPanelSample(
    UKE_PEN_STATE *state,
    uke_u16 x,
    uke_u16 y,
    uke_u8 tip,
    uke_u8 hover,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);

/* Panel sample carrying the pen fields captured by uke_touch_hid (kernel
 * panel source).  Tip requires InRange; InRange without Tip is hover.  The
 * pressure and tilt values are clamped here, not by the caller. */
/* A hand matrix supplies position. Contact requires a recent, positive physical pressure report. */
uke_u8 UkePenHandPressureTip(const UKE_PEN_STATE *state, uke_u64 now);
/* Android-verified 0x1D hand-frame fusion: pops BLE pressure FIFO (retaining cur_p across
 * 150 Hz BLE vs 240 Hz SPI, expired on freshness timeout/disconnect), masks pressure on
 * hover=1, emits Tip=1 with raw_out_p=(cur_p ? cur_p : 1) scaled by BlePressureRawMax on
 * hover=0, and immediately releases to Out-of-Range when present==0. */
int UkePenHandFuse(
    UKE_PEN_STATE *state,
    uke_u8 present,
    uke_u8 hover,
    uke_u16 x,
    uke_u16 y,
    uke_i32 tiltX,
    uke_i32 tiltY,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);
int UkePenHandFuseEx(
    UKE_PEN_STATE *state,
    uke_u8 present,
    uke_u8 hover,
    uke_u16 x,
    uke_u16 y,
    uke_i32 tiltX,
    uke_i32 tiltY,
    uke_i32 tiltXCenti,
    uke_i32 tiltYCenti,
    uke_u16 twist,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);
void UkePenSetBlePressureMax(UKE_PEN_STATE *state, uke_u16 rawMax);
void UkePenSetBarrel(UKE_PEN_STATE *state, uke_u8 pressed);
void UkePenSetOnsetWait(UKE_PEN_STATE *state, uke_u8 enabled);
void UkePenSetPanelPixels(UKE_PEN_STATE *state, uke_u16 maxX, uke_u16 maxY);
int UkePenAtPanelEdge(const UKE_PEN_STATE *state, uke_u16 x, uke_u16 y);
void UkePenSetBattery(
    UKE_PEN_STATE *state,
    uke_u8 batteryPct,
    uke_u8 charging,
    uke_u8 docked,
    uke_u32 serial,
    uke_u16 vendorId
);
void UkePenSetConfig(
    UKE_PEN_STATE *state,
    uke_u8 doubleTapMode,
    uke_u8 slideMode,
    uke_u8 hapticsEnabled,
    uke_u8 twistMode
);
void UkePenReleaseSideButtons(UKE_PEN_STATE *state);
uke_u16 UkePenConsumeBlePressure(UKE_PEN_STATE *state, uke_u64 now100ns);
int UkePenAuxPop(UKE_PEN_STATE *state, UKE_PEN_AUX_REPORT *out);
void UkePenPackKeyReport(uke_u8 modifiers, uke_u8 keycode, uke_u8 out[UKE_PEN_KEY_REPORT_LEN]);
void UkePenPackRadialReport(uke_u8 button, uke_i32 dialDelta, uke_u8 out[UKE_PEN_RADIAL_REPORT_LEN]);
void UkePenPackHapticsCaps(uke_u8 out[UKE_PEN_HAPTICS_CAPS_LEN]);
int UkePenHapticsHandleOutput(
    UKE_PEN_STATE *state,
    const uke_u8 *report,
    uke_u32 reportLen,
    uke_u64 now100ns
);
int UkePenHapticsEnqueue(
    UKE_PEN_STATE *state,
    uke_u16 waveform,
    uke_u8 intensity,
    uke_u8 repeatCount,
    uke_u16 retriggerMs,
    uke_u8 fe11Texture,
    uke_u64 now100ns
);
int UkePenHapticsDequeue(
    UKE_PEN_STATE *state,
    uke_u64 now100ns,
    UKE_PEN_HAPTIC_ITEM *out
);
int UkePenPanelPenSample(
    UKE_PEN_STATE *state,
    const UKE_PEN_PEN_SAMPLE *sample,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);

/* PenPanelSource registry interpretation: 1 => kernel touch poller, anything
 * else => historical user-mode bridge path. */
uke_u8 UkePenPanelSourceFromRegistry(uke_u32 registryValue);

void UkePenPanelPollReset(UKE_PEN_PANEL_POLL *poll);

/* Returns 1 when sequence differs from the last accepted one.  A repeated
 * Sequence is counted as a duplicate and does not update LastFrameTime. */
int UkePenPanelPollAccept(UKE_PEN_PANEL_POLL *poll, uke_u32 sequence, uke_u64 now100ns);

/* Releases a stalled kernel panel contact once no new Sequence has arrived
 * for UKE_PEN_PANEL_SOURCE_STALE.  Safe to call with no frame ever seen.
 * Returns out->Changed. */
int UkePenPanelPollAge(
    UKE_PEN_STATE *state,
    UKE_PEN_PANEL_POLL *poll,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);

int UkePenBleDisconnect(
    UKE_PEN_STATE *state,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);

/* Track BLE link state.  A disconnect clears pressure but leaves the panel
 * contact untouched, matching the upstream behaviour. */
void UkePenSetBleConnected(
    UKE_PEN_STATE *state,
    uke_u8 connected,
    uke_u64 now100ns
);

/* Time based release/lift handling.  Call at least every 10 ms. */
uke_u64 UkePenNextDeadline(const UKE_PEN_STATE *state);

int UkePenTick(
    UKE_PEN_STATE *state,
    uke_u64 now100ns,
    UKE_PEN_REPORT *out
);

/* Fill out from current state.  out->Changed is 1 only if the packed report
 * bytes differ from the previous emitted report. */
void UkePenBuildReport(UKE_PEN_STATE *state, uke_u64 now100ns, UKE_PEN_REPORT *out);

/* Pack the HID input report (report id 1). */
void UkePenPackReport(const UKE_PEN_REPORT *report, uke_u8 out[UKE_PEN_REPORT_LEN]);

/* Scale raw pressure into the HID logical maximum (16383).  The P81c/BLE
 * range is 0..0x4000; UkePenScalePressureM80p handles the 0..8191 panel
 * range; UkePenScalePressureRange is the shared implementation. */
uke_u16 UkePenScalePressure(uke_u16 raw);
uke_u16 UkePenScalePressureM80p(uke_u16 raw);
uke_u16 UkePenScalePressureRange(uke_u16 raw, uke_u16 rawMax);

/* Report descriptor: integrated pen top-level collection 0x0D/0x02. */
extern const uke_u8 g_UkePenHidDescriptor[UKE_PEN_DESC_LEN];

/* SPDX-License-Identifier: MIT */
/* Fixed-width wire format. No user pointers or action presets. */
#define UKE_MAP_CAP 32U
#define UKE_MAP_VERSION 1U
#define UKE_CONSUMER_ID 7U
enum { UkeDown, UkeUp, UkeClick, UkeDouble, UkeHold };
enum { UkeNone, UkeKeyboard, UkeConsumer, UkeNotify };
typedef struct {
    uke_u8 Source, Trigger, Type, Modifiers;
    uke_u16 Usage, Flags;
    uke_u32 Reserved;
} UKE_BINDING;
typedef struct {
    uke_u32 Size, Version, Count, Flags;
    uke_u32 DoubleMs, HoldMs, DebounceMs, Reserved[5];
    UKE_BINDING Entries[UKE_MAP_CAP];
} UKE_BUTTON_MAP;
typedef struct {
    uke_u64 Start, PendingUntil, LastDown;
    uke_u8 Held, Pending, LongSent, LastSource;
    uke_u32 Head, Count;
    uke_u32 Events[16];
} UKE_BUTTON_RUNTIME;
int UkeMapValid(const UKE_BUTTON_MAP *m);
int UkeMapStep(UKE_PEN_STATE *s, const UKE_BUTTON_MAP *m,
               UKE_BUTTON_RUNTIME *r, int input, uke_u64 now);
