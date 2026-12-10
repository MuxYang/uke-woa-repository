/* SPDX-License-Identifier: MIT */
#pragma once

/*
 * uke_touch_pen_abi.h - shared user/kernel ABI for the UKE touch-pen capture
 * producer implemented by uke_touch_hid.sys.
 *
 * Windows owns the touch HID collection (0x0D/0x04) and the TLC that carries
 * the Novatek THP frame, so user mode cannot read the raw frame through HID.
 * The touch driver already reads the 5432-byte THP frame over SPI; it now
 * republishes that frame, plus the 296-byte tail that lies outside the touch
 * checksum, through this format-independent interface.  No pen-coordinate
 * parser is implied: X/Y/Pressure/Tilt stay 0 until the pen payload format is
 * proven on hardware by diffing the raw frames this ABI exposes.
 *
 * ABI v2 adds THP frame-subtype classification.  The frame subtype byte is
 * THP header +0x38 = raw frame +0x138: 0x03 touch, 0x1D stylus hand packet,
 * 0x11 auxiliary stylus/posture.  Only subtype 0x03 reaches the touch contact
 * parser; 0x1D/0x11 captures are published with UKE_PEN_FRAME_FLAG_HAND /
 * UKE_PEN_FRAME_FLAG_POSTURE and their raw frame is available through
 * IOCTL_UKE_TOUCH_GET_PEN_FRAME.  For subtype 0x1D the stylus hand packet
 * lives at raw-frame offset 0x140 (0xF38 bytes): 0x24-byte packet header
 * (hover byte at packet +0x10), then four contiguous s16 little-endian
 * matrices A1 8x60, A2 40x12, A3 8x60, A4 40x12 (3840 bytes total).
 * There is no direct X/Y/pressure field in the hand packet.
 *
 * The record layout is fixed and identical for x64/ARM64 user mode and ARM64
 * kernel: every field is naturally aligned and no implicit padding exists.
 */

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
#include <ntddk.h>
#include <guiddef.h>
#elif defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#include <guiddef.h>
#include <stdint.h>
#else
#include <stdint.h>
typedef uint8_t  UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int8_t   INT8;
typedef int16_t  INT16;
typedef int32_t  INT32;
typedef int64_t  INT64;
#endif

#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN             0x00000022U
#endif
#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED                 0U
#endif
#ifndef FILE_READ_DATA
#define FILE_READ_DATA                  0x0001U
#endif
#ifndef FILE_WRITE_DATA
#define FILE_WRITE_DATA                 0x0002U
#endif
#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* {c19dc6a7-ada4-472e-9838-9afd5a930dce} */
#ifdef DEFINE_GUID
DEFINE_GUID(
    GUID_DEVINTERFACE_UKE_TOUCH_PEN,
    0xc19dc6a7, 0xada4, 0x472e, 0x98, 0x38, 0x9a, 0xfd, 0x5a, 0x93, 0x0d, 0xce
);
#endif

#define UKE_TOUCH_PEN_ABI_VERSION           2U

#define UKE_TOUCH_PEN_IOCTL_BASE            0x900U

#define IOCTL_UKE_TOUCH_GET_PEN_INFO \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 1U, METHOD_BUFFERED, FILE_READ_DATA)

#define IOCTL_UKE_TOUCH_GET_PEN_FRAME \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 2U, METHOD_BUFFERED, FILE_READ_DATA)

#define IOCTL_UKE_TOUCH_TRIAL_M80P CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 3U, METHOD_BUFFERED, FILE_WRITE_DATA)

/* Read-only optional v2 extension. GET_PEN_FRAME retains its original layout
 * and returns the most recent capture of any subtype. */
#define IOCTL_UKE_TOUCH_GET_HAND_CAPTURE CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 4U, METHOD_BUFFERED, FILE_READ_DATA)

#define IOCTL_UKE_TOUCH_TRIAL_P81C CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 5U, METHOD_BUFFERED, FILE_WRITE_DATA)

#define IOCTL_UKE_TOUCH_SET_PEN_MODE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 6U, METHOD_BUFFERED, FILE_WRITE_DATA)

#define IOCTL_UKE_TOUCH_SET_PEN_ACTIVE \
    CTL_CODE(FILE_DEVICE_UNKNOWN, UKE_TOUCH_PEN_IOCTL_BASE + 7U, METHOD_BUFFERED, FILE_WRITE_DATA)

#define UKE_TOUCH_PEN_ACTIVE_HOLD_MS     250U
#define UKE_TOUCH_PEN_RELEASE_GRACE_MS   300U

/*
 * Raw capture geometry.  The Novatek THP frame is 5432 bytes; the final 296
 * bytes (offset 5136) are outside the touch checksum.  The frame subtype byte
 * is THP header +0x38 = raw frame +0x138 (HAL RE, 2026-11-30).
 */
#define UKE_TOUCH_PEN_FRAME_SIZE            40U
#define UKE_TOUCH_PEN_RAW_FRAME_SIZE        5432U
#define UKE_TOUCH_PEN_TAIL_OFFSET           5136U
#define UKE_TOUCH_PEN_TAIL_LEN              296U
#define UKE_TOUCH_PEN_CAPTURE_SIZE          (UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_RAW_FRAME_SIZE)

#define UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET  0x138U  /* THP header +0x38 */

#define UKE_TOUCH_PEN_SUBTYPE_TOUCH         0x03U   /* touch contacts are valid */
#define UKE_TOUCH_PEN_SUBTYPE_HAND          0x1DU   /* stylus hand packet */
#define UKE_TOUCH_PEN_SUBTYPE_POSTURE       0x11U   /* auxiliary stylus posture */

/*
 * Stylus hand packet, present in the raw frame when the subtype is 0x1D.
 * Base raw-frame offset 0x140, total 0xF38 bytes; header 0x24 bytes (hover
 * byte at packet +0x10), then four contiguous s16 little-endian matrices
 * A1 8x60, A2 40x12, A3 8x60, A4 40x12 = 3840 bytes.  The final 0x14 bytes
 * of the 0xF38 packet follow the matrix block and are not interpreted.
 * No X/Y/pressure field.
 */
#define UKE_TOUCH_PEN_HAND_OFFSET           0x140U
#define UKE_TOUCH_PEN_HAND_SIZE             0xF38U
#define UKE_TOUCH_PEN_HAND_HEADER_SIZE      0x24U
#define UKE_TOUCH_PEN_HAND_HOVER_OFFSET     0x10U
#define UKE_TOUCH_PEN_HAND_MATRIX_BYTES     3840U
#define UKE_TOUCH_PEN_MATRIX_C1             8U
#define UKE_TOUCH_PEN_MATRIX_R1             60U
#define UKE_TOUCH_PEN_MATRIX_C2             40U
#define UKE_TOUCH_PEN_MATRIX_R2             12U

/* UKE_PEN_FRAME.Flags (ABI v2 allocation; HAND/POSTURE classify the subtype). */
#define UKE_PEN_FRAME_FLAG_HAND             0x00000001U  /* subtype 0x1D stylus hand packet */
#define UKE_PEN_FRAME_FLAG_POSTURE          0x00000002U  /* subtype 0x11 auxiliary stylus/posture */
#define UKE_PEN_FRAME_FLAG_VALID            0x00000004U  /* record carries a captured SPI frame */
#define UKE_PEN_FRAME_FLAG_TAIL_NONZERO     0x00000008U  /* bytes 5136..5431 are not all zero */
#define UKE_PEN_FRAME_FLAG_MODE_M80P        0x00000010U  /* panel acknowledged mode 1 */
#define UKE_PEN_FRAME_FLAG_MODE_P81C        0x00000020U  /* panel acknowledged mode 3 */

/*
 * Published capture record.  Exactly 40 bytes on x64 and ARM64; unchanged
 * from ABI v1.  Flags is the only field whose meaning grew: a subtype-0x1D
 * frame carries HAND, a 0x11 frame carries POSTURE, and every captured frame
 * carries VALID (all subtype bits are distinct from VALID/TAIL).
 *
 * Sequence is a 1-based publish counter that increments on every publish,
 * including invalid ones and including republishes of byte-identical content.
 * It is the consumer's dedup key: two records with the same Sequence describe
 * the same capture event.  It wraps naturally at 2^32.
 *
 * X/Y/Pressure/TiltX/TiltY are format-independent placeholders and stay 0
 * until a parser is written from hardware evidence.  The stylus hand packet
 * has no direct X/Y/pressure field and is available only as raw bytes.
 */
typedef struct _UKE_PEN_FRAME {
    UINT32 Size;                /* +0x00 sizeof(UKE_PEN_FRAME) == 40 */
    UINT32 Version;             /* +0x04 UKE_TOUCH_PEN_ABI_VERSION */
    UINT32 Sequence;            /* +0x08 publish counter, 1-based */
    UINT32 Flags;               /* +0x0C UKE_PEN_FRAME_FLAG_* */
    UINT64 Timestamp100ns;      /* +0x10 FILETIME epoch, 100 ns units */
    UINT16 X;                   /* +0x18 panel X, 0 until a parser exists */
    UINT16 Y;                   /* +0x1A panel Y, 0 until a parser exists */
    UINT16 Pressure;            /* +0x1C pen pressure, 0 until a parser exists */
    INT8   TiltX;               /* +0x1E pen tilt X, 0 until a parser exists */
    INT8   TiltY;               /* +0x1F pen tilt Y, 0 until a parser exists */
    UINT8  Reserved[8];         /* +0x20 explicit pad, reserved (zero) */
} UKE_PEN_FRAME;

/* Capture time in the same KeQueryInterruptTime domain as the pen driver's
 * timeouts. The UTC field in Frame remains available for trace alignment. */
typedef struct _UKE_TOUCH_HAND_CAPTURE {
    UKE_PEN_FRAME Frame;
    UINT8 Raw[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
    UINT64 InterruptTime100ns;
} UKE_TOUCH_HAND_CAPTURE;

#define UKE_TOUCH_HAND_MAX_AGE_100NS 500000ULL

/* UKE_PEN_INFO.Flags */
#define UKE_PEN_INFO_FLAG_READY             0x00000001U  /* a valid frame has been published */
#define UKE_PEN_INFO_FLAG_PEN_ENABLE        0x00000002U  /* registry PenEnable == 1 */
#define UKE_PEN_INFO_FLAG_PEN_SWITCH_OK     0x00000004U  /* stylus-enable and pen-switch acknowledged */
#define UKE_PEN_INFO_FLAG_HAND_CAPTURE      0x00000008U  /* GET_HAND_CAPTURE supported, even when empty */
#define UKE_PEN_INFO_FLAG_PANEL_CSOT        0x00000010U  /* LcdId != 0 (CSOT panel); 0 = Tianma */
#define UKE_PEN_INFO_FLAG_PALM_REJECT       0x00000020U  /* pen-in-range palm suppression enabled */

typedef struct _UKE_TOUCH_PEN_MODE_REQ {
    UINT32 Size;
    UINT32 Version;
    UINT32 Enable;
    UINT32 SwitchState;
} UKE_TOUCH_PEN_MODE_REQ;

typedef struct _UKE_TOUCH_PEN_ACTIVE_REQ {
    UINT32 Size;
    UINT32 Version;
    UINT32 PenInRange;
    UINT32 HoldMs;
} UKE_TOUCH_PEN_ACTIVE_REQ;

/*
 * Diagnostic snapshot for IOCTL_UKE_TOUCH_GET_PEN_INFO.  Exactly 132 bytes.
 *
 * IOCTL_UKE_TOUCH_GET_PEN_FRAME returns a UKE_PEN_FRAME followed by
 * UKE_TOUCH_PEN_RAW_FRAME_SIZE raw bytes when the output buffer is at least
 * UKE_TOUCH_PEN_CAPTURE_SIZE (5472) bytes; with a 40..5471-byte buffer it
 * returns the 40-byte record only.  In the full capture the raw frame starts
 * at byte 40 and its layout is:
 *   raw +0x138  subtype byte (0x03 touch, 0x1D hand, 0x11 posture)
 *   raw +0x140  stylus hand packet, 0xF38 bytes, when subtype == 0x1D
 *               +0x00 0x24-byte header (hover byte at +0x10)
 *               +0x24 four s16 LE matrices A1 8x60, A2 40x12, A3 8x60,
 *                     A4 40x12 (3840 bytes); 0x14 undecoded bytes follow
 * The legacy 296-byte tail occupies raw [5136, 5432).
 *
 * Subtype is the subtype byte of the current record (0 before the first
 * capture).  HandPresent is 1 when that record is a 0x1D hand packet.
 * HandOffset/HandSize and the matrix dimensions describe where a consumer
 * finds the hand packet inside the raw frame.
 */
typedef struct _UKE_PEN_INFO {
    UINT32 Size;                      /* +0x00 sizeof(UKE_PEN_INFO) == 132 */
    UINT32 Version;                   /* +0x04 UKE_TOUCH_PEN_ABI_VERSION */
    UINT32 FrameRecordSize;           /* +0x08 sizeof(UKE_PEN_FRAME) == 40 */
    UINT32 RawFrameSize;              /* +0x0C 5432 */
    UINT32 CaptureSize;               /* +0x10 5472 (record + raw frame) */
    UINT32 TailOffset;                /* +0x14 5136, relative to the raw frame */
    UINT32 TailSize;                  /* +0x18 296 */
    UINT32 Flags;                     /* +0x1C UKE_PEN_INFO_FLAG_* */
    UINT32 Sequence;                  /* +0x20 last published sequence */
    UINT32 LastFrameFlags;            /* +0x24 last UKE_PEN_FRAME.Flags */
    UINT32 FramesCaptured;            /* +0x28 valid frames published */
    UINT32 FramesInvalid;             /* +0x2C invalid frames published */
    UINT32 SpiReadFailures;           /* +0x30 SPI reads that returned an error */
    UINT32 TailNonZeroFrames;         /* +0x34 captures whose tail was non-zero */
    UINT32 PenEnable;                 /* +0x38 registry PenEnable (0/1) */
    UINT32 PenSwitchState;            /* +0x3C effective state: 1 = M80p, 3 = P81c */
    UINT32 PenStylusStatus;           /* +0x40 NTSTATUS of the stylus-enable command */
    UINT32 PenStylusAttempts;         /* +0x44 attempts used by stylus-enable */
    UINT32 PenSwitchStatus;           /* +0x48 NTSTATUS of the pen-switch command */
    UINT32 PenSwitchAttempts;         /* +0x4C attempts used by pen-switch */
    UINT32 LastSpiStatus;             /* +0x50 NTSTATUS of the last frame SPI read */
    UINT32 LastFrameBytes;            /* +0x54 raw bytes in the last valid capture */
    UINT32 Subtype;                   /* +0x58 subtype byte of the current record */
    UINT32 HandPresent;               /* +0x5C 1 when Subtype == 0x1D */
    UINT32 HandOffset;                /* +0x60 0x140, relative to the raw frame */
    UINT32 HandSize;                  /* +0x64 0xF38 */
    UINT32 MatrixC1;                  /* +0x68 A1/A3 columns: 8 */
    UINT32 MatrixR1;                  /* +0x6C A1/A3 rows: 60 */
    UINT32 MatrixC2;                  /* +0x70 A2/A4 columns: 40 */
    UINT32 MatrixR2;                  /* +0x74 A2/A4 rows: 12 */
    UINT32 HandFrames;                /* +0x78 subtype 0x1D frames published */
    UINT32 PostureFrames;             /* +0x7C subtype 0x11 frames published */
    UINT32 TouchFrames;               /* +0x80 subtype 0x03 frames published */
} UKE_PEN_INFO;

#ifdef UKE_KERNEL_BUILD
C_ASSERT(sizeof(UKE_PEN_FRAME) == UKE_TOUCH_PEN_FRAME_SIZE);
C_ASSERT(FIELD_OFFSET(UKE_TOUCH_HAND_CAPTURE, Raw) == UKE_TOUCH_PEN_FRAME_SIZE);
C_ASSERT(FIELD_OFFSET(UKE_TOUCH_HAND_CAPTURE, InterruptTime100ns) == UKE_TOUCH_PEN_CAPTURE_SIZE);
C_ASSERT(sizeof(UKE_TOUCH_HAND_CAPTURE) == UKE_TOUCH_PEN_CAPTURE_SIZE + sizeof(UINT64));
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Size) == 0x00);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Version) == 0x04);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Sequence) == 0x08);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Flags) == 0x0C);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Timestamp100ns) == 0x10);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, X) == 0x18);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Y) == 0x1A);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Pressure) == 0x1C);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, TiltX) == 0x1E);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, TiltY) == 0x1F);
C_ASSERT(FIELD_OFFSET(UKE_PEN_FRAME, Reserved) == 0x20);
C_ASSERT(sizeof(UKE_PEN_INFO) == 132U);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, Sequence) == 0x20);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, PenEnable) == 0x38);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, LastFrameBytes) == 0x54);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, Subtype) == 0x58);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, HandPresent) == 0x5C);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, HandOffset) == 0x60);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, HandSize) == 0x64);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, MatrixC1) == 0x68);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, MatrixR1) == 0x6C);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, MatrixC2) == 0x70);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, MatrixR2) == 0x74);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, HandFrames) == 0x78);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, PostureFrames) == 0x7C);
C_ASSERT(FIELD_OFFSET(UKE_PEN_INFO, TouchFrames) == 0x80);
C_ASSERT((UKE_TOUCH_PEN_TAIL_OFFSET + UKE_TOUCH_PEN_TAIL_LEN) == UKE_TOUCH_PEN_RAW_FRAME_SIZE);
C_ASSERT(UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET == (0x100U + 0x38U));
C_ASSERT(UKE_TOUCH_PEN_HAND_OFFSET == (0x100U + 0x40U));
C_ASSERT((UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE) <= UKE_TOUCH_PEN_RAW_FRAME_SIZE);
C_ASSERT((UKE_TOUCH_PEN_HAND_HEADER_SIZE +
          (2U * ((UKE_TOUCH_PEN_MATRIX_C1 * UKE_TOUCH_PEN_MATRIX_R1) +
                 (UKE_TOUCH_PEN_MATRIX_C2 * UKE_TOUCH_PEN_MATRIX_R2)) * 2U)) <=
         UKE_TOUCH_PEN_HAND_SIZE);
C_ASSERT((UKE_PEN_FRAME_FLAG_HAND & UKE_PEN_FRAME_FLAG_POSTURE) == 0U);
C_ASSERT((UKE_PEN_FRAME_FLAG_HAND & UKE_PEN_FRAME_FLAG_VALID) == 0U);
C_ASSERT((UKE_PEN_FRAME_FLAG_POSTURE & UKE_PEN_FRAME_FLAG_VALID) == 0U);
C_ASSERT((UKE_PEN_FRAME_FLAG_VALID & UKE_PEN_FRAME_FLAG_TAIL_NONZERO) == 0U);
C_ASSERT(sizeof(UKE_TOUCH_PEN_MODE_REQ) == 16U);
C_ASSERT(sizeof(UKE_TOUCH_PEN_ACTIVE_REQ) == 16U);
#endif

#ifdef __cplusplus
}
#endif
