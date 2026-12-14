/* SPDX-License-Identifier: MIT */
#include "uke_pen_hidfix_proto.h"

static const uke_u8 kP81cBadSeq[10] = {
    0x05U, 0x20U, 0x09U, 0x20U, 0x09U, 0x03U, 0xA1U, 0x01U, 0x85U, 0x06U
};

static const uke_u8 kP81cFixedSeq[10] = {
    0x05U, 0x20U, 0x09U, 0x20U, 0xA1U, 0x01U, 0x09U, 0x03U, 0x85U, 0x06U
};

static int UkeHidFixBytesEqual(const uke_u8 *a, const uke_u8 *b, uke_u32 len)
{
    uke_u32 i;
    for (i = 0U; i < len; ++i) {
        if (a[i] != b[i]) {
            return 0;
        }
    }
    return 1;
}

static uke_u16 UkeHidFixAsciiUpper(uke_u16 ch)
{
    if (ch >= (uke_u16)'a' && ch <= (uke_u16)'z') {
        return (uke_u16)(ch - (uke_u16)'a' + (uke_u16)'A');
    }
    return ch;
}

static int UkeHidFixContainsAscii16(const uke_u16 *hay, uke_u32 hayLen, const char *needle)
{
    uke_u32 nLen = 0U;
    uke_u32 i;

    while (needle[nLen] != '\0') {
        nLen++;
    }
    if (nLen == 0U || hayLen < nLen) {
        return 0;
    }
    for (i = 0U; i + nLen <= hayLen; ++i) {
        uke_u32 j;
        int match = 1;
        for (j = 0U; j < nLen; ++j) {
            if (UkeHidFixAsciiUpper(hay[i + j]) != (uke_u16)(unsigned char)needle[j]) {
                match = 0;
                break;
            }
        }
        if (match != 0) {
            return 1;
        }
    }
    return 0;
}

int UkeHidFixPatchReportMap(uke_u8 *buf, uke_u32 len)
{
    uke_u32 i;

    if (buf == 0 || len < UKE_P81C_RDESC_LEN || len > 1024U) {
        return 0;
    }
    for (i = 0U; i + (uke_u32)sizeof(kP81cBadSeq) <= len; ++i) {
        if (buf[i] == 0x05U &&
            UkeHidFixBytesEqual(buf + i, kP81cBadSeq, (uke_u32)sizeof(kP81cBadSeq)) != 0) {
            uke_u32 k;
            for (k = 0U; k < (uke_u32)sizeof(kP81cFixedSeq); ++k) {
                buf[i + k] = kP81cFixedSeq[k];
            }
            return 1;
        }
    }
    return 0;
}

uke_u8 UkeHidFixDetectModelFromHwId(const uke_u16 *utf16Str, uke_u32 wcharLen)
{
    if (utf16Str == 0 || wcharLen == 0U) {
        return UKE_PEN_MODEL_DEFAULT;
    }
    if (UkeHidFixContainsAscii16(utf16Str, wcharLen, "PID&5081") != 0 ||
        UkeHidFixContainsAscii16(utf16Str, wcharLen, "PID_5081") != 0) {
        return UKE_PEN_MODEL_P81C;
    }
    if (UkeHidFixContainsAscii16(utf16Str, wcharLen, "PID&4D80") != 0 ||
        UkeHidFixContainsAscii16(utf16Str, wcharLen, "PID_4D80") != 0) {
        return UKE_PEN_MODEL_M80P;
    }
    return UKE_PEN_MODEL_DEFAULT;
}

/* A neutral relative mouse report keeps the HID read pipeline running. */
int UkeHidFixGateMouse(uke_u8 model, uke_u8 *buf, uke_u32 length, int active)
{
    uke_u32 i;
    if (model != UKE_PEN_MODEL_M80P || !buf || length < 2 || buf[0] != 1) return 0;
    if (!active) for (i = 1; i < length; ++i) buf[i] = 0;
    return 1;
}

void UkeHidFixClassifyReadReport(
    uke_u8 model,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 suppressRawKeys,
    UKE_HIDFIX_REPORT_ACTION *out
)
{
    uke_u8 reportId;

    if (out == 0) {
        return;
    }
    out->Disposition = UKE_HIDFIX_PASSTHROUGH;
    out->ReportId = 0U;
    out->BodyLen = 0U;
    out->ZeroUpstreamBody = 0U;
    out->Reserved = 0U;

    if (buf == 0 || len < 2U) {
        return;
    }

    reportId = buf[0];
    if (reportId == UKE_PEN_BLE_ID_PRESSURE && len == (UKE_PEN_BLE_BODY_LEN_PRESSURE + 1U)) {
        out->Disposition = UKE_HIDFIX_FORWARD_BLE;
        out->ReportId = reportId;
        out->BodyLen = (uke_u8)UKE_PEN_BLE_BODY_LEN_PRESSURE;
        out->ZeroUpstreamBody = (suppressRawKeys != 0U) ? 1U : 0U;
        return;
    }
    if (reportId == UKE_PEN_BLE_ID_BODY && len == (UKE_PEN_BLE_BODY_LEN_BODY + 1U)) {
        out->Disposition = UKE_HIDFIX_FORWARD_BLE;
        out->ReportId = reportId;
        out->BodyLen = (uke_u8)UKE_PEN_BLE_BODY_LEN_BODY;
        out->ZeroUpstreamBody = (suppressRawKeys != 0U) ? 1U : 0U;
        return;
    }
    if (model == UKE_PEN_MODEL_P81C &&
        reportId == UKE_PEN_BLE_ID_MOTION && len == (UKE_PEN_BLE_BODY_LEN_MOTION + 1U)) {
        out->Disposition = UKE_HIDFIX_FORWARD_BLE;
        out->ReportId = reportId;
        out->BodyLen = (uke_u8)UKE_PEN_BLE_BODY_LEN_MOTION;
        out->ZeroUpstreamBody = 0U;
        return;
    }
}

void UkeHidFixRingInit(UKE_HIDFIX_RING *ring)
{
    uke_u32 i;

    if (ring == 0) {
        return;
    }
    ring->Head = 0U;
    ring->Count = 0U;
    ring->Dropped = 0U;
    for (i = 0U; i < UKE_HIDFIX_RING_CAP; ++i) {
        uke_u32 j;
        ring->Items[i].ReportId = 0U;
        ring->Items[i].BodyLen = 0U;
        ring->Items[i].Reserved[0] = 0U;
        ring->Items[i].Reserved[1] = 0U;
        ring->Items[i].Time100ns = 0ULL;
        for (j = 0U; j < UKE_PEN_BLE_BODY_LEN_MOTION; ++j) {
            ring->Items[i].Body[j] = 0U;
        }
    }
}

void UkeHidFixRingPush(
    UKE_HIDFIX_RING *ring,
    uke_u8 reportId,
    const uke_u8 *body,
    uke_u8 bodyLen,
    uke_u64 time100ns
)
{
    uke_u32 tail;
    uke_u32 i;
    UKE_HIDFIX_RING_ITEM *slot;

    if (ring == 0 || body == 0 || bodyLen == 0U || bodyLen > UKE_PEN_BLE_BODY_LEN_MOTION) {
        return;
    }
    if (ring->Count >= UKE_HIDFIX_RING_CAP) {
        ring->Head = (ring->Head + 1U) % UKE_HIDFIX_RING_CAP;
        ring->Count--;
        ring->Dropped++;
    }
    tail = (ring->Head + ring->Count) % UKE_HIDFIX_RING_CAP;
    slot = &ring->Items[tail];
    slot->ReportId = reportId;
    slot->BodyLen = bodyLen;
    slot->Time100ns = time100ns;
    for (i = 0U; i < bodyLen; ++i) {
        slot->Body[i] = body[i];
    }
    for (; i < UKE_PEN_BLE_BODY_LEN_MOTION; ++i) {
        slot->Body[i] = 0U;
    }
    ring->Count++;
}

int UkeHidFixRingPop(UKE_HIDFIX_RING *ring, UKE_HIDFIX_RING_ITEM *outItem)
{
    if (ring == 0 || outItem == 0 || ring->Count == 0U) {
        return 0;
    }
    *outItem = ring->Items[ring->Head];
    ring->Head = (ring->Head + 1U) % UKE_HIDFIX_RING_CAP;
    ring->Count--;
    return 1;
}
