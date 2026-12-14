/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "uke_kbd_proto.h"

static void TestIdleRecoveryGate(int *passCount, int *failCount)
{
    int ok;

    unsigned misses = 0U;
    unsigned i;
    assert(UkeKbdSlateAttemptDue(0U, 10000000ULL, 2500000ULL));
    for (i = 1U; i < 4U; ++i) {
        assert(!UkeKbdSlateAttemptDue(1U, 10000000ULL, i * 2500000ULL));
    }
    assert(UkeKbdSlateAttemptDue(1U, 10000000ULL, 10000000ULL));
    assert(UkeKbdSlateAttemptDue(1U, 0ULL, 10000001ULL));
    for (i = 0U; i < 12U; ++i) {
        assert(UkeKbdElapsedSeconds(100ULL, 100ULL + i * 2500000ULL) < 3U);
    }
    assert(UkeKbdElapsedSeconds(100ULL, 30000100ULL) == 3U);
    assert(UkeKbdElapsedSeconds(0ULL, 90000100ULL) == 0U);
    assert(UkeKbdElapsedSeconds(101ULL, 100ULL) == 0U);
    assert(UkeKbdLiveHall(1U, 0U, &misses));
    for (i = 0U; i < 3U; ++i) assert(UkeKbdLiveHall(99U, 1U, &misses));
    assert(!UkeKbdLiveHall(99U, 1U, &misses));
    assert(UkeKbdLiveHall(1U, 0U, &misses) && misses == 0U);
    assert(!UkeKbdLiveHall(2U, 1U, &misses));

    /* Idle keyboard on a live link must never arm recovery. */
    ok = (UkeKbdIdleRecoveryArmed(1, 1, 0, 0U, 0U) == UKE_KBD_IDLE_REC_NONE) &&
         (UkeKbdIdleRecoveryArmed(1, 1, 0, UKE_KBD_IDLE_LINK_SILENT_SECONDS - 1U, 0U) == UKE_KBD_IDLE_REC_NONE);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* A dropped Auth bit only arms after the debounce window. */
    ok = (UkeKbdIdleRecoveryArmed(1, 1, 1, 0U, UKE_KBD_IDLE_AUTH_LOST_SECONDS - 1U) == UKE_KBD_IDLE_REC_NONE) &&
         (UkeKbdIdleRecoveryArmed(1, 1, 1, 0U, UKE_KBD_IDLE_AUTH_LOST_SECONDS) == UKE_KBD_IDLE_REC_ARM);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* A silent link arms regardless of the Auth bit. */
    ok = (UkeKbdIdleRecoveryArmed(1, 1, 0, UKE_KBD_IDLE_LINK_SILENT_SECONDS, 0U) == UKE_KBD_IDLE_REC_ARM) &&
         (UkeKbdIdleRecoveryArmed(1, 1, 1, UKE_KBD_IDLE_LINK_SILENT_SECONDS, 0U) == UKE_KBD_IDLE_REC_ARM);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* Disconnected pogo or unfinished host init never arms. */
    ok = (UkeKbdIdleRecoveryArmed(0, 1, 1, 999U, 999U) == UKE_KBD_IDLE_REC_NONE) &&
         (UkeKbdIdleRecoveryArmed(1, 0, 1, 999U, 999U) == UKE_KBD_IDLE_REC_NONE);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* Recovery step: an in-flight attempt or an unexpired interval never acts. */
    ok = (UkeKbdIdleRecoveryStep(1, 1, 0) == UKE_KBD_IDLE_ACTION_NONE) &&
         (UkeKbdIdleRecoveryStep(0, 0, 0) == UKE_KBD_IDLE_ACTION_NONE);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* First attempts only re-authenticate; the failure streak escalates to one MCU reset. */
    ok = (UkeKbdIdleRecoveryStep(0, 1, 0) == UKE_KBD_IDLE_ACTION_REAUTH) &&
         (UkeKbdIdleRecoveryStep(0, 1, UKE_KBD_IDLE_RESET_AFTER_FAILURES - 1) == UKE_KBD_IDLE_ACTION_REAUTH) &&
         (UkeKbdIdleRecoveryStep(0, 1, UKE_KBD_IDLE_RESET_AFTER_FAILURES) == UKE_KBD_IDLE_ACTION_RESET);
    if (ok) { (*passCount)++; } else { (*failCount)++; }
}

static void TestIdleSettlePartialReplies(int *passCount, int *failCount)
{
    int pending = 0;
    int failures = 0;
    int authCompleted = 0;
    int action = UKE_KBD_IDLE_ACTION_NONE;
    int ok;
    int i;

    /*
     * A partial AUTH_START reply refreshes LastLinkActivityTick and disarms the
     * gate without authenticating. The in-flight attempt and the failure streak
     * must survive that traffic, otherwise repeated partial replies never reach
     * the two-failure MCU reset threshold.
     */
    for (i = 0; i < 3; ++i) {
        failures = UkeKbdIdleSettle(1, pending, 1, authCompleted, failures, &pending);
        action = UkeKbdIdleRecoveryStep(pending, 1, failures);
        pending = 1;       /* the re-auth attempt is now in flight */
        authCompleted = 0; /* step 3 never completed */
        failures = UkeKbdIdleSettle(0, pending, 1, authCompleted, failures, &pending);
    }

    ok = (failures >= (int)UKE_KBD_IDLE_RESET_AFTER_FAILURES) &&
         (action == UKE_KBD_IDLE_ACTION_RESET) && (pending == 1);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* A partial reply alone must never clear the streak or the in-flight marker. */
    failures = UkeKbdIdleSettle(0, 1, 1, 0, 1, &pending);
    ok = (failures == 1) && (pending == 1);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* Real authentication recovery clears both. */
    failures = UkeKbdIdleSettle(0, 1, 1, 1, 2, &pending);
    ok = (failures == 0) && (pending == 0);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* An armed sample resolves an in-flight attempt as exactly one failure. */
    failures = UkeKbdIdleSettle(1, 1, 1, 0, 0, &pending);
    ok = (failures == 1) && (pending == 0);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* The timer may run repeatedly while the read worker is queued or blocked. */
    failures = 0;
    pending = 1;
    for (i = 0; i < 4; ++i) {
        failures = UkeKbdIdleSettle(1, pending, 0, 0, failures, &pending);
    }
    ok = (failures == 0) && (pending == 1) &&
         (UkeKbdIdleRecoveryStep(pending, 1, failures) == UKE_KBD_IDLE_ACTION_NONE);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    failures = UkeKbdIdleSettle(1, pending, 1, 0, failures, &pending);
    ok = (failures == 1) && (pending == 0);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* Completion wins even if the last status frame still predates auth. */
    failures = UkeKbdIdleSettle(1, 1, 0, 1, 1, &pending);
    ok = (failures == 0) && (pending == 0);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* A subsequent fresh status with Auth clear remains observable as a loss. */
    ok = (UkeKbdStatusAfterAuth(0x23U) == 0x27U) &&
         ((UkeKbdStatusAfterAuth(0x23U) & 0x04U) != 0U) &&
         ((0x23U & 0x04U) == 0U);
    if (ok) { (*passCount)++; } else { (*failCount)++; }
}

static void TestReauthRequestParse(int *passCount, int *failCount)
{
    uke_u8 frame[UKE_KBD_I2C_READ_LEN];
    UKE_KBD_PARSED_REPORT rep;
    UKE_KBD_VENDOR_INFO vi;
    uke_u32 off;
    int ok;

    /* 0x38 0x80 0x24 with 0x64 = explicit REAUTH request. */
    memset(frame, 0, sizeof(frame));
    memset(&vi, 0, sizeof(vi));
    frame[0] = 0x57U; frame[1] = 0x40U; frame[2] = 0x39U;
    frame[3] = 0x22U; frame[4] = 0x31U; frame[5] = 0x38U; frame[6] = 0x80U;
    frame[7] = 0x24U; frame[8] = 0x01U; frame[9] = 0x64U;
    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    ok = (UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vi) == 0) &&
         (vi.HasReauthRequest == 1U) && (vi.ReauthRequestVal == 0x64U);
    if (ok) { (*passCount)++; } else { (*failCount)++; }

    /* 0x38 0x80 0x24 with 0x01 = explicit INIT request. */
    memset(frame, 0, sizeof(frame));
    memset(&vi, 0, sizeof(vi));
    frame[0] = 0x57U; frame[1] = 0x40U; frame[2] = 0x39U;
    frame[3] = 0x22U; frame[4] = 0x31U; frame[5] = 0x38U; frame[6] = 0x80U;
    frame[7] = 0x24U; frame[8] = 0x01U; frame[9] = 0x01U;
    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    ok = (UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vi) == 0) &&
         (vi.HasReauthRequest == 1U) && (vi.ReauthRequestVal == 0x01U);
    if (ok) { (*passCount)++; } else { (*failCount)++; }
    frame[9] = 0xFFU;
    memset(&vi, 0, sizeof(vi));
    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    (void)UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vi);
    assert(!vi.HasReauthRequest);
    frame[9] = 0x64U;
    frame[8] = 0U;
    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    (void)UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vi);
    assert(!vi.HasReauthRequest);
}

static void TestInputRelease(void)
{
    const uke_u8 keyboard[UKE_KBD_REPORT_LEN_KBD] = { UKE_KBD_REPORT_ID_KBD, 0x02U, 0U, 0x04U };
    const uke_u8 keyboardUp[UKE_KBD_REPORT_LEN_KBD] = { UKE_KBD_REPORT_ID_KBD };
    const uke_u8 consumer[UKE_KBD_REPORT_LEN_CONS] = { UKE_KBD_REPORT_ID_CONS, 0xE9U, 0U };
    const uke_u8 mouse[UKE_KBD_REPORT_LEN_MOUSE] = { UKE_KBD_REPORT_ID_MOUSE, 1U, 9U };
    const uke_u8 moveOnly[UKE_KBD_REPORT_LEN_MOUSE] = { UKE_KBD_REPORT_ID_MOUSE, 0U, 9U };
    const uke_u8 ptp[UKE_KBD_REPORT_LEN_TP_PTP] = {
        UKE_KBD_REPORT_ID_TP, 1U, 3U, 7U, 0x43U, 0x01U, 4U, 1U,
        1U, 9U, 0U, 0U, 0U, 0U, 3U, 12U, 3U, 2U, 8U, 1U, 3U, 0U, 0U,
    };
    const uke_u8 ptpUp[UKE_KBD_REPORT_LEN_TP_PTP] = {
        UKE_KBD_REPORT_ID_TP, 0U, 1U, 7U, 0x43U, 0x01U, 4U, 1U,
        1U, 12U, 3U, 2U, 8U, 1U, 0U, 0U, 0U, 0U, 0U, 0U, 2U, 0x34U, 0x12U,
    };
    const uke_u8 buttonOnly[UKE_KBD_REPORT_LEN_TP_PTP] = { UKE_KBD_REPORT_ID_TP, 1U };
    uke_u8 out[UKE_KBD_REPORT_LEN_TP_PTP];

    assert(UkeKbdBuildInputRelease(keyboard, sizeof(keyboard), 0U, out, sizeof(out)) &&
           memcmp(out, keyboardUp, sizeof(keyboardUp)) == 0);
    assert(UkeKbdBuildInputRelease(consumer, sizeof(consumer), 0U, out, sizeof(out)) &&
           out[0] == UKE_KBD_REPORT_ID_CONS && out[1] == 0U && out[2] == 0U);
    assert(UkeKbdBuildInputRelease(mouse, sizeof(mouse), 0U, out, sizeof(out)) &&
           out[0] == UKE_KBD_REPORT_ID_MOUSE && out[1] == 0U && out[2] == 0U);
    assert(!UkeKbdBuildInputRelease(moveOnly, sizeof(moveOnly), 0U, out, sizeof(out)));
    assert(UkeKbdBuildInputRelease(ptp, sizeof(ptp), 0x1234U, out, sizeof(out)) &&
           memcmp(out, ptpUp, sizeof(ptpUp)) == 0);
    assert(UkeKbdBuildInputRelease(buttonOnly, sizeof(buttonOnly), 0U, out, sizeof(out)) &&
           out[1] == 0U && out[20] == 0U);
    assert(!UkeKbdBuildInputRelease(ptpUp, sizeof(ptpUp), 0U, out, sizeof(out)));
    assert(!UkeKbdBuildInputRelease(ptp, sizeof(ptp) - 1U, 0U, out, sizeof(out)) &&
           !UkeKbdBuildInputRelease(ptp, sizeof(ptp), 0U, out, sizeof(out) - 1U));
}

static void TestNanosicAuditExtensions(int *passCount, int *failCount)
{
    uke_u8 frame[UKE_KBD_I2C_READ_LEN];
    uke_u8 cmd[UKE_KBD_I2C_CMD_WRITE_LEN];
    UKE_KBD_PARSED_REPORT rep;
    UKE_KBD_VENDOR_INFO vinfo;
    uke_u32 off;
    int got;
    uke_u32 i;

    /* 1. ValidateFrameHeader: bit7 masked 0xD7 + valid subtype 0x4A/0x5B/0x6C */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    frame[0] = 0xD7U;
    frame[2] = 0x4AU;
    frame[3] = 0x05U;
    if (UkeKbdValidateFrameHeader(frame, 12U) == 1 &&
        UkeKbdValidateFrameHeader(frame, 3U) == 0) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 1b. ROM bootloader (0x5C) frame classification, 0x57 control, short read */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    frame[0] = 0x5CU;
    frame[1] = 0x04U;
    frame[2] = 0x00U;
    frame[3] = 0xC8U;
    if (UkeKbdIsBootloaderFrame(frame, sizeof(frame)) == 1 &&
        UkeKbdIsBootloaderFrame(frame, UKE_KBD_I2C_FRAME_HDR_LEN) == 0) {
        for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
        frame[0] = 0x57U;
        frame[2] = 0x39U;
        if (UkeKbdIsBootloaderFrame(frame, sizeof(frame)) == 0) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }
    } else {
        (*failCount)++;
    }

    /* 1c. Two consecutive 0x5C frames inside 2 s confirm a ROM bootloader */
    {
        const uke_u64 t0 = 10000000ULL; /* 1 s in 100 ns units */
        const uke_u64 win = UKE_KBD_BOOTLOADER_CONFIRM_WINDOW_100NS;
        uke_u64 lastTick = 0ULL;
        uke_u32 streak = 0U;
        int ok = 1;

        /* A single 0x5C frame is a retryable abort, not a bootloader. */
        ok &= (UkeKbdNoteBootloaderFrame(&lastTick, &streak, t0) == 0 && streak == 1U);
        /* The second frame inside the window confirms it. */
        ok &= (UkeKbdNoteBootloaderFrame(&lastTick, &streak, t0 + win) == 1 && streak == 2U);
        /* One tick past the window restarts the chain without confirming. */
        ok &= (UkeKbdNoteBootloaderFrame(&lastTick, &streak, t0 + (2U * win) + 1U) == 0 && streak == 1U);
        /* Any non-0x5C frame clears the chain. */
        UkeKbdClearBootloaderFrameStreak(&streak, &lastTick);
        ok &= (streak == 0U && lastTick == 0ULL);
        ok &= (UkeKbdNoteBootloaderFrame(&lastTick, &streak, t0 + (3U * win)) == 0 && streak == 1U);
        /* NULL arguments are rejected, not dereferenced. */
        ok &= (UkeKbdNoteBootloaderFrame(0, &streak, 0ULL) == 0);

        if (ok) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }
    }

    /* 2. Multi-packet frame: Consumer (0x06, wire 5B -> HID 3B) + KBD (0x05, 9B) + Mouse (0x02, 8B) + TP (0x19, 21B) */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    frame[0] = 0x57U;
    frame[1] = 0x2CU;
    frame[2] = 0x39U;
    /* Consumer at offset 3 (wire stride 5B, report len 3B) */
    frame[3] = 0x06U; frame[4] = 0xE9U; frame[5] = 0x00U; frame[6] = 0xAAU; frame[7] = 0xBBU;
    /* Keyboard at offset 8 (9B) */
    frame[8] = 0x05U; frame[9] = 0x02U; frame[11] = 0x04U;
    /* Mouse at offset 17 (8B) */
    frame[17] = 0x02U; frame[18] = 0x01U; frame[19] = 0x0AU;
    /* Touchpad at offset 25 (21B -> ends at 46, followed by 0x00 padding) */
    frame[25] = 0x19U; frame[26] = 0x01U; frame[45] = 0x01U;

    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got && rep.ReportId == 0x06U && rep.ReportLength == 3U && rep.Data[1] == 0xE9U && off == 8U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got && rep.ReportId == 0x05U && rep.ReportLength == 9U && rep.Data[3] == 0x04U && off == 17U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got && rep.ReportId == 0x02U && rep.ReportLength == 8U && rep.Data[2] == 0x0AU && off == 25U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got && rep.ReportId == 0x19U && rep.ReportLength == 21U && rep.Data[20] == 0x01U && off == 46U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got == 0) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 3. Vendor packets (0x22 16B Pogo+Hall, 0x23 32B Version) skipped + decoded, trailing KBD extracted */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    for (i = 0U; i < sizeof(vinfo); ++i) ((uke_u8 *)&vinfo)[i] = 0U;
    frame[0] = 0x57U;
    frame[2] = 0x5BU;
    /* Pogo vendor 0x22 at offset 3 (16B): sub[2..4]={0x38,0x80,0xA2}, sub[9]=0x43 (Conn=1,PogoOk=1,Pwr=1) */
    frame[3] = 0x22U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0xA2U; frame[12] = 0x43U;
    /* Hall vendor 0x22 at offset 19 (16B): sub[2..4]={0x38,0x80,0xA4}, sub[8]=0x01 (Near) */
    frame[19] = 0x22U; frame[21] = 0x38U; frame[22] = 0x80U; frame[23] = 0xA4U; frame[27] = 0x01U;
    /* Version vendor 0x23 at offset 35 (32B): sub[2..4]={0x18,0x80,0x01}, sub[7..10]="V1.2" */
    frame[35] = 0x23U; frame[37] = 0x18U; frame[38] = 0x80U; frame[39] = 0x01U;
    frame[42] = 'V'; frame[43] = '1'; frame[44] = '.'; frame[45] = '2';

    off = UKE_KBD_I2C_FRAME_HDR_LEN;
    got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &vinfo);
    if (got == 0 &&
        vinfo.HasPogoStatus && vinfo.Connected && vinfo.PogoOk && vinfo.Power &&
        vinfo.HasHallStatus && vinfo.HallNear &&
        vinfo.HasFwVersion && vinfo.FwVersionHdr == 0x322E3156U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 4. Vendor 0x22 before KBD 0x05 still yields KBD via single-packet wrapper & frame iterator */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    frame[0] = 0x57U; frame[2] = 0x6CU;
    frame[3] = 0x22U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0xA2U; frame[12] = 0x01U;
    frame[19] = 0x05U; frame[22] = 0x28U; /* Enter */
    if (UkeKbdParseI2cPacket(frame, sizeof(frame), &rep) && rep.ReportId == 0x05U && rep.Data[3] == 0x28U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 5. Truncated Consumer fallback (6B total frame) and truncated vendor/HID rejection */
    for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
    frame[0] = 0x57U; frame[2] = 0x39U;
    frame[3] = 0x06U; frame[4] = 0xCDU; frame[5] = 0x00U;
    if (UkeKbdParseI2cPacket(frame, 6U, &rep) && rep.ReportId == 0x06U && rep.ReportLength == 3U && rep.Data[1] == 0xCDU) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
    frame[3] = 0x22U;
    if (UkeKbdParseI2cPacket(frame, 10U, &rep) == 0) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 6. Exact 67B Nanosic_803_firmware_version_read + Nanosic_i2c_write command layout */
    for (i = 0U; i < sizeof(cmd); ++i) cmd[i] = 0xFFU;
    UkeKbdBuildVersionQueryCmd(cmd, sizeof(cmd));
    if (cmd[0] == 0x4CU && cmd[1] == 0x32U && cmd[2] == 0x00U &&
        cmd[3] == 0x4FU && cmd[4] == 0x30U && cmd[5] == 0x80U &&
        cmd[6] == 0x18U && cmd[7] == 0x01U && cmd[8] == 0x00U &&
        cmd[9] == 0x18U && cmd[10] == 0x00U && cmd[66] == 0x00U) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }

    /* 7. Vendor 0x24 / 0x26 invokes specified_packets_detect semantics and halts parsing */
    {
        UKE_KBD_VENDOR_INFO v24;
        UKE_KBD_VENDOR_INFO v26;
        for (i = 0U; i < sizeof(frame); ++i) frame[i] = 0U;
        for (i = 0U; i < sizeof(v24); ++i) {
            ((uke_u8 *)&v24)[i] = 0U;
            ((uke_u8 *)&v26)[i] = 0U;
        }
        frame[0] = 0x57U; frame[2] = 0x39U;
        frame[3] = 0x24U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0xA2U; frame[12] = 0x43U;
        frame[20] = 0x05U; frame[23] = 0x28U; /* Must NOT be parsed after 0x24 */
        off = UKE_KBD_I2C_FRAME_HDR_LEN;
        got = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off, &rep, &v24);

        frame[3] = 0x26U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0xA4U; frame[11] = 0x01U;
        {
            uke_u32 off2 = UKE_KBD_I2C_FRAME_HDR_LEN;
            int got2 = UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off2, &rep, &v26);
            if (got == 0 && off == sizeof(frame) && v24.HasPogoStatus && v24.Connected &&
                got2 == 0 && off2 == sizeof(frame) && v26.HasHallStatus && v26.HallNear) {
                (*passCount)++;
            } else {
                (*failCount)++;
            }
        }
    }
    {
        /* 8. Nanosic 803 ROM bootloader image validation, checksum, header & data packets */
        static uke_u8 fakeFw[UKE_KBD_FW_SLICE_OFFSET + UKE_KBD_FW_HDR_LEN + 600U];
        const uke_u8 *slice = 0;
        uke_u32 binLen = 0U;
        uke_u8 hdrPkt[UKE_KBD_BOOT_HDR_I2C_LEN];
        uke_u8 datPkt[UKE_KBD_BOOT_DATA_I2C_LEN];
        uke_u32 chunkLen = 0U;
        uke_u8 sum8 = 0U;

        memset(fakeFw, 0, sizeof(fakeFw));
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 0] = 0x4EU;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 1] = 0x41U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 2] = 0x4EU;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 3] = 0x4FU;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 21] = 0x11U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 30] = 0x22U;
        /* binLen = 600 (0x00000258) at slice+48 */
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 48] = 0x58U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 49] = 0x02U;
        /* Put two known 32-bit words at payload start: 0x04030201 + 0x08070605 = 0x0C0A0806 */
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 64] = 0x01U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 65] = 0x02U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 66] = 0x03U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 67] = 0x04U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 68] = 0x05U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 69] = 0x06U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 70] = 0x07U;
        fakeFw[UKE_KBD_FW_SLICE_OFFSET + 71] = 0x08U;

        if (UkeKbdValidateFwImage(fakeFw, (uke_u32)sizeof(fakeFw), &slice, &binLen) == 1 &&
            slice == (fakeFw + UKE_KBD_FW_SLICE_OFFSET) && binLen == 600U &&
            UkeKbdComputeBootChecksum32(slice + 64U, binLen) == 0x0C0A0806U) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }

        if (UkeKbdBuildBootHeaderPkt(slice, binLen, hdrPkt, sizeof(hdrPkt)) == 1 &&
            hdrPkt[0] == 0x5CU && hdrPkt[1] == 0x06U && hdrPkt[2] == 0x4EU &&
            hdrPkt[9] == 0x40U && hdrPkt[10] == 0x81U &&
            hdrPkt[11] == 0x45U && hdrPkt[12] == 0x23U &&
            hdrPkt[15] == 0x40U &&
            hdrPkt[19] == 0x58U && hdrPkt[20] == 0x02U &&
            hdrPkt[23] == 0x11U && hdrPkt[32] == 0x22U &&
            hdrPkt[54] == 0x06U && hdrPkt[55] == 0x08U && hdrPkt[56] == 0x0AU && hdrPkt[57] == 0x0CU) {
            for (i = 2U; i < 65U; ++i) sum8 = (uke_u8)(sum8 + hdrPkt[i]);
            if (hdrPkt[65] == sum8) {
                (*passCount)++;
            } else {
                (*failCount)++;
            }
        } else {
            (*failCount)++;
        }

        if (UkeKbdBuildBootDataPkt(slice + 64U, binLen, 0U, datPkt, sizeof(datPkt), &chunkLen) == 1 &&
            chunkLen == 503U && datPkt[0] == 0x5CU && datPkt[1] == 0x07U &&
            datPkt[2] == 0x00U && datPkt[5] == 0x00U &&
            datPkt[8] == 0x01U && datPkt[9] == 0xF7U &&
            datPkt[10] == 0x01U && datPkt[13] == 0x04U &&
            UkeKbdBuildBootDataPkt(slice + 64U, binLen, 503U, datPkt, sizeof(datPkt), &chunkLen) == 1 &&
            chunkLen == 97U && datPkt[4] == 0x01U && datPkt[5] == 0xF7U && datPkt[9] == 97U) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }
    }

    /* 9. Nanosic host power/touchpad/status/version/backlight commands & A2/01 vendor decoding */
    {
        uke_u8 hcmd[UKE_KBD_I2C_CMD_WRITE_LEN];
        UKE_KBD_VENDOR_INFO vi2;
        uke_u32 off2;
        int ok = 1;

        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x31U, 0x38U, 0x25U, 0x01U) == 1 && hcmd[10] == 0x5EU);
        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x31U, 0x38U, 0x25U, 0x00U) == 1 && hcmd[10] == 0x5DU);
        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x31U, 0x38U, 0x21U, 0x01U) == 1 && hcmd[10] == 0x5AU);
        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x31U, 0x38U, 0xA1U, 0x01U) == 1 && hcmd[10] == 0xDAU);
        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x30U, 0x38U, 0x01U, 0x00U) == 1 && hcmd[10] == 0x38U);
        ok &= (UkeKbdBuildHostCmd1(hcmd, sizeof(hcmd), 0x31U, 0x38U, 0x23U, 0x3CU) == 1 && hcmd[10] == 0x97U);

        memset(frame, 0, sizeof(frame));
        memset(&vi2, 0, sizeof(vi2));
        frame[0] = 0x57U; frame[2] = 0x39U;
        /* A2 Pogo status = 0x33 -> Connected=1, PogoOk=1, ScreenActive=1, Power=1 */
        frame[3] = 0x23U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0xA2U; frame[12] = 0x33U;
        /* Kbd/TP version at offset 35: 0x0139 / 0x0008 */
        frame[35] = 0x23U; frame[37] = 0x38U; frame[38] = 0x80U; frame[39] = 0x01U;
        frame[41] = 0x39U; frame[42] = 0x01U; frame[43] = 0x08U; frame[44] = 0x00U;
        off2 = UKE_KBD_I2C_FRAME_HDR_LEN;
        (void)UkeKbdParseI2cFrameNext(frame, sizeof(frame), &off2, &rep, &vi2);
        ok &= (vi2.HasPogoStatus && vi2.PogoRawStatus == 0x33U && vi2.Connected && vi2.PogoOk && vi2.Power && vi2.ScreenActive);
        ok &= (vi2.HasKbdVersion && vi2.KbdVersion == 0x0139U && vi2.TpVersion == 0x0008U);

        if (ok) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }
    }
    /* 10. PTP ScanTime, Feature 0x19/0x1B/0x1C, Touchpad->Mouse synth & CapsLock LED parser */
    {
        uke_u8 rawTp[21];
        uke_u8 ptpOut[UKE_KBD_REPORT_LEN_TP_PTP];
        uke_u8 mouseOut[UKE_KBD_REPORT_LEN_MOUSE];
        uke_u8 tapClick = 0U;
        UKE_KBD_TP_MOUSE_STATE st;
        uke_u8 fbuf[UKE_KBD_TP_FEATURE_LEN];
        uke_u32 flen = 0U;
        uke_u8 caps = 0U;
        uke_u8 led2[2] = { 0x05U, 0x02U };
        uke_u8 ledOff[2] = { 0x05U, 0x00U };
        uke_u8 led1[1] = { 0x02U };
        int ok = 1;

        memset(rawTp, 0, sizeof(rawTp));
        rawTp[0] = 0x19U;
        rawTp[2] = 0x07U; rawTp[3] = 0x01U; /* Tip|InRange|Conf, cid=1 */
        rawTp[4] = 0x64U; rawTp[5] = 0x00U; /* x=100 */
        rawTp[6] = 0xC8U; rawTp[7] = 0x00U; /* y=200 */
        rawTp[20] = 0x01U;

        ok &= (UkeKbdBuildPtpReport(rawTp, 0x1234U, ptpOut, sizeof(ptpOut)) == 1 &&
               ptpOut[0] == 0x19U && ptpOut[1] == 0x00U &&
               ptpOut[2] == 0x03U && ptpOut[3] == 0x01U &&
               ptpOut[20] == 0x01U && ptpOut[21] == 0x34U && ptpOut[22] == 0x12U);

        ok &= (UkeKbdBuildFeatureReport(0x1DU, 0x03U, 0x03U, fbuf, sizeof(fbuf), &flen) == 1 &&
               flen == 2U && fbuf[0] == 0x1DU && fbuf[1] == 0x03U);
        ok &= (UkeKbdBuildFeatureReport(0x1EU, 0x03U, 0x03U, fbuf, sizeof(fbuf), &flen) == 1 &&
               flen == 257U && fbuf[0] == 0x1EU && fbuf[1] == 0xFCU && fbuf[256] == 0xCCU);
        ok &= (UkeKbdBuildFeatureReport(0x1BU, 0x03U, 0x03U, fbuf, sizeof(fbuf), &flen) == 1 &&
               flen == 2U && fbuf[0] == 0x1BU && fbuf[1] == 0x03U);
        ok &= (UkeKbdBuildFeatureReport(0x1CU, 0x00U, 0x03U, fbuf, sizeof(fbuf), &flen) == 1 &&
               flen == 2U && fbuf[0] == 0x1CU && fbuf[1] == 0x03U);

        memset(&st, 0, sizeof(st));
        /* Touch down at t=100ms (x=100, y=200) -> no movement yet */
        ok &= (UkeKbdSynthMouseFromTp(&st, rawTp, 100U, mouseOut, &tapClick) == 0 && tapClick == 0U);
        /* Move to x=108 (+8 -> dx=12), y=208 (+8 -> dy=8) at t=110ms (pure linear 1:1 isotropic) */
        rawTp[4] = 108U; rawTp[6] = 208U;
        ok &= (UkeKbdSynthMouseFromTp(&st, rawTp, 110U, mouseOut, &tapClick) == 1 &&
               mouseOut[0] == 0x02U && mouseOut[1] == 0x00U &&
               mouseOut[2] == 12U && mouseOut[3] == 0U &&
               mouseOut[4] == 8U && mouseOut[5] == 0U);
        /* Fast swipe to x=128 (+20 -> dx=30), y=228 (+20 -> dy=20) at t=115ms (no acceleration jump) */
        rawTp[4] = 128U; rawTp[6] = 228U;
        ok &= (UkeKbdSynthMouseFromTp(&st, rawTp, 115U, mouseOut, &tapClick) == 1 &&
               mouseOut[2] == 30U && mouseOut[3] == 0U &&
               mouseOut[4] == 20U && mouseOut[5] == 0U);
        /* Physical clickpad press -> btn=0x01 */
        rawTp[1] = 0x01U;
        ok &= (UkeKbdSynthMouseFromTp(&st, rawTp, 120U, mouseOut, &tapClick) == 1 && mouseOut[1] == 0x01U);
        /* Release finger & button -> btn=0x00, no tapClick because physical click happened */
        memset(rawTp, 0, sizeof(rawTp));
        rawTp[0] = 0x19U;
        ok &= (UkeKbdSynthMouseFromTp(&st, rawTp, 130U, mouseOut, &tapClick) == 1 &&
               mouseOut[1] == 0x00U && tapClick == 0U);

        /* Quick 1-finger tap -> tapClick == 0x01 */
        rawTp[2] = 0x07U; rawTp[3] = 0x02U; rawTp[4] = 50U; rawTp[6] = 50U; rawTp[20] = 1U;
        (void)UkeKbdSynthMouseFromTp(&st, rawTp, 500U, mouseOut, &tapClick);
        memset(rawTp, 0, sizeof(rawTp)); rawTp[0] = 0x19U;
        (void)UkeKbdSynthMouseFromTp(&st, rawTp, 580U, mouseOut, &tapClick);
        ok &= (tapClick == 0x01U);

        /* CapsLock LED parser */
        ok &= (UkeKbdParseLedOutputReport(0x05U, led2, 2U, &caps) == 1 && caps == 1U);
        ok &= (UkeKbdParseLedOutputReport(0x05U, ledOff, 2U, &caps) == 1 && caps == 0U);
        ok &= (UkeKbdParseLedOutputReport(0x05U, led1, 1U, &caps) == 1 && caps == 1U);

        /* Backlight stepping, Fn combo filter (Space/Backspace/Arrows), Caps release edge & 0x2E LED ACK */
        {
            UKE_KBD_FN_STATE fnSt;
            uke_u8 krep[9];
            uke_u8 cyc = 0U, capsRel = 0U;
            UKE_KBD_VENDOR_INFO viAck;
            uke_u32 offAck;

            memset(&fnSt, 0, sizeof(fnSt));
            ok &= (UkeKbdStepBacklightLevel(0x00U, 0) == 0x1EU);
            ok &= (UkeKbdStepBacklightLevel(0x1EU, 0) == 0x3CU);
            ok &= (UkeKbdStepBacklightLevel(0x3CU, 0) == 0x64U);
            ok &= (UkeKbdStepBacklightLevel(0x64U, 0) == 0x00U);

            /* Fn (0x71) + Space (0x2C) -> cycle backlight once, strip both keys */
            memset(krep, 0, sizeof(krep));
            krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x2CU;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && cyc == 1U && krep[3] == 0U && krep[4] == 0U);
            /* Holding Fn+Space does not re-trigger cycle */
            krep[3] = 0x71U; krep[4] = 0x2CU;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && cyc == 0U);

            /* Fn + Backspace (0x2A) -> Delete (0x4C) */
            memset(krep, 0, sizeof(krep));
            krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x2AU;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && krep[3] == 0x4CU && krep[4] == 0U);

            /* Fn + Left/Right/Up/Down -> Home/End/PageUp/PageDown */
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x50U;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && krep[3] == 0x4AU);
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x4FU;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && krep[3] == 0x4DU);
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x52U;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && krep[3] == 0x4BU);
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U; krep[3] = 0x71U; krep[4] = 0x51U;
            ok &= (UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel) == 1 && krep[3] == 0x4EU);

            /* CapsLock down then up -> outCapsReleased == 1 */
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U; krep[3] = 0x39U;
            (void)UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel);
            ok &= (capsRel == 0U);
            memset(krep, 0, sizeof(krep)); krep[0] = 0x05U;
            (void)UkeKbdFilterKeyReport(&fnSt, krep, &cyc, &capsRel);
            ok &= (capsRel == 1U);

            /* 0x2E LED ACK vendor packet */
            memset(frame, 0, sizeof(frame));
            memset(&viAck, 0, sizeof(viAck));
            frame[0] = 0x57U; frame[2] = 0x39U;
            frame[3] = 0x22U; frame[5] = 0x38U; frame[6] = 0x80U; frame[7] = 0x2EU; frame[9] = 0x00U;
            offAck = UKE_KBD_I2C_FRAME_HDR_LEN;
            (void)UkeKbdParseI2cFrameNext(frame, sizeof(frame), &offAck, &rep, &viAck);
            ok &= (viAck.HasLedAck == 1U);
        }

        if (ok) {
            (*passCount)++;
        } else {
            (*failCount)++;
        }
    }
}

/*
 * 11. Distinguish quiet HID input from an unresponsive transport.
 */
static void TestHealthWatchdog(int *passCount, int *failCount)
{
    const uke_u64 sec = 10000000ULL; /* 1 s in 100 ns units */
    int ok;

    /* 11a. Idle keyboard, no VHF report ever: never probes, never activates. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 t;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (t = 1U; t <= 120U; ++t) {
            if (UkeKbdHealthTick(&st, 0U, 0ULL, 0ULL, 0U, 0U, t * sec) != UKE_KBD_HEALTH_ACTION_NONE) {
                ok = 0;
            }
        }
        ok &= (st.InputStallTicks == 0U && st.ProbeNoInputCount == 0U &&
               st.ProbeOutstanding == 0U && st.LastInputTick == 0ULL);
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11b. Report at t=1, then neither input nor A2: first probe at t=4 and
     * activation after the third unresponsive probe expires at t=19. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 t;
        uke_u64 sent = 0ULL;
        uke_u64 lastInput = 0ULL;
        uke_u32 vhf = 0U;
        int probes = 0;
        int timeouts = 0;
        int reactivations = 0;
        int firstProbe = 0;
        int firstReactivate = 0;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (t = 1U; t <= 25U; ++t) {
            uke_u32 a;
            if (t == 1U) {
                vhf = 1U;       /* one submitted keyboard/touchpad/consumer report */
                lastInput = 1U; /* recorded by the read path at submission */
            }
            a = UkeKbdHealthTick(&st, vhf, lastInput * sec, sent * sec, 0U, 0U, t * sec);
            if ((a & UKE_KBD_HEALTH_ACTION_SEND_PROBE) != 0U) {
                probes++;
                if (firstProbe == 0) {
                    firstProbe = (int)t;
                }
                sent = t; /* the PASSIVE work item completes the probe write now */
            }
            if ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U) {
                timeouts++;
            }
            if ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U) {
                reactivations++;
                ok &= (a & UKE_KBD_HEALTH_ACTION_POWER_CYCLE) == 0U;
                if (firstReactivate == 0) {
                    firstReactivate = (int)t;
                }
            }
        }
        ok &= (firstProbe == 4);
        ok &= (timeouts == 3 && reactivations == 1 && firstReactivate == 19);
        ok &= (probes == 4); /* monitoring restarted 3 s after the activation */
        ok &= (st.ProbeNoInputCount == 3U && st.ProbeFailStreak == 0U);
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11c. A VHF report inside the probe window clears the stall; no failure
     * is charged and the next probe obeys the 5 s probe rate limit. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 t;
        uke_u64 sent = 0ULL;
        uke_u64 lastInput = 0ULL;
        uke_u32 vhf = 0U;
        int probes = 0;
        int timeouts = 0;
        int reactivations = 0;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (t = 1U; t <= 12U; ++t) {
            uke_u32 a;
            if (t == 1U) {
                vhf = 1U; lastInput = 1U;
            } else if (t == 5U) {
                vhf = 2U; lastInput = 5U; /* report inside probe #1's window */
            }
            a = UkeKbdHealthTick(&st, vhf, lastInput * sec, sent * sec, 0U, 0U, t * sec);
            if ((a & UKE_KBD_HEALTH_ACTION_SEND_PROBE) != 0U) {
                probes++;
                sent = t;
            }
            if ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U) {
                timeouts++;
            }
            if ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U) {
                reactivations++;
            }
        }
        /* Probe #1 at t=4; input at t=5; probe #2 at t=9 (5 s rate limit). */
        ok &= (probes == 2 && timeouts == 0 && reactivations == 0);
        ok &= (st.ProbeNoInputCount == 0U && st.ProbeFailStreak == 0U);
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11d. A probe that never reached the wire expires quietly (no fail
     * charge) and the next one is armed after the 5 s probe rate limit. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 t;
        uke_u64 lastInput = 0ULL;
        uke_u32 vhf = 0U;
        int probes = 0;
        int timeouts = 0;
        int reactivations = 0;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (t = 1U; t <= 9U; ++t) {
            uke_u32 a;
            if (t == 1U) {
                vhf = 1U; lastInput = 1U;
            }
            /* ProbeSentTick stays 0: the work item never took ReadLock. */
            a = UkeKbdHealthTick(&st, vhf, lastInput * sec, 0ULL, 0U, 0U, t * sec);
            if ((a & UKE_KBD_HEALTH_ACTION_SEND_PROBE) != 0U) {
                probes++;
            }
            if ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U) {
                timeouts++;
            }
            if ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U) {
                reactivations++;
            }
        }
        /* Armed at t=4, expired at t=9, re-armed immediately (5 s elapsed). */
        ok &= (probes == 2 && timeouts == 0 && reactivations == 0);
        ok &= (st.ProbeNoInputCount == 0U);
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11e. Third input-less probe inside 30 s of the previous activation is
     * rate-limited; the same failure after 30 s activates once. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u32 a;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        st.LastInputTick = 10ULL * sec;
        st.LastVhfReportCount = 1U;
        st.InputStallTicks = 5U;
        st.ProbeFailStreak = 2U;
        st.ProbeNoInputCount = 2U;
        st.ProbeOutstanding = 1U;
        st.LastProbeTick = 15ULL * sec;
        st.LastReactivateTick = 19ULL * sec;
        a = UkeKbdHealthTick(&st, 1U, st.LastInputTick, 15ULL * sec, 0U, 0U, 20ULL * sec);
        ok &= ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U);
        ok &= ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) == 0U);
        ok &= (st.ProbeFailStreak == 0U && st.ProbeNoInputCount == 3U);

        UkeKbdHealthInit(&st, 0U);
        st.LastInputTick = 30ULL * sec;
        st.LastVhfReportCount = 1U;
        st.InputStallTicks = 5U;
        st.ProbeFailStreak = 2U;
        st.ProbeNoInputCount = 2U;
        st.ProbeOutstanding = 1U;
        st.LastProbeTick = 45ULL * sec;
        st.LastReactivateTick = 19ULL * sec; /* 31 s before now: allowed */
        a = UkeKbdHealthTick(&st, 1U, st.LastInputTick, 45ULL * sec, 0U, 0U, 50ULL * sec);
        ok &= ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U);
        ok &= ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U);
        ok &= (st.ProbeNoInputCount == 3U && st.LastReactivateTick == 50ULL * sec);

        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11f. After touchpad input stops, responsive A2 probes preserve the
     * original input timestamp and never activate the keyboard. */
    {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 sent = 0ULL;
        int timeouts = 0;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (uke_u64 t = 1U; t <= 40U; ++t) {
            uke_u32 a = UkeKbdHealthTick(&st, 1U, sec, sent * sec,
                                        (uke_u8)(sent != 0ULL), 0U, t * sec);
            if ((a & UKE_KBD_HEALTH_ACTION_SEND_PROBE) != 0U) sent = t;
            if ((a & UKE_KBD_HEALTH_ACTION_PROBE_TIMEOUT) != 0U) timeouts++;
            if ((a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U) ok = 0;
        }
        ok &= (timeouts >= 3 && st.LastInputTick == sec && st.ProbeFailStreak == 0U &&
               st.ProbeOutstanding == 0U && st.LastReactivateTick == 0ULL);
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }

    /* 11g/h. A2 still replies during a stalled stroke. Cycle power once when
     * the release remains missing; suppress recovery if the release arrives. */
    for (uke_u8 missingRelease = 0U; missingRelease <= 1U; ++missingRelease) {
        UKE_KBD_HEALTH_STATE st;
        uke_u64 sent = 0ULL;
        uke_u32 vhf = 1U;
        uke_u8 held = 1U;
        int cycles = 0;

        ok = 1;
        UkeKbdHealthInit(&st, 0U);
        for (uke_u64 t = 1U; t <= 60U; ++t) {
            uke_u32 a;
            if (missingRelease == 0U && t == 18U) {
                vhf++;
                held = 0U;
            }
            a = UkeKbdHealthTick(&st, vhf, vhf == 1U ? sec : 18ULL * sec, sent * sec,
                                 (uke_u8)(sent != 0ULL), held, t * sec);
            if ((a & UKE_KBD_HEALTH_ACTION_SEND_PROBE) != 0U) sent = t;
            if ((a & UKE_KBD_HEALTH_ACTION_POWER_CYCLE) != 0U) {
                cycles++;
                ok &= t == 19U && (a & UKE_KBD_HEALTH_ACTION_REACTIVATE) != 0U;
            }
        }
        ok &= cycles == missingRelease;
        if (ok) { (*passCount)++; } else { (*failCount)++; }
    }
}

static void TestSlateModeLogic(int *passCount, int *failCount)
{
    int ok = 1;

    /* Pogo connected & not folded back -> Laptop mode (1); otherwise Slate mode (0). */
    ok &= (UkeKbdComputeLaptopMode(0U, 0U) == 0U);
    ok &= (UkeKbdComputeLaptopMode(0U, 1U) == 0U);
    ok &= (UkeKbdComputeLaptopMode(1U, 0U) == 1U);
    ok &= (UkeKbdComputeLaptopMode(1U, 1U) == 0U);
    ok &= (UkeKbdComputeLaptopMode(0x23U, 0U) == 1U);
    ok &= (UkeKbdComputeLaptopMode(1U, 0xFFU) == 0U);

    /* msgpiowin32 WriteFile is a pure toggle: toggle iff boolean states differ. */
    ok &= (UkeKbdSlateNeedsToggle(0U, 0U) == 0);
    ok &= (UkeKbdSlateNeedsToggle(1U, 1U) == 0);
    ok &= (UkeKbdSlateNeedsToggle(0U, 1U) == 1);
    ok &= (UkeKbdSlateNeedsToggle(1U, 0U) == 1);
    ok &= (UkeKbdSlateNeedsToggle(0x02U, 0xFFU) == 0);
    ok &= (UkeKbdSlateNeedsToggle(0x00U, 0xFFU) == 1);

    if (ok) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
}

static void TestNativeBacklightProto(int *passCount, int *failCount)
{
    uke_u8 fbuf[16];
    uke_u32 flen = 0U;
    uke_u8 lvl = 0xFFU;
    uke_u8 out2[2] = { UKE_KBD_REPORT_ID_BL, 45U };
    uke_u8 outClamp[2] = { UKE_KBD_REPORT_ID_BL, 200U };
    uke_u8 out1[1] = { 75U };
    uke_u8 outCaps[2] = { UKE_KBD_REPORT_ID_KBD, 0x02U };
    const uke_u32 col6Start = 532U;
    int ok = 1;

    /* Col6 descriptor appended after Col5 (532..616) */
    ok &= (UKE_KBD_HID_DESC_LEN == 617U);
    ok &= (g_UkeKbdHidDescriptor[col6Start + 8U] == 0x05U &&
           g_UkeKbdHidDescriptor[col6Start + 9U] == 0x0CU &&
           g_UkeKbdHidDescriptor[col6Start + 10U] == 0x09U &&
           g_UkeKbdHidDescriptor[col6Start + 11U] == 0x07U &&
           g_UkeKbdHidDescriptor[col6Start + 12U] == 0xA1U &&
           g_UkeKbdHidDescriptor[col6Start + 13U] == 0x01U);

    /* Feature 0x08 (Suggested Levels) */
    memset(fbuf, 0xAA, sizeof(fbuf));
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL_SUGGEST, 0x3CU, fbuf, sizeof(fbuf), &flen) == 1 &&
           flen == 5U && fbuf[0] == 0x08U && fbuf[1] == 0U && fbuf[2] == 30U && fbuf[3] == 60U && fbuf[4] == 100U);
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL_SUGGEST, 0x3CU, fbuf, 4U, &flen) == 0);

    /* Feature 0x09 (Initial Level) */
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL_INIT, 0x3CU, fbuf, sizeof(fbuf), &flen) == 1 &&
           flen == 2U && fbuf[0] == 0x09U && fbuf[1] == 60U);
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL_INIT, 250U, fbuf, sizeof(fbuf), &flen) == 1 &&
           flen == 2U && fbuf[1] == 100U);
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL_INIT, 0U, fbuf, 1U, &flen) == 0);
    ok &= (UkeKbdBuildBacklightFeatureReport(UKE_KBD_REPORT_ID_BL, 0U, fbuf, sizeof(fbuf), &flen) == 0);

    /* Output 0x07 SetLevel parsing */
    ok &= (UkeKbdParseBacklightOutputReport(UKE_KBD_REPORT_ID_BL, out2, sizeof(out2), &lvl) == 1 && lvl == 45U);
    ok &= (UkeKbdParseBacklightOutputReport(0U, out2, sizeof(out2), &lvl) == 1 && lvl == 45U);
    ok &= (UkeKbdParseBacklightOutputReport(UKE_KBD_REPORT_ID_BL, outClamp, sizeof(outClamp), &lvl) == 1 && lvl == 100U);
    ok &= (UkeKbdParseBacklightOutputReport(UKE_KBD_REPORT_ID_BL, out1, sizeof(out1), &lvl) == 1 && lvl == 75U);
    ok &= (UkeKbdParseBacklightOutputReport(0U, out1, sizeof(out1), &lvl) == 0);
    ok &= (UkeKbdParseBacklightOutputReport(UKE_KBD_REPORT_ID_KBD, outCaps, sizeof(outCaps), &lvl) == 0);
    ok &= (UkeKbdParseBacklightOutputReport(UKE_KBD_REPORT_ID_BL, 0, sizeof(out2), &lvl) == 0);

    /* Input button mapping */
    ok &= (UkeKbdMapBacklightKeyToButtonMask(1U, 0U) == UKE_KBD_BL_BTN_NEXT);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x0079U) == UKE_KBD_BL_BTN_INC);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x007AU) == UKE_KBD_BL_BTN_DEC);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x007CU) == UKE_KBD_BL_BTN_OOC);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x007FU) == UKE_KBD_BL_BTN_AUTO);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x00E9U) == 0U);
    ok &= (UkeKbdMapBacklightKeyToButtonMask(0U, 0x006FU) == 0U);

    if (ok) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
}

static void TestWinCtrlBacklightCombo(int *passCount, int *failCount)
{
    UKE_KBD_FN_STATE st;
    uke_u8 rep[UKE_KBD_REPORT_LEN_KBD];
    uke_u8 mask = 0U;
    int ok = 1;

    memset(&st, 0, sizeof(st));

    /* 1. Left Win+Ctrl+Up (mod=0x09, key=0x52) -> strip 0x52, emit INC once */
    memset(rep, 0, sizeof(rep));
    rep[0] = UKE_KBD_REPORT_ID_KBD; rep[1] = 0x09U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 1 && mask == UKE_KBD_BL_BTN_INC && rep[3] == 0U);

    /* Holding Win+Ctrl+Up does not re-trigger, still strips 0x52 */
    rep[1] = 0x09U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 1 && mask == 0U && rep[3] == 0U);

    /* Releasing Up while keeping Win+Ctrl held resets edge */
    rep[1] = 0x09U; rep[3] = 0U;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U);

    /* Re-pressing Up while Win+Ctrl held triggers INC again */
    rep[1] = 0x09U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 1 && mask == UKE_KBD_BL_BTN_INC && rep[3] == 0U);

    /* 2. Right Win+Ctrl+Down (mod=0x90, key=0x51) -> strip 0x51, emit DEC */
    memset(rep, 0, sizeof(rep));
    rep[0] = UKE_KBD_REPORT_ID_KBD; rep[1] = 0x90U; rep[3] = UKE_KBD_HID_KEY_DOWN;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 1 && mask == UKE_KBD_BL_BTN_DEC && rep[3] == 0U);

    /* 3. Non-matching combos must NOT be stripped or trigger */
    /* Win+Ctrl+Shift+Up (mod=0x0B) */
    memset(rep, 0, sizeof(rep));
    rep[0] = UKE_KBD_REPORT_ID_KBD; rep[1] = 0x0BU; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    /* Ctrl+Alt+Up (mod=0x05, reserved for IDE multi-cursor) */
    rep[1] = 0x05U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    /* Win+Alt+Up (mod=0x0C, Windows 11 Snap top half) */
    rep[1] = 0x0CU; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    /* Plain Up (mod=0x00) */
    rep[1] = 0x00U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    /* Ctrl+Up only (mod=0x01) */
    rep[1] = 0x01U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    /* Win+Up only (mod=0x08, Maximize window) */
    rep[1] = 0x08U; rep[3] = UKE_KBD_HID_KEY_UP;
    ok &= (UkeKbdFilterBacklightCombo(&st, rep, &mask) == 0 && mask == 0U && rep[3] == UKE_KBD_HID_KEY_UP);

    if (ok) {
        (*passCount)++;
    } else {
        (*failCount)++;
    }
}

int main(void)
{
    UKE_KBD_PARSED_REPORT rep;
    uke_u8 pkt[68];
    uke_u8 feat[UKE_KBD_TP_FEATURE_LEN];
    uke_u32 featLen = 0U;

    assert(sizeof(g_UkeKbdHidDescriptor) == UKE_KBD_HID_DESC_LEN);
    assert(g_UkeKbdHidDescriptor[0] == 0x05U && g_UkeKbdHidDescriptor[UKE_KBD_HID_DESC_LEN - 1U] == 0xC0U);

    /* 1. Keyboard Report (0x05, 9B) */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x57U;
    pkt[2] = 0x39U;
    pkt[3] = 0x05U;
    pkt[4] = 0x02U; /* Left Shift */
    pkt[6] = 0x04U; /* Key 'A' */
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 1);
    assert(rep.ReportId == 0x05U && rep.ReportLength == 9U);
    assert(rep.Data[1] == 0x02U && rep.Data[3] == 0x04U);

    /* 2. Mouse Report (0x02, 8B) */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0xD7U; /* bit 7 ignored */
    pkt[2] = 0x4AU;
    pkt[3] = 0x02U;
    pkt[4] = 0x01U; /* Left button */
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 1);
    assert(rep.ReportId == 0x02U && rep.ReportLength == 8U && rep.Data[1] == 0x01U);

    /* 3. Precision Touchpad Report (0x19, 21B) */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x57U;
    pkt[2] = 0x5BU;
    pkt[3] = 0x19U;
    pkt[23] = 0x01U; /* Contact count */
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 1);
    assert(rep.ReportId == 0x19U && rep.ReportLength == 21U && rep.Data[20] == 0x01U);

    /* 4. Consumer Control Report (0x06, 3B) */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x57U;
    pkt[2] = 0x6CU;
    pkt[3] = 0x06U;
    pkt[4] = 0xE9U; /* Volume Up */
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 1);
    assert(rep.ReportId == 0x06U && rep.ReportLength == 3U && rep.Data[1] == 0xE9U);

    /* 5. Reject invalid magic/subtype */
    pkt[0] = 0x58U;
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 0);
    pkt[0] = 0x57U;
    pkt[2] = 0x40U;
    assert(UkeKbdParseI2cPacket(pkt, sizeof(pkt), &rep) == 0);

    /* 6. Touchpad Feature report (258B ContactCountMax=3) */
    assert(UkeKbdBuildFeatureReport(0x19U, 0x00U, 0x03U, feat, sizeof(feat), &featLen) == 1);
    assert(featLen == 258U && feat[0] == 0x19U && feat[1] == 3U);

    {
        /* 7. Clean-room mutual-auth wire builders & parsers (Steps 1, 3, 5 + 0x28 pulse) */
        uke_u8 cmdBuf[UKE_KBD_I2C_CMD_WRITE_LEN];
        uke_u8 authFrame[UKE_KBD_I2C_READ_LEN];
        uke_u8 km[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
        uke_u8 chal[16] = { 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16 };
        uke_u8 tok[16] = { 16,15,14,13,12,11,10,9,8,7,6,5,4,3,2,1 };
        UKE_KBD_VENDOR_INFO vi;
        UKE_KBD_PARSED_REPORT tmpRep;
        uke_u32 offAuth;
        uke_u32 sum = 0U;
        uke_u32 k;

        assert(UkeKbdBuildAuthStartCmd(cmdBuf, sizeof(cmdBuf)) == 1);
        assert(cmdBuf[0] == 0x4CU && cmdBuf[3] == 0x4FU && cmdBuf[7] == 0x31U && cmdBuf[8] == 6U);
        assert(memcmp(cmdBuf + 9U, "MIAUTH", 6U) == 0);
        for (k = 3U; k <= 14U; ++k) sum += cmdBuf[k];
        assert(cmdBuf[15] == (uke_u8)(sum & 0xFFU));

        assert(UkeKbdBuildAuthStep3Cmd(km, chal, cmdBuf, sizeof(cmdBuf)) == 1);
        assert(cmdBuf[7] == 0x32U && cmdBuf[8] == 20U && memcmp(cmdBuf + 9U, km, 4U) == 0 && memcmp(cmdBuf + 13U, chal, 16U) == 0);

        assert(UkeKbdBuildAuthStep5Cmd(tok, cmdBuf, sizeof(cmdBuf)) == 1);
        assert(cmdBuf[7] == 0x33U && cmdBuf[8] == 16U && memcmp(cmdBuf + 9U, tok, 16U) == 0);

        /* Parse Step 1 reply (0x24 vendor 64B sub-packet: 38 80 31 1A ...) */
        memset(authFrame, 0, sizeof(authFrame));
        memset(&vi, 0, sizeof(vi));
        authFrame[0] = 0x57U; authFrame[1] = 0x40U; authFrame[2] = 0x39U;
        authFrame[3] = 0x24U; authFrame[4] = 0x31U; authFrame[5] = 0x38U; authFrame[6] = 0x80U;
        authFrame[7] = 0x31U; authFrame[8] = 0x1AU;
        memcpy(authFrame + 3U + 8U, chal, 16U);
        memcpy(authFrame + 3U + 24U, km, 4U);
        authFrame[3U + 28U] = 0xAAU; authFrame[3U + 29U] = 0xBBU; authFrame[3U + 30U] = 0xCCU; authFrame[3U + 31U] = 0xDDU;
        sum = 0U;
        for (k = 0U; k < 32U; ++k) sum += authFrame[3U + k];
        authFrame[3U + 32U] = (uke_u8)(sum & 0xFFU);
        offAuth = UKE_KBD_I2C_FRAME_HDR_LEN;
        assert(UkeKbdParseI2cFrameNext(authFrame, sizeof(authFrame), &offAuth, &tmpRep, &vi) == 0);
        assert(vi.AuthStartRsp.Valid == 1U && memcmp(vi.AuthStartRsp.Uid, chal, 16U) == 0);
        assert(memcmp(vi.AuthStartRsp.KeyMeta1, km, 4U) == 0 && vi.AuthStartRsp.KeyMeta2[0] == 0xAAU);

        /* Parse Step 3 reply (0x24 vendor 64B sub-packet: 38 80 32 20 ...) */
        memset(authFrame, 0, sizeof(authFrame));
        memset(&vi, 0, sizeof(vi));
        authFrame[0] = 0x57U; authFrame[1] = 0x40U; authFrame[2] = 0x39U;
        authFrame[3] = 0x24U; authFrame[4] = 0x31U; authFrame[5] = 0x38U; authFrame[6] = 0x80U;
        authFrame[7] = 0x32U; authFrame[8] = 0x20U;
        memcpy(authFrame + 3U + 6U, tok, 16U);
        memcpy(authFrame + 3U + 22U, chal, 16U);
        sum = 0U;
        for (k = 0U; k < 38U; ++k) sum += authFrame[3U + k];
        authFrame[3U + 38U] = (uke_u8)(sum & 0xFFU);
        offAuth = UKE_KBD_I2C_FRAME_HDR_LEN;
        assert(UkeKbdParseI2cFrameNext(authFrame, sizeof(authFrame), &offAuth, &tmpRep, &vi) == 0);
        assert(vi.AuthStep3Rsp.Valid == 1U && vi.AuthStep3Rsp.HasKbdChallenge == 1U);
        assert(memcmp(vi.AuthStep3Rsp.KbdToken, tok, 16U) == 0 && memcmp(vi.AuthStep3Rsp.KbdChallenge, chal, 16U) == 0);

        /* Parse 0x38 0x80 0x28 unsolicited auth/keepalive pulse */
        memset(authFrame, 0, sizeof(authFrame));
        memset(&vi, 0, sizeof(vi));
        authFrame[0] = 0x57U; authFrame[1] = 0x69U; authFrame[2] = 0x39U;
        authFrame[3] = 0x22U; authFrame[4] = 0x31U; authFrame[5] = 0x38U; authFrame[6] = 0x80U;
        authFrame[7] = 0x28U; authFrame[8] = 0x01U; authFrame[9] = 0x00U; authFrame[10] = 0x34U;
        offAuth = UKE_KBD_I2C_FRAME_HDR_LEN;
        assert(UkeKbdParseI2cFrameNext(authFrame, sizeof(authFrame), &offAuth, &tmpRep, &vi) == 0);
        assert(vi.HasAuthRequest == 1U);

        /* Parse 0x38 0x80 0x33 Step 5 reply and 0x38 0x80 0x64 vendor heartbeat */
        memset(authFrame, 0, sizeof(authFrame));
        memset(&vi, 0, sizeof(vi));
        authFrame[0] = 0x57U; authFrame[1] = 0x40U; authFrame[2] = 0x39U;
        authFrame[3] = 0x22U; authFrame[4] = 0x31U; authFrame[5] = 0x38U; authFrame[6] = 0x80U;
        authFrame[7] = 0x33U; authFrame[8] = 0x01U; authFrame[9] = 0x01U;
        offAuth = UKE_KBD_I2C_FRAME_HDR_LEN;
        assert(UkeKbdParseI2cFrameNext(authFrame, sizeof(authFrame), &offAuth, &tmpRep, &vi) == 0);
        assert(vi.HasStep5Reply == 1U && vi.Step5Status == 0x01U);

        memset(authFrame, 0, sizeof(authFrame));
        memset(&vi, 0, sizeof(vi));
        authFrame[0] = 0x57U; authFrame[1] = 0xDCU; authFrame[2] = 0x39U;
        authFrame[3] = 0x22U; authFrame[4] = 0x31U; authFrame[5] = 0x38U; authFrame[6] = 0x80U;
        authFrame[7] = 0x64U; authFrame[8] = 0x06U;
        offAuth = UKE_KBD_I2C_FRAME_HDR_LEN;
        assert(UkeKbdParseI2cFrameNext(authFrame, sizeof(authFrame), &offAuth, &tmpRep, &vi) == 0);
        assert(vi.HasVendorHeartbeat == 1U);
    }

    {
        int extPass = 0;
        int extFail = 0;
        if (UkeKbdReplugDue(4999999+1,1,0,1,0,0) == 0) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(5000001,1,0,1,0,0) == 1) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(100000001,1,95000001,1,0,0) == 1) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(105000001,1,100000001,1,0,0) == 0) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(130000001,1,100000001,1,0,0) == 1) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(5000001,1,0,0,0,0) == 0) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(5000001,1,0,1,1,0) == 0) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(5000001,1,0,1,0,1) == 0) ++extPass; else ++extFail;
        if (UkeKbdReplugDue(5000001,0,0,1,0,0) == 0) ++extPass; else ++extFail;
        TestNanosicAuditExtensions(&extPass, &extFail);
        TestHealthWatchdog(&extPass, &extFail);
        TestIdleRecoveryGate(&extPass, &extFail);
        TestIdleSettlePartialReplies(&extPass, &extFail);
        TestReauthRequestParse(&extPass, &extFail);
        TestInputRelease();
        TestSlateModeLogic(&extPass, &extFail);
        TestNativeBacklightProto(&extPass, &extFail);
        TestWinCtrlBacklightCombo(&extPass, &extFail);
        if (extFail != 0 || extPass != 55) {
            printf("UKE_KBD_HOST_TEST=FAIL (extPass=%d extFail=%d)\n", extPass, extFail);
            return 1;
        }
        printf("UKE_KBD_HOST_TEST=PASS (%d assertions passed)\n", 36 + extPass);
    }
    return 0;
}
