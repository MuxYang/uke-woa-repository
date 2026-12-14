/* SPDX-License-Identifier: MIT */
#include "uke_kbd_proto.h"

/*
 * 617-byte multi-collection HID descriptor (Windows 11 Precision Touchpad + Native Backlight):
 *   Col1 (0x05): Boot Keyboard (9B Input, 2B LED Output)
 *   Col2 (0x02): Mouse (8B Input: 5 buttons + 16-bit rel X/Y/Wheel; PTP Mouse Compatibility Mode)
 *   Col3 (0x19/0x1D/0x1E): Windows Precision Touchpad (23B Input w/ 16-bit Scan Time,
 *                          2B Capabilities Feature [MaxCount=3, ButtonType=Clickpad],
 *                          257B PTPHQA Certification Feature)
 *   Col4 (0x1B/0x1C): PTP Configuration TLC (Input Mode 0=Mouse/3=PTP + Selective Reporting)
 *   Col5 (0x06): Consumer Control (3B Input)
 *   Col6 (0x07/0x08/0x09): Windows 11 Native Keyboard Backlight (Consumer Page 0x0C / Usage 0x07)
 */
const uke_u8 g_UkeKbdHidDescriptor[UKE_KBD_HID_DESC_LEN] = {
    /* Col1: Keyboard (61 bytes) */
    0x05U, 0x01U, 0x09U, 0x06U, 0xA1U, 0x01U, 0x85U, 0x05U, 0x05U, 0x07U, 0x19U, 0xE0U, 0x29U, 0xE7U, 0x15U, 0x00U,
    0x25U, 0x01U, 0x75U, 0x01U, 0x95U, 0x08U, 0x81U, 0x02U, 0x81U, 0x03U, 0x95U, 0x05U, 0x05U, 0x08U, 0x19U, 0x01U,
    0x29U, 0x05U, 0x91U, 0x02U, 0x95U, 0x01U, 0x75U, 0x03U, 0x91U, 0x01U, 0x95U, 0x06U, 0x75U, 0x08U, 0x15U, 0x00U,
    0x26U, 0xA4U, 0x00U, 0x05U, 0x07U, 0x19U, 0x00U, 0x2AU, 0xA4U, 0x00U, 0x81U, 0x00U, 0xC0U,
    /* Col2: Mouse (56 bytes) */
    0x05U, 0x01U, 0x09U, 0x02U, 0xA1U, 0x01U, 0x85U, 0x02U, 0x09U, 0x01U, 0xA1U, 0x00U, 0x05U, 0x09U, 0x19U, 0x01U,
    0x29U, 0x05U, 0x15U, 0x00U, 0x25U, 0x01U, 0x95U, 0x05U, 0x75U, 0x01U, 0x81U, 0x02U, 0x95U, 0x01U, 0x75U, 0x03U,
    0x81U, 0x01U, 0x05U, 0x01U, 0x09U, 0x30U, 0x09U, 0x31U, 0x09U, 0x38U, 0x16U, 0x00U, 0x80U, 0x26U, 0xFFU, 0x7FU,
    0x75U, 0x10U, 0x95U, 0x03U, 0x81U, 0x06U, 0xC0U, 0xC0U,
    /* Col3: Windows Precision Touchpad (309 bytes) */
    0x05U, 0x0DU, 0x09U, 0x05U, 0xA1U, 0x01U, 0x85U, 0x19U,
    0x05U, 0x09U, 0x09U, 0x01U, 0x15U, 0x00U, 0x25U, 0x01U, 0x35U, 0x00U, 0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U,
    0x75U, 0x01U, 0x95U, 0x01U, 0x81U, 0x02U, 0x95U, 0x07U, 0x81U, 0x03U,
    /* Finger 1 (65 bytes) */
    0x05U, 0x0DU, 0x09U, 0x22U, 0xA1U, 0x02U, 0x09U, 0x47U, 0x09U, 0x42U, 0x15U, 0x00U, 0x25U, 0x01U, 0x35U, 0x00U,
    0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U, 0x75U, 0x01U, 0x95U, 0x02U, 0x81U, 0x02U, 0x95U, 0x06U, 0x81U, 0x03U,
    0x09U, 0x51U, 0x25U, 0x0FU, 0x75U, 0x08U, 0x95U, 0x01U, 0x81U, 0x02U, 0x05U, 0x01U, 0x09U, 0x30U, 0x26U, 0x7FU,
    0x0CU, 0x35U, 0x00U, 0x46U, 0xACU, 0x03U, 0x55U, 0x0EU, 0x65U, 0x11U, 0x75U, 0x10U, 0x95U, 0x01U, 0x81U, 0x02U,
    0x09U, 0x31U, 0x26U, 0x57U, 0x08U, 0x46U, 0xA4U, 0x01U, 0x81U, 0x02U, 0xC0U,
    /* Finger 2 (75 bytes? wait - count exact!) */
    0x05U, 0x0DU, 0x09U, 0x22U, 0xA1U, 0x02U, 0x09U, 0x47U, 0x09U, 0x42U, 0x15U, 0x00U, 0x25U, 0x01U, 0x35U, 0x00U,
    0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U, 0x75U, 0x01U, 0x95U, 0x02U, 0x81U, 0x02U, 0x95U, 0x06U, 0x81U, 0x03U,
    0x09U, 0x51U, 0x25U, 0x0FU, 0x75U, 0x08U, 0x95U, 0x01U, 0x81U, 0x02U, 0x05U, 0x01U, 0x09U, 0x30U, 0x26U, 0x7FU,
    0x0CU, 0x35U, 0x00U, 0x46U, 0xACU, 0x03U, 0x55U, 0x0EU, 0x65U, 0x11U, 0x75U, 0x10U, 0x95U, 0x01U, 0x81U, 0x02U,
    0x09U, 0x31U, 0x26U, 0x57U, 0x08U, 0x46U, 0xA4U, 0x01U, 0x81U, 0x02U, 0xC0U,
    /* Finger 3 */
    0x05U, 0x0DU, 0x09U, 0x22U, 0xA1U, 0x02U, 0x09U, 0x47U, 0x09U, 0x42U, 0x15U, 0x00U, 0x25U, 0x01U, 0x35U, 0x00U,
    0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U, 0x75U, 0x01U, 0x95U, 0x02U, 0x81U, 0x02U, 0x95U, 0x06U, 0x81U, 0x03U,
    0x09U, 0x51U, 0x25U, 0x0FU, 0x75U, 0x08U, 0x95U, 0x01U, 0x81U, 0x02U, 0x05U, 0x01U, 0x09U, 0x30U, 0x26U, 0x7FU,
    0x0CU, 0x35U, 0x00U, 0x46U, 0xACU, 0x03U, 0x55U, 0x0EU, 0x65U, 0x11U, 0x75U, 0x10U, 0x95U, 0x01U, 0x81U, 0x02U,
    0x09U, 0x31U, 0x26U, 0x57U, 0x08U, 0x46U, 0xA4U, 0x01U, 0x81U, 0x02U, 0xC0U,
    /* Contact Count + Scan Time */
    0x05U, 0x0DU, 0x35U, 0x00U, 0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U, 0x09U, 0x54U, 0x15U, 0x00U, 0x25U, 0x0FU,
    0x75U, 0x08U, 0x95U, 0x01U, 0x81U, 0x02U, 0x09U, 0x56U, 0x66U, 0x01U, 0x10U, 0x55U, 0x0CU, 0x27U, 0xFFU, 0xFFU,
    0x00U, 0x00U, 0x75U, 0x10U, 0x95U, 0x01U, 0x81U, 0x02U,
    /* Feature 0x1D: Device Capabilities (Contact Count Max + Button Type) */
    0x85U, 0x1DU, 0x55U, 0x00U, 0x65U, 0x00U, 0x09U, 0x55U, 0x09U, 0x59U, 0x15U, 0x00U, 0x25U, 0x0FU, 0x75U, 0x04U,
    0x95U, 0x02U, 0xB1U, 0x02U,
    /* Feature 0x1E: PTPHQA Certification Status (256B) */
    0x85U, 0x1EU, 0x06U, 0x00U, 0xFFU, 0x09U, 0xC5U, 0x15U, 0x00U, 0x26U, 0xFFU, 0x00U, 0x75U, 0x08U, 0x96U, 0x00U,
    0x01U, 0xB1U, 0x02U, 0xC0U,
    /* Col4: Configuration TLC (45 bytes) */
    0x05U, 0x0DU, 0x09U, 0x0EU, 0xA1U, 0x01U, 0x85U, 0x1BU, 0x09U, 0x22U, 0xA1U, 0x02U, 0x09U, 0x52U, 0x15U, 0x00U,
    0x25U, 0x0AU, 0x75U, 0x08U, 0x95U, 0x01U, 0xB1U, 0x02U, 0xC0U, 0x85U, 0x1CU, 0x09U, 0x22U, 0xA1U, 0x02U, 0x09U,
    0x57U, 0x09U, 0x58U, 0x15U, 0x00U, 0x25U, 0x01U, 0x75U, 0x01U, 0x95U, 0x02U, 0xB1U, 0x02U, 0x95U, 0x06U, 0xB1U,
    0x03U, 0xC0U, 0xC0U,
    /* Col5: Consumer Control (25 bytes) */
    0x05U, 0x0CU, 0x09U, 0x01U, 0xA1U, 0x01U, 0x85U, 0x06U, 0x15U, 0x00U, 0x26U, 0x80U, 0x03U, 0x19U, 0x00U, 0x2AU,
    0x80U, 0x03U, 0x75U, 0x10U, 0x95U, 0x01U, 0x81U, 0x00U, 0xC0U,
    /* Col6: Windows 11 Native Keyboard Backlight TLC (85 bytes, Page 0x0C / Usage 0x07) */
    0x35U, 0x00U, 0x45U, 0x00U, 0x55U, 0x00U, 0x65U, 0x00U,
    0x05U, 0x0CU, 0x09U, 0x07U, 0xA1U, 0x01U,
    0x85U, 0x07U, 0x09U, 0x79U, 0x09U, 0x7AU, 0x09U, 0x7CU, 0x0AU, 0x15U, 0x05U, 0x09U, 0x7FU,
    0x15U, 0x00U, 0x25U, 0x01U, 0x75U, 0x01U, 0x95U, 0x05U, 0x81U, 0x02U, 0x95U, 0x03U, 0x81U, 0x03U,
    0x85U, 0x07U, 0x09U, 0x7BU, 0x15U, 0x00U, 0x25U, 0x64U, 0x75U, 0x08U, 0x95U, 0x01U, 0x91U, 0x02U,
    0x85U, 0x08U, 0x0AU, 0x17U, 0x05U, 0x15U, 0x00U, 0x25U, 0x64U, 0x75U, 0x08U, 0x95U, 0x04U, 0xB1U, 0x02U,
    0x85U, 0x09U, 0x09U, 0x7BU, 0x15U, 0x00U, 0x25U, 0x64U, 0x75U, 0x08U, 0x95U, 0x01U, 0xB1U, 0x02U,
    0xC0U
};

static const uke_u8 g_MsDefaultPtpHqaBlob[256] = {
    0xFCU, 0x28U, 0xFEU, 0x84U, 0x40U, 0xCBU, 0x9AU, 0x87U, 0x0DU, 0xBEU, 0x57U, 0x3CU, 0xB6U, 0x70U, 0x09U, 0x88U,
    0x07U, 0x97U, 0x2DU, 0x2BU, 0xE3U, 0x38U, 0x34U, 0xB6U, 0x6CU, 0xEDU, 0xB0U, 0xF7U, 0xE5U, 0x9CU, 0xF6U, 0xC2U,
    0x2EU, 0x84U, 0x1BU, 0xE8U, 0xB4U, 0x51U, 0x78U, 0x43U, 0x1FU, 0x28U, 0x4BU, 0x7CU, 0x2DU, 0x53U, 0xAFU, 0xFCU,
    0x47U, 0x70U, 0x1BU, 0x59U, 0x6FU, 0x74U, 0x43U, 0xC4U, 0xF3U, 0x47U, 0x18U, 0x53U, 0x1AU, 0xA2U, 0xA1U, 0x71U,
    0xC7U, 0x95U, 0x0EU, 0x31U, 0x55U, 0x21U, 0xD3U, 0xB5U, 0x1EU, 0xE9U, 0x0CU, 0xBAU, 0xECU, 0xB8U, 0x89U, 0x19U,
    0x3EU, 0xB3U, 0xAFU, 0x75U, 0x81U, 0x9DU, 0x53U, 0xB9U, 0x41U, 0x57U, 0xF4U, 0x6DU, 0x39U, 0x26U, 0x4EU, 0x4DU,
    0xABU, 0xF9U, 0x7BU, 0x6DU, 0x5FU, 0x6AU, 0x23U, 0x2EU, 0x91U, 0x88U, 0x3EU, 0xB0U, 0xDFU, 0x73U, 0xCCU, 0x1BU,
    0x75U, 0x8DU, 0x8EU, 0x8CU, 0x95U, 0xFCU, 0xA7U, 0x6CU, 0x83U, 0xEFU, 0x64U, 0x43U, 0x52U, 0xDAU, 0xBAU, 0x5AU,
    0xFAU, 0xE5U, 0xEFU, 0x7AU, 0xDFU, 0x7FU, 0xF7U, 0xB5U, 0x9BU, 0x6AU, 0xFAU, 0x22U, 0x6BU, 0xE7U, 0x3BU, 0x46U,
    0xF6U, 0x41U, 0xEBU, 0x70U, 0xE1U, 0x7CU, 0x8BU, 0x94U, 0xAFU, 0x2AU, 0xC5U, 0xFAU, 0x3CU, 0x9BU, 0xC2U, 0x1BU,
    0xDCU, 0x5AU, 0x0EU, 0xCFU, 0xE6U, 0x3AU, 0xA5U, 0xDFU, 0xEAU, 0x56U, 0x3EU, 0x4EU, 0xD6U, 0xD2U, 0x4BU, 0x66U,
    0x37U, 0x39U, 0x0CU, 0xA2U, 0x9EU, 0x4AU, 0x5BU, 0xABU, 0x64U, 0x27U, 0xFAU, 0xAFU, 0x3EU, 0x27U, 0xA2U, 0xB7U,
    0xFDU, 0x66U, 0xD6U, 0xB5U, 0xD3U, 0xF9U, 0x5EU, 0x70U, 0x83U, 0xBEU, 0x46U, 0x3AU, 0x73U, 0xBDU, 0xEAU, 0x14U,
    0xEFU, 0xC6U, 0x5DU, 0x5EU, 0x32U, 0x9CU, 0xE5U, 0x0BU, 0xCDU, 0xA7U, 0x72U, 0x63U, 0x7BU, 0x72U, 0x36U, 0x3EU,
    0xCBU, 0xC7U, 0xF7U, 0xF3U, 0xFAU, 0x77U, 0x5DU, 0x41U, 0xF8U, 0xD1U, 0x1CU, 0xF8U, 0xD6U, 0x2EU, 0x54U, 0x6BU,
    0x3FU, 0xB9U, 0xA5U, 0xC4U, 0xFAU, 0xBBU, 0xECU, 0x3CU, 0x64U, 0x6FU, 0xB9U, 0xCFU, 0xC3U, 0xB5U, 0x35U, 0xCCU
};

static int IsValidPacketSubtype(uke_u8 t)
{
    return (t == 0x39U || t == 0x4AU || t == 0x5BU || t == 0x6CU);
}

static uke_u8 UkeKbdSumBytes(const uke_u8 *buf, uke_u32 len)
{
    uke_u32 i;
    uke_u32 sum = 0U;
    for (i = 0U; i < len; ++i) {
        sum += (uke_u32)buf[i];
    }
    return (uke_u8)(sum & 0xFFU);
}

static void UkeKbdParseVendorSubPacket(
    const uke_u8 *sub,
    uke_u32 subLen,
    UKE_KBD_VENDOR_INFO *ioVendorInfo
)
{
    const uke_u8 *p;
    uke_u32 i;

    if (ioVendorInfo == 0 || sub == 0 || subLen < 9U) {
        return;
    }

    p = sub + 2U; /* Nanosic_i2c_specified_packets_detect receives sub + 2 */
    if (p[0] == 0x18U && p[1] == 0x80U && p[2] == 0x01U && subLen >= 11U) {
        ioVendorInfo->HasFwVersion = 1U;
        ioVendorInfo->FwVersionHdr =
            ((uke_u32)sub[7]) |
            ((uke_u32)sub[8] << 8U) |
            ((uke_u32)sub[9] << 16U) |
            ((uke_u32)sub[10] << 24U);
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0x01U && subLen >= 10U) {
        ioVendorInfo->HasKbdVersion = 1U;
        ioVendorInfo->KbdVersion = (uke_u16)(((uke_u16)sub[7] << 8U) | (uke_u16)sub[6]);
        ioVendorInfo->TpVersion  = (uke_u16)(((uke_u16)sub[9] << 8U) | (uke_u16)sub[8]);
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0xA2U && subLen >= 10U) {
        uke_u8 val = sub[9];
        ioVendorInfo->HasPogoStatus = 1U;
        ioVendorInfo->PogoRawStatus = val;
        ioVendorInfo->Connected = (val & 0x01U) ? 1U : 0U;
        ioVendorInfo->PogoOk = ((val >> 1U) & 0x01U) ? 1U : 0U;
        ioVendorInfo->ScreenActive = ((val >> 4U) & 0x01U) ? 1U : 0U;
        ioVendorInfo->Power = ((val & 0x60U) != 0U) ? 1U : 0U;
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0xA4U) {
        ioVendorInfo->HasHallStatus = 1U;
        ioVendorInfo->HallNear = (sub[8] != 0U) ? 1U : 0U;
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == UKE_KBD_CAPS_LED_CMD && subLen >= 7U) {
        ioVendorInfo->HasLedAck = 1U;
        ioVendorInfo->LedAckVal = sub[6];
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0x28U) {
        /* Unsolicited keyboard keepalive / status pulse (only triggers auth if unauthenticated) */
        ioVendorInfo->HasAuthRequest = 1U;
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0x24U && subLen >= 7U &&
               sub[5] == 1U && (sub[6] == 0x64U || sub[6] == 0x01U)) {
        /* Explicit MCU MiAuth re-request: 0x64 = REAUTH, 0x01 = INIT (always re-authenticate). */
        ioVendorInfo->HasReauthRequest = 1U;
        ioVendorInfo->ReauthRequestVal = sub[6];
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == 0x64U) {
        /* Unsolicited keyboard status / heartbeat frame */
        ioVendorInfo->HasVendorHeartbeat = 1U;
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == UKE_KBD_AUTH_CMD_STEP5) {
        ioVendorInfo->HasStep5Reply = 1U;
        ioVendorInfo->Step5Status = (subLen >= 7U) ? sub[6] : 0U;
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == UKE_KBD_AUTH_CMD_START &&
               sub[5] == 0x1AU && subLen >= 33U) {
        if (UkeKbdSumBytes(sub, 32U) == sub[32]) {
            ioVendorInfo->AuthStartRsp.Valid = 1U;
            for (i = 0U; i < UKE_KBD_AUTH_UID_LEN; ++i) {
                ioVendorInfo->AuthStartRsp.Uid[i] = sub[8U + i];
            }
            for (i = 0U; i < UKE_KBD_AUTH_KEYMETA_LEN; ++i) {
                ioVendorInfo->AuthStartRsp.KeyMeta1[i] = sub[24U + i];
                ioVendorInfo->AuthStartRsp.KeyMeta2[i] = sub[28U + i];
            }
        }
    } else if (p[0] == 0x38U && p[1] == 0x80U && p[2] == UKE_KBD_AUTH_CMD_STEP3) {
        if (sub[5] == 0x20U && subLen >= 39U && UkeKbdSumBytes(sub, 38U) == sub[38]) {
            ioVendorInfo->AuthStep3Rsp.Valid = 1U;
            ioVendorInfo->AuthStep3Rsp.HasKbdChallenge = 1U;
            for (i = 0U; i < UKE_KBD_AUTH_TOKEN_LEN; ++i) {
                ioVendorInfo->AuthStep3Rsp.KbdToken[i] = sub[6U + i];
            }
            for (i = 0U; i < UKE_KBD_AUTH_CHAL_LEN; ++i) {
                ioVendorInfo->AuthStep3Rsp.KbdChallenge[i] = sub[22U + i];
            }
        } else if (sub[5] == 0x10U && subLen >= 23U && UkeKbdSumBytes(sub, 22U) == sub[22]) {
            ioVendorInfo->AuthStep3Rsp.Valid = 1U;
            ioVendorInfo->AuthStep3Rsp.HasKbdChallenge = 0U;
            for (i = 0U; i < UKE_KBD_AUTH_TOKEN_LEN; ++i) {
                ioVendorInfo->AuthStep3Rsp.KbdToken[i] = sub[6U + i];
            }
        }
    }
}

int UkeKbdValidateFrameHeader(const uke_u8 *rawBuf, uke_u32 rawLen)
{
    if (rawBuf == 0 || rawLen <= UKE_KBD_I2C_FRAME_HDR_LEN) {
        return 0;
    }
    if ((rawBuf[0] & 0x7FU) != 0x57U || !IsValidPacketSubtype(rawBuf[2])) {
        return 0;
    }
    return 1;
}

/*
 * Nanosic 803 ROM bootloader replies use the 0x5C I2C command prefix and are not
 * valid 0x57 HID frames. A read starting with 0x5C therefore looks like the MCU
 * fell back to its bootloader (or rebooted into it), not like a merely corrupt
 * HID frame. Callers must still confirm it with UkeKbdNoteBootloaderFrame before
 * acting on it: a single 0x5C can be a bit-flipped 0x57 frame.
 */
int UkeKbdIsBootloaderFrame(const uke_u8 *rawBuf, uke_u32 rawLen)
{
    if (rawBuf == 0 || rawLen <= UKE_KBD_I2C_FRAME_HDR_LEN) {
        return 0;
    }
    if (rawBuf[0] != UKE_KBD_BOOT_I2C_PREFIX) {
        return 0;
    }
    return UkeKbdValidateFrameHeader(rawBuf, rawLen) ? 0 : 1;
}

int UkeKbdNoteBootloaderFrame(uke_u64 *ioLastTick, uke_u32 *ioStreak, uke_u64 nowTick)
{
    uke_u64 last;
    uke_u32 streak;

    if (ioLastTick == 0 || ioStreak == 0) {
        return 0;
    }

    last = *ioLastTick;
    if (last != 0ULL && nowTick >= last &&
        (nowTick - last) <= UKE_KBD_BOOTLOADER_CONFIRM_WINDOW_100NS) {
        streak = (*ioStreak < 0xFFFFFFFFU) ? (*ioStreak + 1U) : *ioStreak;
    } else {
        streak = 1U;
    }

    *ioLastTick = nowTick;
    *ioStreak = streak;
    return (streak >= 2U) ? 1 : 0;
}

void UkeKbdClearBootloaderFrameStreak(uke_u32 *ioStreak, uke_u64 *ioLastTick)
{
    if (ioStreak != 0) {
        *ioStreak = 0U;
    }
    if (ioLastTick != 0) {
        *ioLastTick = 0ULL;
    }
}

void UkeKbdHealthInit(UKE_KBD_HEALTH_STATE *State, uke_u32 VhfReportCount)
{
    if (State == 0) {
        return;
    }
    State->LastInputTick = 0ULL;
    State->LastProbeTick = 0ULL;
    State->LastReactivateTick = 0ULL;
    State->LastVhfReportCount = VhfReportCount;
    State->InputStallTicks = 0U;
    State->ProbeFailStreak = 0U;
    State->ProbeNoInputCount = 0U;
    State->ProbeOutstanding = 0U;
}

/*
 * Input-only health state machine. Every 1 Hz sample feeds exactly one of:
 *   1. new VHF report      -> record LastInputTick, clear stall/probe state
 *   2. no input for >30 s  -> disarm (idle or dead-before-input keyboard)
 *   3. armed, no input     -> probe after 3 s; recover after three sent
 *                             probes with a missing A2 or a held input
 * A2 detects responsive transport during idle. Only VHF reports are input progress.
 */
uke_u32 UkeKbdHealthTick(
    UKE_KBD_HEALTH_STATE *State,
    uke_u32 VhfReportCount,
    uke_u64 LastInputTick,
    uke_u64 ProbeSentTick,
    uke_u8 ProbeStatusSeen,
    uke_u8 InputHeld,
    uke_u64 NowTick
)
{
    uke_u32 actions = UKE_KBD_HEALTH_ACTION_NONE;

    if (State == 0) {
        return actions;
    }

    /* 1. A new submitted VHF report is the only progress signal. */
    if (VhfReportCount != State->LastVhfReportCount) {
        State->LastVhfReportCount = VhfReportCount;
        State->LastInputTick = (LastInputTick != 0ULL && LastInputTick <= NowTick)
            ? LastInputTick
            : NowTick;
        State->InputStallTicks = 0U;
        State->ProbeFailStreak = 0U;
        State->ProbeOutstanding = 0U;
        return actions;
    }

    /* 2. Arm only after recent input: >30 s quiet disarms an idle keyboard. */
    if (State->LastInputTick == 0ULL || NowTick < State->LastInputTick ||
        (NowTick - State->LastInputTick) > UKE_KBD_HEALTH_INPUT_ARM_WINDOW_100NS) {
        State->InputStallTicks = 0U;
        State->ProbeFailStreak = 0U;
        State->ProbeOutstanding = 0U;
        State->LastProbeTick = 0ULL;
        return actions;
    }

    if (State->InputStallTicks < 0xFFFFFFFFU) {
        State->InputStallTicks++;
    }

    /* 3. Account separately for input silence and unresponsive transport. */
    if (State->ProbeOutstanding != 0U) {
        if (ProbeSentTick == 0ULL) {
            /*
             * The probe never reached the wire (ReadLock timeout or a failed
             * write). A probe that was not sent is not a failed probe: expire
             * it quietly once the window measured from the arm time elapses.
             */
            if (State->LastProbeTick != 0ULL && NowTick >= State->LastProbeTick &&
                (NowTick - State->LastProbeTick) < UKE_KBD_HEALTH_PROBE_REPLY_WINDOW_100NS) {
                return actions;
            }
            State->ProbeOutstanding = 0U;
        } else if (NowTick < ProbeSentTick ||
                   (NowTick - ProbeSentTick) < UKE_KBD_HEALTH_PROBE_REPLY_WINDOW_100NS) {
            /* Sent: wait out the 5 s input window. */
            return actions;
        } else {
            State->ProbeOutstanding = 0U;
            if (State->ProbeNoInputCount < 0xFFFFFFFFU) {
                State->ProbeNoInputCount++;
            }
            actions |= UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT;
            if (ProbeStatusSeen != 0U && InputHeld == 0U) {
                State->ProbeFailStreak = 0U;
            } else if (State->ProbeFailStreak < 0xFFFFFFFFU) {
                State->ProbeFailStreak++;
            }

            if (State->ProbeFailStreak >= UKE_KBD_HEALTH_PROBE_FAIL_LIMIT) {
                /* Healthy idle replies suppress recovery. A missing input release
                 * can leave the entire input path stuck even when A2 still works. */
                State->ProbeFailStreak = 0U;
                State->InputStallTicks = 0U;
                if (State->LastReactivateTick == 0ULL || NowTick < State->LastReactivateTick ||
                    (NowTick - State->LastReactivateTick) >= UKE_KBD_REACTIVATE_MIN_INTERVAL_100NS) {
                    State->LastReactivateTick = NowTick;
                    actions |= UKE_KBD_HEALTH_ACTION_REACTIVATE;
                    if (InputHeld != 0U) {
                        actions |= UKE_KBD_HEALTH_ACTION_POWER_CYCLE;
                    }
                }
                return actions;
            }
        }
    }

    /* 4. Probe after three consecutive seconds without input, max one per 5 s. */
    if (State->InputStallTicks < UKE_KBD_HEALTH_STALL_SECONDS) {
        return actions;
    }
    if (State->LastProbeTick != 0ULL && NowTick >= State->LastProbeTick &&
        (NowTick - State->LastProbeTick) < UKE_KBD_HEALTH_PROBE_MIN_INTERVAL_100NS) {
        return actions;
    }

    State->LastProbeTick = NowTick;
    State->ProbeOutstanding = 1U;
    actions |= UKE_KBD_HEALTH_ACTION_SEND_PROBE;
    return actions;
}


int UkeKbdParseI2cFrameNext(
    const uke_u8 *rawBuf,
    uke_u32 rawLen,
    uke_u32 *ioOffset,
    UKE_KBD_PARSED_REPORT *outReport,
    UKE_KBD_VENDOR_INFO *ioVendorInfo
)
{
    if (!UkeKbdValidateFrameHeader(rawBuf, rawLen) || ioOffset == 0 || outReport == 0) {
        return 0;
    }
    if (*ioOffset < UKE_KBD_I2C_FRAME_HDR_LEN) {
        return 0;
    }

    while (*ioOffset < rawLen) {
        const uke_u8 *sub = rawBuf + *ioOffset;
        uke_u32 subLen = rawLen - *ioOffset;
        uke_u32 copyLen = 0U;
        uke_u32 wireLen = 0U;
        uke_u32 i;

        switch (sub[0]) {
        case UKE_KBD_REPORT_ID_KBD:
            copyLen = UKE_KBD_REPORT_LEN_KBD;
            wireLen = UKE_KBD_WIRE_LEN_KBD;
            break;
        case UKE_KBD_REPORT_ID_MOUSE:
            copyLen = UKE_KBD_REPORT_LEN_MOUSE;
            wireLen = UKE_KBD_WIRE_LEN_MOUSE;
            break;
        case UKE_KBD_REPORT_ID_TP:
            copyLen = UKE_KBD_REPORT_LEN_TP;
            wireLen = UKE_KBD_WIRE_LEN_TP;
            break;
        case UKE_KBD_REPORT_ID_CONS:
            copyLen = UKE_KBD_REPORT_LEN_CONS;
            wireLen = (subLen >= UKE_KBD_WIRE_LEN_CONS) ? UKE_KBD_WIRE_LEN_CONS : UKE_KBD_REPORT_LEN_CONS;
            break;
        case UKE_KBD_PKT_VENDOR_16:
            wireLen = UKE_KBD_WIRE_LEN_V16;
            break;
        case UKE_KBD_PKT_VENDOR_32:
            wireLen = UKE_KBD_WIRE_LEN_V32;
            break;
        case UKE_KBD_PKT_VENDOR_64_1:
        case UKE_KBD_PKT_VENDOR_64_2:
            UkeKbdParseVendorSubPacket(sub, subLen, ioVendorInfo);
            *ioOffset = rawLen;
            return 0;
        default:
            *ioOffset = rawLen;
            return 0;
        }

        if (copyLen > 0U) {
            if (subLen < copyLen || copyLen > sizeof(outReport->Data)) {
                *ioOffset = rawLen;
                return 0;
            }
            outReport->ReportId = sub[0];
            outReport->ReportLength = copyLen;
            for (i = 0U; i < copyLen; ++i) {
                outReport->Data[i] = sub[i];
            }
            *ioOffset += wireLen;
            return 1;
        }

        if (subLen < wireLen) {
            *ioOffset = rawLen;
            return 0;
        }
        UkeKbdParseVendorSubPacket(sub, subLen, ioVendorInfo);
        *ioOffset += wireLen;
    }

    return 0;
}

void UkeKbdBuildVersionQueryCmd(uke_u8 *outBuf, uke_u32 outBufCap)
{
    uke_u32 i;

    if (outBuf == 0 || outBufCap < UKE_KBD_I2C_CMD_WRITE_LEN) {
        return;
    }
    for (i = 0U; i < outBufCap; ++i) {
        outBuf[i] = 0U;
    }
    /* Nanosic_803_firmware_version_read (66B) prefixed by 0x4C per Nanosic_i2c_write. */
    outBuf[0] = UKE_KBD_I2C_READ_CMD_BYTE;
    outBuf[1] = 0x32U;
    outBuf[2] = 0x00U;
    outBuf[3] = 0x4FU;
    outBuf[4] = 0x30U;
    outBuf[5] = 0x80U;
    outBuf[6] = 0x18U;
    outBuf[7] = 0x01U;
    outBuf[8] = 0x00U;
    outBuf[9] = 0x18U;
}

int UkeKbdBuildHostCmd1(
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u8 dst,
    uke_u8 target,
    uke_u8 cmd,
    uke_u8 val
)
{
    uke_u32 i;
    uke_u32 sum = 0U;

    if (outBuf == 0 || outBufCap < UKE_KBD_I2C_CMD_WRITE_LEN) {
        return 0;
    }
    for (i = 0U; i < outBufCap; ++i) {
        outBuf[i] = 0U;
    }

    /* 66B Nanosic host command prefixed by 0x4C; checksum = sum(bytes[3..9]) & 0xFF. */
    outBuf[0] = UKE_KBD_I2C_READ_CMD_BYTE;
    outBuf[1] = 0x32U;
    outBuf[2] = 0x00U;
    outBuf[3] = 0x4EU;
    outBuf[4] = dst;
    outBuf[5] = 0x80U;
    outBuf[6] = target;
    outBuf[7] = cmd;
    outBuf[8] = 0x01U;
    outBuf[9] = val;
    for (i = 3U; i <= 9U; ++i) {
        sum += (uke_u32)outBuf[i];
    }
    outBuf[10] = (uke_u8)(sum & 0xFFU);
    return 1;
}

static int UkeKbdBuildAuthCmdFrame(
    uke_u8 authCmd,
    const uke_u8 *payload,
    uke_u32 payloadLen,
    uke_u8 *outBuf,
    uke_u32 outBufCap
)
{
    uke_u32 i;

    if (outBuf == 0 || outBufCap < UKE_KBD_I2C_CMD_WRITE_LEN || payload == 0 ||
        payloadLen == 0U || (9U + payloadLen + 1U) > UKE_KBD_I2C_CMD_WRITE_LEN) {
        return 0;
    }
    for (i = 0U; i < outBufCap; ++i) {
        outBuf[i] = 0U;
    }
    outBuf[0] = UKE_KBD_I2C_READ_CMD_BYTE;
    outBuf[1] = 0x32U;
    outBuf[2] = 0x00U;
    outBuf[3] = 0x4FU;
    outBuf[4] = 0x31U;
    outBuf[5] = 0x80U;
    outBuf[6] = 0x38U;
    outBuf[7] = authCmd;
    outBuf[8] = (uke_u8)payloadLen;
    for (i = 0U; i < payloadLen; ++i) {
        outBuf[9U + i] = payload[i];
    }
    outBuf[9U + payloadLen] = UkeKbdSumBytes(outBuf + 3U, 6U + payloadLen);
    return 1;
}

int UkeKbdBuildAuthStartCmd(uke_u8 *outBuf, uke_u32 outBufCap)
{
    static const uke_u8 kMagic[6] = { 0x4DU, 0x49U, 0x41U, 0x55U, 0x54U, 0x48U }; /* "MIAUTH" */
    return UkeKbdBuildAuthCmdFrame(UKE_KBD_AUTH_CMD_START, kMagic, 6U, outBuf, outBufCap);
}

int UkeKbdBuildAuthStep3Cmd(
    const uke_u8 keyMeta[UKE_KBD_AUTH_KEYMETA_LEN],
    const uke_u8 hostChallenge[UKE_KBD_AUTH_CHAL_LEN],
    uke_u8 *outBuf,
    uke_u32 outBufCap
)
{
    uke_u8 payload[20];
    uke_u32 i;

    if (keyMeta == 0 || hostChallenge == 0) {
        return 0;
    }
    for (i = 0U; i < 4U; ++i) {
        payload[i] = keyMeta[i];
    }
    for (i = 0U; i < 16U; ++i) {
        payload[4U + i] = hostChallenge[i];
    }
    return UkeKbdBuildAuthCmdFrame(UKE_KBD_AUTH_CMD_STEP3, payload, 20U, outBuf, outBufCap);
}

int UkeKbdBuildAuthStep5Cmd(
    const uke_u8 hostToken[UKE_KBD_AUTH_TOKEN_LEN],
    uke_u8 *outBuf,
    uke_u32 outBufCap
)
{
    if (hostToken == 0) {
        return 0;
    }
    return UkeKbdBuildAuthCmdFrame(UKE_KBD_AUTH_CMD_STEP5, hostToken, 16U, outBuf, outBufCap);
}

int UkeKbdParseI2cPacket(
    const uke_u8 *rawBuf,
    uke_u32 rawLen,
    UKE_KBD_PARSED_REPORT *outReport
)
{
    uke_u32 offset = UKE_KBD_I2C_FRAME_HDR_LEN;
    return UkeKbdParseI2cFrameNext(rawBuf, rawLen, &offset, outReport, 0);
}

int UkeKbdBuildFeatureReport(
    uke_u8 reportId,
    uke_u8 tpInputMode,
    uke_u8 tpSelectiveFlags,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
)
{
    uke_u32 i;

    if (outBuf == 0 || outBytesWritten == 0) {
        return 0;
    }

    if (reportId == UKE_KBD_REPORT_ID_TP_CAPS) {
        if (outBufCap < UKE_KBD_TP_CAPS_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP_CAPS;
        outBuf[1] = 0x03U; /* low nibble: MaxContactCount=3, high nibble: ButtonType=0 (Clickpad) */
        *outBytesWritten = UKE_KBD_TP_CAPS_FEAT_LEN;
        return 1;
    }

    if (reportId == UKE_KBD_REPORT_ID_TP_HQA) {
        if (outBufCap < UKE_KBD_TP_HQA_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP_HQA;
        for (i = 0U; i < 256U; ++i) {
            outBuf[1U + i] = g_MsDefaultPtpHqaBlob[i];
        }
        *outBytesWritten = UKE_KBD_TP_HQA_FEAT_LEN;
        return 1;
    }

    if (reportId == UKE_KBD_REPORT_ID_TP) {
        if (outBufCap < UKE_KBD_TP_FEATURE_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP;
        outBuf[1] = 3U; /* legacy fallback */
        for (i = 0U; i < 256U; ++i) {
            outBuf[2U + i] = g_MsDefaultPtpHqaBlob[i];
        }
        *outBytesWritten = UKE_KBD_TP_FEATURE_LEN;
        return 1;
    }

    if (reportId == UKE_KBD_REPORT_ID_TP_MODE) {
        if (outBufCap < UKE_KBD_TP_MODE_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP_MODE;
        outBuf[1] = tpInputMode;
        *outBytesWritten = UKE_KBD_TP_MODE_FEAT_LEN;
        return 1;
    }

    if (reportId == UKE_KBD_REPORT_ID_TP_SEL) {
        if (outBufCap < UKE_KBD_TP_MODE_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP_SEL;
        outBuf[1] = (uke_u8)(tpSelectiveFlags & 0x03U);
        *outBytesWritten = UKE_KBD_TP_MODE_FEAT_LEN;
        return 1;
    }

    return 0;
}

int UkeKbdBuildPtpReport(
    const uke_u8 *rawTp21,
    uke_u16 scanTime100us,
    uke_u8 *outBuf,
    uke_u32 outBufCap
)
{
    uke_u32 k;
    uke_u8 activeCnt = 0U;
    uke_u8 reportedCnt;

    if (rawTp21 == 0 || outBuf == 0 || outBufCap < UKE_KBD_REPORT_LEN_TP_PTP) {
        return 0;
    }

    outBuf[0] = UKE_KBD_REPORT_ID_TP;
    /* Clickpad has a single physical button (Button 1) in bit 0. */
    outBuf[1] = ((rawTp21[1] & 0x03U) != 0U) ? 0x01U : 0x00U;

    for (k = 0U; k < 3U; ++k) {
        const uke_u8 *inF = rawTp21 + 2U + (k * 6U);
        uke_u8 *outF = outBuf + 2U + (k * 6U);
        uke_u8 tip = ((inF[0] & 0x01U) != 0U) ? 1U : 0U;
        uke_u8 conf = (((inF[0] & 0x04U) != 0U) || tip != 0U) ? 1U : 0U;
        uke_u16 x = (uke_u16)(((uke_u16)inF[3] << 8U) | (uke_u16)inF[2]);
        uke_u16 y = (uke_u16)(((uke_u16)inF[5] << 8U) | (uke_u16)inF[4]);
        if (x > 3199U) {
            x = 3199U;
        }
        if (y > 2135U) {
            y = 2135U;
        }
        /* Descriptor bit 0 = Confidence (0x47), bit 1 = Tip Switch (0x42) */
        outF[0] = (uke_u8)((tip << 1U) | conf);
        outF[1] = (uke_u8)(inF[1] & 0x0FU);
        outF[2] = (uke_u8)(x & 0xFFU);
        outF[3] = (uke_u8)((x >> 8U) & 0xFFU);
        outF[4] = (uke_u8)(y & 0xFFU);
        outF[5] = (uke_u8)((y >> 8U) & 0xFFU);
        if (tip != 0U) {
            activeCnt++;
        }
    }

    reportedCnt = rawTp21[20];
    if (reportedCnt > 3U) {
        reportedCnt = 3U;
    }
    if (reportedCnt < activeCnt) {
        reportedCnt = activeCnt;
    }
    outBuf[20] = reportedCnt;
    outBuf[21] = (uke_u8)(scanTime100us & 0xFFU);
    outBuf[22] = (uke_u8)((scanTime100us >> 8U) & 0xFFU);
    return 1;
}

/* Build a release only for controls previously reported as down. */
int UkeKbdBuildInputRelease(
    const uke_u8 *lastReport,
    uke_u32 reportLen,
    uke_u16 scanTime100us,
    uke_u8 *outBuf,
    uke_u32 outBufCap
)
{
    uke_u32 i;
    uke_u8 active = 0U;

    if (lastReport == 0 || outBuf == 0 || reportLen == 0U || outBufCap < reportLen) {
        return 0;
    }
    switch (lastReport[0]) {
    case UKE_KBD_REPORT_ID_KBD:
        if (reportLen != UKE_KBD_REPORT_LEN_KBD) {
            return 0;
        }
        active = lastReport[1];
        for (i = 3U; i < UKE_KBD_REPORT_LEN_KBD; ++i) {
            active |= lastReport[i];
        }
        break;
    case UKE_KBD_REPORT_ID_CONS:
        if (reportLen != UKE_KBD_REPORT_LEN_CONS) {
            return 0;
        }
        active = (uke_u8)(lastReport[1] | lastReport[2]);
        break;
    case UKE_KBD_REPORT_ID_MOUSE:
        if (reportLen != UKE_KBD_REPORT_LEN_MOUSE) {
            return 0;
        }
        active = lastReport[1];
        break;
    case UKE_KBD_REPORT_ID_TP:
        if (reportLen != UKE_KBD_REPORT_LEN_TP_PTP) {
            return 0;
        }
        for (i = 0U; i < reportLen; ++i) {
            outBuf[i] = 0U;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_TP;
        for (i = 2U; i < 20U; i += 6U) {
            if ((lastReport[i] & 0x02U) != 0U) {
                uke_u32 j;
                uke_u32 dst = 2U + (outBuf[20] * 6U);
                outBuf[dst] = (uke_u8)(lastReport[i] & 0x01U);
                for (j = 1U; j < 6U; ++j) {
                    outBuf[dst + j] = lastReport[i + j];
                }
                ++outBuf[20];
            }
        }
        outBuf[21] = (uke_u8)(scanTime100us & 0xFFU);
        outBuf[22] = (uke_u8)(scanTime100us >> 8U);
        return outBuf[20] != 0U || (lastReport[1] & 0x01U) != 0U;
    default:
        return 0;
    }

    if (active == 0U) {
        return 0;
    }
    outBuf[0] = lastReport[0];
    for (i = 1U; i < reportLen; ++i) {
        outBuf[i] = 0U;
    }
    return 1;
}

static int UkeKbdAbsInt(int v)
{
    return (v < 0) ? -v : v;
}

int UkeKbdSynthMouseFromTp(
    UKE_KBD_TP_MOUSE_STATE *state,
    const uke_u8 *rawTp21,
    uke_u32 nowMs,
    uke_u8 *outMouse8,
    uke_u8 *outTapClickMask
)
{
    uke_u8 fCid[3];
    uke_u16 fX[3];
    uke_u16 fY[3];
    uke_u8 nActive = 0U;
    uke_u8 k;
    uke_u8 physBtn;
    int dx = 0;
    int dy = 0;
    int wheel = 0;
    int emit;

    if (outTapClickMask != 0) {
        *outTapClickMask = 0U;
    }
    if (state == 0 || rawTp21 == 0 || outMouse8 == 0) {
        return 0;
    }

    for (k = 0U; k < 3U; ++k) {
        const uke_u8 *f = rawTp21 + 2U + (k * 6U);
        if ((f[0] & 0x01U) != 0U) {
            fCid[nActive] = f[1];
            fX[nActive] = (uke_u16)(((uke_u16)f[3] << 8U) | (uke_u16)f[2]);
            fY[nActive] = (uke_u16)(((uke_u16)f[5] << 8U) | (uke_u16)f[4]);
            nActive++;
        }
    }

    physBtn = (uke_u8)(rawTp21[1] & 0x03U);
    if (physBtn == 0x01U && nActive >= 2U) {
        physBtn = 0x02U; /* Two-finger physical clickpad press -> Right Click */
    }

    if (nActive == 1U) {
        if (state->Active && state->PrevContactCount == 1U && state->TrackedId == fCid[0]) {
            int rawDx = (int)fX[0] - (int)state->PrevX;
            int rawDy = (int)fY[0] - (int)state->PrevY;
            if (UkeKbdAbsInt(rawDx) <= 500 && UkeKbdAbsInt(rawDy) <= 500) {
                /*
                 * Pure linear 1:1 isotropic scaling (no velocity jump):
                 * Pad 7 touchpad physical resolution is X=34 cnt/mm, Y=51 cnt/mm (3:2 ratio).
                 */
                int accX = state->RemX + (rawDx * 3);
                dx = accX / 2;
                state->RemX = accX - (dx * 2);
                dy = rawDy;
                state->RemY = 0;
                state->TapTotalDist += (uke_u32)(UkeKbdAbsInt(rawDx) + UkeKbdAbsInt(rawDy));
            }
        } else {
            state->RemX = 0;
            state->RemY = 0;
            if (!state->Active) {
                state->TapStartMs = nowMs;
                state->TapTotalDist = 0U;
                state->TapMaxFingers = 1U;
                state->TapEligible = (physBtn == 0U) ? 1U : 0U;
            }
        }
        state->Active = 1U;
        state->TrackedId = fCid[0];
        state->PrevX = fX[0];
        state->PrevY = fY[0];
    } else if (nActive >= 2U) {
        uke_u16 avgY = (uke_u16)(((uke_u32)fY[0] + (uke_u32)fY[1]) / 2U);
        if (state->Active && state->PrevContactCount >= 2U) {
            int rawDy = (int)avgY - (int)state->PrevY2;
            if (UkeKbdAbsInt(rawDy) <= 400) {
                int accS = state->RemScroll - rawDy;
                wheel = accS / 55;
                state->RemScroll = accS - (wheel * 55);
                state->TapTotalDist += (uke_u32)UkeKbdAbsInt(rawDy);
            }
        } else {
            state->RemScroll = 0;
            if (!state->Active) {
                state->TapStartMs = nowMs;
                state->TapTotalDist = 0U;
                state->TapMaxFingers = 2U;
                state->TapEligible = (physBtn == 0U) ? 1U : 0U;
            } else if (state->TapEligible && (nowMs - state->TapStartMs) <= 100U) {
                state->TapMaxFingers = 2U;
            }
        }
        state->Active = 1U;
        state->PrevY2 = avgY;
    } else {
        if (state->Active && state->TapEligible && physBtn == 0U &&
            (nowMs - state->TapStartMs) <= 220U && state->TapTotalDist <= 50U) {
            if (outTapClickMask != 0) {
                *outTapClickMask = (state->TapMaxFingers >= 2U) ? 0x02U : 0x01U;
            }
        }
        state->Active = 0U;
        state->TapEligible = 0U;
        state->RemX = 0;
        state->RemY = 0;
        state->RemScroll = 0;
    }

    if (physBtn != 0U) {
        state->TapEligible = 0U;
    }

    emit = (dx != 0 || dy != 0 || wheel != 0 || physBtn != state->PrevButtons) ? 1 : 0;
    state->PrevContactCount = nActive;
    state->PrevButtons = physBtn;

    if (emit) {
        uke_u16 udx = (uke_u16)(dx & 0xFFFF);
        uke_u16 udy = (uke_u16)(dy & 0xFFFF);
        uke_u16 uwh = (uke_u16)(wheel & 0xFFFF);
        outMouse8[0] = UKE_KBD_REPORT_ID_MOUSE;
        outMouse8[1] = physBtn;
        outMouse8[2] = (uke_u8)(udx & 0xFFU);
        outMouse8[3] = (uke_u8)((udx >> 8U) & 0xFFU);
        outMouse8[4] = (uke_u8)(udy & 0xFFU);
        outMouse8[5] = (uke_u8)((udy >> 8U) & 0xFFU);
        outMouse8[6] = (uke_u8)(uwh & 0xFFU);
        outMouse8[7] = (uke_u8)((uwh >> 8U) & 0xFFU);
    }
    return emit;
}

uke_u8 UkeKbdStepBacklightLevel(uke_u8 curLevel, int dir)
{
    static const uke_u8 kLevels[4] = { 0x00U, 0x1EU, 0x3CU, 0x64U };
    uke_u32 idx = 3U;
    uke_u32 i;

    for (i = 0U; i < 4U; ++i) {
        if (curLevel <= kLevels[i]) {
            idx = i;
            break;
        }
    }
    if (dir > 0) {
        idx = (idx < 3U) ? (idx + 1U) : 3U;
    } else if (dir < 0) {
        idx = (idx > 0U) ? (idx - 1U) : 0U;
    } else {
        idx = (idx + 1U) & 3U;
    }
    return kLevels[idx];
}

int UkeKbdFilterKeyReport(
    UKE_KBD_FN_STATE *state,
    uke_u8 *kbdRep9,
    uke_u8 *outCycleBacklight,
    uke_u8 *outCapsReleased
)
{
    uke_u8 fnPresent = 0U;
    uke_u8 spaceAction = 0U;
    uke_u8 capsNow = 0U;
    uke_u8 outKeys[6];
    uke_u32 outCount = 0U;
    uke_u32 i;
    int translated = 0;

    if (outCycleBacklight != 0) {
        *outCycleBacklight = 0U;
    }
    if (outCapsReleased != 0) {
        *outCapsReleased = 0U;
    }
    if (state == 0 || kbdRep9 == 0) {
        return 0;
    }

    for (i = 0U; i < 6U; ++i) {
        uke_u8 k = kbdRep9[3U + i];
        if (k == UKE_KBD_HID_KEY_FN) {
            fnPresent = 1U;
        } else if (k == UKE_KBD_HID_KEY_CAPSLOCK) {
            capsNow = 1U;
        }
        outKeys[i] = 0U;
    }

    state->FnDown = fnPresent;
    if (state->CapsKeyDown && !capsNow) {
        if (outCapsReleased != 0) {
            *outCapsReleased = 1U;
        }
    }
    state->CapsKeyDown = capsNow;

    for (i = 0U; i < 6U; ++i) {
        uke_u8 k = kbdRep9[3U + i];
        if (k == 0U || k == UKE_KBD_HID_KEY_FN) {
            continue;
        }
        if (fnPresent) {
            if (k == UKE_KBD_HID_KEY_SPACE) {
                spaceAction = 1U;
                translated = 1;
                continue;
            } else if (k == UKE_KBD_HID_KEY_BACKSPACE) {
                k = UKE_KBD_HID_KEY_DELETE;
                translated = 1;
            } else if (k == UKE_KBD_HID_KEY_LEFT) {
                k = UKE_KBD_HID_KEY_HOME;
                translated = 1;
            } else if (k == UKE_KBD_HID_KEY_RIGHT) {
                k = UKE_KBD_HID_KEY_END;
                translated = 1;
            } else if (k == UKE_KBD_HID_KEY_UP) {
                k = UKE_KBD_HID_KEY_PAGEUP;
                translated = 1;
            } else if (k == UKE_KBD_HID_KEY_DOWN) {
                k = UKE_KBD_HID_KEY_PAGEDOWN;
                translated = 1;
            }
        }
        if (outCount < 6U) {
            outKeys[outCount++] = k;
        }
    }

    for (i = 0U; i < 6U; ++i) {
        kbdRep9[3U + i] = outKeys[i];
    }

    if (spaceAction && !state->PrevSpaceAction) {
        if (outCycleBacklight != 0) {
            *outCycleBacklight = 1U;
        }
    }
    state->PrevSpaceAction = spaceAction;
    return translated;
}

int UkeKbdParseLedOutputReport(
    uke_u8 reportId,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 *outCapsOn
)
{
    uke_u8 ledMask;

    if (buf == 0 || len == 0U || outCapsOn == 0) {
        return 0;
    }
    if (reportId != 0U && reportId != UKE_KBD_REPORT_ID_KBD) {
        return 0;
    }
    if (len >= 2U && buf[0] == UKE_KBD_REPORT_ID_KBD) {
        ledMask = buf[1];
    } else if (len == 1U) {
        ledMask = buf[0];
    } else {
        return 0;
    }

    *outCapsOn = ((ledMask & 0x02U) != 0U) ? 1U : 0U;
    return 1;
}

static uke_u32 ReadLe32(const uke_u8 *p)
{
    return ((uke_u32)p[0]) |
           ((uke_u32)p[1] << 8U) |
           ((uke_u32)p[2] << 16U) |
           ((uke_u32)p[3] << 24U);
}

static void WriteLe32(uke_u8 *p, uke_u32 v)
{
    p[0] = (uke_u8)(v & 0xFFU);
    p[1] = (uke_u8)((v >> 8U) & 0xFFU);
    p[2] = (uke_u8)((v >> 16U) & 0xFFU);
    p[3] = (uke_u8)((v >> 24U) & 0xFFU);
}

static void WriteBe32(uke_u8 *p, uke_u32 v)
{
    p[0] = (uke_u8)((v >> 24U) & 0xFFU);
    p[1] = (uke_u8)((v >> 16U) & 0xFFU);
    p[2] = (uke_u8)((v >> 8U) & 0xFFU);
    p[3] = (uke_u8)(v & 0xFFU);
}

uke_u32 UkeKbdComputeBootChecksum32(const uke_u8 *buf, uke_u32 len)
{
    uke_u32 sum = 0U;
    uke_u32 words = len >> 2U;
    uke_u32 i;

    if (buf == 0 || len < 4U) {
        return 0U;
    }
    for (i = 0U; i < words; ++i) {
        sum += ReadLe32(buf + (i * 4U));
    }
    return sum;
}

int UkeKbdValidateFwImage(
    const uke_u8 *fileBuf,
    uke_u32 fileLen,
    const uke_u8 **outSlice,
    uke_u32 *outBinLen
)
{
    const uke_u8 *slice;
    uke_u32 remain;
    uke_u32 binLen;

    if (fileBuf == 0 || outSlice == 0 || outBinLen == 0) {
        return 0;
    }
    if (fileLen <= (UKE_KBD_FW_SLICE_OFFSET + UKE_KBD_FW_HDR_LEN)) {
        return 0;
    }
    slice = fileBuf + UKE_KBD_FW_SLICE_OFFSET;
    remain = fileLen - UKE_KBD_FW_SLICE_OFFSET - UKE_KBD_FW_HDR_LEN;
    binLen = ReadLe32(slice + 48U);
    if (binLen < 4U || binLen > remain) {
        return 0;
    }

    *outSlice = slice;
    *outBinLen = binLen;
    return 1;
}

int UkeKbdBuildBootHeaderPkt(
    const uke_u8 *imgSlice,
    uke_u32 binLen,
    uke_u8 *outI2cBuf,
    uke_u32 outBufCap
)
{
    uke_u8 *hdr;
    uke_u32 csum32;
    uke_u32 i;
    uke_u8 sum8 = 0U;

    if (imgSlice == 0 || outI2cBuf == 0 || outBufCap < UKE_KBD_BOOT_HDR_I2C_LEN || binLen < 4U) {
        return 0;
    }
    for (i = 0U; i < UKE_KBD_BOOT_HDR_I2C_LEN; ++i) {
        outI2cBuf[i] = 0U;
    }

    outI2cBuf[0] = UKE_KBD_BOOT_I2C_PREFIX;
    hdr = outI2cBuf + 1U;
    hdr[0] = UKE_KBD_BOOT_CMD_HEADER;

    for (i = 0U; i < 7U; ++i) {
        hdr[1U + i] = imgSlice[i];
    }
    hdr[8]  = 0x40U;
    hdr[9]  = 0x81U;
    WriteLe32(hdr + 10U, 0x00002345U);
    WriteLe32(hdr + 14U, 0x00000040U);
    WriteLe32(hdr + 18U, binLen);
    for (i = 0U; i < 10U; ++i) {
        hdr[22U + i] = imgSlice[21U + i];
    }

    csum32 = UkeKbdComputeBootChecksum32(imgSlice + UKE_KBD_FW_HDR_LEN, binLen);
    WriteLe32(hdr + 53U, csum32);

    for (i = 1U; i < 64U; ++i) {
        sum8 = (uke_u8)(sum8 + hdr[i]);
    }
    hdr[64] = sum8;
    return 1;
}

int UkeKbdBuildBootDataPkt(
    const uke_u8 *binData,
    uke_u32 binLen,
    uke_u32 offset,
    uke_u8 *outI2cBuf,
    uke_u32 outBufCap,
    uke_u32 *outChunkLen
)
{
    uke_u8 *pkt;
    uke_u32 remain;
    uke_u32 chunkLen;
    uke_u32 i;

    if (binData == 0 || outI2cBuf == 0 || outChunkLen == 0 ||
        outBufCap < UKE_KBD_BOOT_DATA_I2C_LEN || offset >= binLen) {
        return 0;
    }

    remain = binLen - offset;
    chunkLen = (remain > UKE_KBD_BOOT_DATA_MAX_CHUNK) ? UKE_KBD_BOOT_DATA_MAX_CHUNK : remain;

    for (i = 0U; i < UKE_KBD_BOOT_DATA_I2C_LEN; ++i) {
        outI2cBuf[i] = 0U;
    }
    outI2cBuf[0] = UKE_KBD_BOOT_I2C_PREFIX;
    pkt = outI2cBuf + 1U;
    pkt[0] = UKE_KBD_BOOT_CMD_DATA;
    WriteBe32(pkt + 1U, offset);
    WriteBe32(pkt + 5U, chunkLen);
    for (i = 0U; i < chunkLen; ++i) {
        pkt[9U + i] = binData[offset + i];
    }

    *outChunkLen = chunkLen;
    return 1;
}

uke_u8 UkeKbdComputeLaptopMode(uke_u8 pogoConnected, uke_u8 hallNear)
{
    return (pogoConnected != 0U && hallNear == 0U) ? 1U : 0U;
}

int UkeKbdSlateNeedsToggle(uke_u8 currentMode, uke_u8 desiredMode)
{
    return ((currentMode != 0U) != (desiredMode != 0U)) ? 1 : 0;
}

int UkeKbdBuildBacklightFeatureReport(
    uke_u8 reportId,
    uke_u8 curLevel,
    uke_u8 *outBuf,
    uke_u32 outBufCap,
    uke_u32 *outBytesWritten
)
{
    if (outBuf == 0 || outBytesWritten == 0) {
        return 0;
    }

    if (reportId == UKE_KBD_REPORT_ID_BL_SUGGEST) {
        if (outBufCap < UKE_KBD_BL_SUGGEST_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_BL_SUGGEST;
        outBuf[1] = 0x00U;
        outBuf[2] = 0x1EU;
        outBuf[3] = 0x3CU;
        outBuf[4] = UKE_KBD_BL_MAX_LEVEL;
        *outBytesWritten = UKE_KBD_BL_SUGGEST_FEAT_LEN;
        return 1;
    }

    if (reportId == UKE_KBD_REPORT_ID_BL_INIT) {
        if (outBufCap < UKE_KBD_BL_INIT_FEAT_LEN) {
            return 0;
        }
        outBuf[0] = UKE_KBD_REPORT_ID_BL_INIT;
        outBuf[1] = (curLevel > UKE_KBD_BL_MAX_LEVEL) ? UKE_KBD_BL_MAX_LEVEL : curLevel;
        *outBytesWritten = UKE_KBD_BL_INIT_FEAT_LEN;
        return 1;
    }

    return 0;
}

int UkeKbdParseBacklightOutputReport(
    uke_u8 reportId,
    const uke_u8 *buf,
    uke_u32 len,
    uke_u8 *outLevel
)
{
    uke_u8 v;

    if (buf == 0 || len == 0U || outLevel == 0) {
        return 0;
    }
    if (!(reportId == UKE_KBD_REPORT_ID_BL ||
          (reportId == 0U && len >= 2U && buf[0] == UKE_KBD_REPORT_ID_BL))) {
        return 0;
    }

    if (len >= 2U && buf[0] == UKE_KBD_REPORT_ID_BL) {
        v = buf[1];
    } else if (len == 1U && reportId == UKE_KBD_REPORT_ID_BL) {
        v = buf[0];
    } else {
        return 0;
    }

    *outLevel = (v > UKE_KBD_BL_MAX_LEVEL) ? UKE_KBD_BL_MAX_LEVEL : v;
    return 1;
}

uke_u8 UkeKbdMapBacklightKeyToButtonMask(
    uke_u8 isFnSpace,
    uke_u16 consUsage
)
{
    if (isFnSpace != 0U) {
        return UKE_KBD_BL_BTN_NEXT;
    }
    if (consUsage == 0x0079U) {
        return UKE_KBD_BL_BTN_INC;
    }
    if (consUsage == 0x007AU) {
        return UKE_KBD_BL_BTN_DEC;
    }
    if (consUsage == 0x007CU) {
        return UKE_KBD_BL_BTN_OOC;
    }
    if (consUsage == 0x007FU) {
        return UKE_KBD_BL_BTN_AUTO;
    }
    return 0U;
}

int UkeKbdFilterBacklightCombo(
    UKE_KBD_FN_STATE *state,
    uke_u8 *kbdRep9,
    uke_u8 *outBlBtnMask
)
{
    uke_u8 mod;
    uke_u8 winCtrlOnly;
    uke_u8 upNow = 0U;
    uke_u8 downNow = 0U;
    uke_u8 outKeys[6];
    uke_u32 outCount = 0U;
    uke_u8 mask = 0U;
    int stripped = 0;
    uke_u32 i;

    if (outBlBtnMask != 0) {
        *outBlBtnMask = 0U;
    }
    if (state == 0 || kbdRep9 == 0) {
        return 0;
    }

    mod = kbdRep9[1];
    winCtrlOnly = (uke_u8)(((mod & UKE_KBD_MOD_CTRL_MASK) != 0U) &&
                           ((mod & UKE_KBD_MOD_GUI_MASK) != 0U) &&
                           ((mod & UKE_KBD_MOD_OTHER_MASK) == 0U) &&
                           (state->FnDown == 0U));

    for (i = 0U; i < 6U; ++i) {
        outKeys[i] = 0U;
    }

    for (i = 0U; i < 6U; ++i) {
        uke_u8 k = kbdRep9[3U + i];
        if (k == 0U) {
            continue;
        }
        if (winCtrlOnly && k == UKE_KBD_HID_KEY_UP) {
            upNow = 1U;
            stripped = 1;
            continue;
        }
        if (winCtrlOnly && k == UKE_KBD_HID_KEY_DOWN) {
            downNow = 1U;
            stripped = 1;
            continue;
        }
        if (outCount < 6U) {
            outKeys[outCount++] = k;
        }
    }

    for (i = 0U; i < 6U; ++i) {
        kbdRep9[3U + i] = outKeys[i];
    }

    if (upNow && !state->PrevBlUpAction) {
        mask |= UKE_KBD_BL_BTN_INC;
    }
    if (downNow && !state->PrevBlDownAction) {
        mask |= UKE_KBD_BL_BTN_DEC;
    }
    state->PrevBlUpAction = upNow;
    state->PrevBlDownAction = downNow;

    if (outBlBtnMask != 0) {
        *outBlBtnMask = mask;
    }
    return stripped;
}

/* Interrupt time in 100 ns units. Repeated detached reports must not restart the fast window. */
int UkeKbdReplugDue(uke_u64 now, uke_u64 start, uke_u64 last, int ready, int connected, int folded)
{
    if (!ready || connected || folded || !start || now < start) return 0;
    if (last < start) last = start;
    if (now < last) return 0;
    return now - last >= (now - start <= 100000000ULL ? 5000000ULL : 30000000ULL);
}
