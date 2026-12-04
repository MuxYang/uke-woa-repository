// SPDX-License-Identifier: MIT
#include "uke_touch_proto.h"

/* Single 6-byte logical Finger slot descriptor (73 bytes) */
#define UKE_TOUCH_HID_FINGER_SLOT                                           \
    0x05U, 0x0DU,               /*   Usage Page (Digitizer) */              \
    0x09U, 0x22U,               /*   Usage (Finger) */                      \
    0xA1U, 0x02U,               /*   Collection (Logical) */                \
    0x09U, 0x42U,               /*     Usage (Tip Switch) */                \
    0x15U, 0x00U,               /*     Logical Minimum (0) */               \
    0x25U, 0x01U,               /*     Logical Maximum (1) */               \
    0x75U, 0x01U,               /*     Report Size (1) */                   \
    0x95U, 0x01U,               /*     Report Count (1) */                  \
    0x81U, 0x02U,               /*     Input (Data,Var,Abs) */              \
    0x09U, 0x32U,               /*     Usage (In Range) */                  \
    0x81U, 0x02U,               /*     Input (Data,Var,Abs) */              \
    0x95U, 0x06U,               /*     Report Count (6) */                  \
    0x81U, 0x03U,               /*     Input (Const,Var,Abs) */             \
    0x09U, 0x51U,               /*     Usage (Contact Identifier) */        \
    0x75U, 0x08U,               /*     Report Size (8) */                   \
    0x95U, 0x01U,               /*     Report Count (1) */                  \
    0x25U, 0x7FU,               /*     Logical Maximum (127) */             \
    0x81U, 0x02U,               /*     Input (Data,Var,Abs) */              \
    0x05U, 0x01U,               /*     Usage Page (Generic Desktop) */      \
    0x09U, 0x30U,               /*     Usage (X) */                         \
    0x75U, 0x10U,               /*     Report Size (16) */                  \
    0x55U, 0x0EU,               /*     Unit Exponent (-2) */                \
    0x65U, 0x11U,               /*     Unit (cm) */                         \
    0x35U, 0x00U,               /*     Physical Minimum (0) */              \
    0x46U, 0x36U, 0x09U,        /*     Physical Maximum (2358 = 23.58cm) */ \
    0x26U, 0xFFU, 0x7CU,        /*     Logical Maximum (31999) */           \
    0x81U, 0x02U,               /*     Input (Data,Var,Abs) */              \
    0x09U, 0x31U,               /*     Usage (Y) */                         \
    0x46U, 0x26U, 0x06U,        /*     Physical Maximum (1574 = 15.74cm) */ \
    0x26U, 0x6FU, 0x53U,        /*     Logical Maximum (21359) */           \
    0x81U, 0x02U,               /*     Input (Data,Var,Abs) */              \
    0x55U, 0x00U,               /*     Unit Exponent (0) */                 \
    0x65U, 0x00U,               /*     Unit (None) */                       \
    0x45U, 0x00U,               /*     Physical Maximum (0) */              \
    0xC0U                       /*   End Collection */

/* Multi-Touch Digitizer HID Descriptor (10 contacts, 32000 x 21360) */
const uke_u8 g_UkeTouchHidDescriptor[UKE_TOUCH_HID_DESC_LEN] = {
    0x05U, 0x0DU,               /* Usage Page (Digitizer) */
    0x09U, 0x04U,               /* Usage (Touch Screen) */
    0xA1U, 0x01U,               /* Collection (Application) */
    0x85U, 0x01U,               /*   Report ID (1) */

    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 0 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 1 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 2 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 3 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 4 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 5 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 6 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 7 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 8 */
    UKE_TOUCH_HID_FINGER_SLOT,  /* Slot 9 */

    0x05U, 0x0DU,               /*   Usage Page (Digitizer) */
    0x09U, 0x54U,               /*   Usage (Contact Count) */
    0x75U, 0x08U,               /*   Report Size (8) */
    0x95U, 0x01U,               /*   Report Count (1) */
    0x25U, 0x0AU,               /*   Logical Maximum (10) */
    0x81U, 0x02U,               /*   Input (Data,Var,Abs) */

    0x09U, 0x56U,               /*   Usage (Scan Time) */
    0x75U, 0x10U,               /*   Report Size (16) */
    0x95U, 0x01U,               /*   Report Count (1) */
    0x55U, 0x0CU,               /*   Unit Exponent (-4 -> 100us) */
    0x66U, 0x01U, 0x10U,        /*   Unit (Seconds) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U, /* Logical Max 65535 */
    0x81U, 0x02U,               /*   Input (Data,Var,Abs) */

    0x55U, 0x00U,               /*   Unit Exponent (0) */
    0x65U, 0x00U,               /*   Unit (None) */

    /* Feature Report ID 2: Contact Count Maximum (2B total) */
    0x85U, 0x02U,               /*   Report ID (2) */
    0x09U, 0x55U,               /*   Usage (Contact Count Maximum) */
    0x75U, 0x08U,               /*   Report Size (8) */
    0x95U, 0x01U,               /*   Report Count (1) */
    0x25U, 0x0AU,               /*   Logical Maximum (10) */
    0xB1U, 0x02U,               /*   Feature (Data,Var,Abs) */
    0xC0U                       /* End Collection */
};

/* Verified from nt36532_touch.ko (.rodata+0x9838..0x985b) */
const UKE_NVT_REG_PROFILE g_UkeNvtRegProfiles[UKE_NVT_REG_PROFILE_COUNT] = {
    { UKE_NVT_TRIM_ADDR_PRIMARY, UKE_NVT_SWRST_N8_PRIMARY, UKE_NVT_CRC_ERR_PRIMARY },
    { UKE_NVT_TRIM_ADDR_ALT,     UKE_NVT_SWRST_N8_ALT,     UKE_NVT_CRC_ERR_ALT },
    { UKE_NVT_TRIM_ADDR_LEGACY,  UKE_NVT_SWRST_N8_LEGACY,  UKE_NVT_CRC_ERR_LEGACY }
};

static uke_u16 ReadLe16(const uke_u8 *p)
{
    return (uke_u16)((uke_u16)p[0] | ((uke_u16)p[1] << 8));
}

static uke_u32 ReadLe32(const uke_u8 *p)
{
    return (uke_u32)p[0] |
           ((uke_u32)p[1] << 8) |
           ((uke_u32)p[2] << 16) |
           ((uke_u32)p[3] << 24);
}

static uke_u16 ReadBe16(const uke_u8 *p)
{
    return (uke_u16)(((uke_u16)p[0] << 8) | (uke_u16)p[1]);
}

void UkeTouchBuildSetPageCmd(uke_u32 addr, uke_u8 outCmd[3])
{
    outCmd[0] = 0xFFU;
    outCmd[1] = (uke_u8)((addr >> 15) & 0xFFU);
    outCmd[2] = (uke_u8)((addr >> 7) & 0xFFU);
}

void UkeTouchPrepareSpiRead(
    uke_u8 regLow7,
    uke_u32 payloadBytes,
    uke_u8 *outTxBuf,
    uke_u32 *outWireLen
)
{
    uke_u32 i;
    uke_u32 wireLen = payloadBytes + UKE_TOUCH_SPI_TURNAROUND;

    if (outTxBuf != 0) {
        outTxBuf[0] = (uke_u8)(regLow7 & 0x7FU);
        for (i = 1U; i < wireLen; ++i) {
            outTxBuf[i] = 0U;
        }
    }
    if (outWireLen != 0) {
        *outWireLen = wireLen;
    }
}

void UkeTouchPrepareSpiWrite(
    uke_u8 regLow7,
    const uke_u8 *payload,
    uke_u32 payloadBytes,
    uke_u8 *outTxBuf,
    uke_u32 *outWireLen
)
{
    uke_u32 i;
    uke_u32 wireLen = 1U + payloadBytes;

    if (outTxBuf != 0) {
        outTxBuf[0] = (uke_u8)((regLow7 & 0x7FU) | 0x80U);
        for (i = 0U; i < payloadBytes; ++i) {
            outTxBuf[1U + i] = (payload != 0) ? payload[i] : 0U;
        }
    }
    if (outWireLen != 0) {
        *outWireLen = wireLen;
    }
}

int UkeTouchExtractSpiReadPayload(
    const uke_u8 *rxBuf,
    uke_u32 wireLen,
    uke_u8 *outPayload,
    uke_u32 payloadBytes
)
{
    uke_u32 i;

    if (rxBuf == 0 || outPayload == 0 || wireLen < (payloadBytes + UKE_TOUCH_SPI_TURNAROUND)) {
        return 0;
    }
    for (i = 0U; i < payloadBytes; ++i) {
        outPayload[i] = rxBuf[UKE_TOUCH_SPI_TURNAROUND + i];
    }
    return 1;
}

int UkeTouchMatchTrimId(const uke_u8 id6[6], uke_u32 *outChipId)
{
    if (id6 == 0) {
        return 0;
    }
    /* Match verified trim_id_table[0]: mask {00,00,00,01,01,01}, ID {FF,FF,FF,32,65,03} -> NT36532 */
    if (id6[3] == 0x32U && id6[4] == 0x65U && id6[5] == 0x03U) {
        if (outChipId != 0) {
            *outChipId = 0x36532U;
        }
        return 1;
    }
    return 0;
}

int UkeTouchSelectMmap(
    uke_u8 cascadeRegVal,
    uke_u32 *outEventBufAddr,
    uke_u32 *outRawPipe0Addr
)
{
    /* nvt_ts_check_chip_ver_trim_loop (0x8764): tbnz w8, #0 -> Single; bit0==0 -> Cascade */
    uke_u32 isCascade = ((cascadeRegVal & 0x01U) == 0U) ? 1U : 0U;

    if (outEventBufAddr != 0) {
        *outEventBufAddr = isCascade ? UKE_NVT_CASCADE_EVENT_BUF_ADDR : UKE_NVT_EVENT_BUF_ADDR;
    }
    if (outRawPipe0Addr != 0) {
        *outRawPipe0Addr = isCascade ? UKE_NVT_CASCADE_RAW_PIPE0_ADDR : UKE_NVT_RAW_PIPE0_ADDR;
    }
    return (int)isCascade;
}

int UkeTouchValidateFwInfo(
    const uke_u8 *payload38,
    uke_u32 payloadLen,
    uke_u8 *outFwVer,
    uke_u16 *outMaxX,
    uke_u16 *outMaxY
)
{
    if (payload38 == 0 || payloadLen < UKE_NVT_FW_INFO_PAYLOAD_LEN) {
        return 0;
    }
    /* nvt_get_fw_info (0x38b4): rbuf[1] + rbuf[2] == 0xFF */
    if ((uke_u32)payload38[0] + (uke_u32)payload38[1] != 0xFFU) {
        return 0;
    }
    if (outFwVer != 0) {
        *outFwVer = payload38[0];
    }
    if (outMaxX != 0) {
        *outMaxX = ReadBe16(payload38 + 4);
    }
    if (outMaxY != 0) {
        *outMaxY = ReadBe16(payload38 + 6);
    }
    return 1;
}

int UkeTouchCheckWatchdog(
    UKE_TOUCH_THP_STATE *state,
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u8 *outResetCode
)
{
    uke_u32 i;

    if (outResetCode != 0) {
        *outResetCode = 0U;
    }
    if (state == 0 || frame == 0 || frameLen < UKE_TOUCH_WATCHDOG_BYTES) {
        return 0;
    }

    for (i = 0U; i < UKE_TOUCH_WATCHDOG_BYTES; ++i) {
        if (frame[i] != 0xFDU && frame[i] != 0xFEU) {
            state->WatchdogCount = 0U;
            return 0;
        }
    }

    state->WatchdogCount++;
    if (state->WatchdogCount > UKE_TOUCH_WATCHDOG_LIMIT) {
        state->WatchdogCount = 0U;
        if (outResetCode != 0) {
            *outResetCode = frame[0];
        }
    }
    return 1;
}

int UkeTouchValidatePointChecksum(
    const uke_u8 *pkt,
    uke_u32 pktLen
)
{
    uke_u32 i;
    uke_u32 sum = 0U;

    if (pkt == 0 || pktLen < 65U) {
        return 0;
    }
    /* nvt_ts_work_func (0x8c34): sum(rbuf[1..64]) + rbuf[65] == 0 mod 256 */
    for (i = 0U; i < 64U; ++i) {
        sum += (uke_u32)pkt[i];
    }
    return (((0U - sum) & 0xFFU) == pkt[64]) ? 1 : 0;
}

int UkeTouchValidateThpPacket(
    const uke_u8 *frame5432,
    uke_u32 frameLen,
    uke_u16 *outCounter,
    uke_u8 *outScanMode
)
{
    const uke_u8 *h;
    uke_u32 length;
    uke_u32 sum;
    uke_u32 offset;

    if (frame5432 == 0 || frameLen != UKE_TOUCH_THP_FRAME_SIZE) {
        return 0;
    }

    h = frame5432 + UKE_TOUCH_THP_HDR_OFFSET;
    length = ReadLe32(h + 8);
    if (h[0] != 0xA5U || h[1] != 0x61U || length != 0x4BFU ||
        ReadLe32(h + 16) != ~length ||
        ReadLe16(h + 12) != (ReadLe16(h + 4) ^ 0xFFFFU) ||
        h[48] != UKE_TOUCH_COLS || h[49] != UKE_TOUCH_ROWS ||
        h[56] != 3U || (h[24] != 2U && h[24] != 4U)) {
        return 0;
    }

    sum = ReadLe16(h + 4);
    for (offset = 0U; offset < (length * 4U); offset += 2U) {
        sum += ReadLe16(h + 20 + offset);
    }
    if ((sum & 0xFFFFU) != 0U) {
        return 0;
    }

    if (outCounter != 0) {
        *outCounter = ReadLe16(h + 2);
    }
    if (outScanMode != 0) {
        *outScanMode = h[24];
    }
    return 1;
}

uke_u8 UkeTouchFrameSubtype(
    const uke_u8 *frame5432,
    uke_u32 frameLen
)
{
    if (frame5432 == 0 ||
        frameLen < (UKE_TOUCH_THP_HDR_OFFSET + UKE_TOUCH_THP_SUBTYPE_OFFSET + 1U)) {
        return 0U;
    }
    return frame5432[UKE_TOUCH_THP_HDR_OFFSET + UKE_TOUCH_THP_SUBTYPE_OFFSET];
}

int UkeTouchFrameIsTouch(
    const uke_u8 *frame5432,
    uke_u32 frameLen
)
{
    return (UkeTouchFrameSubtype(frame5432, frameLen) == UKE_TOUCH_PEN_SUBTYPE_TOUCH) ? 1 : 0;
}

int UkeTouchCheckThpHeader(
    const uke_u8 *frame5432,
    uke_u32 frameLen,
    uke_u16 *outCounter,
    uke_u8 *outScanMode
)
{
    const uke_u8 *h;
    uke_u16 crc, invCrc;
    uke_u32 mk, invMk;

    if (frame5432 == 0 || frameLen < (UKE_TOUCH_THP_HDR_OFFSET + 64U)) {
        return 0;
    }

    h = frame5432 + UKE_TOUCH_THP_HDR_OFFSET;
    crc = ReadLe16(h + 4);
    invCrc = ReadLe16(h + 12);
    mk = ReadLe32(h + 8);
    invMk = ReadLe32(h + 16);
    if (invCrc != (uke_u16)(crc ^ 0xFFFFU) || invMk != ~mk) {
        return 0;
    }
    if (h[24] != 2U && h[24] != 4U) {
        return 0;
    }

    if (outCounter != 0) {
        *outCounter = ReadLe16(h + 2);
    }
    if (outScanMode != 0) {
        *outScanMode = h[24];
    }
    return 1;
}

uke_u32 UkeTouchCrc32Words(
    const uke_u8 *data,
    uke_u32 len,
    uke_u32 avail
)
{
    uke_u32 checksum = 0xFFFFFFFFU;
    uke_u32 words = (len + 4U) / 4U;
    uke_u32 i, b, j;

    if (data == 0) {
        return 0U;
    }
    for (i = 0U; i < words; ++i) {
        uke_u32 w = 0U;
        for (b = 0U; b < 4U; ++b) {
            uke_u32 at = (i * 4U) + b;
            if (at < avail) {
                w |= ((uke_u32)data[at] << (8U * b));
            }
        }
        checksum ^= w;
        for (j = 0U; j < 32U; ++j) {
            checksum = (checksum & 0x80000000U) ? ((checksum << 1) ^ 0x04C11DB7U) : (checksum << 1);
        }
    }
    return checksum;
}

static int ReadFwWord(const uke_u8 *d, uke_u32 size, uke_u32 pos, uke_u32 *outVal)
{
    if (pos > size || (size - pos) < 4U) {
        return 0;
    }
    *outVal = ReadLe32(d + pos);
    return 1;
}

int UkeTouchParseFwImage(
    const uke_u8 *data,
    uke_u32 size,
    UKE_NVT_FW_IMAGE *outFw
)
{
    uke_u32 end = 0U;
    uke_u32 pos;
    uke_u32 infoSecNum = 0U;
    uke_u32 ovlyInfo;
    uke_u32 ovlySecNum;
    uke_u32 partCount;
    uke_u32 list;
    int findBinHeader = 0;

    if (data == 0 || outFw == 0 || size < 0x40U) {
        return 0;
    }

    outFw->Count = 0U;
    outFw->Cascade2ndHeader = 0U;

    if (!ReadFwWord(data, size, 0U, &end) || end < 0x30U || end > size) {
        return 0;
    }

    outFw->Cascade2ndHeader = (uke_u8)((data[0x20] & 0x02U) >> 1);
    pos = 0x30U;
    if (outFw->Cascade2ndHeader) {
        while (pos < (end / 2U)) {
            infoSecNum++;
            pos += 0x10U;
        }
        infoSecNum += 1U;
    } else {
        while (pos < end) {
            infoSecNum++;
            pos += 0x10U;
        }
    }

    ovlyInfo = (uke_u32)((data[0x28] & 0x10U) >> 4);
    ovlySecNum = ovlyInfo ? (uke_u32)(data[0x28] & 0x0FU) : 0U;
    partCount = 2U + ovlySecNum + infoSecNum;
    if (partCount < 2U || partCount > UKE_NVT_MAX_FW_PARTITIONS) {
        return 0;
    }

    for (list = 0U; list < partCount; ++list) {
        UKE_NVT_FW_PARTITION *p = &outFw->Parts[list];
        p->BinAddr = 0U;
        p->SramAddr = 0U;
        p->Size = 0U;
        p->Crc = 0U;

        if (list < 2U) {
            if (!ReadFwWord(data, size, (list * 12U) + 0U, &p->BinAddr) ||
                !ReadFwWord(data, size, (list * 12U) + 4U, &p->SramAddr) ||
                !ReadFwWord(data, size, (list * 12U) + 8U, &p->Size)) {
                return 0;
            }
            if (p->BinAddr > size || p->Size > (size - p->BinAddr)) {
                return 0;
            }
            p->Crc = UkeTouchCrc32Words(data + p->BinAddr, p->Size, size - p->BinAddr);
        } else if (list < (2U + infoSecNum)) {
            if (!findBinHeader) {
                pos = 0x30U + (0x10U * (list - 2U));
            } else if (outFw->Cascade2ndHeader) {
                pos = end - 0x10U;
            }
            if (!ReadFwWord(data, size, pos + 0U, &p->SramAddr) ||
                !ReadFwWord(data, size, pos + 4U, &p->Size) ||
                !ReadFwWord(data, size, pos + 8U, &p->BinAddr) ||
                !ReadFwWord(data, size, pos + 12U, &p->Crc)) {
                return 0;
            }
            if (p->BinAddr < end && p->Size != 0U) {
                findBinHeader = 1;
            }
        } else {
            pos = outFw->Parts[1].BinAddr + (0x10U * (list - 2U - infoSecNum));
            if (!ReadFwWord(data, size, pos + 0U, &p->SramAddr) ||
                !ReadFwWord(data, size, pos + 4U, &p->Size) ||
                !ReadFwWord(data, size, pos + 8U, &p->BinAddr) ||
                !ReadFwWord(data, size, pos + 12U, &p->Crc)) {
                return 0;
            }
        }

        if (p->BinAddr > size || p->Size > (size - p->BinAddr)) {
            return 0;
        }
    }

    outFw->Count = partCount;
    return 1;
}

static uke_u16 InterpolateAxisCoord(uke_u32 weightedSumTimes2, uke_u32 totalWeight, uke_u32 cells, uke_u32 maxCoord)
{
    uke_u32 numer;
    uke_u32 coord;

    if (totalWeight == 0U || cells == 0U) {
        return 0U;
    }
    numer = weightedSumTimes2 * maxCoord;
    coord = numer / (totalWeight * cells * 2U);
    if (coord > maxCoord) {
        coord = maxCoord;
    }
    return (uke_u16)coord;
}

int UkeTouchExtractContactsFromThp(
    UKE_TOUCH_THP_STATE *state,
    const uke_u8 *frame5432,
    uke_i32 threshold,
    UKE_TOUCH_CONTACT *outContacts,
    uke_u32 maxContacts,
    uke_u32 *outCount
)
{
    const uke_u8 *matPtr;
    uke_u32 r, c;
    uke_u32 found = 0U;

    if (state == 0 || frame5432 == 0 || outContacts == 0 || outCount == 0) {
        return 0;
    }
    if (!UkeTouchValidateThpPacket(frame5432, UKE_TOUCH_THP_FRAME_SIZE, 0, 0) &&
        !UkeTouchCheckThpHeader(frame5432, UKE_TOUCH_THP_FRAME_SIZE, 0, 0)) {
        return 0;
    }

    state->WatchdogCount = 0U;
    matPtr = frame5432 + UKE_TOUCH_THP_HDR_OFFSET + 64U;
    if (!state->HasBaseline) {
        for (r = 0U; r < UKE_TOUCH_NODES; ++r) {
            state->Baseline[r] = (uke_i32)(uke_i16)ReadLe16(matPtr + (r * 2U));
        }
        state->HasBaseline = 1U;
        *outCount = 0U;
        return 1;
    }

    for (r = 0U; r < UKE_TOUCH_ROWS; ++r) {
        for (c = 0U; c < UKE_TOUCH_COLS; ++c) {
            uke_u32 idx = (r * UKE_TOUCH_COLS) + c;
            uke_i32 raw = (uke_i32)(uke_i16)ReadLe16(matPtr + (idx * 2U));
            uke_i32 delta = raw - state->Baseline[idx];
            if (delta >= threshold) {
                uke_i32 top = (r > 0U) ? ((uke_i32)(uke_i16)ReadLe16(matPtr + ((idx - UKE_TOUCH_COLS) * 2U)) - state->Baseline[idx - UKE_TOUCH_COLS]) : -32768;
                uke_i32 bot = (r + 1U < UKE_TOUCH_ROWS) ? ((uke_i32)(uke_i16)ReadLe16(matPtr + ((idx + UKE_TOUCH_COLS) * 2U)) - state->Baseline[idx + UKE_TOUCH_COLS]) : -32768;
                uke_i32 lft = (c > 0U) ? ((uke_i32)(uke_i16)ReadLe16(matPtr + ((idx - 1U) * 2U)) - state->Baseline[idx - 1U]) : -32768;
                uke_i32 rgt = (c + 1U < UKE_TOUCH_COLS) ? ((uke_i32)(uke_i16)ReadLe16(matPtr + ((idx + 1U) * 2U)) - state->Baseline[idx + 1U]) : -32768;

                if (delta >= top && delta > bot && delta >= lft && delta > rgt) {
                    if (found < maxContacts) {
                        /* Sub-cell 3x3 weighted centroid around local peak */
                        uke_u32 wSum = 0U;
                        uke_u32 xSum2 = 0U;
                        uke_u32 ySum2 = 0U;
                        uke_i32 dr, dc;

                        for (dr = -1; dr <= 1; ++dr) {
                            uke_i32 nr = (uke_i32)r + dr;
                            if (nr < 0 || nr >= (uke_i32)UKE_TOUCH_ROWS) {
                                continue;
                            }
                            for (dc = -1; dc <= 1; ++dc) {
                                uke_i32 nc = (uke_i32)c + dc;
                                uke_u32 nIdx;
                                uke_i32 nDelta;
                                if (nc < 0 || nc >= (uke_i32)UKE_TOUCH_COLS) {
                                    continue;
                                }
                                nIdx = ((uke_u32)nr * UKE_TOUCH_COLS) + (uke_u32)nc;
                                nDelta = (uke_i32)(uke_i16)ReadLe16(matPtr + (nIdx * 2U)) - state->Baseline[nIdx];
                                if (nDelta > 0) {
                                    uke_u32 w = (uke_u32)nDelta;
                                    wSum += w;
                                    xSum2 += w * ((uke_u32)nc * 2U + 1U);
                                    ySum2 += w * ((uke_u32)nr * 2U + 1U);
                                }
                            }
                        }

                        outContacts[found].TipSwitch = 1U;
                        outContacts[found].ContactId = (uke_u8)found;
                        outContacts[found].X = InterpolateAxisCoord(xSum2, wSum, UKE_TOUCH_COLS, UKE_TOUCH_X_MAX);
                        outContacts[found].Y = InterpolateAxisCoord(ySum2, wSum, UKE_TOUCH_ROWS, UKE_TOUCH_Y_MAX);
                        found++;
                    }
                }
            }
        }
    }

    *outCount = found;
    return 1;
}

/*
 * Apache-2.0 finger-tracking core for NT36532 40x60 THP matrix:
 * median/baseline reference with slow quiet-frame drift, steepest-ascent blob labeling,
 * ridge peak merging, palm rejection, persistent contact ID tracking, adaptive smoothing,
 * and landscape Y-axis mirror (row 0 = bottom -> Y_MAX, row 39 = top -> 0).
 */
static const uke_i32 g_UkeRowCenters[UKE_TOUCH_ROWS] = {
    26, 78, 130, 182, 234, 286, 338, 390, 442, 494,
    546, 598, 650, 702, 754, 806, 856, 906, 956, 1006,
    1056, 1106, 1156, 1206, 1256, 1306, 1356, 1406, 1456, 1506,
    1556, 1606, 1656, 1706, 1756, 1806, 1856, 1906, 1956, 2006
};

static const uke_i32 g_UkeColCenters[UKE_TOUCH_COLS] = {
    25, 75, 125, 175, 225, 275, 325, 375, 425, 476,
    528, 580, 632, 684, 736, 788, 840, 892, 944, 996,
    1048, 1099, 1149, 1199, 1249, 1299, 1349, 1399, 1449, 1499,
    1549, 1599, 1649, 1699, 1749, 1799, 1849, 1899, 1949, 2000,
    2052, 2104, 2156, 2208, 2260, 2312, 2364, 2416, 2468, 2520,
    2572, 2623, 2673, 2723, 2773, 2823, 2873, 2923, 2973, 3023
};

#define UKE_TRK_SUPER_RES         10
#define UKE_TRK_AXIS_BASE         2700
#define UKE_TRK_AXIS_EDGE         600
#define UKE_TRK_AXIS_GAIN         4350
#define UKE_TRK_NOISE_TH          100
#define UKE_TRK_PEAK_TH           220
#define UKE_TRK_DOWN_TH           300
#define UKE_TRK_UP_TH             220
#define UKE_TRK_COORD_REDUCE      25
#define UKE_TRK_CENTROID_FLOOR    30
#define UKE_TRK_MERGE_SPAN        2
#define UKE_TRK_PALM_MIN_NODES    60
#define UKE_TRK_REF_RATE          32
#define UKE_TRK_HOLD_FRAMES       1U
#define UKE_TRK_MAX_PEAKS         24
#define UKE_TRK_FRAME_HZ          120
#define UKE_TRK_MIN_CUTOFF_MHZ    1000
#define UKE_TRK_CUTOFF_PER_SPEED  3
#define UKE_TRK_SPEED_CUTOFF_MHZ  1000
#define UKE_TRK_TRACK_RADIUS      2000
#define UKE_TRK_REJOIN_RADIUS     240

typedef struct _UKE_TRK_PEAK {
    uke_i32 Index;
    uke_i32 Value;
} UKE_TRK_PEAK;

typedef struct _UKE_TRK_BLOB {
    uke_i64 SumW;
    uke_i64 SumRow;
    uke_i64 SumCol;
    uke_i32 Peak;
    uke_i32 Area;
} UKE_TRK_BLOB;

typedef struct _UKE_TRK_CAND {
    uke_i32 X;
    uke_i32 Y;
    uke_i32 Peak;
    uke_i32 Slot;
    uke_u8  TrackingId;
} UKE_TRK_CAND;

static uke_i32 UkeTrkMapEdgeAxis(uke_i32 value, uke_i32 maximum, int lowEdgeBias)
{
    uke_i32 edgeStart;
    if (value < UKE_TRK_AXIS_EDGE) {
        uke_i32 mapped = (UKE_TRK_AXIS_GAIN * (UKE_TRK_AXIS_EDGE - value)) / UKE_TRK_AXIS_BASE;
        if (mapped > UKE_TRK_AXIS_EDGE - 1) {
            mapped = UKE_TRK_AXIS_EDGE - 1;
        }
        value = UKE_TRK_AXIS_EDGE - mapped - (lowEdgeBias ? 1 : 0);
        return (value < 0) ? 0 : value;
    }
    edgeStart = maximum - UKE_TRK_AXIS_EDGE;
    if (value > edgeStart) {
        uke_i32 mapped = (UKE_TRK_AXIS_GAIN * (value - edgeStart)) / UKE_TRK_AXIS_BASE;
        if (mapped > UKE_TRK_AXIS_EDGE - 1) {
            mapped = UKE_TRK_AXIS_EDGE - 1;
        }
        value = edgeStart + mapped;
        return (value >= maximum) ? (maximum - 1) : value;
    }
    return value;
}

static uke_i64 UkeTrkFilterAlpha(uke_i64 cutoffMhz)
{
    uke_i64 w = (cutoffMhz * 411775LL) / (1000LL * (uke_i64)UKE_TRK_FRAME_HZ);
    return (w * 65536LL) / (65536LL + w);
}

static void UkeTrkFollow(UKE_TOUCH_TRACK_SLOT *slot, uke_i32 x, uke_i32 y, int weak)
{
    uke_i64 sx, sy, speedAlpha, speed, alpha, avx, avy;

    if (weak) {
        return;
    }
    sx = (((uke_i64)x * 16LL) - (uke_i64)slot->Fx) * (uke_i64)UKE_TRK_FRAME_HZ / 16LL;
    sy = (((uke_i64)y * 16LL) - (uke_i64)slot->Fy) * (uke_i64)UKE_TRK_FRAME_HZ / 16LL;
    speedAlpha = UkeTrkFilterAlpha(UKE_TRK_SPEED_CUTOFF_MHZ);
    slot->Vx = (uke_i32)((uke_i64)slot->Vx + (((sx - (uke_i64)slot->Vx) * speedAlpha) / 65536LL));
    slot->Vy = (uke_i32)((uke_i64)slot->Vy + (((sy - (uke_i64)slot->Vy) * speedAlpha) / 65536LL));
    avx = (slot->Vx < 0) ? -(uke_i64)slot->Vx : (uke_i64)slot->Vx;
    avy = (slot->Vy < 0) ? -(uke_i64)slot->Vy : (uke_i64)slot->Vy;
    speed = avx + avy;
    alpha = UkeTrkFilterAlpha((uke_i64)UKE_TRK_MIN_CUTOFF_MHZ + ((speed * (uke_i64)UKE_TRK_CUTOFF_PER_SPEED) / 2LL));
    slot->Fx = (uke_i32)((uke_i64)slot->Fx + (((((uke_i64)x * 16LL) - (uke_i64)slot->Fx) * alpha) / 65536LL));
    slot->Fy = (uke_i32)((uke_i64)slot->Fy + (((((uke_i64)y * 16LL) - (uke_i64)slot->Fy) * alpha) / 65536LL));
    slot->Rx = (slot->Fx + 8) / 16;
    slot->Ry = (slot->Fy + 8) / 16;
}

static uke_u8 UkeTrkAllocId(const UKE_TOUCH_TRACK_CORE *core)
{
    uke_u32 id;
    for (id = 0U; id < UKE_TOUCH_TRACK_SLOTS; ++id) {
        uke_u32 s;
        int taken = 0;
        for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS; ++s) {
            if (core->Slots[s].Active && core->Slots[s].TrackingId == (uke_u8)id) {
                taken = 1;
                break;
            }
        }
        if (!taken) {
            return (uke_u8)id;
        }
    }
    return (uke_u8)(UKE_TOUCH_TRACK_SLOTS - 1U);
}

static uke_u16 UkeTrkScaleCoord(uke_i32 rawVal, uke_u32 rawMax, uke_u32 hidMax, uke_u8 invert)
{
    uke_u32 clamped;
    uke_u32 scaled;

    if (rawVal <= 0) {
        clamped = 0U;
    } else if ((uke_u32)rawVal >= rawMax) {
        clamped = rawMax - 1U;
    } else {
        clamped = (uke_u32)rawVal;
    }

    scaled = (uke_u32)(((uke_i64)clamped * (uke_i64)hidMax + (uke_i64)((rawMax - 1U) / 2U)) / (uke_i64)(rawMax - 1U));
    if (scaled > hidMax) {
        scaled = hidMax;
    }
    if (invert != 0U) {
        scaled = hidMax - scaled;
    }
    return (uke_u16)scaled;
}

static void UkeTrkSortI16(uke_i16 *v, uke_u32 n)
{
    uke_u32 i;
    for (i = 1U; i < n; ++i) {
        uke_i16 x = v[i];
        uke_u32 j = i;
        while (j > 0U && v[j - 1U] > x) {
            v[j] = v[j - 1U];
            --j;
        }
        v[j] = x;
    }
}

void UkeTouchTrackCoreReset(
    UKE_TOUCH_TRACK_CORE *core,
    uke_u8 invertX,
    uke_u8 invertY
)
{
    uke_u32 i;
    uke_u8 *p;

    if (core == 0) {
        return;
    }
    p = (uke_u8 *)core;
    for (i = 0U; i < (uke_u32)sizeof(*core); ++i) {
        p[i] = 0U;
    }
    core->InvertX = invertX ? 1U : 0U;
    core->InvertY = invertY ? 1U : 0U;
}

int UkeTouchTrackProcessThp(
    UKE_TOUCH_TRACK_CORE *core,
    const uke_u8 *frame5432,
    UKE_TOUCH_CONTACT *outContacts,
    uke_u32 maxContacts,
    uke_u32 *outCount
)
{
    const uke_u8 *matPtr;
    uke_u16 fCnt = 0U;
    uke_u8 scanMode = 0U;
    uke_i32 i;
    int peakActive = 0;
    UKE_TRK_PEAK peaks[UKE_TRK_MAX_PEAKS];
    uke_i32 replaced[UKE_TRK_MAX_PEAKS];
    uke_i32 into[UKE_TRK_MAX_PEAKS];
    UKE_TRK_BLOB blobs[UKE_TRK_MAX_PEAKS];
    UKE_TRK_CAND found[UKE_TRK_MAX_PEAKS];
    uke_u8 usedCand[UKE_TRK_MAX_PEAKS];
    uke_i32 npeaks = 0;
    uke_i32 nfound = 0;
    uke_i32 p, q;
    uke_u32 s, outN = 0U;

    if (core == 0 || frame5432 == 0 || outContacts == 0 || outCount == 0) {
        return 0;
    }
    if (!UkeTouchValidateThpPacket(frame5432, UKE_TOUCH_THP_FRAME_SIZE, &fCnt, &scanMode) &&
        !UkeTouchCheckThpHeader(frame5432, UKE_TOUCH_THP_FRAME_SIZE, &fCnt, &scanMode)) {
        return 0;
    }

    (void)fCnt;
    core->WatchdogCount = 0U;
    matPtr = frame5432 + UKE_TOUCH_THP_HDR_OFFSET + 64U;

    /* Initialize reference baseline: immediate on type 2 (baseline frame), else median of startup frames */
    if (!core->HaveReference) {
        if (scanMode == 2U) {
            for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
                core->Reference[i] = (uke_i16)ReadLe16(matPtr + ((uke_u32)i * 2U));
            }
            core->HaveReference = 1U;
            core->StartupCount = 0U;
            *outCount = 0U;
            return 1;
        }
        for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
            core->Startup[core->StartupCount][i] = (uke_i16)ReadLe16(matPtr + ((uke_u32)i * 2U));
        }
        core->StartupCount++;
        if (core->StartupCount >= UKE_TOUCH_STARTUP_FRAMES) {
            uke_i16 col[UKE_TOUCH_STARTUP_FRAMES];
            for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
                uke_u32 k;
                for (k = 0U; k < UKE_TOUCH_STARTUP_FRAMES; ++k) {
                    col[k] = core->Startup[k][i];
                }
                UkeTrkSortI16(col, UKE_TOUCH_STARTUP_FRAMES);
                core->Reference[i] = (uke_i16)(((uke_i32)col[(UKE_TOUCH_STARTUP_FRAMES / 2U) - 1U] +
                                                (uke_i32)col[UKE_TOUCH_STARTUP_FRAMES / 2U]) / 2);
            }
            core->HaveReference = 1U;
            core->StartupCount = 0U;
        }
        *outCount = 0U;
        return 1;
    }

    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        uke_i32 raw = (uke_i32)(uke_i16)ReadLe16(matPtr + ((uke_u32)i * 2U));
        core->Delta[i] = raw - (uke_i32)core->Reference[i];
        if (core->Delta[i] >= UKE_TRK_PEAK_TH) {
            peakActive = 1;
        }
    }

    /* Slow reference drift tracking on quiet frames (prevents thermal/EMI baseline drift) */
    if (!peakActive) {
        for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
            uke_i32 d = core->Delta[i];
            uke_i32 step = d / UKE_TRK_REF_RATE;
            if (step == 0) {
                step = (d > 0) ? 1 : ((d < 0) ? -1 : 0);
            }
            core->Reference[i] = (uke_i16)((uke_i32)core->Reference[i] + step);
        }
    }

    /* Steepest-ascent blob labeling */
    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        core->Label[i] = -1;
    }
    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        uke_i32 cur;
        uke_i32 foundIdx;
        if (core->Delta[i] < UKE_TRK_NOISE_TH) {
            continue;
        }
        cur = i;
        for (;;) {
            uke_i32 best = cur;
            uke_i32 bv = core->Delta[cur];
            uke_i32 r = cur / (uke_i32)UKE_TOUCH_COLS;
            uke_i32 c = cur % (uke_i32)UKE_TOUCH_COLS;
            uke_i32 dr, dc;
            for (dr = -1; dr <= 1; ++dr) {
                for (dc = -1; dc <= 1; ++dc) {
                    uke_i32 rr, cc, ni;
                    if (dr == 0 && dc == 0) {
                        continue;
                    }
                    rr = r + dr;
                    cc = c + dc;
                    if (rr < 0 || rr >= (uke_i32)UKE_TOUCH_ROWS || cc < 0 || cc >= (uke_i32)UKE_TOUCH_COLS) {
                        continue;
                    }
                    ni = (rr * (uke_i32)UKE_TOUCH_COLS) + cc;
                    if (core->Delta[ni] > bv || (core->Delta[ni] == bv && ni > best && core->Delta[ni] > core->Delta[cur])) {
                        bv = core->Delta[ni];
                        best = ni;
                    }
                }
            }
            if (best == cur) {
                break;
            }
            cur = best;
        }

        foundIdx = -1;
        for (p = 0; p < npeaks; ++p) {
            if (peaks[p].Index == cur) {
                foundIdx = p;
                break;
            }
        }
        if (foundIdx < 0) {
            if (npeaks == UKE_TRK_MAX_PEAKS) {
                uke_i32 weakest = 0;
                for (p = 1; p < npeaks; ++p) {
                    if (peaks[p].Value < peaks[weakest].Value) {
                        weakest = p;
                    }
                }
                if (peaks[weakest].Value >= core->Delta[cur]) {
                    continue;
                }
                peaks[weakest].Index = cur;
                peaks[weakest].Value = core->Delta[cur];
                replaced[weakest]++;
                foundIdx = weakest;
            } else {
                replaced[npeaks] = 0;
                peaks[npeaks].Index = cur;
                peaks[npeaks].Value = core->Delta[cur];
                foundIdx = npeaks++;
            }
        }
        core->Label[i] = foundIdx | (replaced[foundIdx] << 8);
    }

    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        if (core->Label[i] >= 0) {
            uke_i32 idx = core->Label[i] & 0xFF;
            core->Label[i] = ((core->Label[i] >> 8) == replaced[idx]) ? idx : -1;
        }
    }

    /* Fold nearby ridge peaks within UKE_TRK_MERGE_SPAN into their strongest neighbor */
    for (p = 0; p < npeaks; ++p) {
        uke_i32 pr = peaks[p].Index / (uke_i32)UKE_TOUCH_COLS;
        uke_i32 pc = peaks[p].Index % (uke_i32)UKE_TOUCH_COLS;
        into[p] = p;
        for (q = 0; q < npeaks; ++q) {
            uke_i32 dr, dc, best;
            if (q == p) {
                continue;
            }
            dr = (peaks[q].Index / (uke_i32)UKE_TOUCH_COLS) - pr;
            dc = (peaks[q].Index % (uke_i32)UKE_TOUCH_COLS) - pc;
            if (dr < -UKE_TRK_MERGE_SPAN || dr > UKE_TRK_MERGE_SPAN ||
                dc < -UKE_TRK_MERGE_SPAN || dc > UKE_TRK_MERGE_SPAN) {
                continue;
            }
            best = into[p];
            if (best >= 0 && best < npeaks) {
                uke_i32 qVal = peaks[q].Value;
                uke_i32 bestVal = peaks[best].Value;
                if (qVal > bestVal || (qVal == bestVal && q < best)) {
                    into[p] = q;
                }
            }
        }
    }
    for (p = 0; p < npeaks; ++p) {
        uke_i32 r = p;
        while (into[r] != r) {
            r = into[r];
        }
        into[p] = r;
    }
    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        if (core->Label[i] >= 0) {
            core->Label[i] = into[core->Label[i]];
        }
    }

    /* Weighted centroids with 30% peak floor and palm rejection */
    for (p = 0; p < npeaks; ++p) {
        blobs[p].SumW = 0LL;
        blobs[p].SumRow = 0LL;
        blobs[p].SumCol = 0LL;
        blobs[p].Peak = peaks[p].Value;
        blobs[p].Area = 0;
    }
    for (i = 0; i < (uke_i32)UKE_TOUCH_NODES; ++i) {
        uke_i32 lbl = core->Label[i];
        uke_i32 fl, w;
        if (lbl < 0) {
            continue;
        }
        fl = (peaks[lbl].Value * UKE_TRK_CENTROID_FLOOR) / 100;
        if (fl < UKE_TRK_COORD_REDUCE) {
            fl = UKE_TRK_COORD_REDUCE;
        }
        w = core->Delta[i] - fl;
        if (w < 0) {
            w = 0;
        }
        blobs[lbl].SumW += (uke_i64)w;
        blobs[lbl].SumRow += (uke_i64)w * (uke_i64)g_UkeRowCenters[i / (uke_i32)UKE_TOUCH_COLS] * (uke_i64)UKE_TRK_SUPER_RES;
        blobs[lbl].SumCol += (uke_i64)w * (uke_i64)g_UkeColCenters[i % (uke_i32)UKE_TOUCH_COLS] * (uke_i64)UKE_TRK_SUPER_RES;
        blobs[lbl].Area++;
    }

    for (p = 0; p < npeaks; ++p) {
        uke_i32 x, y;
        if (blobs[p].SumW <= 0LL || blobs[p].Area >= UKE_TRK_PALM_MIN_NODES) {
            continue;
        }
        x = (uke_i32)((blobs[p].SumCol + (blobs[p].SumW / 2LL)) / blobs[p].SumW);
        y = (uke_i32)((blobs[p].SumRow + (blobs[p].SumW / 2LL)) / blobs[p].SumW);
        if (x < 0) x = 0;
        if (x >= (uke_i32)UKE_TOUCH_LONG_AXIS_RAW_MAX) x = (uke_i32)UKE_TOUCH_LONG_AXIS_RAW_MAX - 1;
        if (y < 0) y = 0;
        if (y >= (uke_i32)UKE_TOUCH_SHORT_AXIS_RAW_MAX) y = (uke_i32)UKE_TOUCH_SHORT_AXIS_RAW_MAX - 1;
        x = UkeTrkMapEdgeAxis(x, (uke_i32)UKE_TOUCH_LONG_AXIS_RAW_MAX, 0);
        y = UkeTrkMapEdgeAxis(y, (uke_i32)UKE_TOUCH_SHORT_AXIS_RAW_MAX, 1);
        found[nfound].X = x;
        found[nfound].Y = y;
        found[nfound].Peak = blobs[p].Peak;
        found[nfound].Slot = -1;
        found[nfound].TrackingId = 0U;
        usedCand[nfound] = 0U;
        nfound++;
    }

    /* Greedy minimum-distance assignment to existing slots using predicted positions */
    {
        uke_i32 slotMatch[UKE_TOUCH_TRACK_SLOTS];
        uke_u8 slotAssigned[UKE_TOUCH_TRACK_SLOTS];
        for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS; ++s) {
            slotMatch[s] = -1;
            slotAssigned[s] = 0U;
        }
        for (;;) {
            uke_i64 bestDist = 0x7FFFFFFFFFFFFFFFLL;
            uke_i32 bestS = -1;
            uke_i32 bestC = -1;
            for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS; ++s) {
                const UKE_TOUCH_TRACK_SLOT *sl = &core->Slots[s];
                uke_i64 limit, px, py;
                if (!sl->Active || slotAssigned[s]) {
                    continue;
                }
                px = (uke_i64)sl->X + ((uke_i64)sl->Dx * (uke_i64)(sl->Missed + 1U));
                py = (uke_i64)sl->Y + ((uke_i64)sl->Dy * (uke_i64)(sl->Missed + 1U));
                limit = sl->Missed
                    ? ((uke_i64)UKE_TRK_REJOIN_RADIUS * (uke_i64)UKE_TRK_REJOIN_RADIUS)
                    : ((uke_i64)UKE_TRK_TRACK_RADIUS * (uke_i64)UKE_TRK_TRACK_RADIUS);
                for (q = 0; q < nfound; ++q) {
                    uke_i64 dx, dy, d2;
                    if (usedCand[q] || found[q].Peak < UKE_TRK_UP_TH) {
                        continue;
                    }
                    dx = (uke_i64)found[q].X - px;
                    dy = (uke_i64)found[q].Y - py;
                    d2 = (dx * dx) + (dy * dy);
                    if (d2 <= limit && d2 < bestDist) {
                        bestDist = d2;
                        bestS = (uke_i32)s;
                        bestC = q;
                    }
                }
            }
            if (bestS < 0 || bestC < 0) {
                break;
            }
            slotMatch[bestS] = bestC;
            slotAssigned[bestS] = 1U;
            usedCand[bestC] = 1U;
        }

        /* Update matched slots and apply brief hold grace for dropped frames */
        for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS; ++s) {
            UKE_TOUCH_TRACK_SLOT *sl = &core->Slots[s];
            uke_i32 best = slotMatch[s];
            if (!sl->Active) {
                continue;
            }
            if (best < 0) {
                sl->Missed++;
                if (peakActive && sl->Age >= 2U && sl->Missed <= UKE_TRK_HOLD_FRAMES) {
                    continue;
                }
                sl->Active = 0U;
                continue;
            }
            sl->Dx = (found[best].X - sl->X) / (uke_i32)(sl->Missed + 1U);
            sl->Dy = (found[best].Y - sl->Y) / (uke_i32)(sl->Missed + 1U);
            sl->Missed = 0U;
            sl->X = found[best].X;
            sl->Y = found[best].Y;
            if (sl->Age < 0xFFFFU) {
                sl->Age++;
            }
            {
                uke_i32 prevRx = sl->Rx;
                uke_i32 prevRy = sl->Ry;
                UkeTrkFollow(sl, found[best].X, found[best].Y, found[best].Peak < UKE_TRK_DOWN_TH);
                if (sl->Age == 2U) {
                    sl->Rx = prevRx;
                    sl->Ry = prevRy;
                }
            }
            found[best].Slot = (uke_i32)s;
            found[best].TrackingId = sl->TrackingId;
            found[best].X = sl->Rx;
            found[best].Y = sl->Ry;
        }
    }

    /* Allocate new slots for strong unmatched contacts (>= DOWN threshold) */
    for (q = 0; q < nfound; ++q) {
        if (usedCand[q] || found[q].Peak < UKE_TRK_DOWN_TH) {
            continue;
        }
        for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS; ++s) {
            if (!core->Slots[s].Active) {
                UKE_TOUCH_TRACK_SLOT *sl = &core->Slots[s];
                sl->Active = 1U;
                sl->TrackingId = UkeTrkAllocId(core);
                sl->Age = 1U;
                sl->Missed = 0U;
                sl->X = found[q].X;
                sl->Y = found[q].Y;
                sl->Rx = found[q].X;
                sl->Ry = found[q].Y;
                sl->Fx = found[q].X * 16;
                sl->Fy = found[q].Y * 16;
                sl->Vx = 0;
                sl->Vy = 0;
                sl->Dx = 0;
                sl->Dy = 0;
                found[q].Slot = (uke_i32)s;
                found[q].TrackingId = sl->TrackingId;
                usedCand[q] = 1U;
                break;
            }
        }
    }

    /* Emit confirmed contacts (age >= 2 debounces single-frame EMI spikes) + held contacts */
    for (q = 0; q < nfound && outN < maxContacts; ++q) {
        if (found[q].Slot < 0 || core->Slots[found[q].Slot].Age < 2U) {
            continue;
        }
        outContacts[outN].TipSwitch = 1U;
        outContacts[outN].ContactId = found[q].TrackingId;
        outContacts[outN].X = UkeTrkScaleCoord(found[q].X, UKE_TOUCH_LONG_AXIS_RAW_MAX, UKE_TOUCH_X_MAX, core->InvertX);
        outContacts[outN].Y = UkeTrkScaleCoord(found[q].Y, UKE_TOUCH_SHORT_AXIS_RAW_MAX, UKE_TOUCH_Y_MAX, core->InvertY);
        outN++;
    }
    for (s = 0U; s < UKE_TOUCH_TRACK_SLOTS && outN < maxContacts; ++s) {
        const UKE_TOUCH_TRACK_SLOT *sl = &core->Slots[s];
        if (!sl->Active || sl->Missed == 0U || sl->Age < 2U) {
            continue;
        }
        outContacts[outN].TipSwitch = 1U;
        outContacts[outN].ContactId = sl->TrackingId;
        outContacts[outN].X = UkeTrkScaleCoord(sl->Rx, UKE_TOUCH_LONG_AXIS_RAW_MAX, UKE_TOUCH_X_MAX, core->InvertX);
        outContacts[outN].Y = UkeTrkScaleCoord(sl->Ry, UKE_TOUCH_SHORT_AXIS_RAW_MAX, UKE_TOUCH_Y_MAX, core->InvertY);
        outN++;
    }

    *outCount = outN;
    return 1;
}

void UkeTouchBuildInputReport(
    const UKE_TOUCH_CONTACT *contacts,
    uke_u32 contactCount,
    uke_u16 scanTime100Us,
    uke_u8 outReport[UKE_TOUCH_INPUT_REPORT_LEN]
)
{
    uke_u32 i;
    uke_u32 emitCount;

    if (outReport == 0) {
        return;
    }

    emitCount = (contacts != 0)
        ? ((contactCount > UKE_TOUCH_MAX_CONTACTS) ? UKE_TOUCH_MAX_CONTACTS : contactCount)
        : 0U;

    for (i = 0U; i < UKE_TOUCH_INPUT_REPORT_LEN; ++i) {
        outReport[i] = 0U;
    }

    outReport[0] = UKE_TOUCH_REPORT_ID_INPUT;
    for (i = 0U; i < emitCount; ++i) {
        uke_u32 off = 1U + (i * 6U);
        outReport[off + 0U] = contacts[i].TipSwitch ? 0x03U : 0x00U;
        outReport[off + 1U] = contacts[i].ContactId;
        outReport[off + 2U] = (uke_u8)(contacts[i].X & 0xFFU);
        outReport[off + 3U] = (uke_u8)((contacts[i].X >> 8) & 0xFFU);
        outReport[off + 4U] = (uke_u8)(contacts[i].Y & 0xFFU);
        outReport[off + 5U] = (uke_u8)((contacts[i].Y >> 8) & 0xFFU);
    }

    outReport[61] = (uke_u8)emitCount;
    outReport[62] = (uke_u8)(scanTime100Us & 0xFFU);
    outReport[63] = (uke_u8)((scanTime100Us >> 8) & 0xFFU);
}

void UkeTouchMergeLiftContacts(
    const UKE_TOUCH_CONTACT *prevContacts,
    uke_u32 prevCount,
    const UKE_TOUCH_CONTACT *currContacts,
    uke_u32 currCount,
    UKE_TOUCH_CONTACT *outEmit,
    uke_u32 maxEmit,
    uke_u32 *outEmitCount
)
{
    uke_u32 outN = 0U;
    uke_u32 i, j;

    if (outEmitCount == 0) {
        return;
    }
    *outEmitCount = 0U;
    if (outEmit == 0 || maxEmit == 0U) {
        return;
    }

    if (currContacts != 0) {
        for (i = 0U; i < currCount && outN < maxEmit; ++i) {
            outEmit[outN++] = currContacts[i];
        }
    }

    if (prevContacts != 0) {
        for (i = 0U; i < prevCount && outN < maxEmit; ++i) {
            int stillDown = 0;
            if (currContacts != 0) {
                for (j = 0U; j < currCount; ++j) {
                    if (currContacts[j].ContactId == prevContacts[i].ContactId) {
                        stillDown = 1;
                        break;
                    }
                }
            }
            if (!stillDown) {
                outEmit[outN].TipSwitch = 0U;
                outEmit[outN].ContactId = prevContacts[i].ContactId;
                outEmit[outN].X = prevContacts[i].X;
                outEmit[outN].Y = prevContacts[i].Y;
                outN++;
            }
        }
    }

    *outEmitCount = outN;
}

/* ------------------------------------------------------------------------
 * Format-independent pen capture producer
 * ------------------------------------------------------------------------ */

static void UkePenZeroBytes(void *buf, uke_u32 len)
{
    uke_u8 *p = (uke_u8 *)buf;
    uke_u32 i;

    if (p == 0) {
        return;
    }
    for (i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

void UkeTouchPenBuildInitPlan(
    uke_u32 eventBufAddr,
    uke_u32 penEnable,
    uke_u32 penSwitchState,
    UKE_TOUCH_PEN_INIT_PLAN *outPlan
)
{
    UKE_TOUCH_PEN_INIT_STEP *step;

    if (outPlan == 0) {
        return;
    }

    /* PenSwitchState: 0/absent and every unrecognized value fall back to P81c. */
    UkePenZeroBytes(outPlan, (uke_u32)sizeof(*outPlan));
    outPlan->SwitchState = (penSwitchState == UKE_TOUCH_PEN_SWITCH_M80P)
        ? UKE_TOUCH_PEN_SWITCH_M80P : UKE_TOUCH_PEN_SWITCH_P81C;

    /* PenEnable == 0: no plan, therefore no SPI write can be issued. */
    if (penEnable == 0U) {
        outPlan->Count = 0U;
        return;
    }

    outPlan->Count = UKE_TOUCH_PEN_INIT_STEPS;
    step = &outPlan->Steps[0];
    step->Addr = eventBufAddr | UKE_NVT_EVENT_HOST_CMD_OFF;
    UkeTouchBuildSetPageCmd(step->Addr, step->PageCmd);
    /* Raw CTP_SPI_WRITE {0x50|0x80, 0xBF, 0x04, 0x00, 0x01, 0x00} = stylus enable */
    step->Wire[0] = (uke_u8)(UKE_NVT_EVENT_HOST_CMD_OFF | 0x80U);
    step->Wire[1] = 0xBFU;
    step->Wire[2] = 0x04U;
    step->Wire[3] = 0x00U;
    step->Wire[4] = 0x01U;
    step->Wire[5] = 0x00U;
    step->WireLen = 6U;
    step->AckTx[0] = (uke_u8)UKE_NVT_EVENT_HOST_CMD_OFF;
    step->AckTx[1] = 0xFFU;
    step->AckTx[2] = 0U;
    step->AckLen = 3U;
    step->AckIndex = 2U;
    step->MaxAttempts = UKE_TOUCH_PEN_STYLUS_RETRIES;
    step->DelayMs = UKE_TOUCH_PEN_CMD_DELAY_MS;
    step->RetryDelayMs = UKE_TOUCH_PEN_CMD_RETRY_DELAY_MS;

    step = &outPlan->Steps[1];
    step->Addr = eventBufAddr | UKE_NVT_EVENT_HOST_CMD_OFF;
    UkeTouchBuildSetPageCmd(step->Addr, step->PageCmd);
    /* Raw CTP_SPI_WRITE {0x50|0x80, 0x7B, state} = pen switch */
    step->Wire[0] = (uke_u8)(UKE_NVT_EVENT_HOST_CMD_OFF | 0x80U);
    step->Wire[1] = 0x7BU;
    step->Wire[2] = (uke_u8)(outPlan->SwitchState & 0xFFU);
    step->WireLen = 3U;
    step->AckTx[0] = (uke_u8)UKE_NVT_EVENT_HOST_CMD_OFF;
    step->AckTx[1] = 0xFFU;
    step->AckTx[2] = 0U;
    step->AckLen = 3U;
    step->AckIndex = 2U;
    step->MaxAttempts = UKE_TOUCH_PEN_SWITCH_RETRIES;
    step->DelayMs = UKE_TOUCH_PEN_CMD_DELAY_MS;
    step->RetryDelayMs = UKE_TOUCH_PEN_CMD_RETRY_DELAY_MS;
}

uke_u32 UkeTouchPenPublishFrame(
    UKE_PEN_FRAME *outFrame,
    uke_u32 *inoutSequence,
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u64 timestamp100ns
)
{
    uke_u32 sequence = 1U;
    uke_u32 flags = 0U;
    uke_u32 i;

    if (outFrame == 0) {
        return 0U;
    }

    if (inoutSequence != 0) {
        sequence = *inoutSequence + 1U;   /* 32-bit wrap is intentional */
        *inoutSequence = sequence;
    }

    UkePenZeroBytes(outFrame, (uke_u32)sizeof(*outFrame));
    outFrame->Size = (UINT32)sizeof(*outFrame);
    outFrame->Version = UKE_TOUCH_PEN_ABI_VERSION;
    outFrame->Sequence = sequence;
    outFrame->Timestamp100ns = timestamp100ns;

    if (frame != 0 && frameLen == UKE_TOUCH_PEN_RAW_FRAME_SIZE) {
        uke_u8 subtype = UkeTouchFrameSubtype(frame, frameLen);

        flags = UKE_PEN_FRAME_FLAG_VALID;
        if (subtype == UKE_TOUCH_PEN_SUBTYPE_HAND) {
            flags |= UKE_PEN_FRAME_FLAG_HAND;
        } else if (subtype == UKE_TOUCH_PEN_SUBTYPE_POSTURE) {
            flags |= UKE_PEN_FRAME_FLAG_POSTURE;
        }
        for (i = 0U; i < UKE_TOUCH_PEN_TAIL_LEN; ++i) {
            if (frame[UKE_TOUCH_PEN_TAIL_OFFSET + i] != 0U) {
                flags |= UKE_PEN_FRAME_FLAG_TAIL_NONZERO;
                break;
            }
        }
    }

    outFrame->Flags = flags;
    return flags;
}

void UkeTouchUpdateHandCapture(UKE_TOUCH_HAND_CAPTURE *slot, const UKE_PEN_FRAME *record,
                               const uke_u8 *raw, uke_u64 interruptTime)
{
    uke_u32 i;
    if (!slot) return;
    if (!record || !(record->Flags & UKE_PEN_FRAME_FLAG_VALID) || !raw) {
        slot->Frame.Flags = 0U;
        slot->Frame.Sequence = 0U;
        slot->InterruptTime100ns = 0ULL;
        return;
    }
    if (!(record->Flags & UKE_PEN_FRAME_FLAG_HAND)) return;
    slot->Frame = *record;
    for (i = 0; i < UKE_TOUCH_PEN_RAW_FRAME_SIZE; ++i) slot->Raw[i] = raw[i];
    slot->InterruptTime100ns = interruptTime;
}

int UkeTouchHandCaptureReady(const UKE_TOUCH_HAND_CAPTURE *slot, uke_u64 now)
{
    return slot != 0 &&
           (slot->Frame.Flags & (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND)) ==
               (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND) &&
           now >= slot->InterruptTime100ns &&
           now - slot->InterruptTime100ns <= UKE_TOUCH_HAND_MAX_AGE_100NS;
}

int UkeTouchPenCopyTail(
    const uke_u8 *frame,
    uke_u32 frameLen,
    uke_u8 *outTail,
    uke_u32 tailLen
)
{
    uke_u32 i;
    uke_u32 srcOff;

    if (outTail == 0) {
        return 0;
    }
    if (frame == 0 || tailLen > frameLen) {
        UkePenZeroBytes(outTail, tailLen);
        return 0;
    }

    srcOff = frameLen - tailLen;
    for (i = 0U; i < tailLen; ++i) {
        outTail[i] = frame[srcOff + i];
    }
    return 1;
}

UKE_TOUCH_PEN_IOCTL_RESULT UkeTouchPenValidateIoctl(
    uke_u32 ioControlCode,
    uke_u32 outputBufferLength,
    int hasValidFrame
)
{
    if (ioControlCode == (uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO) {
        return (outputBufferLength >= (uke_u32)sizeof(UKE_PEN_INFO))
            ? UKE_TOUCH_PEN_IOCTL_OK : UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL;
    }
    if (ioControlCode == (uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME) {
        if (outputBufferLength < (uke_u32)sizeof(UKE_PEN_FRAME)) {
            return UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL;
        }
        return (hasValidFrame != 0)
            ? UKE_TOUCH_PEN_IOCTL_OK : UKE_TOUCH_PEN_IOCTL_NOT_READY;
    }
    if (ioControlCode == (uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE) {
        if (outputBufferLength < (uke_u32)sizeof(UKE_TOUCH_HAND_CAPTURE)) {
            return UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL;
        }
        return (hasValidFrame != 0)
            ? UKE_TOUCH_PEN_IOCTL_OK : UKE_TOUCH_PEN_IOCTL_NOT_READY;
    }
    return UKE_TOUCH_PEN_IOCTL_INVALID_DEVICE_REQUEST;
}

uke_u32 UkeTouchPenFrameResponseLength(uke_u32 outputBufferLength)
{
    if (outputBufferLength >= (uke_u32)UKE_TOUCH_PEN_CAPTURE_SIZE) {
        return (uke_u32)UKE_TOUCH_PEN_CAPTURE_SIZE;
    }
    if (outputBufferLength >= (uke_u32)UKE_TOUCH_PEN_FRAME_SIZE) {
        return (uke_u32)UKE_TOUCH_PEN_FRAME_SIZE;
    }
    return 0U;
}
