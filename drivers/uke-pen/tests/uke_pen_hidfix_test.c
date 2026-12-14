/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include "../hidfix/uke_pen_hidfix_proto.h"

static unsigned g_checks = 0U;
static unsigned g_failures = 0U;

#define CHECK(cond, msg)                                                 \
    do {                                                                 \
        g_checks++;                                                      \
        if (!(cond)) {                                                   \
            g_failures++;                                                \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, (msg));      \
        }                                                                \
    } while (0)

int main(void)
{
    /* 1. P81c 137-byte Report Map repair */
    {
        uke_u8 desc[UKE_P81C_RDESC_LEN];
        memset(desc, 0, sizeof(desc));
        desc[80] = 0x05U; desc[81] = 0x20U;
        desc[82] = 0x09U; desc[83] = 0x20U;
        desc[84] = 0x09U; desc[85] = 0x03U;
        desc[86] = 0xA1U; desc[87] = 0x01U;
        desc[88] = 0x85U; desc[89] = 0x06U;
        CHECK(UkeHidFixPatchReportMap(desc, sizeof(desc)) == 1, "P81c 137B desc patched");
        CHECK(desc[84] == 0xA1U && desc[85] == 0x01U && desc[86] == 0x09U && desc[87] == 0x03U,
              "Usage/Collection swapped");
        CHECK(UkeHidFixPatchReportMap(desc, sizeof(desc)) == 0, "patching is idempotent");
        CHECK(UkeHidFixPatchReportMap(desc, 136U) == 0, "short descriptor rejected");
    }

    /* 2. Hardware ID model detection */
    {
        static const uke_u16 p81c[] = L"BTHLEDevice\\{00001812-0000-1000-8000-00805f9b34fb}_Dev_VID&010022_PID&5081";
        static const uke_u16 m80p[] = L"BTHLEDevice\\{00001812-0000-1000-8000-00805f9b34fb}_Dev_VID&010022_PID&4d80";
        static const uke_u16 other[] = L"HID\\VID_045E&PID_0001";
        CHECK(UkeHidFixDetectModelFromHwId(p81c, (uke_u32)(sizeof(p81c) / 2U)) == UKE_PEN_MODEL_P81C,
              "detect P81c");
        CHECK(UkeHidFixDetectModelFromHwId(m80p, (uke_u32)(sizeof(m80p) / 2U)) == UKE_PEN_MODEL_M80P,
              "detect M80p case-insensitive");
        CHECK(UkeHidFixDetectModelFromHwId(other, (uke_u32)(sizeof(other) / 2U)) == UKE_PEN_MODEL_DEFAULT,
              "unknown hwid -> default");
    }

    /* 3. Report classification & raw key suppression */
    {
        UKE_HIDFIX_REPORT_ACTION act;
        uke_u8 r5[15] = { 5, 0x10, 0x20, 0, 0, 1, 0, 2, 0, 3, 0, 0, 0, 0, 0 };
        uke_u8 r2[2] = { 2, 0x6E };
        uke_u8 r6[21] = { 6, 1, 2, 3 };
        uke_u8 r1[5] = { 1, 0, 1, 2, 0 };

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r5, sizeof(r5), 1U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_FORWARD_BLE && act.ReportId == 5U &&
              act.BodyLen == 14U && act.ZeroUpstreamBody == 1U,
              "Report 5 forwarded and KP-Plus suppressed");

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r2, sizeof(r2), 1U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_FORWARD_BLE && act.ReportId == 2U &&
              act.BodyLen == 1U && act.ZeroUpstreamBody == 1U,
              "Report 2 forwarded and raw key suppressed");

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r2, sizeof(r2), 0U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_FORWARD_BLE && act.ZeroUpstreamBody == 0U,
              "Report 2 not suppressed when target inactive");

        const uke_u8 bodyCodes[] = {0x6E, 0x58, 0x61, 0x5B, 0x00};
        for (unsigned int i = 0; i < sizeof(bodyCodes); ++i) {
            r2[1] = bodyCodes[i];
            UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r2, sizeof(r2), 1U, &act);
            CHECK(act.Disposition == UKE_HIDFIX_FORWARD_BLE && act.ZeroUpstreamBody == 1U &&
                  act.ReportId == 2U && act.BodyLen == 1U && r2[1] == bodyCodes[i],
                  "P81c keycode or zero release is routed unchanged before zeroing upstream");
        }

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r6, sizeof(r6), 1U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_FORWARD_BLE && act.ReportId == 6U &&
              act.BodyLen == 20U && act.ZeroUpstreamBody == 0U,
              "P81c Report 6 forwarded");

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_M80P, r6, sizeof(r6), 1U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_PASSTHROUGH,
              "M80p ignores Report 6");

        UkeHidFixClassifyReadReport(UKE_PEN_MODEL_P81C, r1, sizeof(r1), 1U, &act);
        CHECK(act.Disposition == UKE_HIDFIX_PASSTHROUGH,
              "Report 1 mouse passes through");
        CHECK(!UkeHidFixGateMouse(UKE_PEN_MODEL_P81C,r1,sizeof(r1),0) && r1[2]==1, "Pro untouched");
        CHECK(UkeHidFixGateMouse(UKE_PEN_MODEL_M80P,r1,sizeof(r1),1) && r1[3]==2, "active movement");
        CHECK(!UkeHidFixGateMouse(UKE_PEN_MODEL_M80P,r1,1,0), "short input ignored");
        CHECK(UkeHidFixGateMouse(UKE_PEN_MODEL_M80P,r1,sizeof(r1),0) &&
              r1[0]==1 && !r1[2] && !r1[3], "neutral inactive mouse");
        r1[0]=2; r1[1]=110;
        CHECK(!UkeHidFixGateMouse(UKE_PEN_MODEL_M80P,r1,2,0) && r1[1]==110,"body untouched");
    }

    /* 4. Ring buffer FIFO & overflow */
    {
        UKE_HIDFIX_RING ring;
        UKE_HIDFIX_RING_ITEM item;
        uke_u8 body[20];
        uke_u32 i;

        UkeHidFixRingInit(&ring);
        for (i = 0U; i < UKE_HIDFIX_RING_CAP + 4U; ++i) {
            memset(body, (int)(i + 1U), sizeof(body));
            UkeHidFixRingPush(&ring, 5U, body, 14U, 1000ULL + i);
        }
        CHECK(ring.Count == UKE_HIDFIX_RING_CAP && ring.Dropped == 4U,
              "ring caps at 32 and drops oldest 4");
        CHECK(UkeHidFixRingPop(&ring, &item) == 1 && item.Body[0] == 5U && item.Time100ns == 1004ULL,
              "oldest remaining popped first");
        while (UkeHidFixRingPop(&ring, &item) != 0) {}
        CHECK(ring.Count == 0U && UkeHidFixRingPop(&ring, &item) == 0,
              "empty ring pop returns 0");
    }

    printf("UKE_PEN_HIDFIX_TEST=%s (%u assertions, %u failures)\n",
           g_failures == 0U ? "PASS" : "FAIL", g_checks, g_failures);
    return g_failures == 0U ? 0 : 1;
}
