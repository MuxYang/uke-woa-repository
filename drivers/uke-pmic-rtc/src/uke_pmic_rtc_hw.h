// SPDX-License-Identifier: MIT
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
typedef INT32  uke_i32;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
typedef int32_t  uke_i32;
#endif

/*
 * Qualcomm PMK8550 SPMI PMIC RTC definitions (verified from Pad 7 rtc-pm8xxx.ko
 * pmk8350_regs / pm8xxx_rtc_read_rtc_data and uke-cliffs7-board.dts rtc@6100).
 */
#define UKE_RTC_SID                 0U
#define UKE_RTC_PERIPH              0x61U
#define UKE_RTC_PPID                0x0061U

#define UKE_RTC_REG_WRITE_DATA      0x40U
#define UKE_RTC_REG_CTRL            0x46U
#define UKE_RTC_CTRL_ENABLE_BIT     0x80U
#define UKE_RTC_REG_READ_DATA       0x48U

/* Stock uke DTB rtc@6100: PMK8550 SID 0, alarm PID 0x62, IRQ bit 1.
 * These offsets are the standard PMIC peripheral IRQ registers. */
#define UKE_RTC_ALARM_PERIPH        0x62U
#define UKE_RTC_ALARM_IRQ_BIT       (1U << 1)
#define UKE_RTC_ALARM_IRQ_RT_STS    0x10U
#define UKE_RTC_ALARM_IRQ_EN_SET    0x15U

#define UKE_PMIC_RTC_STATUS_VERSION 1U
#define UKE_PMIC_RTC_ALARM_STATUS_VERSION 1U

#ifdef CTL_CODE
#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN         0x00000022U
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED             0U
#endif
#ifndef FILE_READ_DATA
#define FILE_READ_DATA              0x0001U
#endif
#define IOCTL_UKE_RTC_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803U, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_RTC_GET_ALARM_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804U, METHOD_BUFFERED, FILE_READ_DATA)
#endif

typedef struct _UKE_PMIC_RTC_STATUS {
    uke_u32 Version;
    uke_u32 RtcApid;
    uke_u32 RtcOwner;
    uke_u32 CtrlReg;
    uke_u32 Enabled;
    uke_u32 RawSeconds;
    uke_u32 InitialSeconds;
    uke_u32 ReadCount;
    uke_u32 RolloverRetries;
    uke_u32 ReadErrors;
} UKE_PMIC_RTC_STATUS;

typedef struct _UKE_PMIC_RTC_ALARM_STATUS {
    uke_u32 Version;
    uke_u32 AlarmApid;
    uke_u32 AlarmOwner;
    uke_u32 IrqAsserted;
    uke_u32 IrqEnabled;
} UKE_PMIC_RTC_ALARM_STATUS;

typedef int (*UKE_RTC_READ_FN)(void *ctx, uke_u8 regOff, uke_u8 *outBuf, uke_u32 len);

int UkePmicRtcReadSeconds(
    UKE_RTC_READ_FN readFn,
    void *readCtx,
    uke_u32 *outSeconds,
    int *outRolloverRetried
);

int UkePmicRtcIsEnabled(uke_u8 ctrlReg);
