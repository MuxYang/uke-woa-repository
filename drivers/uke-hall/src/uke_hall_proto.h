// SPDX-License-Identifier: MIT
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
#endif

/* Hardware identity & GPIO lines verified from xiaomi_hall.ko & uke-cliffs7-board.dts */
#define UKE_HALL_VID                    0x2717U
#define UKE_HALL_PID                    0x0081U
#define UKE_HALL_GPIO_LID_PIN           99U
#define UKE_HALL_GPIO_TABLE_PIN         100U
#define UKE_HALL_DEFAULT_ACTIVE_LOW     0x03U

/* Software debounce coalescing window (ms) for mechanical magnet chatter */
#define UKE_HALL_DEFAULT_DEBOUNCE_MS    15U
#define UKE_HALL_MAX_DEBOUNCE_MS        200U

/* VHF HID descriptor & report geometry */
#define UKE_HALL_HID_DESC_LEN           82U
#define UKE_HALL_PROTO_VERSION          1U

#define UKE_HALL_REPORT_ID_STATE        0x01U
#define UKE_HALL_REPORT_ID_FEATURE      0x02U
#define UKE_HALL_REPORT_ID_SYSCTL       0x03U

#define UKE_HALL_STATE_REPORT_LEN       6U
#define UKE_HALL_FEATURE_REPORT_LEN     10U
#define UKE_HALL_SYSCTL_REPORT_LEN      2U
#define UKE_HALL_MAX_REPORT_LEN         10U

/* Decoded state flags byte */
#define UKE_HALL_FLAG_LID_CLOSED        0x01U
#define UKE_HALL_FLAG_TABLET_MODE       0x02U
#define UKE_HALL_FLAG_LID_VALID         0x04U
#define UKE_HALL_FLAG_TABLE_VALID       0x08U

/* Hardware topology bits exposed in feature report */
#define UKE_HALL_HW_DUAL_GPIO_IO        0x04U
#define UKE_HALL_HW_HAS_INTERRUPTS      0x08U
#define UKE_HALL_HW_SLEEP_ON_LID        0x10U
#define UKE_HALL_HW_NATIVE_LID_SWITCH   0x20U

/* Windows poclass.h SYS_BUTTON_LID event bitmask constants (tested in host unit tests) */
#define UKE_SYS_BUTTON_LID              0x00000004U
#define UKE_SYS_BUTTON_LID_OPEN         0x00010000U
#define UKE_SYS_BUTTON_LID_CLOSED       0x00020000U
#define UKE_SYS_BUTTON_LID_INITIAL      0x00040000U
#define UKE_SYS_BUTTON_LID_CHANGED      0x00080000U

/* Consecutive identical poll samples required before committing a state transition */
#define UKE_HALL_STABLE_SAMPLES         2U

typedef struct _UKE_HALL_DEBOUNCE {
    uke_u8 HasCandidate;
    uke_u8 CandidateRaw;
    uke_u8 Streak;
} UKE_HALL_DEBOUNCE;

typedef struct _UKE_HALL_STATE {
    uke_u8 RawLid;
    uke_u8 RawTable;
    uke_u8 LidClosed;
    uke_u8 TabletMode;
    uke_u8 LidValid;
    uke_u8 TableValid;
    uke_u8 Flags;
    uke_u8 PackedRaw;
} UKE_HALL_STATE;

extern const uke_u8 g_UkeHallHidDescriptor[UKE_HALL_HID_DESC_LEN];

uke_u8 UkeHallApplyPolarity(uke_u8 rawVal, uke_u8 activeLow);

void UkeHallDecodeRawPins(
    uke_u8 rawLid,
    uke_u8 rawTable,
    uke_u8 lidValid,
    uke_u8 tableValid,
    uke_u8 activeLowMask,
    UKE_HALL_STATE *outState
);

void UkeHallDecodeGpioMasks(
    uke_u8 ioCount,
    uke_u8 mask0,
    uke_u8 mask1,
    uke_u8 activeLowMask,
    UKE_HALL_STATE *outState
);

int UkeHallDetectTransition(
    const UKE_HALL_STATE *prevState,
    const UKE_HALL_STATE *newState,
    int *outLidChanged,
    int *outTableChanged
);

int UkeHallShouldTriggerSleep(
    uke_u8 enableSleepOnLid,
    int initialized,
    const UKE_HALL_STATE *prevState,
    const UKE_HALL_STATE *newState
);

int UkeHallComputeConvertibleSlateMode(const UKE_HALL_STATE *state);

uke_u32 UkeHallClampDebounceMs(uke_u32 rawMs);

int UkeHallBuildStateInputReport(
    const UKE_HALL_STATE *state,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
);

int UkeHallBuildFeatureReport(
    uke_u8 reportId,
    const UKE_HALL_STATE *state,
    uke_u8 initialRaw,
    uke_u16 irqCount16,
    uke_u8 hwFlags,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
);

int UkeHallBuildSysCtlReport(
    uke_u8 sleepActive,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
);

uke_u32 UkeHallBuildLidEventMask(int isInitial, uke_u8 lidClosed);

int UkeHallDebounceSample(
    UKE_HALL_DEBOUNCE *filter,
    uke_u8 committedRaw,
    uke_u8 sampleRaw,
    uke_u8 requiredSamples
);

/* Delay after starting or sampling. Zero means the timer stays stopped. */
static inline uke_u32 UkeHallPollDelay(int inD0, int timerEnabled, int displayOff, int lidDebouncing)
{
    if (!inD0 || !timerEnabled) {
        return 0U;
    }
    return displayOff && !lidDebouncing ? 500U : 100U;
}

static inline int UkeHallD0NeedsSample(int initialized, int timerEnabled, int initialSamplePending)
{
    return initialized && (timerEnabled || initialSamplePending);
}
