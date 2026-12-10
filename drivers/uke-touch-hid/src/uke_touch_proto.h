/* SPDX-License-Identifier: MIT */
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
typedef INT16  uke_i16;
typedef INT32  uke_i32;
typedef INT64  uke_i64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
typedef int16_t  uke_i16;
typedef int32_t  uke_i32;
typedef int64_t  uke_i64;
#endif

#include "uke_touch_pen_abi.h"

/* NT36532 hardware & geometry constants verified from nt36532_touch.ko & dtbo_0 */
#define UKE_TOUCH_X_MAX                 31999U
#define UKE_TOUCH_Y_MAX                 21359U
#define UKE_TOUCH_ROWS                  40U
#define UKE_TOUCH_COLS                  60U
#define UKE_TOUCH_NODES                 (UKE_TOUCH_ROWS * UKE_TOUCH_COLS)
#define UKE_TOUCH_THP_FRAME_SIZE        5432U
#define UKE_TOUCH_THP_HDR_OFFSET        256U
#define UKE_TOUCH_THP_SUBTYPE_OFFSET    0x38U   /* subtype byte: H + 0x38 = frame + 0x138 */
#define UKE_TOUCH_MAX_CONTACTS          10U
#define UKE_TOUCH_SPI_TURNAROUND        2U
#define UKE_TOUCH_MAX_SPI_PAYLOAD       8190U
#define UKE_TOUCH_WATCHDOG_BYTES        6U
#define UKE_TOUCH_WATCHDOG_LIMIT        10U
#define UKE_TOUCH_STARTUP_FRAMES        16U
#define UKE_TOUCH_TRACK_SLOTS           10U
#define UKE_TOUCH_LONG_AXIS_RAW_MAX     30480U
#define UKE_TOUCH_SHORT_AXIS_RAW_MAX    20320U

/*
 * Verified from nt36532_touch.ko (.data+0x0, .rodata+0x9838..0x985b,
 * .rodata+0x9e00 Single mmap, .rodata+0x9ecc Cascade mmap).
 */
#define UKE_NVT_ENG_RST_ADDR            0x007FFF80U
#define UKE_NVT_TRIM_ADDR_PRIMARY       0x001FB104U
#define UKE_NVT_SWRST_N8_PRIMARY        0x001FB43EU
#define UKE_NVT_CRC_ERR_PRIMARY         0x001FB535U
#define UKE_NVT_TRIM_ADDR_ALT           0x0003F004U
#define UKE_NVT_SWRST_N8_ALT            0x0003F0FEU
#define UKE_NVT_CRC_ERR_ALT             0x0003F135U
#define UKE_NVT_TRIM_ADDR_LEGACY        0x0001F64EU
#define UKE_NVT_SWRST_N8_LEGACY         0x0001F01AU
#define UKE_NVT_CRC_ERR_LEGACY          0x00000000U
#define UKE_NVT_REG_PROFILE_COUNT       3U

#define UKE_NVT_CASCADE_ID_ADDR         0x001FB12CU
#define UKE_NVT_EVENT_BUF_ADDR          0x00125800U
#define UKE_NVT_CASCADE_EVENT_BUF_ADDR  0x0011C400U
#define UKE_NVT_RAW_PIPE0_ADDR          0x0010C1ECU
#define UKE_NVT_CASCADE_RAW_PIPE0_ADDR  0x0010B200U
#define UKE_NVT_CASCADE_POLL_INFO_ADDR  0x001093D8U
#define UKE_NVT_FW_INFO_OFFSET          0x78U
#define UKE_NVT_FW_INFO_PAYLOAD_LEN     38U

/* NT36532 Cascade host-download SRAM/CRC/boot-ready registers (verified from uke NT36532E) */
#define UKE_NVT_BOOT_RDY_ADDR           0x001FB50DU
#define UKE_NVT_TX_AUTO_COPY_EN_ADDR    0x001FC925U
#define UKE_NVT_ILM_DES_ADDR            0x001FB528U
#define UKE_NVT_ILM_LEN_ADDR            0x001FB518U
#define UKE_NVT_DLM_DES_ADDR            0x001FB52CU
#define UKE_NVT_DLM_LEN_ADDR            0x001FB530U
#define UKE_NVT_G_ILM_CRC_ADDR          0x001FB500U
#define UKE_NVT_G_DLM_CRC_ADDR          0x001FB504U
#define UKE_NVT_R_ILM_CRC_ADDR          0x001FB520U
#define UKE_NVT_R_DLM_CRC_ADDR          0x001FB524U
#define UKE_NVT_BLD_CRC_FLAGS_ADDR      0x001FB533U
#define UKE_NVT_EVENT_HOST_CMD_OFF      0x50U
#define UKE_NVT_EVENT_RESET_COMP_OFF    0x60U
#define UKE_NVT_DOZE_DELAY_ADDR         0x00113718U
#define UKE_NVT_HOST_CMD_ENABLE_CRC     0xAEU
#define UKE_NVT_RESET_STATE_MIN         0xA0U
#define UKE_NVT_RESET_STATE_MAX         0xAFU
#define UKE_NVT_MAX_FW_PARTITIONS       64U
#define UKE_NVT_FW_CHUNK_BYTES          4096U

#define UKE_NVT_CMD_ENG_RST             0x5AU
#define UKE_NVT_CMD_BOOTLOADER_RST      0x69U
#define UKE_NVT_CMD_SW_RST_IDLE         0xAAU

typedef struct _UKE_NVT_FW_PARTITION {
    uke_u32 BinAddr;
    uke_u32 SramAddr;
    uke_u32 Size;
    uke_u32 Crc;
} UKE_NVT_FW_PARTITION;

typedef struct _UKE_NVT_FW_IMAGE {
    uke_u32 Count;
    uke_u8  Cascade2ndHeader;
    UKE_NVT_FW_PARTITION Parts[UKE_NVT_MAX_FW_PARTITIONS];
} UKE_NVT_FW_IMAGE;

#define UKE_TOUCH_REPORT_ID_INPUT       0x01U
#define UKE_TOUCH_REPORT_ID_MAXCNT      0x02U
#define UKE_TOUCH_CONTACT_REPORT_LEN    10U
#define UKE_TOUCH_CONTACT_COUNT_OFFSET  (1U + UKE_TOUCH_MAX_CONTACTS * UKE_TOUCH_CONTACT_REPORT_LEN)
#define UKE_TOUCH_INPUT_REPORT_LEN      (UKE_TOUCH_CONTACT_COUNT_OFFSET + 3U)
#define UKE_TOUCH_MAXCNT_FEAT_LEN       2U
#define UKE_TOUCH_HID_DESC_LEN          1045U

extern const uke_u8 g_UkeTouchHidDescriptor[UKE_TOUCH_HID_DESC_LEN];

typedef struct _UKE_NVT_REG_PROFILE {
    uke_u32 TrimAddr;
    uke_u32 SwrstN8Addr;
    uke_u32 CrcErrAddr;
} UKE_NVT_REG_PROFILE;

extern const UKE_NVT_REG_PROFILE g_UkeNvtRegProfiles[UKE_NVT_REG_PROFILE_COUNT];

typedef struct _UKE_TOUCH_CONTACT {
    uke_u8  TipSwitch;
    uke_u8  ContactId;
    uke_u16 X;
    uke_u16 Y;
    uke_u16 Width;  /* tenths of a millimetre */
    uke_u16 Height;
    uke_u8  Confidence;
} UKE_TOUCH_CONTACT;

typedef struct _UKE_TOUCH_THP_STATE {
    uke_u8  HasBaseline;
    uke_u32 WatchdogCount;
    uke_i32 Baseline[UKE_TOUCH_NODES];
} UKE_TOUCH_THP_STATE;

typedef struct _UKE_TOUCH_TRACK_SLOT {
    uke_u8  Active;
    uke_u8  TrackingId;
    uke_u16 Age;
    uke_i32 X;
    uke_i32 Y;
    uke_i32 Rx;
    uke_i32 Ry;
    uke_i32 Fx;
    uke_i32 Fy;
    uke_i32 Vx;
    uke_i32 Vy;
    uke_i32 Dx;
    uke_i32 Dy;
    uke_u8  Missed;
    uke_u8  Cancelled;
    uke_u16 Width;
    uke_u16 Height;
} UKE_TOUCH_TRACK_SLOT;

typedef struct _UKE_TOUCH_TRACK_CORE {
    uke_i16 Reference[UKE_TOUCH_NODES];
    uke_u8  HaveReference;
    uke_u8  InvertY;
    uke_u8  InvertX;
    uke_u8  RebaseStreak;
    uke_u8  NextContactId;
    uke_u32 StartupCount;
    uke_i16 Startup[UKE_TOUCH_STARTUP_FRAMES][UKE_TOUCH_NODES];
    UKE_TOUCH_TRACK_SLOT Slots[UKE_TOUCH_TRACK_SLOTS];
    uke_i32 Delta[UKE_TOUCH_NODES];
    uke_i32 Label[UKE_TOUCH_NODES];
    uke_u32 WatchdogCount;
} UKE_TOUCH_TRACK_CORE;

void UkeTouchBuildSetPageCmd(uke_u32 addr, uke_u8 outCmd[3]);
void UkeTouchPrepareSpiRead(
    uke_u8 regLow7,
    uke_u32 payloadBytes,
    uke_u8 *outTxBuf,
    uke_u32 *outWireLen
);
void UkeTouchPrepareSpiWrite(
    uke_u8 regLow7,
    const uke_u8 *payload,
    uke_u32 payloadBytes,
    uke_u8 *outTxBuf,
    uke_u32 *outWireLen
);
int UkeTouchExtractSpiReadPayload(
    const uke_u8 *rxBuf,
    uke_u32 wireLen,
    uke_u8 *outPayload,
    uke_u32 payloadBytes
);
int UkeTouchMatchTrimId(const uke_u8 id6[6], uke_u32 *outChipId);
int UkeTouchSelectMmap(
    uke_u8 cascadeRegVal,
    uke_u32 *outEventBufAddr,
    uke_u32 *outRawPipe0Addr
);
int UkeTouchValidateFwInfo(
    const uke_u8 *payload38,
    uke_u32 payloadLen,
    uke_u8 *outFwVer,
    uke_u16 *outMaxX,
    uke_u16 *outMaxY
);
int UkeTouchCheckWatchdog(
    UKE_TOUCH_THP_STATE *state,
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u8 *outResetCode
);
int UkeTouchValidatePointChecksum(
    const uke_u8 *pkt,
    uke_u32 pktLen
);
int UkeTouchValidateThpPacket(
    const uke_u8 *frame5432,
    uke_u32 frameLen,
    uke_u16 *outCounter,
    uke_u8 *outScanMode
);
int UkeTouchCheckThpHeader(
    const uke_u8 *frame5432,
    uke_u32 frameLen,
    uke_u16 *outCounter,
    uke_u8 *outScanMode
);
/*
 * THP frame subtype at H+0x38 = frame+0x138 (HAL RE, 2026-11-30).  Touch
 * contact parsing is valid only for subtype 0x03; 0x1D is a stylus hand
 * packet and 0x11 auxiliary posture.  Short/NULL frames return 0, which is
 * not a touch subtype.
 */
uke_u8 UkeTouchFrameSubtype(
    const uke_u8 *frame5432,
    uke_u32 frameLen
);
int UkeTouchFrameIsTouch(
    const uke_u8 *frame5432,
    uke_u32 frameLen
);
uke_u32 UkeTouchCrc32Words(
    const uke_u8 *data,
    uke_u32 len,
    uke_u32 avail
);
int UkeTouchParseFwImage(
    const uke_u8 *data,
    uke_u32 size,
    UKE_NVT_FW_IMAGE *outFw
);
int UkeTouchExtractContactsFromThp(
    UKE_TOUCH_THP_STATE *state,
    const uke_u8 *frame5432,
    uke_i32 threshold,
    UKE_TOUCH_CONTACT *outContacts,
    uke_u32 maxContacts,
    uke_u32 *outCount
);
void UkeTouchTrackCoreReset(
    UKE_TOUCH_TRACK_CORE *core,
    uke_u8 invertX,
    uke_u8 invertY
);
void UkeTouchTrackClearSlots(UKE_TOUCH_TRACK_CORE *core);
int UkeTouchTrackProcessThp(
    UKE_TOUCH_TRACK_CORE *core,
    const uke_u8 *frame5432,
    UKE_TOUCH_CONTACT *outContacts,
    uke_u32 maxContacts,
    uke_u32 *outCount
);
void UkeTouchBuildInputReport(
    const UKE_TOUCH_CONTACT *contacts,
    uke_u32 contactCount,
    uke_u16 scanTime100Us,
    uke_u8 outReport[UKE_TOUCH_INPUT_REPORT_LEN]
);

/* Merge active contacts with explicit TipSwitch=0 lift entries for any previously active ContactId that ended. */
void UkeTouchMergeLiftContacts(
    const UKE_TOUCH_CONTACT *prevContacts,
    uke_u32 prevCount,
    const UKE_TOUCH_CONTACT *currContacts,
    uke_u32 currCount,
    UKE_TOUCH_CONTACT *outEmit,
    uke_u32 maxEmit,
    uke_u32 *outEmitCount
);

/* ------------------------------------------------------------------------
 * Format-independent pen capture producer
 *
 * The raw THP frame (5432 bytes) and its 296-byte tail are published without
 * interpreting any pen payload.  The kernel driver wraps these pure helpers
 * with a WDFSPINLOCK; the host tests exercise the same code paths.
 * ------------------------------------------------------------------------ */

/* PenSwitchState registry values: P81c is the default, M80p the alternate. */
#define UKE_TOUCH_PEN_SWITCH_P81C               3U
#define UKE_TOUCH_PEN_SWITCH_M80P               1U

/* Vendor stylus-enable / pen-switch retry policy. */
#define UKE_TOUCH_PEN_STYLUS_RETRIES            5U
#define UKE_TOUCH_PEN_SWITCH_RETRIES            10U
#define UKE_TOUCH_PEN_CMD_DELAY_MS              20U
#define UKE_TOUCH_PEN_CMD_RETRY_DELAY_MS        10U
#define UKE_TOUCH_PEN_INIT_STEPS                2U

/* One vendor command: page switch, raw CTP_SPI_WRITE, then a 2-byte ack read. */
typedef struct _UKE_TOUCH_PEN_INIT_STEP {
    uke_u32 Addr;               /* EventBufAddr | UKE_NVT_EVENT_HOST_CMD_OFF */
    uke_u8  PageCmd[3];         /* {0xFF, addr >> 15, addr >> 7} */
    uke_u8  Wire[6];            /* raw CTP_SPI_WRITE bytes, byte0 has bit7 set */
    uke_u32 WireLen;
    uke_u8  AckTx[3];           /* CTP_SPI_READ logical 50 FF plus one wire dummy */
    uke_u32 AckLen;
    uke_u32 AckIndex;           /* index of the ack data byte in the RX buffer */
    uke_u32 MaxAttempts;
    uke_u32 DelayMs;
    uke_u32 RetryDelayMs;
} UKE_TOUCH_PEN_INIT_STEP;

typedef struct _UKE_TOUCH_PEN_INIT_PLAN {
    uke_u32 Count;              /* 0 when PenEnable == 0: the driver issues no SPI writes */
    uke_u32 SwitchState;        /* effective state: 1 = M80p, 3 = P81c */
    UKE_TOUCH_PEN_INIT_STEP Steps[UKE_TOUCH_PEN_INIT_STEPS];
} UKE_TOUCH_PEN_INIT_PLAN;

void UkeTouchPenBuildInitPlan(
    uke_u32 eventBufAddr,
    uke_u32 penEnable,
    uke_u32 penSwitchState,
    UKE_TOUCH_PEN_INIT_PLAN *outPlan
);

/*
 * Publish one capture record.  frame == 0 (or a length other than 5432)
 * publishes an invalid record with Flags == 0.  Sequence always advances.
 * A full frame sets VALID; the subtype byte at frame+0x138 adds HAND (0x1D)
 * or POSTURE (0x11), and a non-zero 296-byte tail adds TAIL_NONZERO.
 * Returns the Flags value written to outFrame.
 */
uke_u32 UkeTouchPenPublishFrame(
    UKE_PEN_FRAME *outFrame,
    uke_u32 *inoutSequence,
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u64 timestamp100ns
);

uke_u32 UkeTouchPenFrameWithMode(uke_u32 flags, uke_u32 acknowledgedMode);

/* Copy the last tailLen bytes of an N-byte frame.  Returns 0 and zero-fills the tail if the frame is too short. */
int UkeTouchPenCopyTail(
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u8 *outTail,
    uke_u32 tailLen
);

typedef enum _UKE_TOUCH_PEN_IOCTL_RESULT {
    UKE_TOUCH_PEN_IOCTL_OK = 0,
    UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL = 1,
    UKE_TOUCH_PEN_IOCTL_NOT_READY = 2,
    UKE_TOUCH_PEN_IOCTL_INVALID_DEVICE_REQUEST = 3
} UKE_TOUCH_PEN_IOCTL_RESULT;

UKE_TOUCH_PEN_IOCTL_RESULT UkeTouchPenValidateIoctl(
    uke_u32 ioControlCode,
    uke_u32 outputBufferLength,
    int hasValidFrame
);

/* Bytes the driver writes for IOCTL_UKE_TOUCH_GET_PEN_FRAME: 0, 40, or 5472. */
uke_u32 UkeTouchPenFrameResponseLength(uke_u32 outputBufferLength);

/* Caller serializes access to the slot and its source. Invalid publications
 * clear the slot; touch and posture publications preserve it. */
void UkeTouchUpdateHandCapture(UKE_TOUCH_HAND_CAPTURE *slot, const UKE_PEN_FRAME *record,
                               const uke_u8 *raw, uke_u64 interruptTime);
int UkeTouchHandCaptureReady(const UKE_TOUCH_HAND_CAPTURE *slot, uke_u64 now);

void UkeTouchPenBuildDisablePlan(
    uke_u32 eventBufAddr,
    UKE_TOUCH_PEN_INIT_PLAN *outPlan
);

int UkeTouchValidatePenModeReq(
    const UKE_TOUCH_PEN_MODE_REQ *req,
    uke_u32 *outEnable,
    uke_u32 *outSwitchState
);

uke_u64 UkeTouchComputePalmRejectDeadline(
    uke_u64 now100ns,
    uke_u32 penInRange,
    uke_u32 holdMs
);

int UkeTouchPalmRejectActive(
    uke_u64 now100ns,
    uke_u64 deadline100ns
);

int UkeTouchIsPenHandFrameTorn(
    const uke_u8 *frame5432,
    uke_u32 frameLen
);
