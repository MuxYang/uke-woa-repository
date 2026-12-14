/* SPDX-License-Identifier: MIT */
#pragma once

/*
 * uke_pen_hidfix_proto.h - Pure-C protocol helpers for the Xiaomi Focus Pen
 * (M80p 0022:4D80) & Focus Pen Pro (P81c 0022:5081) BLE HID lower filter.
 */

#include "uke_pen_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UKE_P81C_RDESC_LEN       137U
#define UKE_HIDFIX_RING_CAP      32U

typedef enum _UKE_HIDFIX_DISPOSITION {
    UKE_HIDFIX_PASSTHROUGH = 0,
    UKE_HIDFIX_FORWARD_BLE = 1
} UKE_HIDFIX_DISPOSITION;

typedef struct _UKE_HIDFIX_REPORT_ACTION {
    UKE_HIDFIX_DISPOSITION Disposition;
    uke_u8 ReportId;
    uke_u8 BodyLen;
    uke_u8 ZeroUpstreamBody;
    uke_u8 Reserved;
} UKE_HIDFIX_REPORT_ACTION;

typedef struct _UKE_HIDFIX_RING_ITEM {
    uke_u8  ReportId;
    uke_u8  BodyLen;
    uke_u8  Reserved[2];
    uke_u8  Body[UKE_PEN_BLE_BODY_LEN_MOTION];
    uke_u64 Time100ns;
} UKE_HIDFIX_RING_ITEM;

typedef struct _UKE_HIDFIX_RING {
    UKE_HIDFIX_RING_ITEM Items[UKE_HIDFIX_RING_CAP];
    uke_u32 Head;
    uke_u32 Count;
    uke_u32 Dropped;
} UKE_HIDFIX_RING;

/* Fixes P81c's malformed 137-byte BLE HID Report Map in-place:
 *   05 20 09 20 [09 03] [A1 01] 85 06  ->  05 20 09 20 [A1 01] [09 03] 85 06
 * Returns 1 when patched, 0 when unchanged. */
int UkeHidFixPatchReportMap(uke_u8 *buf, uke_u32 len);

/* Detects UKE_PEN_MODEL_P81C (2), UKE_PEN_MODEL_M80P (1), or DEFAULT (0)
 * from a UTF-16LE Hardware ID string or multi-string. */
uke_u8 UkeHidFixDetectModelFromHwId(const uke_u16 *utf16Str, uke_u32 wcharLen);

/* Classifies an incoming BLE HID Input Report (Report ID in buf[0]). */
int UkeHidFixGateMouse(uke_u8 model, uke_u8 *buf, uke_u32 length, int active);

void UkeHidFixClassifyReadReport(
    uke_u8 model,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 suppressRawKeys,
    UKE_HIDFIX_REPORT_ACTION *out
);

void UkeHidFixRingInit(UKE_HIDFIX_RING *ring);
void UkeHidFixRingPush(
    UKE_HIDFIX_RING *ring,
    uke_u8 reportId,
    const uke_u8 *body,
    uke_u8 bodyLen,
    uke_u64 time100ns
);
int UkeHidFixRingPop(UKE_HIDFIX_RING *ring, UKE_HIDFIX_RING_ITEM *outItem);

#ifdef __cplusplus
}
#endif
