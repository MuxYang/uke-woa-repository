/* SPDX-License-Identifier: MIT */
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
#endif

int UkeKbdReplugDue(uke_u64 now, uke_u64 start, uke_u64 last, int ready, int connected, int folded);

#define UKE_KBD_I2C_READ_LEN        68U
#define UKE_KBD_I2C_READ_CMD_BYTE   0x4CU
#define UKE_KBD_HID_DESC_LEN        617U
#define UKE_KBD_VID                 0x15D9U
#define UKE_KBD_PID                 0x00A3U

#define UKE_KBD_REPORT_ID_KBD       0x05U
#define UKE_KBD_REPORT_ID_MOUSE     0x02U
#define UKE_KBD_REPORT_ID_TP        0x19U
#define UKE_KBD_REPORT_ID_TP_MODE   0x1BU
#define UKE_KBD_REPORT_ID_TP_SEL    0x1CU
#define UKE_KBD_REPORT_ID_TP_CAPS   0x1DU
#define UKE_KBD_REPORT_ID_TP_HQA    0x1EU
#define UKE_KBD_REPORT_ID_CONS      0x06U
#define UKE_KBD_REPORT_ID_BL        0x07U
#define UKE_KBD_REPORT_ID_BL_SUGGEST 0x08U
#define UKE_KBD_REPORT_ID_BL_INIT   0x09U

#define UKE_KBD_REPORT_LEN_KBD      9U
#define UKE_KBD_REPORT_LEN_MOUSE    8U
#define UKE_KBD_REPORT_LEN_TP       21U
#define UKE_KBD_REPORT_LEN_TP_PTP   23U
#define UKE_KBD_REPORT_LEN_CONS     3U
#define UKE_KBD_REPORT_LEN_BL       2U
#define UKE_KBD_BL_SUGGEST_FEAT_LEN 5U
#define UKE_KBD_BL_INIT_FEAT_LEN    2U
#define UKE_KBD_BL_MAX_LEVEL        100U
#define UKE_KBD_TP_CAPS_FEAT_LEN    2U
#define UKE_KBD_TP_HQA_FEAT_LEN     257U
#define UKE_KBD_TP_FEATURE_LEN      258U
#define UKE_KBD_TP_MODE_FEAT_LEN    2U
#define UKE_KBD_MAX_REPORT_LEN      258U

#define UKE_KBD_BL_BTN_INC          0x01U
#define UKE_KBD_BL_BTN_DEC          0x02U
#define UKE_KBD_BL_BTN_OOC          0x04U
#define UKE_KBD_BL_BTN_NEXT         0x08U
#define UKE_KBD_BL_BTN_AUTO         0x10U

#define UKE_KBD_TP_INPUT_MODE_MOUSE 0x00U
#define UKE_KBD_TP_INPUT_MODE_PTP   0x03U

#define UKE_KBD_CAPS_LED_CMD        0x2EU
#define UKE_KBD_CAPS_LED_ON         0xFDU
#define UKE_KBD_CAPS_LED_OFF        0xFCU

#define UKE_KBD_I2C_FRAME_HDR_LEN   3U
#define UKE_KBD_I2C_CMD_WRITE_LEN   67U

#define UKE_KBD_IRQ_CONFIRM_TICKS   8U
#define UKE_KBD_IRQ_FALLBACK_TICKS  4U

static inline int UkeKbdIrqCheckNeeded(int attached, int latched, int lineHigh, int readFailed)
{
    return attached && (latched || !lineHigh || readFailed);
}

#define UKE_KBD_IRQ_GUARD_STOP  0
#define UKE_KBD_IRQ_GUARD_AGAIN 1
#define UKE_KBD_IRQ_GUARD_READ  2

static inline int UkeKbdIrqGuardStep(uke_u32 *remaining, int current, int unhealthy)
{
    if (*remaining == 0U || !current || !unhealthy) {
        *remaining = 0;
        return UKE_KBD_IRQ_GUARD_STOP;
    }
    return --*remaining == 0U ? UKE_KBD_IRQ_GUARD_READ : UKE_KBD_IRQ_GUARD_AGAIN;
}

/* Nanosic 803 ROM bootloader over I2C 0x4C (command prefix 0x5C) */
#define UKE_KBD_BOOT_I2C_PREFIX     0x5CU
#define UKE_KBD_BOOT_CMD_READ_ID    0x04U
#define UKE_KBD_BOOT_CMD_STATUS     0x05U
#define UKE_KBD_BOOT_CMD_HEADER     0x06U
#define UKE_KBD_BOOT_CMD_DATA       0x07U
#define UKE_KBD_BOOT_CMD_FINISH     0x08U
#define UKE_KBD_BOOT_CMD_START      0x09U
#define UKE_KBD_BOOT_EXPECTED_ID    0xC8U

#define UKE_KBD_FW_SLICE_OFFSET     0x7FC0U
#define UKE_KBD_FW_HDR_LEN          64U
#define UKE_KBD_BOOT_HDR_PAYLOAD    65U
#define UKE_KBD_BOOT_HDR_I2C_LEN    66U
#define UKE_KBD_BOOT_DATA_MAX_CHUNK 503U
#define UKE_KBD_BOOT_DATA_PAYLOAD   512U
#define UKE_KBD_BOOT_DATA_I2C_LEN   513U

/*
 * A single 0x5C byte can be a bit-flipped 0x57 HID frame (0x57 ^ 0x5C = 0x0B),
 * so one 0x5C read is not proof of a ROM bootloader. Two consecutive 0x5C
 * frames within this window are required before the re-upload path is armed.
 */
#define UKE_KBD_BOOTLOADER_CONFIRM_WINDOW_100NS (2ULL * 10000000ULL)

/*
 * Input-report health watchdog. The ONLY progress signal is a change in the
 * submitted VHF report count: ISR activity, A01/A2 status replies and pogo
 * status changes are deliberately not health progress.
 *
 * - The stall detector is armed only while a VHF input report was observed
 *   within UKE_KBD_HEALTH_INPUT_ARM_WINDOW_100NS (30 s). An idle keyboard
 *   therefore never probes and never re-activates.
 * - While armed, three consecutive 1 Hz samples without a new VHF report arm
 *   one A01 status probe, at most one probe per 5 s.
 * - A probe with no new VHF report within 5 s is recorded as input silence.
 *   A2 confirms transport liveness. When the last delivered report still
 *   holds a key, button or contact, A2 cannot explain the missing release.
 * - Three consecutive failed probes request one full activation, rate-limited
 *   to 30 s; the probe/stall counters then restart.
 */
#define UKE_KBD_HEALTH_INPUT_ARM_WINDOW_100NS        (30ULL * 10000000ULL)
#define UKE_KBD_HEALTH_STALL_SECONDS                 3U
#define UKE_KBD_HEALTH_PROBE_REPLY_WINDOW_100NS      (5ULL * 10000000ULL)
#define UKE_KBD_HEALTH_PROBE_MIN_INTERVAL_100NS      (5ULL * 10000000ULL)
#define UKE_KBD_HEALTH_PROBE_FAIL_LIMIT              3U
#define UKE_KBD_REACTIVATE_MIN_INTERVAL_100NS        (30ULL * 10000000ULL)

#define UKE_KBD_HEALTH_ACTION_NONE                   0x00000000U
#define UKE_KBD_HEALTH_ACTION_SEND_PROBE             0x00000001U
#define UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT          0x00000002U
#define UKE_KBD_HEALTH_ACTION_REACTIVATE             0x00000004U
#define UKE_KBD_HEALTH_ACTION_POWER_CYCLE            0x00000008U

/*
 * Idle / Modern Standby (DRIPS) recovery gate.
 *
 * The MCU can silently lose its authenticated state, or stop answering at all,
 * while the driver still believes the pogo link is connected: no
 * Disconnected -> Connected transition is observed, so the hot-plug
 * reactivation path never arms. An idle keyboard must stay untouched (no
 * probe, no power cycle), therefore the gate only opens on hard evidence that
 * the link is dead: a dropped Auth bit in PogoRawStatus, or a complete absence
 * of frames and interrupts.
 */
#define UKE_KBD_IDLE_LINK_SILENT_SECONDS 10U
#define UKE_KBD_IDLE_AUTH_LOST_SECONDS   3U

#define UKE_KBD_IDLE_REC_NONE 0
#define UKE_KBD_IDLE_REC_ARM  1

/* A 250 ms Hall poll must not consume the one-second ACPI retry budget.
 * A new desired posture, a new interface or D0 entry resets attempts to zero. */
static inline int UkeKbdSlateAttemptDue(unsigned attempts, uke_u64 due, uke_u64 now)
{
    return attempts == 0U || due == 0U || now >= due;
}

/* Timer callbacks also service GPIO and diagnostics. Count elapsed time only. */
static inline uke_u32 UkeKbdElapsedSeconds(uke_u64 since, uke_u64 now)
{
    return since != 0U && now > since ? (uke_u32)((now - since) / 10000000ULL) : 0U;
}

/* The live publisher writes 2 on stop. Tolerate isolated read failures,
 * then release suppression if the publisher disappears. */
static inline unsigned UkeKbdLiveHall(unsigned sample, unsigned prior, unsigned *misses)
{
    if (sample <= 2U) {
        *misses = 0U;
        return sample == 1U;
    }
    if (*misses < 4U) ++*misses;
    return *misses < 4U && prior != 0U;
}

/* Successful host authentication supersedes an older unauthenticated status. */
static inline unsigned UkeKbdStatusAfterAuth(unsigned rawStatus)
{
    return rawStatus | 0x04U;
}

static inline int UkeKbdIdleRecoveryArmed(int connected, int hostInitDone, int authBitLost,
                                          unsigned silentSeconds, unsigned authLostSeconds)
{
    if (!connected || !hostInitDone) {
        return UKE_KBD_IDLE_REC_NONE;
    }
    if (authBitLost && authLostSeconds >= UKE_KBD_IDLE_AUTH_LOST_SECONDS) {
        return UKE_KBD_IDLE_REC_ARM;
    }
    return silentSeconds >= UKE_KBD_IDLE_LINK_SILENT_SECONDS ? UKE_KBD_IDLE_REC_ARM : UKE_KBD_IDLE_REC_NONE;
}

/*
 * Recovery step for the gated idle/DRIPS path. It deliberately does NOT use the
 * UkeKbdHealthTick() state machine: that machine disarms unless VHF input arrived
 * inside the 30 s arm window, which is exactly the state after an idle pause.
 */
#define UKE_KBD_IDLE_ACTION_NONE   0
#define UKE_KBD_IDLE_ACTION_REAUTH 1
#define UKE_KBD_IDLE_ACTION_RESET  2

#define UKE_KBD_IDLE_MIN_INTERVAL_SECONDS 15U
#define UKE_KBD_IDLE_RESET_AFTER_FAILURES 2U

static inline int UkeKbdIdleRecoveryStep(int inFlight, int intervalOk, int failures)
{
    if (inFlight || !intervalOk) {
        return UKE_KBD_IDLE_ACTION_NONE;
    }
    return failures >= (int)UKE_KBD_IDLE_RESET_AFTER_FAILURES
        ? UKE_KBD_IDLE_ACTION_RESET : UKE_KBD_IDLE_ACTION_REAUTH;
}

/*
 * Settle the gated idle/DRIPS bookkeeping for one watchdog sample.
 *
 * finished != 0: the worker has completed the queued attempt. An unfinished
 *                 attempt cannot be charged as a failure by the watchdog.
 * armed != 0: the gate is open, so the previous attempt is resolved before a new
 *             one starts. A restored Auth bit clears the streak; an attempt that
 *             never authenticated counts as one failure.
 * armed == 0: traffic disarmed the gate. Only a real authentication recovery may
 *             drop the in-flight marker and the failure streak. A partial reply
 *             (an AUTH_START that never completes step 3) refreshes
 *             LastLinkActivityTick without authenticating, and clearing there
 *             would keep the two-failure MCU reset threshold unreachable.
 *
 * Returns the updated failure streak and writes the new in-flight marker.
 */
static inline int UkeKbdIdleSettle(int armed, int pending, int finished, int authCompleted,
                                   int failures, int *outPending)
{
    if (authCompleted != 0) {
        *outPending = 0;
        return 0;
    }
    if (pending != 0 && finished == 0) {
        *outPending = pending;
        return failures;
    }
    if (armed != 0) {
        *outPending = 0;
        return pending != 0 ? failures + 1 : failures;
    }
    *outPending = pending;
    return failures;
}

typedef struct _UKE_KBD_HEALTH_STATE {
    uke_u64 LastInputTick;       /* time of the last observed VHF input (100 ns) */
    uke_u64 LastProbeTick;       /* time the last probe was armed (100 ns) */
    uke_u64 LastReactivateTick;  /* time of the last watchdog activation (100 ns) */
    uke_u32 LastVhfReportCount;  /* VhfReportCount at the previous 1 Hz sample */
    uke_u32 InputStallTicks;     /* consecutive 1 Hz samples without VHF input */
    uke_u32 ProbeFailStreak;     /* consecutive probes with neither VHF input nor A2 */
    uke_u32 ProbeNoInputCount;   /* cumulative probes with no VHF input */
    uke_u8  ProbeOutstanding;    /* a probe is armed and awaiting VHF input */
} UKE_KBD_HEALTH_STATE;

/*
 * Reset the whole detector (D0 entry, host init not done, pogo disconnected).
 * VhfReportCount seeds the sample baseline so pre-reset reports are not
 * mistaken for new input.
 */
void UkeKbdHealthInit(UKE_KBD_HEALTH_STATE *State, uke_u32 VhfReportCount);

/*
 * One 1 Hz health sample. VhfReportCount is the driver's submitted-report
 * counter; LastInputTick is the report path's recorded time of the newest
 * VHF input (0 if none); ProbeSentTick is the completed-write time of the
 * outstanding probe (0 while it has not reached the wire). ProbeStatusSeen
 * refers to a valid A2 received after that write. Returns a mask of
 * UKE_KBD_HEALTH_ACTION_* for the caller to execute at PASSIVE_LEVEL.
 */
uke_u32 UkeKbdHealthTick(
    UKE_KBD_HEALTH_STATE *State,
    uke_u32 VhfReportCount,
    uke_u64 LastInputTick,
    uke_u64 ProbeSentTick,
    uke_u8 ProbeStatusSeen,
    uke_u8 InputHeld,
    uke_u64 NowTick
);

#define UKE_KBD_WIRE_LEN_KBD        9U
#define UKE_KBD_WIRE_LEN_MOUSE      8U
#define UKE_KBD_WIRE_LEN_TP         21U
#define UKE_KBD_WIRE_LEN_CONS       5U
#define UKE_KBD_WIRE_LEN_V16        16U
#define UKE_KBD_WIRE_LEN_V32        32U

#define UKE_KBD_PKT_VENDOR_16       0x22U
#define UKE_KBD_PKT_VENDOR_32       0x23U
#define UKE_KBD_PKT_VENDOR_64_1     0x24U
#define UKE_KBD_PKT_VENDOR_64_2     0x26U

extern const uke_u8 g_UkeKbdHidDescriptor[UKE_KBD_HID_DESC_LEN];

typedef struct _UKE_KBD_PARSED_REPORT {
    uke_u8  ReportId;
    uke_u32 ReportLength;
    uke_u8  Data[UKE_KBD_TP_FEATURE_LEN];
} UKE_KBD_PARSED_REPORT;

#define UKE_KBD_AUTH_CMD_START      0x31U
#define UKE_KBD_AUTH_CMD_STEP3      0x32U
#define UKE_KBD_AUTH_CMD_STEP5      0x33U
#define UKE_KBD_AUTH_UID_LEN        16U
#define UKE_KBD_AUTH_KEYMETA_LEN    4U
#define UKE_KBD_AUTH_CHAL_LEN       16U
#define UKE_KBD_AUTH_TOKEN_LEN      16U

typedef struct _UKE_KBD_AUTH_START_RSP {
    uke_u8 Valid;
    uke_u8 Uid[UKE_KBD_AUTH_UID_LEN];
    uke_u8 KeyMeta1[UKE_KBD_AUTH_KEYMETA_LEN];
    uke_u8 KeyMeta2[UKE_KBD_AUTH_KEYMETA_LEN];
} UKE_KBD_AUTH_START_RSP;

typedef struct _UKE_KBD_AUTH_STEP3_RSP {
    uke_u8 Valid;
    uke_u8 HasKbdChallenge;
    uke_u8 KbdToken[UKE_KBD_AUTH_TOKEN_LEN];
    uke_u8 KbdChallenge[UKE_KBD_AUTH_CHAL_LEN];
} UKE_KBD_AUTH_STEP3_RSP;

typedef struct _UKE_KBD_VENDOR_INFO {
    uke_u8  HasPogoStatus;
    uke_u8  PogoRawStatus;
    uke_u8  Connected;
    uke_u8  PogoOk;
    uke_u8  Power;
    uke_u8  ScreenActive;
    uke_u8  HasHallStatus;
    uke_u8  HallNear;
    uke_u8  HasFwVersion;
    uke_u32 FwVersionHdr;
    uke_u8  HasKbdVersion;
    uke_u16 KbdVersion;
    uke_u16 TpVersion;
    uke_u8  HasLedAck;
    uke_u8  LedAckVal;
    uke_u8  HasAuthRequest;
    uke_u8  HasReauthRequest;   /* 0x38 0x80 0x24 explicit MCU MiAuth re-request */
    uke_u8  ReauthRequestVal;   /* 0x64 = REAUTH, 0x01 = INIT */
    uke_u8  HasStep5Reply;
    uke_u8  Step5Status;
    uke_u8  HasVendorHeartbeat;
    UKE_KBD_AUTH_START_RSP AuthStartRsp;
    UKE_KBD_AUTH_STEP3_RSP AuthStep3Rsp;
} UKE_KBD_VENDOR_INFO;

int UkeKbdValidateFrameHeader(const uke_u8 *rawBuf, uke_u32 rawLen);
int UkeKbdIsBootloaderFrame(const uke_u8 *rawBuf, uke_u32 rawLen);

/*
 * Consecutive-bootloader-frame tracker. Records one 0x5C observation at
 * nowTick (100 ns units) and returns 1 when two consecutive observations fall
 * inside UKE_KBD_BOOTLOADER_CONFIRM_WINDOW_100NS. Any non-0x5C frame must be
 * reported through UkeKbdClearBootloaderFrameStreak so the chain restarts.
 */
int UkeKbdNoteBootloaderFrame(uke_u64 *ioLastTick, uke_u32 *ioStreak, uke_u64 nowTick);
void UkeKbdClearBootloaderFrameStreak(uke_u32 *ioStreak, uke_u64 *ioLastTick);
int UkeKbdParseI2cFrameNext(
    const uke_u8 *rawBuf,
    uke_u32 rawLen,
    uke_u32 *ioOffset,
    UKE_KBD_PARSED_REPORT *outReport,
    UKE_KBD_VENDOR_INFO *ioVendorInfo
);
void UkeKbdBuildVersionQueryCmd(uke_u8 *outBuf, uke_u32 outBufCap);
int UkeKbdBuildHostCmd1(
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u8 dst,
    uke_u8 target,
    uke_u8 cmd,
    uke_u8 val
);
int UkeKbdBuildAuthStartCmd(uke_u8 *outBuf, uke_u32 outBufCap);
int UkeKbdBuildAuthStep3Cmd(
    const uke_u8 keyMeta[UKE_KBD_AUTH_KEYMETA_LEN],
    const uke_u8 hostChallenge[UKE_KBD_AUTH_CHAL_LEN],
    uke_u8 *outBuf,
    uke_u32 outBufCap
);
int UkeKbdBuildAuthStep5Cmd(
    const uke_u8 hostToken[UKE_KBD_AUTH_TOKEN_LEN],
    uke_u8 *outBuf,
    uke_u32 outBufCap
);

int UkeKbdParseI2cPacket(
    const uke_u8 *rawBuf,
    uke_u32 rawLen,
    UKE_KBD_PARSED_REPORT *outReport
);

typedef struct _UKE_KBD_TP_MOUSE_STATE {
    uke_u8  Active;
    uke_u8  TrackedId;
    uke_u8  PrevContactCount;
    uke_u8  PrevButtons;
    uke_u16 PrevX;
    uke_u16 PrevY;
    uke_u16 PrevY2;
    int     RemX;
    int     RemY;
    int     RemScroll;
    uke_u32 TapStartMs;
    uke_u32 TapTotalDist;
    uke_u8  TapMaxFingers;
    uke_u8  TapEligible;
} UKE_KBD_TP_MOUSE_STATE;

int UkeKbdBuildFeatureReport(
    uke_u8 reportId,
    uke_u8 tpInputMode,
    uke_u8 tpSelectiveFlags,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
);

int UkeKbdBuildPtpReport(
    const uke_u8 *rawTp21,
    uke_u16 scanTime100us,
    uke_u8 *outBuf,
    uke_u32 outBufCap
);

int UkeKbdBuildInputRelease(
    const uke_u8 *lastReport,
    uke_u32 reportLen,
    uke_u16 scanTime100us,
    uke_u8 *outBuf,
    uke_u32 outBufCap
);

int UkeKbdSynthMouseFromTp(
    UKE_KBD_TP_MOUSE_STATE *state,
    const uke_u8 *rawTp21,
    uke_u32 nowMs,
    uke_u8 *outMouse8,
    uke_u8 *outTapClickMask
);

typedef struct _UKE_KBD_FN_STATE {
    uke_u8  FnDown;
    uke_u8  PrevSpaceAction;
    uke_u8  CapsKeyDown;
    uke_u8  PrevBlUpAction;
    uke_u8  PrevBlDownAction;
} UKE_KBD_FN_STATE;

#define UKE_KBD_MOD_CTRL_MASK       0x11U
#define UKE_KBD_MOD_GUI_MASK        0x88U
#define UKE_KBD_MOD_OTHER_MASK      0x66U

#define UKE_KBD_BL_BTN_VALID_MASK   (UKE_KBD_BL_BTN_INC | UKE_KBD_BL_BTN_DEC | \
                                     UKE_KBD_BL_BTN_OOC | UKE_KBD_BL_BTN_NEXT | \
                                     UKE_KBD_BL_BTN_AUTO)

/* Control IOCTLs exposed via \DosDevices\UkeKbd (\\.\UkeKbd) for optional
 * user-mode hotkey ownership handoff and native backlight triggers. */
#define UKE_KBD_CTL_DEVICE_TYPE     0x00008011U
#define UKE_KBD_IOCTL_FUNC_CLAIM    0x801U
#define UKE_KBD_IOCTL_FUNC_BL_STEP  0x802U

#define UKE_KBD_HID_KEY_FN          0x71U
#define UKE_KBD_HID_KEY_BACKSPACE   0x2AU
#define UKE_KBD_HID_KEY_SPACE       0x2CU
#define UKE_KBD_HID_KEY_CAPSLOCK    0x39U
#define UKE_KBD_HID_KEY_HOME        0x4AU
#define UKE_KBD_HID_KEY_PAGEUP      0x4BU
#define UKE_KBD_HID_KEY_DELETE      0x4CU
#define UKE_KBD_HID_KEY_END         0x4DU
#define UKE_KBD_HID_KEY_PAGEDOWN    0x4EU
#define UKE_KBD_HID_KEY_RIGHT       0x4FU
#define UKE_KBD_HID_KEY_LEFT        0x50U
#define UKE_KBD_HID_KEY_DOWN        0x51U
#define UKE_KBD_HID_KEY_UP          0x52U

uke_u8 UkeKbdStepBacklightLevel(uke_u8 curLevel, int dir);

int UkeKbdFilterKeyReport(
    UKE_KBD_FN_STATE *state,
    uke_u8 *kbdRep9,
    uke_u8 *outCycleBacklight,
    uke_u8 *outCapsReleased
);

int UkeKbdParseLedOutputReport(
    uke_u8 reportId,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 *outCapsOn
);

uke_u32 UkeKbdComputeBootChecksum32(const uke_u8 *buf, uke_u32 len);

int UkeKbdValidateFwImage(
    const uke_u8 *fileBuf,
    uke_u32 fileLen,
    const uke_u8 **outSlice,
    uke_u32 *outBinLen
);

int UkeKbdBuildBootHeaderPkt(
    const uke_u8 *imgSlice,
    uke_u32 binLen,
    uke_u8 *outI2cBuf,
    uke_u32 outBufCap
);

int UkeKbdBuildBootDataPkt(
    const uke_u8 *binData,
    uke_u32 binLen,
    uke_u32 offset,
    uke_u8 *outI2cBuf,
    uke_u32 outBufCap,
    uke_u32 *outChunkLen
);

/* Laptop/Slate posture helpers for PNP0C60 (msgpiowin32) toggle injection. */
uke_u8 UkeKbdComputeLaptopMode(uke_u8 pogoConnected, uke_u8 hallNear);
int UkeKbdSlateNeedsToggle(uke_u8 currentMode, uke_u8 desiredMode);

/* Windows 11 native HID Keyboard Backlight helpers (Consumer Page 0x0C / Usage 0x07). */
int UkeKbdBuildBacklightFeatureReport(
    uke_u8 reportId,
    uke_u8 curLevel,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
);

int UkeKbdParseBacklightOutputReport(
    uke_u8 reportId,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 *outLevel
);

uke_u8 UkeKbdMapBacklightKeyToButtonMask(
    uke_u8 isFnSpace,
    uke_u16 consUsage
);

int UkeKbdFilterBacklightCombo(
    UKE_KBD_FN_STATE *state,
    uke_u8 *kbdRep9,
    uke_u8 *outBlBtnMask
);
