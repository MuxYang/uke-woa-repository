/* SPDX-License-Identifier: MIT */
#pragma once

/* Shared ABI between uke_pen.sys and UkePenBridge.exe. */

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
#elif defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#else
#include <stdint.h>
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint8_t UCHAR;
typedef uint16_t USHORT;
typedef int64_t LONGLONG;
typedef uint64_t ULONGLONG;
#endif

#if (defined(UKE_KERNEL_BUILD) || defined(_WIN32)) && !defined(DEFINE_GUID)
#include <guiddef.h>
#endif

#include "uke_pen_proto.h"

#if defined(DEFINE_GUID) && (defined(UKE_KERNEL_BUILD) || defined(INITGUID))
/* {7f3c2a61-9e4b-4c8d-9a01-6b5e2f0d8c47} */
DEFINE_GUID(GUID_DEVINTERFACE_UKE_PEN,
    0x7f3c2a61, 0x9e4b, 0x4c8d, 0x9a, 0x01, 0x6b, 0x5e, 0x2f, 0x0d, 0x8c, 0x47);
#endif

#define UKE_PEN_ABI_VERSION 2U
#define UKE_PEN_DEVICE_PATH L"\\\\.\\UkePen"

/* Version 1 submit was exactly 64 bytes and carried no tilt.  Version 2
 * appends TiltX/TiltY and accepts version 1 buffers so an older bridge or
 * drone can keep submitting without a rebuild. */
#define UKE_PEN_SUBMIT_V1_SIZE 64U

#define UKE_PEN_IOCTL_BASE 0x800

#define IOCTL_UKE_PEN_SUBMIT \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 1, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_PEN_GET_STATUS \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 2, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_PEN_RESET \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 3, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_PEN_WAIT_HAPTIC \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 4, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_PEN_SET_BATTERY \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 5, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_PEN_SET_CONFIG \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 6, METHOD_BUFFERED, FILE_WRITE_DATA)

enum {
    UKE_PEN_SUBMIT_PANEL = 1,
    UKE_PEN_SUBMIT_BLE = 2,
    UKE_PEN_SUBMIT_DISCONNECT = 3,
    UKE_PEN_SUBMIT_TICK = 4,
    UKE_PEN_SUBMIT_CONNECTED = 5
};

#define UKE_PEN_SUBMIT_F_USE_TIMESTAMP 0x00000001U

typedef struct _UKE_PEN_SUBMIT {
    ULONG Size;
    ULONG Version;
    ULONG Kind;
    ULONG Flags;
    LONGLONG Time100ns;
    ULONG X;
    ULONG Y;
    UCHAR Tip;
    UCHAR Hover;
    UCHAR BleConnected;
    UCHAR Reserved;
    ULONG BleReportId;
    ULONG BleBodyLen;
    UCHAR BleBody[UKE_PEN_BLE_BODY_LEN_MOTION];
    /* Version 2.  Signed tilt in whole degrees (-60..60); clamped by the
     * driver.  Version 1 callers leave these bytes absent and get tilt 0. */
    LONG TiltX;
    LONG TiltY;
} UKE_PEN_SUBMIT, *PUKE_PEN_SUBMIT;

typedef struct _UKE_PEN_STATUS {
    ULONG Size;
    ULONG Version;
    UKE_PEN_STATE State;
    ULONG LastNtStatus;
    ULONG SubmitCount;
    ULONG RejectedCount;
    ULONG TimerTicks;
    /* Version 2 kernel panel-source diagnostics. */
    ULONG PanelSource;
    ULONG PanelPolls;
    ULONG PanelFrames;
    ULONG PanelDuplicates;
    ULONG PanelStaleReleases;
} UKE_PEN_STATUS, *PUKE_PEN_STATUS;

typedef struct _UKE_PEN_HAPTIC_EVENT {
    ULONG Size;
    ULONG Version;
    USHORT Waveform;
    UCHAR Intensity;
    UCHAR RepeatCount;
    USHORT RetriggerMs;
    UCHAR Fe11Texture;
    UCHAR Reserved0;
    LONGLONG QueuedTime100ns;
    ULONGLONG Sequence;
} UKE_PEN_HAPTIC_EVENT, *PUKE_PEN_HAPTIC_EVENT;

typedef struct _UKE_PEN_BATTERY_INFO {
    ULONG Size;
    ULONG Version;
    UCHAR BatteryPct;
    UCHAR Charging;
    UCHAR Docked;
    UCHAR Model;
    USHORT VendorId;
    USHORT Reserved0;
    ULONG Serial;
    ULONG Reserved1;
} UKE_PEN_BATTERY_INFO, *PUKE_PEN_BATTERY_INFO;

typedef struct _UKE_PEN_CONFIG_INFO {
    ULONG Size;
    ULONG Version;
    UCHAR DoubleTapMode;
    UCHAR SlideMode;
    UCHAR HapticsEnabled;
    UCHAR TwistMode;
    ULONG ConfigFlags;
    UCHAR Reserved[8]; /* Former squeeze shortcut mode occupied the first byte. */
} UKE_PEN_CONFIG_INFO, *PUKE_PEN_CONFIG_INFO;

/* Zero flags retain the original v2 configuration request semantics. */
/* Flag 0x00000001 was the squeeze shortcut override and is ignored. */
#define UKE_PEN_CONFIG_KEEP_DOUBLE_TAP   0x00000002U

/* v1 bridge queried status with a 240-byte buffer.  Accept it and truncate
 * the v2 status rather than failing the old binary's --selftest. */
#define UKE_PEN_STATUS_V1_SIZE 240U

#ifdef UKE_KERNEL_BUILD
C_ASSERT(sizeof(UKE_PEN_SUBMIT) == 72);
C_ASSERT(FIELD_OFFSET(UKE_PEN_SUBMIT, TiltX) == 64);
C_ASSERT(FIELD_OFFSET(UKE_PEN_SUBMIT, TiltY) == 68);
C_ASSERT(FIELD_OFFSET(UKE_PEN_STATUS, State) == 2 * sizeof(ULONG));
C_ASSERT(FIELD_OFFSET(UKE_PEN_STATUS, LastNtStatus) ==
         2 * sizeof(ULONG) + sizeof(UKE_PEN_STATE));
C_ASSERT(FIELD_OFFSET(UKE_PEN_STATUS, PanelSource) ==
         2 * sizeof(ULONG) + sizeof(UKE_PEN_STATE) + 4 * sizeof(ULONG));
C_ASSERT(sizeof(UKE_PEN_HAPTIC_EVENT) == 32);
C_ASSERT(sizeof(UKE_PEN_BATTERY_INFO) == 24);
C_ASSERT(sizeof(UKE_PEN_CONFIG_INFO) == 24);
#endif

#define IOCTL_UKE_PEN_SET_BUTTON_MAP CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 7, METHOD_BUFFERED, FILE_WRITE_DATA)
#define IOCTL_UKE_PEN_GET_BUTTON_MAP CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 8, METHOD_BUFFERED, FILE_READ_DATA)
#define IOCTL_UKE_PEN_POP_BUTTON_EVENT CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_PEN_IOCTL_BASE + 9, METHOD_BUFFERED, FILE_READ_DATA)
