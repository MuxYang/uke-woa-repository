/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "uke_touch_proto.h"

static unsigned g_UkeTouchChecks = 0U;

#define CHECK(cond) \
    do { \
        assert(cond); \
        ++g_UkeTouchChecks; \
    } while (0)

static void WriteLe16(uke_u8 *p, uke_u16 v)
{
    p[0] = (uke_u8)(v & 0xFFU);
    p[1] = (uke_u8)((v >> 8) & 0xFFU);
}

static void WriteLe32(uke_u8 *p, uke_u32 v)
{
    p[0] = (uke_u8)(v & 0xFFU);
    p[1] = (uke_u8)((v >> 8) & 0xFFU);
    p[2] = (uke_u8)((v >> 16) & 0xFFU);
    p[3] = (uke_u8)((v >> 24) & 0xFFU);
}

static void BuildValidThpFrame(uke_u8 frame[UKE_TOUCH_THP_FRAME_SIZE], uke_u16 counter, uke_i16 peakVal)
{
    uke_u8 *h = frame + UKE_TOUCH_THP_HDR_OFFSET;
    uke_u32 length = 0x4BFU;
    uke_u16 check1 = 0x1234U;
    uke_u32 sum = 0U;
    uke_u32 off;

    memset(frame, 0, UKE_TOUCH_THP_FRAME_SIZE);
    h[0] = 0xA5U;
    h[1] = 0x61U;
    WriteLe16(h + 2, counter);
    WriteLe32(h + 8, length);
    WriteLe16(h + 12, (uke_u16)(check1 ^ 0xFFFFU));
    WriteLe32(h + 16, ~length);
    h[24] = 2U;
    h[48] = UKE_TOUCH_COLS;
    h[49] = UKE_TOUCH_ROWS;
    h[56] = 3U;

    if (peakVal != 0) {
        /* Peak at row 10, col 30, plus asymmetric neighbor to exercise 3x3 centroid */
        uke_u32 idx = (10U * UKE_TOUCH_COLS) + 30U;
        WriteLe16(h + 64U + (idx * 2U), (uke_u16)peakVal);
        WriteLe16(h + 64U + ((idx + 1U) * 2U), (uke_u16)(peakVal / 4));
    }

    WriteLe16(h + 4, check1);
    sum = check1;
    for (off = 2U; off < (length * 4U); off += 2U) {
        sum += (uke_u16)(h[20U + off] | ((uke_u16)h[21U + off] << 8));
    }
    WriteLe16(h + 20, (uke_u16)((0x10000U - (sum & 0xFFFFU)) & 0xFFFFU));
}

static void AddBroadContact(uke_u8 frame[UKE_TOUCH_THP_FRAME_SIZE], uke_i32 row, uke_i32 col)
{
    uke_u8 *h = frame + UKE_TOUCH_THP_HDR_OFFSET;
    uke_u32 sum = (uke_u32)(h[4] | ((uke_u16)h[5] << 8));
    uke_u32 off;
    uke_i32 r, c;
    /* Two nearby peaks joined by a broad footprint. Each peak basin is
     * smaller than the old 60-node threshold. */
    for (r = row - 2; r <= row + 2; ++r) {
        for (c = col - 3; c <= col + 3; ++c) {
            uke_i32 y = r - row;
            uke_i32 x = c - col;
            uke_i32 z = x < 0 ? x + 2 : x - 2;
            if (c >= 0) {
                WriteLe16(h + 64 + 2 * (r * (uke_i32)UKE_TOUCH_COLS + c),
                          (uke_u16)(500 - 45 * y * y - 45 * z * z));
            }
        }
    }
    for (off = 2U; off < 0x4BFU * 4U; off += 2U) {
        sum += (uke_u16)(h[20U + off] | ((uke_u16)h[21U + off] << 8));
    }
    WriteLe16(h + 20, (uke_u16)(0x10000U - (sum & 0xFFFFU)));
}

static void TestPalmCancellationAndSlotBudget(void)
{
    static UKE_TOUCH_TRACK_CORE core;
    uke_u8 frame[UKE_TOUCH_THP_FRAME_SIZE], report[UKE_TOUCH_INPUT_REPORT_LEN];
    UKE_TOUCH_CONTACT finger[10], palm[10], emitted[10], full[10];
    uke_u32 count, n, i;

    UkeTouchTrackCoreReset(&core, 0U, 1U);
    BuildValidThpFrame(frame, 1U, 0);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);
    BuildValidThpFrame(frame, 2U, 500);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);
    BuildValidThpFrame(frame, 3U, 500);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 1);
    CHECK(finger[0].Confidence == 1 && finger[0].Width != 0 && finger[0].Height != 0);

    BuildValidThpFrame(frame, 4U, 0);
    AddBroadContact(frame, 10, 30);
    CHECK(UkeTouchTrackProcessThp(&core, frame, palm, 10, &count) && count == 1);
    CHECK(palm[0].Confidence == 0 && palm[0].TipSwitch == 1);
    CHECK(palm[0].ContactId == finger[0].ContactId);
    CHECK(palm[0].X == finger[0].X && palm[0].Y == finger[0].Y);
    UkeTouchBuildInputReport(palm, count, 10U, report);
    CHECK(report[1] == 3 && report[7] != 0 && report[9] != 0);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);
    UkeTouchMergeLiftContacts(palm, 1, NULL, 0, emitted, 10, &n);
    CHECK(n == 1 && emitted[0].TipSwitch == 0 && emitted[0].Confidence == 0);
    CHECK(emitted[0].Width == 0 && emitted[0].Height == 0);
    CHECK(emitted[0].X == palm[0].X && emitted[0].Y == palm[0].Y);

    UkeTouchTrackClearSlots(&core);
    CHECK(core.HaveReference == 1);
    BuildValidThpFrame(frame, 5U, 0);
    AddBroadContact(frame, 14, 2);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);

    /* A strong separate finger survives alongside a broader, weaker palm. */
    BuildValidThpFrame(frame, 6U, 750);
    AddBroadContact(frame, 10, 36);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 0);
    CHECK(UkeTouchTrackProcessThp(&core, frame, finger, 10, &count) && count == 1);
    CHECK(finger[0].Confidence == 1 && finger[0].Width <= 157U && finger[0].Height <= 157U);

    for (i = 0; i < 10; ++i) {
        full[i] = (UKE_TOUCH_CONTACT){1, (uke_u8)(i + 20), 100, 100, 118, 118, 1};
        finger[i] = (UKE_TOUCH_CONTACT){1, (uke_u8)i, 100, 100, 118, 118, 1};
    }
    full[9] = finger[9];
    full[9].Confidence = 0;
    UkeTouchMergeLiftContacts(finger, 10, full, 10, emitted, 10, &n);
    CHECK(n == 10 && emitted[9].TipSwitch == 1 && emitted[9].Confidence == 0);
    for (i = 0; i < 9; ++i) {
        CHECK(emitted[i].ContactId == i && emitted[i].TipSwitch == 0 && emitted[i].Confidence == 1);
    }
}

int main(void)
{
    uke_u8 cmd[3] = {0};
    uke_u8 tx[16] = {0};
    uke_u8 rx[16] = {0};
    uke_u8 payload[6] = {0};
    uke_u8 zero6[6] = {0};
    uke_u8 cmdByte = UKE_NVT_CMD_ENG_RST;
    uke_u32 wireLen = 0U;
    uke_u32 chipId = 0U;
    const uke_u8 trimWire[8] = {0xFFU, 0xAAU, 0xFFU, 0xFFU, 0xFFU, 0x32U, 0x65U, 0x03U};
    const uke_u8 badTrim[6] = {0xFFU, 0xFFU, 0xFFU, 0x32U, 0x65U, 0x00U};
    uke_u32 evAddr = 0U;
    uke_u32 rawAddr = 0U;
    uke_u8 fwInfo[UKE_NVT_FW_INFO_PAYLOAD_LEN];
    uke_u8 fwVer = 0U;
    uke_u16 maxX = 0U;
    uke_u16 maxY = 0U;
    uke_u8 wdBuf[16];
    uke_u8 resetCode = 0U;
    uke_u8 ptPkt[65];
    uke_u32 ptSum = 0U;
    uke_u32 i;
    static uke_u8 frame[UKE_TOUCH_THP_FRAME_SIZE];
    static UKE_TOUCH_THP_STATE state;
    UKE_TOUCH_CONTACT contacts[UKE_TOUCH_MAX_CONTACTS];
    UKE_TOUCH_CONTACT tenContacts[UKE_TOUCH_MAX_CONTACTS];
    uke_u32 cCount = 0U;
    uke_u16 cnt = 0U;
    uke_u8 sm = 0U;
    uke_u8 rep[UKE_TOUCH_INPUT_REPORT_LEN];

    /* 0. 10-contact HID Report Descriptor invariants */
    CHECK(sizeof(g_UkeTouchHidDescriptor) == UKE_TOUCH_HID_DESC_LEN);
    CHECK(UKE_TOUCH_HID_DESC_LEN == 1045U);
    CHECK(g_UkeTouchHidDescriptor[UKE_TOUCH_HID_DESC_LEN - 1U] == 0xC0U);
    CHECK(g_UkeTouchHidDescriptor[6] == 0x85U && g_UkeTouchHidDescriptor[7] == 0x01U);
    CHECK(g_UkeTouchHidDescriptor[UKE_TOUCH_HID_DESC_LEN - 1U] == 0xC0U);

    /* 1. Novatek NT36532 profile table & XDATA page switch */
    CHECK(g_UkeNvtRegProfiles[0].TrimAddr == 0x001FB104U && g_UkeNvtRegProfiles[0].SwrstN8Addr == 0x001FB43EU);
    CHECK(g_UkeNvtRegProfiles[1].TrimAddr == 0x0003F004U && g_UkeNvtRegProfiles[1].SwrstN8Addr == 0x0003F0FEU);
    CHECK(g_UkeNvtRegProfiles[2].TrimAddr == 0x0001F64EU && g_UkeNvtRegProfiles[2].SwrstN8Addr == 0x0001F01AU);
    UkeTouchBuildSetPageCmd(UKE_NVT_TRIM_ADDR_PRIMARY, cmd);
    CHECK(cmd[0] == 0xFFU && cmd[1] == 0x3FU && cmd[2] == 0x62U);
    UkeTouchBuildSetPageCmd(UKE_NVT_ENG_RST_ADDR, cmd);
    CHECK(cmd[0] == 0xFFU && cmd[1] == 0xFFU && cmd[2] == 0xFFU);
    UkeTouchBuildSetPageCmd(UKE_NVT_CASCADE_EVENT_BUF_ADDR, cmd);
    CHECK(cmd[0] == 0xFFU && cmd[1] == 0x23U && cmd[2] == 0x88U);

    /* 2. SPI write framing (0x80 write bit), SPI read turnaround discard, and trim ID match */
    UkeTouchPrepareSpiWrite((uke_u8)(UKE_NVT_ENG_RST_ADDR & 0x7FU), &cmdByte, 1U, tx, &wireLen);
    CHECK(wireLen == 2U && tx[0] == 0x80U && tx[1] == 0x5AU);
    UkeTouchPrepareSpiWrite((uke_u8)(UKE_NVT_TRIM_ADDR_PRIMARY & 0x7FU), zero6, 6U, tx, &wireLen);
    CHECK(wireLen == 7U && tx[0] == 0x84U && tx[1] == 0U && tx[6] == 0U);
    UkeTouchPrepareSpiRead((uke_u8)(UKE_NVT_TRIM_ADDR_PRIMARY & 0x7FU), 6U, tx, &wireLen);
    CHECK(wireLen == 8U && tx[0] == 0x04U && tx[1] == 0U);
    memcpy(rx, trimWire, 8U);
    CHECK(UkeTouchExtractSpiReadPayload(rx, wireLen, payload, 6U) == 1);
    CHECK(UkeTouchMatchTrimId(payload, &chipId) == 1 && chipId == 0x36532U);
    CHECK(UkeTouchMatchTrimId(badTrim, &chipId) == 0);

    /* 3. Cascade (bit0 == 0) vs Single (bit0 == 1) chip mmap selection */
    CHECK(UkeTouchSelectMmap(0x00U, &evAddr, &rawAddr) == 1);
    CHECK(evAddr == UKE_NVT_CASCADE_EVENT_BUF_ADDR && rawAddr == UKE_NVT_CASCADE_RAW_PIPE0_ADDR);
    CHECK(UkeTouchSelectMmap(0x02U, &evAddr, &rawAddr) == 1);
    CHECK(evAddr == UKE_NVT_CASCADE_EVENT_BUF_ADDR && rawAddr == UKE_NVT_CASCADE_RAW_PIPE0_ADDR);
    CHECK(UkeTouchSelectMmap(0x01U, &evAddr, &rawAddr) == 0);
    CHECK(evAddr == UKE_NVT_EVENT_BUF_ADDR && rawAddr == UKE_NVT_RAW_PIPE0_ADDR);
    CHECK(UkeTouchSelectMmap(0x03U, &evAddr, &rawAddr) == 0);
    CHECK(evAddr == UKE_NVT_EVENT_BUF_ADDR && rawAddr == UKE_NVT_RAW_PIPE0_ADDR);

    /* 4. FW info checksum + BE16 coordinate bounds */
    memset(fwInfo, 0, sizeof(fwInfo));
    fwInfo[0] = 0x21U;
    fwInfo[1] = 0xDEU; /* 0x21 + 0xDE == 0xFF */
    fwInfo[4] = 0x0CU; fwInfo[5] = 0x80U; /* BE16 3200 */
    fwInfo[6] = 0x08U; fwInfo[7] = 0x58U; /* BE16 2136 */
    CHECK(UkeTouchValidateFwInfo(fwInfo, sizeof(fwInfo), &fwVer, &maxX, &maxY) == 1);
    CHECK(fwVer == 0x21U && maxX == 3200U && maxY == 2136U);
    fwInfo[1] = 0xDFU;
    CHECK(UkeTouchValidateFwInfo(fwInfo, sizeof(fwInfo), &fwVer, &maxX, &maxY) == 0);

    /* 5. Watchdog detection (10 allowed, 11th triggers SW reset code & resets counter) */
    memset(&state, 0, sizeof(state));
    memset(wdBuf, 0xFEU, sizeof(wdBuf));
    for (i = 0U; i < UKE_TOUCH_WATCHDOG_LIMIT; ++i) {
        CHECK(UkeTouchCheckWatchdog(&state, wdBuf, sizeof(wdBuf), &resetCode) == 1);
        CHECK(resetCode == 0U && state.WatchdogCount == (i + 1U));
    }
    wdBuf[0] = 0x00U;
    CHECK(UkeTouchCheckWatchdog(&state, wdBuf, sizeof(wdBuf), &resetCode) == 0);
    CHECK(state.WatchdogCount == 0U && resetCode == 0U);
    memset(wdBuf, 0xFEU, sizeof(wdBuf));
    for (i = 0U; i < UKE_TOUCH_WATCHDOG_LIMIT; ++i) {
        CHECK(UkeTouchCheckWatchdog(&state, wdBuf, sizeof(wdBuf), &resetCode) == 1);
        CHECK(resetCode == 0U);
    }
    CHECK(UkeTouchCheckWatchdog(&state, wdBuf, sizeof(wdBuf), &resetCode) == 1);
    CHECK(resetCode == 0xFEU && state.WatchdogCount == 0U);

    /* 6. Point packet 65-byte two's complement checksum */
    for (i = 0U; i < 64U; ++i) {
        ptPkt[i] = (uke_u8)(i + 1U);
        ptSum += ptPkt[i];
    }
    ptPkt[64] = (uke_u8)((0U - ptSum) & 0xFFU);
    CHECK(UkeTouchValidatePointChecksum(ptPkt, sizeof(ptPkt)) == 1);
    ptPkt[64] ^= 0x01U;
    CHECK(UkeTouchValidatePointChecksum(ptPkt, sizeof(ptPkt)) == 0);

    /* 7. THP 5432-byte checksum + baseline + weighted sub-cell centroid + 10-contact report */
    memset(&state, 0, sizeof(state));
    BuildValidThpFrame(frame, 1U, 0);
    CHECK(UkeTouchValidateThpPacket(frame, sizeof(frame), &cnt, &sm) == 1);
    CHECK(cnt == 1U && sm == 2U);
    CHECK(UkeTouchExtractContactsFromThp(&state, frame, 100, contacts, UKE_TOUCH_MAX_CONTACTS, &cCount) == 1);
    CHECK(state.HasBaseline == 1U && cCount == 0U);

    BuildValidThpFrame(frame, 2U, 500);
    CHECK(UkeTouchExtractContactsFromThp(&state, frame, 100, contacts, UKE_TOUCH_MAX_CONTACTS, &cCount) == 1);
    CHECK(cCount == 1U && contacts[0].TipSwitch == 1U);
    /* Peak at col=30 (center ~16266) shifted slightly right by col=31 (+125) -> ~(30.2 + 0.5)/60 * 31999 */
    CHECK(contacts[0].X > 16266U && contacts[0].X < 16600U);
    CHECK(contacts[0].Y > 5400U && contacts[0].Y < 5800U);

    UkeTouchBuildInputReport(contacts, cCount, 1234U, rep);
    CHECK(rep[0] == 0x01U && rep[1] == 0x07U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET] == 1U);

    for (i = 0U; i < UKE_TOUCH_MAX_CONTACTS; ++i) {
        tenContacts[i].TipSwitch = 1U;
        tenContacts[i].Confidence = 1U;
        tenContacts[i].Width = 118U;
        tenContacts[i].Height = 157U;
        tenContacts[i].ContactId = (uke_u8)i;
        tenContacts[i].X = (uke_u16)(1000U + (i * 500U));
        tenContacts[i].Y = (uke_u16)(2000U + (i * 300U));
    }
    UkeTouchBuildInputReport(tenContacts, UKE_TOUCH_MAX_CONTACTS, 0xABCDU, rep);
    CHECK(rep[0] == 0x01U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET] == 10U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET + 1U] == 0xCDU && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET + 2U] == 0xABU);
    CHECK(rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 0U] == 0x07U);
    CHECK(rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 1U] == 9U);
    CHECK((uke_u16)(rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 2U] | ((uke_u16)rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 3U] << 8)) == 5500U);
    CHECK((uke_u16)(rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 4U] | ((uke_u16)rep[1 + (9U * UKE_TOUCH_CONTACT_REPORT_LEN) + 5U] << 8)) == 4700U);

    /* NULL contacts must emit 0 contacts rather than empty slots with ContactCount > 0 */
    UkeTouchBuildInputReport(NULL, 4U, 0x1122U, rep);
    CHECK(rep[0] == 0x01U && rep[1] == 0U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET] == 0U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET + 1U] == 0x22U && rep[UKE_TOUCH_CONTACT_COUNT_OFFSET + 2U] == 0x11U);

    /* 8. Real O82 CSOT & TM firmware partition parser + ILM/DLM CRC-32 */
    {
        static const char *kFwPaths[2] = {
            "firmware/novatek_nt36532_o82_fw_csot.bin",
            "firmware/novatek_nt36532_o82_fw_tm.bin"
        };
        static uke_u8 fwBuf[262144];
        UKE_NVT_FW_IMAGE fw;
        uke_u32 k;

        for (k = 0U; k < 2U; ++k) {
            FILE *fp = fopen(kFwPaths[k], "rb");
            size_t nRead;
            if (fp == NULL) {
                printf("  [SKIP] optional user-supplied %s not present\n", kFwPaths[k]);
                continue;
            }
            nRead = fread(fwBuf, 1U, sizeof(fwBuf), fp);
            fclose(fp);
            CHECK(nRead == 245760U);
            CHECK(UkeTouchParseFwImage(fwBuf, (uke_u32)nRead, &fw) == 1);
            CHECK(fw.Count == 16U);
            CHECK(fw.Cascade2ndHeader == 1U);
            CHECK(fw.Parts[0].SramAddr == 0x00000000U && fw.Parts[0].Size > 65536U && fw.Parts[0].Crc != 0U);
            CHECK(fw.Parts[1].SramAddr == 0x00100000U && fw.Parts[1].Size > 65536U && fw.Parts[1].Crc != 0U);
        }
    }

    /* 9. Upgraded tracking core: Y-axis mirror (row 10 -> near bottom), ridge merge, persistent ContactId, clean lift */
    {
        static UKE_TOUCH_TRACK_CORE core;
        UKE_TOUCH_CONTACT tContacts[UKE_TOUCH_MAX_CONTACTS];
        uke_u32 tCount = 0U;
        uke_u8 firstId = 0xFFU;

        UkeTouchTrackCoreReset(&core, 0U, 1U);
        /* Frame 1 (type 2): establishes baseline immediately */
        BuildValidThpFrame(frame, 10U, 0);
        CHECK(UkeTouchTrackProcessThp(&core, frame, tContacts, UKE_TOUCH_MAX_CONTACTS, &tCount) == 1);
        CHECK(core.HaveReference == 1U && tCount == 0U);

        /* Frame 2 (type 4): first finger sample at row 10, col 30 (debounced age=1 -> 0 reported) */
        BuildValidThpFrame(frame, 11U, 600);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24] = 4U;
        CHECK(UkeTouchTrackProcessThp(&core, frame, tContacts, UKE_TOUCH_MAX_CONTACTS, &tCount) == 1);
        CHECK(tCount == 0U);

        /* Frame 3 (type 4): second sample (age=2 -> confirmed!), plus secondary ridge peak at col 32 merged into 1 finger */
        BuildValidThpFrame(frame, 12U, 600);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24] = 4U;
        WriteLe16(frame + UKE_TOUCH_THP_HDR_OFFSET + 64U + (((10U * UKE_TOUCH_COLS) + 32U) * 2U), 450U);
        CHECK(UkeTouchTrackProcessThp(&core, frame, tContacts, UKE_TOUCH_MAX_CONTACTS, &tCount) == 1);
        CHECK(tCount == 1U && tContacts[0].TipSwitch == 1U);
        firstId = tContacts[0].ContactId;
        /* Row 10 of 40 is ~25% from row 0; with InvertY=1 it MUST map to ~75% of Y_MAX (> 14000) */
        CHECK(tContacts[0].Y > 14000U && tContacts[0].Y < 17000U);
        CHECK(tContacts[0].X > 15500U && tContacts[0].X < 18000U);

        /* Frame 4 (type 4): finger stays/moves slightly -> keeps exact same persistent ContactId */
        BuildValidThpFrame(frame, 13U, 600);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24] = 4U;
        CHECK(UkeTouchTrackProcessThp(&core, frame, tContacts, UKE_TOUCH_MAX_CONTACTS, &tCount) == 1);
        CHECK(tCount == 1U && tContacts[0].ContactId == firstId);

        /* Frame 5 (type 4): quiet frame -> releases immediately */
        BuildValidThpFrame(frame, 14U, 0);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24] = 4U;
        CHECK(UkeTouchTrackProcessThp(&core, frame, tContacts, UKE_TOUCH_MAX_CONTACTS, &tCount) == 1);
        CHECK(tCount == 0U);

        /* 10. Explicit TipSwitch=0 lift packet merge for Windows Multi-Touch HID */
        {
            UKE_TOUCH_CONTACT prev[2] = {
                { 1U, 0U, 12000U, 8000U, 118U, 157U, 1U },
                { 1U, 1U, 20000U, 9000U, 118U, 157U, 1U }
            };
            UKE_TOUCH_CONTACT curr[1] = {
                { 1U, 1U, 20100U, 9050U, 118U, 157U, 1U }
            };
            UKE_TOUCH_CONTACT emit[UKE_TOUCH_MAX_CONTACTS];
            uke_u8 liftReport[UKE_TOUCH_INPUT_REPORT_LEN];
            uke_u32 emitCount = 0U;

            /* Contact 0 lifts while contact 1 stays down */
            UkeTouchMergeLiftContacts(prev, 2U, curr, 1U, emit, UKE_TOUCH_MAX_CONTACTS, &emitCount);
            CHECK(emitCount == 2U);
            CHECK(emit[1].ContactId == 1U && emit[1].TipSwitch == 1U);
            CHECK(emit[0].ContactId == 0U && emit[0].TipSwitch == 0U && emit[0].X == 12000U && emit[0].Y == 8000U);

            /* Contact 1 lifts (currCount == 0) -> MUST emit 1 contact with TipSwitch=0 */
            UkeTouchMergeLiftContacts(curr, 1U, 0, 0U, emit, UKE_TOUCH_MAX_CONTACTS, &emitCount);
            CHECK(emitCount == 1U);
            CHECK(emit[0].ContactId == 1U && emit[0].TipSwitch == 0U && emit[0].X == 20100U && emit[0].Y == 9050U);

            UkeTouchBuildInputReport(emit, emitCount, 1234U, liftReport);
            CHECK(liftReport[0] == UKE_TOUCH_REPORT_ID_INPUT);
            CHECK(liftReport[1] == 0x04U); /* TipSwitch=0, InRange=0, Confidence=1 */
            CHECK(liftReport[2] == 1U);    /* ContactId=1 */
            CHECK(liftReport[UKE_TOUCH_CONTACT_COUNT_OFFSET] == 1U);   /* ContactCount=1 */
        }
    }

    /* 11. Pen capture ABI: fixed 40-byte record, 132-byte info, IOCTL codes */
    CHECK(sizeof(UKE_PEN_FRAME) == UKE_TOUCH_PEN_FRAME_SIZE);
    CHECK(UKE_TOUCH_PEN_FRAME_SIZE == 40U);
    CHECK(offsetof(UKE_PEN_FRAME, Size) == 0x00U);
    CHECK(offsetof(UKE_PEN_FRAME, Version) == 0x04U);
    CHECK(offsetof(UKE_PEN_FRAME, Sequence) == 0x08U);
    CHECK(offsetof(UKE_PEN_FRAME, Flags) == 0x0CU);
    CHECK(offsetof(UKE_PEN_FRAME, Timestamp100ns) == 0x10U);
    CHECK(offsetof(UKE_PEN_FRAME, X) == 0x18U);
    CHECK(offsetof(UKE_PEN_FRAME, Y) == 0x1AU);
    CHECK(offsetof(UKE_PEN_FRAME, Pressure) == 0x1CU);
    CHECK(offsetof(UKE_PEN_FRAME, TiltX) == 0x1EU);
    CHECK(offsetof(UKE_PEN_FRAME, TiltY) == 0x1FU);
    CHECK(offsetof(UKE_PEN_FRAME, Reserved) == 0x20U);
    CHECK(sizeof(UKE_PEN_INFO) == 132U);
    CHECK(offsetof(UKE_PEN_INFO, FrameRecordSize) == 0x08U);
    CHECK(offsetof(UKE_PEN_INFO, TailSize) == 0x18U);
    CHECK(offsetof(UKE_PEN_INFO, Flags) == 0x1CU);
    CHECK(offsetof(UKE_PEN_INFO, Sequence) == 0x20U);
    CHECK(offsetof(UKE_PEN_INFO, FramesCaptured) == 0x28U);
    CHECK(offsetof(UKE_PEN_INFO, PenEnable) == 0x38U);
    CHECK(offsetof(UKE_PEN_INFO, LastFrameBytes) == 0x54U);
    CHECK(offsetof(UKE_PEN_INFO, Subtype) == 0x58U);
    CHECK(offsetof(UKE_PEN_INFO, HandPresent) == 0x5CU);
    CHECK(offsetof(UKE_PEN_INFO, HandOffset) == 0x60U);
    CHECK(offsetof(UKE_PEN_INFO, HandSize) == 0x64U);
    CHECK(offsetof(UKE_PEN_INFO, MatrixC1) == 0x68U);
    CHECK(offsetof(UKE_PEN_INFO, MatrixR1) == 0x6CU);
    CHECK(offsetof(UKE_PEN_INFO, MatrixC2) == 0x70U);
    CHECK(offsetof(UKE_PEN_INFO, MatrixR2) == 0x74U);
    CHECK(offsetof(UKE_PEN_INFO, HandFrames) == 0x78U);
    CHECK(offsetof(UKE_PEN_INFO, PostureFrames) == 0x7CU);
    CHECK(offsetof(UKE_PEN_INFO, TouchFrames) == 0x80U);
    CHECK(UKE_TOUCH_PEN_ABI_VERSION == 2U);
    CHECK((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO == 0x00226404U);
    CHECK((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME == 0x00226408U);
    CHECK(UKE_TOUCH_PEN_RAW_FRAME_SIZE == UKE_TOUCH_THP_FRAME_SIZE);
    CHECK(UKE_TOUCH_PEN_RAW_FRAME_SIZE == 5432U);
    CHECK(UKE_TOUCH_PEN_TAIL_OFFSET == 5136U);
    CHECK(UKE_TOUCH_PEN_TAIL_LEN == 296U);
    CHECK(UKE_TOUCH_PEN_TAIL_OFFSET + UKE_TOUCH_PEN_TAIL_LEN == UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    CHECK(UKE_TOUCH_PEN_CAPTURE_SIZE == 5472U);
    CHECK(UKE_TOUCH_PEN_CAPTURE_SIZE == (UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_RAW_FRAME_SIZE));

    /* ABI v2 Flags: HAND/POSTURE classify the subtype; VALID/TAIL are distinct bits. */
    CHECK(UKE_PEN_FRAME_FLAG_HAND == 0x00000001U);
    CHECK(UKE_PEN_FRAME_FLAG_POSTURE == 0x00000002U);
    CHECK(UKE_PEN_FRAME_FLAG_VALID == 0x00000004U);
    CHECK(UKE_PEN_FRAME_FLAG_TAIL_NONZERO == 0x00000008U);
    CHECK((UKE_PEN_FRAME_FLAG_HAND & (UKE_PEN_FRAME_FLAG_POSTURE | UKE_PEN_FRAME_FLAG_VALID |
                                      UKE_PEN_FRAME_FLAG_TAIL_NONZERO)) == 0U);
    CHECK((UKE_PEN_FRAME_FLAG_POSTURE & (UKE_PEN_FRAME_FLAG_VALID |
                                         UKE_PEN_FRAME_FLAG_TAIL_NONZERO)) == 0U);
    CHECK((UKE_PEN_FRAME_FLAG_VALID & UKE_PEN_FRAME_FLAG_TAIL_NONZERO) == 0U);

    /* Hand packet / subtype geometry (HAL RE 2026-11-30). */
    CHECK(UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET == 0x138U);
    CHECK(UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET == (UKE_TOUCH_THP_HDR_OFFSET + UKE_TOUCH_THP_SUBTYPE_OFFSET));
    CHECK(UKE_TOUCH_PEN_SUBTYPE_TOUCH == 0x03U);
    CHECK(UKE_TOUCH_PEN_SUBTYPE_HAND == 0x1DU);
    CHECK(UKE_TOUCH_PEN_SUBTYPE_POSTURE == 0x11U);
    CHECK(UKE_TOUCH_PEN_HAND_OFFSET == 0x140U);
    CHECK(UKE_TOUCH_PEN_HAND_OFFSET == (UKE_TOUCH_THP_HDR_OFFSET + 0x40U));
    CHECK(UKE_TOUCH_PEN_HAND_SIZE == 0xF38U);
    CHECK(UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE == 0x1078U);
    CHECK(UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE <= UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    CHECK(UKE_TOUCH_PEN_HAND_HEADER_SIZE == 0x24U);
    CHECK(UKE_TOUCH_PEN_HAND_HOVER_OFFSET == 0x10U);
    CHECK(UKE_TOUCH_PEN_HAND_MATRIX_BYTES == 3840U);
    CHECK(UKE_TOUCH_PEN_MATRIX_C1 == 8U && UKE_TOUCH_PEN_MATRIX_R1 == 60U);
    CHECK(UKE_TOUCH_PEN_MATRIX_C2 == 40U && UKE_TOUCH_PEN_MATRIX_R2 == 12U);
    CHECK((2U * ((UKE_TOUCH_PEN_MATRIX_C1 * UKE_TOUCH_PEN_MATRIX_R1) +
                 (UKE_TOUCH_PEN_MATRIX_C2 * UKE_TOUCH_PEN_MATRIX_R2)) * 2U) ==
          UKE_TOUCH_PEN_HAND_MATRIX_BYTES);
    CHECK(UKE_TOUCH_PEN_HAND_HEADER_SIZE + UKE_TOUCH_PEN_HAND_MATRIX_BYTES <= UKE_TOUCH_PEN_HAND_SIZE);

    /* 12. Frame publish: Sequence advances on every publish and is the dedup key */
    {
        static UKE_PEN_FRAME penRec;
        static uke_u8 penFrame[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
        uke_u32 penSeq = 0U;
        uke_u32 penFlags;

        memset(penFrame, 0, sizeof(penFrame));
        penFrame[0] = 0x5AU;
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, penFrame, (uke_u32)sizeof(penFrame), 0x1122334455667788ULL);
        CHECK(penFlags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK(penRec.Size == 40U && penRec.Version == UKE_TOUCH_PEN_ABI_VERSION);
        CHECK(penRec.Sequence == 1U && penSeq == 1U);
        CHECK(penRec.Flags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK(penRec.Timestamp100ns == 0x1122334455667788ULL);
        CHECK(penRec.X == 0U && penRec.Y == 0U && penRec.Pressure == 0U);
        CHECK(penRec.TiltX == 0 && penRec.TiltY == 0);

        /* Byte-identical republish still advances Sequence (consumers dedup on it). */
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, penFrame, (uke_u32)sizeof(penFrame), 0x1122334455667789ULL);
        CHECK(penFlags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK(penSeq == 2U && penRec.Sequence == 2U);

        /* A non-zero byte at tail offset 5136 sets TAIL_NONZERO. */
        penFrame[UKE_TOUCH_PEN_TAIL_OFFSET + 17U] = 0x01U;
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, penFrame, (uke_u32)sizeof(penFrame), 0x112233445566778AULL);
        CHECK(penSeq == 3U);
        CHECK(penFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_TAIL_NONZERO));
        CHECK(penRec.Flags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_TAIL_NONZERO));

        /* D0Entry / ReleaseHardware invalid publish: Flags=0, Sequence still advances. */
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, NULL, 0U, 0x112233445566778BULL);
        CHECK(penFlags == 0U && penRec.Flags == 0U);
        CHECK(penSeq == 4U && penRec.Sequence == 4U);
        CHECK(penRec.Timestamp100ns == 0x112233445566778BULL);

        /* A frame of the wrong length is not a capture. */
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, penFrame, 100U, 0x112233445566778CULL);
        CHECK(penFlags == 0U && penRec.Flags == 0U && penSeq == 5U);

        /* 32-bit Sequence wraps naturally. */
        penSeq = 0xFFFFFFFFU;
        penFlags = UkeTouchPenPublishFrame(&penRec, &penSeq, penFrame, (uke_u32)sizeof(penFrame), 0ULL);
        CHECK(penSeq == 0U && penRec.Sequence == 0U);
        CHECK(penFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_TAIL_NONZERO));

        /* A NULL sequence pointer still publishes a 1-based record. */
        penFlags = UkeTouchPenPublishFrame(&penRec, NULL, penFrame, (uke_u32)sizeof(penFrame), 0ULL);
        CHECK(penFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_TAIL_NONZERO));
        CHECK(penRec.Sequence == 1U);
    }

    /* 13. Tail copy: last 296 bytes of the 5432-byte frame, offset 5136 */
    {
        static uke_u8 tailFrame[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
        uke_u8 penTail[UKE_TOUCH_PEN_TAIL_LEN];
        uke_u32 ti;
        int tailOk;

        for (ti = 0U; ti < (uke_u32)sizeof(tailFrame); ++ti) {
            tailFrame[ti] = (uke_u8)((ti * 7U) + 3U);
        }
        memset(penTail, 0xAA, sizeof(penTail));
        tailOk = UkeTouchPenCopyTail(tailFrame, (uke_u32)sizeof(tailFrame), penTail, (uke_u32)sizeof(penTail));
        CHECK(tailOk == 1);
        CHECK((uke_u32)(sizeof(tailFrame) - sizeof(penTail)) == UKE_TOUCH_PEN_TAIL_OFFSET);
        CHECK(penTail[0] == tailFrame[5136U]);
        CHECK(penTail[0] == (uke_u8)((5136U * 7U + 3U) & 0xFFU));
        CHECK(penTail[UKE_TOUCH_PEN_TAIL_LEN - 1U] == tailFrame[UKE_TOUCH_PEN_RAW_FRAME_SIZE - 1U]);
        for (ti = 0U; ti < UKE_TOUCH_PEN_TAIL_LEN; ++ti) {
            if (penTail[ti] != tailFrame[UKE_TOUCH_PEN_TAIL_OFFSET + ti]) {
                break;
            }
        }
        CHECK(ti == UKE_TOUCH_PEN_TAIL_LEN);

        /* Too-short frame: no out-of-bounds read and the tail is zero-filled. */
        memset(penTail, 0xAA, sizeof(penTail));
        tailOk = UkeTouchPenCopyTail(tailFrame, 100U, penTail, (uke_u32)sizeof(penTail));
        CHECK(tailOk == 0);
        for (ti = 0U; ti < UKE_TOUCH_PEN_TAIL_LEN; ++ti) {
            if (penTail[ti] != 0U) {
                break;
            }
        }
        CHECK(ti == UKE_TOUCH_PEN_TAIL_LEN);
        CHECK(UkeTouchPenCopyTail(NULL, 0U, penTail, (uke_u32)sizeof(penTail)) == 0);
    }

    /* 14. IOCTL length validation and read-not-ready behaviour */
    CHECK(sizeof(UKE_PEN_INFO) == 132U);
    CHECK(UKE_TOUCH_PEN_CAPTURE_SIZE - UKE_TOUCH_PEN_FRAME_SIZE == UKE_TOUCH_PEN_RAW_FRAME_SIZE);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, 0U, 0) == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, 131U, 0) == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, 132U, 0) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, (uke_u32)sizeof(UKE_PEN_INFO) - 1U, 0) == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, (uke_u32)sizeof(UKE_PEN_INFO), 0) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, (uke_u32)sizeof(UKE_PEN_INFO), 1) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_INFO, 4096U, 1) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, 0U, 1) == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, (uke_u32)sizeof(UKE_PEN_FRAME) - 1U, 1) == UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, (uke_u32)sizeof(UKE_PEN_FRAME), 0) == UKE_TOUCH_PEN_IOCTL_NOT_READY);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, (uke_u32)sizeof(UKE_PEN_FRAME), 1) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, UKE_TOUCH_PEN_CAPTURE_SIZE - 1U, 1) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_PEN_FRAME, UKE_TOUCH_PEN_CAPTURE_SIZE, 1) == UKE_TOUCH_PEN_IOCTL_OK);
    CHECK(UkeTouchPenValidateIoctl(0x1234U, 4096U, 1) == UKE_TOUCH_PEN_IOCTL_INVALID_DEVICE_REQUEST);
    CHECK(UkeTouchPenFrameResponseLength(0U) == 0U);
    CHECK(UkeTouchPenFrameResponseLength(UKE_TOUCH_PEN_FRAME_SIZE - 1U) == 0U);
    CHECK(UkeTouchPenFrameResponseLength(UKE_TOUCH_PEN_FRAME_SIZE) == UKE_TOUCH_PEN_FRAME_SIZE);
    CHECK(UkeTouchPenFrameResponseLength(UKE_TOUCH_PEN_FRAME_SIZE + 1U) == UKE_TOUCH_PEN_FRAME_SIZE);
    CHECK(UkeTouchPenFrameResponseLength(UKE_TOUCH_PEN_CAPTURE_SIZE - 1U) == UKE_TOUCH_PEN_FRAME_SIZE);
    CHECK(UkeTouchPenFrameResponseLength(UKE_TOUCH_PEN_CAPTURE_SIZE) == UKE_TOUCH_PEN_CAPTURE_SIZE);
    CHECK(UkeTouchPenFrameResponseLength(8192U) == UKE_TOUCH_PEN_CAPTURE_SIZE);

    /* 15. Vendor pen init plan: PenEnable=0 issues no SPI writes at all */
    {
        UKE_TOUCH_PEN_INIT_PLAN penPlan;

        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 0U, 0U, &penPlan);
        CHECK(penPlan.Count == 0U);
        CHECK(penPlan.Steps[0].WireLen == 0U && penPlan.Steps[1].WireLen == 0U);
        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 0U, 1U, &penPlan);
        CHECK(penPlan.Count == 0U && penPlan.Steps[1].WireLen == 0U);

        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 1U, 0U, &penPlan);
        CHECK(penPlan.Count == 2U);
        CHECK(penPlan.SwitchState == UKE_TOUCH_PEN_SWITCH_P81C);
        CHECK(penPlan.Steps[0].Addr == (UKE_NVT_CASCADE_EVENT_BUF_ADDR | 0x50U));
        CHECK(penPlan.Steps[0].PageCmd[0] == 0xFFU && penPlan.Steps[0].PageCmd[1] == 0x23U && penPlan.Steps[0].PageCmd[2] == 0x88U);
        CHECK(penPlan.Steps[0].WireLen == 6U);
        CHECK(penPlan.Steps[0].Wire[0] == 0xD0U);
        CHECK(penPlan.Steps[0].Wire[1] == 0xBFU && penPlan.Steps[0].Wire[2] == 0x04U);
        CHECK(penPlan.Steps[0].Wire[3] == 0x00U && penPlan.Steps[0].Wire[4] == 0x01U && penPlan.Steps[0].Wire[5] == 0x00U);
        CHECK(penPlan.Steps[1].AckLen == 3U && penPlan.Steps[1].AckIndex == 2U && penPlan.Steps[1].AckTx[2] == 0U);
        CHECK(penPlan.Steps[0].AckTx[0] == 0x50U && penPlan.Steps[0].AckTx[1] == 0xFFU);
        CHECK(penPlan.Steps[0].AckTx[2] == 0U && penPlan.Steps[0].AckLen == 3U && penPlan.Steps[0].AckIndex == 2U);
        CHECK(penPlan.Steps[0].MaxAttempts == UKE_TOUCH_PEN_STYLUS_RETRIES);
        CHECK(penPlan.Steps[1].WireLen == 3U);
        CHECK(penPlan.Steps[1].Wire[0] == 0xD0U && penPlan.Steps[1].Wire[1] == 0x7BU && penPlan.Steps[1].Wire[2] == 0x03U);
        CHECK(penPlan.Steps[1].MaxAttempts == UKE_TOUCH_PEN_SWITCH_RETRIES);
        CHECK(penPlan.Steps[0].DelayMs >= 10U && penPlan.Steps[0].DelayMs <= 20U);
        CHECK(penPlan.Steps[0].RetryDelayMs >= 10U && penPlan.Steps[0].RetryDelayMs <= 20U);

        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 1U, 1U, &penPlan);
        CHECK(penPlan.SwitchState == UKE_TOUCH_PEN_SWITCH_M80P);
        CHECK(penPlan.Steps[1].Wire[2] == 0x01U);

        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 1U, 3U, &penPlan);
        CHECK(penPlan.SwitchState == UKE_TOUCH_PEN_SWITCH_P81C && penPlan.Steps[1].Wire[2] == 0x03U);

        UkeTouchPenBuildInitPlan(UKE_NVT_CASCADE_EVENT_BUF_ADDR, 1U, 0x7FU, &penPlan);
        CHECK(penPlan.SwitchState == UKE_TOUCH_PEN_SWITCH_P81C && penPlan.Steps[1].Wire[2] == 0x03U);

        UkeTouchPenBuildInitPlan(UKE_NVT_EVENT_BUF_ADDR, 1U, 0U, &penPlan);
        CHECK(penPlan.Steps[0].PageCmd[0] == 0xFFU && penPlan.Steps[0].PageCmd[1] == 0x24U && penPlan.Steps[0].PageCmd[2] == 0xB0U);
    }

    /* 16. THP subtype gate: 0x03 is touch; 0x1D/0x11 publish HAND/POSTURE and skip touch */
    {
        static UKE_PEN_FRAME subRec;
        static uke_u8 subFrame[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
        uke_u32 subSeq = 0U;
        uke_u32 subFlags;

        BuildValidThpFrame(subFrame, 77U, 0);
        CHECK(subFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] == UKE_TOUCH_PEN_SUBTYPE_TOUCH);
        CHECK(UkeTouchFrameSubtype(subFrame, (uke_u32)sizeof(subFrame)) == UKE_TOUCH_PEN_SUBTYPE_TOUCH);
        CHECK(UkeTouchFrameIsTouch(subFrame, (uke_u32)sizeof(subFrame)) == 1);
        CHECK(UkeTouchValidateThpPacket(subFrame, (uke_u32)sizeof(subFrame), &cnt, &sm) == 1);
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, subFrame, (uke_u32)sizeof(subFrame), 1ULL);
        CHECK(subFlags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK((subFlags & (UKE_PEN_FRAME_FLAG_HAND | UKE_PEN_FRAME_FLAG_POSTURE)) == 0U);
        CHECK(subSeq == 1U && subRec.Sequence == 1U);

        /* 0x1D hand packet: strict rejects, relaxed header check accepts (must be gated). */
        subFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        CHECK(UkeTouchFrameSubtype(subFrame, (uke_u32)sizeof(subFrame)) == UKE_TOUCH_PEN_SUBTYPE_HAND);
        CHECK(UkeTouchFrameIsTouch(subFrame, (uke_u32)sizeof(subFrame)) == 0);
        CHECK(UkeTouchValidateThpPacket(subFrame, (uke_u32)sizeof(subFrame), &cnt, &sm) == 0);
        CHECK(UkeTouchCheckThpHeader(subFrame, (uke_u32)sizeof(subFrame), &cnt, &sm) == 1);
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, subFrame, (uke_u32)sizeof(subFrame), 2ULL);
        CHECK(subFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        CHECK((subFlags & UKE_PEN_FRAME_FLAG_POSTURE) == 0U);
        CHECK(subRec.Flags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        CHECK(subSeq == 2U && subRec.Sequence == 2U);

        /* 0x11 posture: also skipped by the touch parser, published as POSTURE. */
        subFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_POSTURE;
        CHECK(UkeTouchFrameSubtype(subFrame, (uke_u32)sizeof(subFrame)) == UKE_TOUCH_PEN_SUBTYPE_POSTURE);
        CHECK(UkeTouchFrameIsTouch(subFrame, (uke_u32)sizeof(subFrame)) == 0);
        CHECK(UkeTouchValidateThpPacket(subFrame, (uke_u32)sizeof(subFrame), &cnt, &sm) == 0);
        CHECK(UkeTouchCheckThpHeader(subFrame, (uke_u32)sizeof(subFrame), &cnt, &sm) == 1);
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, subFrame, (uke_u32)sizeof(subFrame), 3ULL);
        CHECK(subFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_POSTURE));
        CHECK((subFlags & UKE_PEN_FRAME_FLAG_HAND) == 0U);
        CHECK(subSeq == 3U && subRec.Sequence == 3U);

        /* Unknown subtype: published but not touch, no HAND/POSTURE classification. */
        subFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = 0x7FU;
        CHECK(UkeTouchFrameIsTouch(subFrame, (uke_u32)sizeof(subFrame)) == 0);
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, subFrame, (uke_u32)sizeof(subFrame), 4ULL);
        CHECK(subFlags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK(subSeq == 4U);

        /* Touch subtype still publishes as VALID after a pen frame, Sequence keeps advancing. */
        subFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_TOUCH;
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, subFrame, (uke_u32)sizeof(subFrame), 5ULL);
        CHECK(subFlags == UKE_PEN_FRAME_FLAG_VALID);
        CHECK((subFlags & (UKE_PEN_FRAME_FLAG_HAND | UKE_PEN_FRAME_FLAG_POSTURE)) == 0U);
        CHECK(subSeq == 5U);

        /* Short/NULL frames never classify as touch; invalid publish still advances Sequence. */
        CHECK(UkeTouchFrameSubtype(subFrame, UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET) == 0U);
        CHECK(UkeTouchFrameIsTouch(subFrame, UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET) == 0);
        CHECK(UkeTouchFrameSubtype(NULL, (uke_u32)sizeof(subFrame)) == 0U);
        CHECK(UkeTouchFrameIsTouch(NULL, (uke_u32)sizeof(subFrame)) == 0);
        subFlags = UkeTouchPenPublishFrame(&subRec, &subSeq, NULL, 0U, 6ULL);
        CHECK(subFlags == 0U && subRec.Flags == 0U);
        CHECK(subSeq == 6U && subRec.Sequence == 6U);
    }

    /* 17. Subtype 0x03 touch contacts are unchanged by the subtype gate */
    {
        static UKE_TOUCH_TRACK_CORE subCore;
        UKE_TOUCH_CONTACT subContacts[UKE_TOUCH_MAX_CONTACTS];
        uke_u32 subCount = 0U;

        UkeTouchTrackCoreReset(&subCore, 0U, 1U);

        BuildValidThpFrame(frame, 201U, 0);
        CHECK(UkeTouchFrameIsTouch(frame, (uke_u32)sizeof(frame)) == 1);
        CHECK(UkeTouchTrackProcessThp(&subCore, frame, subContacts, UKE_TOUCH_MAX_CONTACTS, &subCount) == 1);
        CHECK(subCore.HaveReference == 1U && subCount == 0U);

        BuildValidThpFrame(frame, 202U, 500);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        CHECK(UkeTouchTrackProcessThp(&subCore, frame, subContacts, UKE_TOUCH_MAX_CONTACTS, &subCount) == 1);
        CHECK(subCount == 0U);

        BuildValidThpFrame(frame, 203U, 500);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        CHECK(UkeTouchTrackProcessThp(&subCore, frame, subContacts, UKE_TOUCH_MAX_CONTACTS, &subCount) == 1);
        CHECK(subCount == 1U && subContacts[0].TipSwitch == 1U);
        /* Same weighted-centroid result as before the subtype gate (X 16262, Y 15620). */
        CHECK(subContacts[0].X > 16100U && subContacts[0].X < 16600U);
        CHECK(subContacts[0].Y > 14000U && subContacts[0].Y < 17000U);
    }

    /* 18. Full capture layout: 40-byte record + 5432 raw bytes; hand packet at raw 0x140 */
    {
        static uke_u8 capFrame[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
        static uke_u8 capture[UKE_TOUCH_PEN_CAPTURE_SIZE];
        static UKE_PEN_FRAME capRec;
        uke_u32 capSeq = 0U;
        uke_u32 capFlags;
        uke_u32 ci;

        for (ci = 0U; ci < (uke_u32)sizeof(capFrame); ++ci) {
            capFrame[ci] = (uke_u8)((ci * 13U) + 7U);
        }
        /* Keep the out-of-checksum tail zero so Flags is exactly VALID|HAND. */
        memset(capFrame + UKE_TOUCH_PEN_TAIL_OFFSET, 0, UKE_TOUCH_PEN_TAIL_LEN);
        capFrame[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        capFrame[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HOVER_OFFSET] = 0x01U;
        capFrame[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] = 0x34U;
        capFrame[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE + 1U] = 0x12U;

        capFlags = UkeTouchPenPublishFrame(&capRec, &capSeq, capFrame, (uke_u32)sizeof(capFrame), 0ULL);
        CHECK(capFlags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        CHECK(capRec.Flags == (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));

        memset(capture, 0xEE, sizeof(capture));
        memcpy(capture, &capRec, sizeof(capRec));
        memcpy(capture + UKE_TOUCH_PEN_FRAME_SIZE, capFrame, sizeof(capFrame));
        CHECK((uke_u32)sizeof(capRec) == UKE_TOUCH_PEN_FRAME_SIZE);
        CHECK((uke_u32)sizeof(capture) == UKE_TOUCH_PEN_CAPTURE_SIZE);
        CHECK(capture[UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] ==
              UKE_TOUCH_PEN_SUBTYPE_HAND);
        CHECK(capture[UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET] ==
              capFrame[UKE_TOUCH_PEN_HAND_OFFSET]);
        CHECK(capture[UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET +
                      UKE_TOUCH_PEN_HAND_HOVER_OFFSET] == 0x01U);
        CHECK(capture[UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET +
                      UKE_TOUCH_PEN_HAND_HEADER_SIZE] == 0x34U);
        CHECK(capture[UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET +
                      UKE_TOUCH_PEN_HAND_HEADER_SIZE + 1U] == 0x12U);
        CHECK(UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE ==
              UKE_TOUCH_PEN_FRAME_SIZE + 0x1078U);
        CHECK(UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE <=
              (uke_u32)sizeof(capture));
        CHECK(UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE +
              UKE_TOUCH_PEN_HAND_MATRIX_BYTES <=
              UKE_TOUCH_PEN_FRAME_SIZE + UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_SIZE);
    }

    /* 19. Dedicated latest-0x1D hand-capture cache (1.0.0.11 ABI v2 extension) */
    {
        static UKE_TOUCH_HAND_CAPTURE slot;
        static UKE_PEN_FRAME rec;
        static uke_u8 raw[UKE_TOUCH_PEN_RAW_FRAME_SIZE];
        uke_u32 seq = 10U;
        const uke_u64 t0 = 10000000ULL;

        CHECK(sizeof(UKE_TOUCH_HAND_CAPTURE) == (UKE_TOUCH_PEN_CAPTURE_SIZE + sizeof(UINT64)));
        CHECK(sizeof(UKE_TOUCH_HAND_CAPTURE) == 5480U);
        CHECK(offsetof(UKE_TOUCH_HAND_CAPTURE, Frame) == 0U);
        CHECK(offsetof(UKE_TOUCH_HAND_CAPTURE, Raw) == UKE_TOUCH_PEN_FRAME_SIZE);
        CHECK(offsetof(UKE_TOUCH_HAND_CAPTURE, InterruptTime100ns) == UKE_TOUCH_PEN_CAPTURE_SIZE);
        CHECK((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE == 0x00226410U);
        CHECK((uke_u32)IOCTL_UKE_TOUCH_TRIAL_P81C == 0x0022A414U);
        CHECK(UKE_PEN_INFO_FLAG_HAND_CAPTURE == 0x00000008U);
        CHECK(UKE_TOUCH_HAND_MAX_AGE_100NS == 500000ULL);

        /* IOCTL validation for GET_HAND_CAPTURE */
        CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE, 0U, 1) ==
              UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
        CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE,
                                       (uke_u32)sizeof(UKE_TOUCH_HAND_CAPTURE) - 1U, 1) ==
              UKE_TOUCH_PEN_IOCTL_BUFFER_TOO_SMALL);
        CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE,
                                       (uke_u32)sizeof(UKE_TOUCH_HAND_CAPTURE), 0) ==
              UKE_TOUCH_PEN_IOCTL_NOT_READY);
        CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE,
                                       (uke_u32)sizeof(UKE_TOUCH_HAND_CAPTURE), 1) ==
              UKE_TOUCH_PEN_IOCTL_OK);
        CHECK(UkeTouchPenValidateIoctl((uke_u32)IOCTL_UKE_TOUCH_GET_HAND_CAPTURE, 8192U, 1) ==
              UKE_TOUCH_PEN_IOCTL_OK);

        /* Empty/NULL safety */
        memset(&slot, 0, sizeof(slot));
        CHECK(UkeTouchHandCaptureReady(NULL, t0) == 0);
        CHECK(UkeTouchHandCaptureReady(&slot, t0) == 0);
        UkeTouchUpdateHandCapture(NULL, &rec, raw, t0);

        /* Touch frame (0x03) alone never populates LastHand */
        BuildValidThpFrame(raw, 300U, 0);
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 100ULL) == UKE_PEN_FRAME_FLAG_VALID);
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0);
        CHECK(UkeTouchHandCaptureReady(&slot, t0) == 0);

        /* First 0x1D hand frame populates LastHand with sequence=12 */
        raw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HOVER_OFFSET] = 1U;
        raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] = 0x5AU;
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 200ULL) ==
              (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        CHECK(UkeTouchPenFrameWithMode(rec.Flags, 0U) == rec.Flags);
        CHECK(UkeTouchPenFrameWithMode(rec.Flags, UKE_TOUCH_PEN_SWITCH_P81C) ==
              (rec.Flags | UKE_PEN_FRAME_FLAG_MODE_P81C));
        CHECK(UkeTouchPenFrameWithMode(rec.Flags, UKE_TOUCH_PEN_SWITCH_M80P) ==
              (rec.Flags | UKE_PEN_FRAME_FLAG_MODE_M80P));
        CHECK(UkeTouchPenFrameWithMode(UKE_PEN_FRAME_FLAG_VALID, UKE_TOUCH_PEN_SWITCH_P81C) ==
              UKE_PEN_FRAME_FLAG_VALID);
        CHECK(UkeTouchPenFrameWithMode(UKE_PEN_FRAME_FLAG_HAND, UKE_TOUCH_PEN_SWITCH_P81C) ==
              UKE_PEN_FRAME_FLAG_HAND);
        rec.Flags = UkeTouchPenFrameWithMode(rec.Flags, UKE_TOUCH_PEN_SWITCH_P81C);
        CHECK(rec.Sequence == 12U);
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0);
        CHECK(UkeTouchHandCaptureReady(&slot, t0) == 1);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + UKE_TOUCH_HAND_MAX_AGE_100NS) == 1);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + UKE_TOUCH_HAND_MAX_AGE_100NS + 1ULL) == 0);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 - 1ULL) == 0);
        CHECK(slot.Frame.Sequence == 12U);
        CHECK((slot.Frame.Flags & UKE_PEN_FRAME_FLAG_MODE_P81C) != 0U);
        CHECK(slot.Frame.Timestamp100ns == 200ULL);
        CHECK(slot.InterruptTime100ns == t0);
        CHECK(slot.Raw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] == UKE_TOUCH_PEN_SUBTYPE_HAND);
        CHECK(slot.Raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] == 0x5AU);

        /* Interleaved 0x03 touch & 0x11 posture frames advance main seq without clobbering LastHand */
        BuildValidThpFrame(raw, 301U, 400);
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 300ULL) == UKE_PEN_FRAME_FLAG_VALID);
        CHECK(rec.Sequence == 13U);
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0 + 80000ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 80000ULL) == 1);
        CHECK(slot.Frame.Sequence == 12U);
        CHECK(slot.InterruptTime100ns == t0);
        CHECK(slot.Raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] == 0x5AU);

        raw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_POSTURE;
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 400ULL) ==
              (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_POSTURE));
        CHECK(rec.Sequence == 14U);
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0 + 160000ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 160000ULL) == 1);
        CHECK(slot.Frame.Sequence == 12U);
        CHECK(slot.InterruptTime100ns == t0);

        /* Newer 0x1D hand frame overwrites LastHand with new sequence and timestamp */
        raw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] = 0xA5U;
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 500ULL) ==
              (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        CHECK(rec.Sequence == 15U);
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0 + 200000ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 200000ULL) == 1);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 200000ULL + UKE_TOUCH_HAND_MAX_AGE_100NS) == 1);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 200000ULL + UKE_TOUCH_HAND_MAX_AGE_100NS + 1ULL) == 0);
        CHECK(slot.Frame.Sequence == 15U);
        CHECK(slot.Frame.Timestamp100ns == 500ULL);
        CHECK(slot.InterruptTime100ns == t0 + 200000ULL);
        CHECK(slot.Raw[UKE_TOUCH_PEN_HAND_OFFSET + UKE_TOUCH_PEN_HAND_HEADER_SIZE] == 0xA5U);

        /* Invalid publish (D0Entry/D0Exit/ReleaseHardware) clears LastHand */
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, NULL, 0U, 600ULL) == 0U);
        UkeTouchUpdateHandCapture(&slot, NULL, NULL, 0ULL);
        CHECK(slot.Frame.Flags == 0U && slot.Frame.Sequence == 0U && slot.InterruptTime100ns == 0ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 200000ULL) == 0);

        /* Invalid record with Flags==0 also clears LastHand */
        raw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        CHECK(UkeTouchPenPublishFrame(&rec, &seq, raw, sizeof(raw), 700ULL) ==
              (UKE_PEN_FRAME_FLAG_VALID | UKE_PEN_FRAME_FLAG_HAND));
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0 + 300000ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 300000ULL) == 1);
        rec.Flags = 0U;
        UkeTouchUpdateHandCapture(&slot, &rec, raw, t0 + 300000ULL);
        CHECK(UkeTouchHandCaptureReady(&slot, t0 + 300000ULL) == 0);
    }

    /* 18. Persistent pen mode request, palm rejection window, disable plan & torn-frame checks */
    {
        UKE_TOUCH_PEN_MODE_REQ modeReq;
        UKE_TOUCH_PEN_INIT_PLAN disablePlan;
        uke_u8 handRaw[UKE_TOUCH_THP_FRAME_SIZE];
        uke_u32 en = 0U, sw = 0U;
        uke_u64 deadline;

        CHECK(sizeof(UKE_TOUCH_PEN_MODE_REQ) == 16U);
        CHECK(sizeof(UKE_TOUCH_PEN_ACTIVE_REQ) == 16U);
        CHECK((uke_u32)IOCTL_UKE_TOUCH_SET_PEN_MODE == 0x0022A418U);
        CHECK((uke_u32)IOCTL_UKE_TOUCH_SET_PEN_ACTIVE == 0x0022A41CU);

        memset(&modeReq, 0, sizeof(modeReq));
        CHECK(UkeTouchValidatePenModeReq(&modeReq, &en, &sw) == 0);
        modeReq.Size = sizeof(modeReq);
        modeReq.Version = UKE_TOUCH_PEN_ABI_VERSION;
        modeReq.Enable = 1U;
        modeReq.SwitchState = 0U;
        CHECK(UkeTouchValidatePenModeReq(&modeReq, &en, &sw) == 1);
        CHECK(en == 1U && sw == UKE_TOUCH_PEN_SWITCH_P81C);
        modeReq.SwitchState = UKE_TOUCH_PEN_SWITCH_M80P;
        CHECK(UkeTouchValidatePenModeReq(&modeReq, &en, &sw) == 1);
        CHECK(en == 1U && sw == UKE_TOUCH_PEN_SWITCH_M80P);
        modeReq.Enable = 0U;
        CHECK(UkeTouchValidatePenModeReq(&modeReq, &en, &sw) == 1);
        CHECK(en == 0U);

        UkeTouchPenBuildDisablePlan(0x11C400U, &disablePlan);
        CHECK(disablePlan.Count == 1U);
        CHECK(disablePlan.Steps[0].WireLen == 6U);
        CHECK(disablePlan.Steps[0].Wire[1] == 0xBFU && disablePlan.Steps[0].Wire[4] == 0x00U);

        deadline = UkeTouchComputePalmRejectDeadline(1000000ULL, 1U, 0U);
        CHECK(deadline == 1000000ULL + 2500000ULL);
        CHECK(UkeTouchPalmRejectActive(1000000ULL, deadline) == 1);
        CHECK(UkeTouchPalmRejectActive(deadline - 1ULL, deadline) == 1);
        CHECK(UkeTouchPalmRejectActive(deadline, deadline) == 0);
        CHECK(UkeTouchPalmRejectActive(1000000ULL, 0ULL) == 0);
        CHECK(UkeTouchComputePalmRejectDeadline(1000000ULL, 1U, 5000U) == 1000000ULL + 10000000ULL);
        CHECK(UkeTouchComputePalmRejectDeadline(1000000ULL, 0U, 5000U) == 1000000ULL + 3000000ULL);

        BuildValidThpFrame(handRaw, 400U, 0);
        handRaw[UKE_TOUCH_PEN_FRAME_SUBTYPE_OFFSET] = UKE_TOUCH_PEN_SUBTYPE_HAND;
        CHECK(UkeTouchIsPenHandFrameTorn(handRaw, sizeof(handRaw)) == 0);
        /* Corrupt outer crc complement */
        handRaw[UKE_TOUCH_THP_HDR_OFFSET + 12U] ^= 0x01U;
        CHECK(UkeTouchIsPenHandFrameTorn(handRaw, sizeof(handRaw)) == 1);
    }

    /* 19. Baseline poisoning protection & auto-rebaseline deadlock recovery (1.0.0.18) */
    {
        static UKE_TOUCH_TRACK_CORE blCore;
        UKE_TOUCH_CONTACT blContacts[UKE_TOUCH_MAX_CONTACTS];
        uke_u32 blCount = 0U;
        uke_u32 nodeIdx;
        uke_u32 fr;
        uke_u8 *mat = frame + UKE_TOUCH_THP_HDR_OFFSET + 64U;

        /* 19a. Negative-dip tear protection: 1 torn frame with half-screen 0 must not pull Reference[] down */
        UkeTouchTrackCoreReset(&blCore, 0U, 1U);
        BuildValidThpFrame(frame, 500U, 0);
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10000U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCore.HaveReference == 1U && blCount == 0U);

        BuildValidThpFrame(frame, 501U, 0);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), (nodeIdx < (UKE_TOUCH_NODES / 2U)) ? 0U : 10000U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCore.Reference[0] == 10000);
        CHECK(blCore.Reference[UKE_TOUCH_NODES - 1U] == 10000);

        BuildValidThpFrame(frame, 502U, 0);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10000U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCount == 0U);

        /* 19b. Quiet drift clamping: +180 quiet frame moves Reference[] by at most +4 (not 180/32=5) */
        BuildValidThpFrame(frame, 503U, 0);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10180U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCore.Reference[0] == 10004);

        /* 19c. Global baseline jump deadlock recovery: 9600 baseline -> 10007 +/- 40 flat noise */
        UkeTouchTrackCoreReset(&blCore, 0U, 1U);
        BuildValidThpFrame(frame, 510U, 0);
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 9600U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCore.HaveReference == 1U && blCount == 0U);

        for (fr = 0U; fr < 8U; ++fr) {
            BuildValidThpFrame(frame, (uke_u16)(511U + fr), 0);
            frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
            for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
                uke_i32 ripple = (uke_i32)((nodeIdx * 17U + fr * 7U) % 81U) - 40;
                WriteLe16(mat + (nodeIdx * 2U), (uke_u16)(10007 + ripple));
            }
            CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        }
        CHECK(blCount == 0U);
        CHECK(blCore.Reference[0] >= 9967 && blCore.Reference[0] <= 10047);
        BuildValidThpFrame(frame, 520U, 0);
        frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10007U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        CHECK(blCount == 0U);

        /* 19d. Partial poisoned baseline (100 nodes at 9600) with flat 10007 +/- 40 recovers in 8 frames */
        UkeTouchTrackCoreReset(&blCore, 0U, 1U);
        BuildValidThpFrame(frame, 530U, 0);
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10000U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        for (nodeIdx = 0U; nodeIdx < 100U; ++nodeIdx) {
            blCore.Reference[nodeIdx] = 9600;
        }
        for (fr = 0U; fr < 8U; ++fr) {
            BuildValidThpFrame(frame, (uke_u16)(531U + fr), 0);
            frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
            for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
                uke_i32 ripple = (uke_i32)((nodeIdx * 13U + fr * 5U) % 81U) - 40;
                WriteLe16(mat + (nodeIdx * 2U), (uke_u16)(10007 + ripple));
            }
            CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        }
        CHECK(blCount == 0U);
        CHECK(blCore.Reference[0] >= 9967 && blCore.Reference[0] <= 10047);

        /* 19e. No false re-baseline during a 30-frame localized finger hold */
        UkeTouchTrackCoreReset(&blCore, 0U, 1U);
        BuildValidThpFrame(frame, 550U, 0);
        for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
            WriteLe16(mat + (nodeIdx * 2U), 10000U);
        }
        CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
        for (fr = 0U; fr < 30U; ++fr) {
            uke_i32 dr, dc;
            BuildValidThpFrame(frame, (uke_u16)(551U + fr), 0);
            frame[UKE_TOUCH_THP_HDR_OFFSET + 24U] = 4U;
            for (nodeIdx = 0U; nodeIdx < UKE_TOUCH_NODES; ++nodeIdx) {
                WriteLe16(mat + (nodeIdx * 2U), 10000U);
            }
            for (dr = -1; dr <= 1; ++dr) {
                for (dc = -1; dc <= 1; ++dc) {
                    uke_u32 idx = ((15U + (uke_u32)dr) * UKE_TOUCH_COLS) + (25U + (uke_u32)dc);
                    uke_u16 add = (dr == 0 && dc == 0) ? 600U : 250U;
                    WriteLe16(mat + (idx * 2U), (uke_u16)(10000U + add));
                }
            }
            CHECK(UkeTouchTrackProcessThp(&blCore, frame, blContacts, UKE_TOUCH_MAX_CONTACTS, &blCount) == 1);
            if (fr >= 1U) {
                CHECK(blCount == 1U && blContacts[0].TipSwitch == 1U);
            }
        }
        CHECK(blCore.Reference[(15U * UKE_TOUCH_COLS) + 25U] == 10000);
    }

    CHECK(UkeTouchPenCaptureNotice(1, 1) == UKE_TOUCH_PEN_NOTIFY_HAND);
    CHECK(UkeTouchPenCaptureNotice(1, 0) == UKE_TOUCH_PEN_NOTIFY_OTHER);
    CHECK(UkeTouchPenCaptureNotice(0, 1) == UKE_TOUCH_PEN_NOTIFY_INVALID);
    TestPalmCancellationAndSlotBudget();
    printf("UKE_TOUCH_HID_HOST_TEST=PASS (%u assertions)\n", g_UkeTouchChecks);
    return 0;
}
