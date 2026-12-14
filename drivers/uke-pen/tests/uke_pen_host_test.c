/* SPDX-License-Identifier: MIT */
/* Host-side protocol and stroke-state tests for the uke pen core. */
#include "uke_pen_proto.h"
#include "uke_pen_abi.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    unsigned long long _a = (unsigned long long)(a); \
    unsigned long long _b = (unsigned long long)(b); \
    g_checks++; \
    if (_a != _b) { \
        g_failures++; \
        printf("FAIL %s:%d: %s=%llu expected %s=%llu\n", \
               __FILE__, __LINE__, #a, _a, #b, _b); \
    } \
} while (0)

#define MS(n) ((uke_u64)(n) * UKE_PEN_MS)

static void PutPressure(uke_u8 body[14], uke_u16 raw)
{
    memset(body, 0, 14);
    body[0] = (uke_u8)(raw & 0xFFU);
    body[1] = (uke_u8)(raw >> 8);
}

static void TestDescriptor(void)
{
    size_t pos = 0U;
    int colDepth = 0;
    uke_u32 curReportId = 0U;
    uke_u32 reportSize = 0U;
    uke_u32 reportCount = 0U;
    uke_u32 inputBits[8] = {0};
    uke_u32 outputBits[8] = {0};
    uke_u32 featureBits[8] = {0};
    int seenUsagePage = 0;

    CHECK_EQ(sizeof(g_UkePenHidDescriptor), UKE_PEN_DESC_LEN);
    CHECK_EQ(UKE_PEN_DESC_LEN, 469);
    CHECK_EQ(UKE_PEN_REPORT_LEN, 23);

    /* Full structural HID short-item descriptor parser. */
    while (pos < UKE_PEN_DESC_LEN) {
        uke_u8 b = g_UkePenHidDescriptor[pos];
        uke_u8 sizeCode = (uke_u8)(b & 0x03U);
        uke_u32 dataLen = (sizeCode == 3U) ? 4U : (uke_u32)sizeCode;
        uke_u8 type = (uke_u8)((b >> 2) & 0x03U);
        uke_u8 tag = (uke_u8)((b >> 4) & 0x0FU);
        uke_u32 uval = 0U;
        uke_u32 i;

        CHECK(b != 0xFEU); /* No long items */
        CHECK(pos + 1U + dataLen <= UKE_PEN_DESC_LEN);
        for (i = 0U; i < dataLen; ++i) {
            uval |= ((uke_u32)g_UkePenHidDescriptor[pos + 1U + i]) << (i * 8U);
        }

        if (type == 0U) { /* Main item */
            if (tag == 0x0AU) { /* Collection */
                colDepth++;
            } else if (tag == 0x0CU) { /* End Collection */
                CHECK(colDepth > 0);
                colDepth--;
            } else if (tag == 0x08U) { /* Input */
                CHECK(curReportId < 8U);
                inputBits[curReportId] += reportSize * reportCount;
            } else if (tag == 0x09U) { /* Output */
                CHECK(curReportId < 8U);
                outputBits[curReportId] += reportSize * reportCount;
            } else if (tag == 0x0BU) { /* Feature */
                CHECK(curReportId < 8U);
                featureBits[curReportId] += reportSize * reportCount;
            }
        } else if (type == 1U) { /* Global item */
            if (tag == 0x00U) { /* Usage Page */
                seenUsagePage = 1;
                (void)uval;
            } else if (tag == 0x07U) { /* Report Size */
                reportSize = uval;
            } else if (tag == 0x08U) { /* Report ID */
                CHECK(uval > 0U && uval < 8U);
                curReportId = uval;
            } else if (tag == 0x09U) { /* Report Count */
                reportCount = uval;
            }
        }
        pos += 1U + dataLen;
    }

    CHECK_EQ(pos, UKE_PEN_DESC_LEN);
    CHECK_EQ(inputBits[7], 16U);
    CHECK_EQ(colDepth, 0);
    CHECK_EQ(seenUsagePage, 1);
    CHECK_EQ(inputBits[UKE_PEN_REPORT_ID], (UKE_PEN_REPORT_LEN - 1U) * 8U);
    CHECK_EQ(inputBits[UKE_PEN_KEY_REPORT_ID], (UKE_PEN_KEY_REPORT_LEN - 1U) * 8U);
    CHECK_EQ(inputBits[UKE_PEN_RADIAL_REPORT_ID], (UKE_PEN_RADIAL_REPORT_LEN - 1U) * 8U);
    CHECK_EQ(featureBits[UKE_PEN_HAPTICS_CAPS_REPORT_ID], (UKE_PEN_HAPTICS_CAPS_LEN - 1U) * 8U);
    CHECK_EQ(outputBits[UKE_PEN_HAPTICS_OUT_REPORT_ID], (UKE_PEN_HAPTICS_OUT_LEN - 1U) * 8U);
}

static void TestAbiV2(void)
{
    UKE_PEN_SUBMIT submit;

    memset(&submit, 0, sizeof submit);
    CHECK_EQ(UKE_PEN_ABI_VERSION, 2);
    CHECK_EQ(UKE_PEN_SUBMIT_V1_SIZE, 64);
    CHECK_EQ(sizeof(UKE_PEN_SUBMIT), 72);
    CHECK_EQ(offsetof(UKE_PEN_SUBMIT, TiltX), 64);
    CHECK_EQ(offsetof(UKE_PEN_SUBMIT, TiltY), 68);
    CHECK_EQ(offsetof(UKE_PEN_SUBMIT, BleBody) + sizeof submit.BleBody, 64);
    CHECK_EQ(sizeof(UKE_PEN_PEN_SAMPLE), 20);
}

static void TestPressureScale(void)
{
    CHECK_EQ(UkePenScalePressure(0), 0);
    CHECK_EQ(UkePenScalePressure(1), 1);
    CHECK_EQ(UkePenScalePressure(0x0100), 256);
    CHECK_EQ(UkePenScalePressure(0x2000), 8192);
    CHECK_EQ(UkePenScalePressure(0x3000), 12287);
    CHECK_EQ(UkePenScalePressure(0x4000), 16383);
    CHECK_EQ(UkePenScalePressure(0xFFFF), 16383);

    CHECK_EQ(UkePenScalePressureM80p(0), 0);
    CHECK_EQ(UkePenScalePressureM80p(0x0100), 512);
    CHECK_EQ(UkePenScalePressureM80p(0x1000), 8193);
    CHECK_EQ(UkePenScalePressureM80p(0x1FFF), 16383);
    CHECK_EQ(UkePenScalePressureM80p(0xFFFF), 16383);

    CHECK_EQ(UkePenScalePressureRange(0x2000, 0x4000), 8192);
    CHECK_EQ(UkePenScalePressureRange(0x1000, 0x4000), 4096);
    /* A zero range falls back to the BLE range instead of dividing by zero. */
    CHECK_EQ(UkePenScalePressureRange(100, 0), 100);
}

static void TestBleAccept(void)
{
    UKE_PEN_STATE st;
    uke_u8 pressure[14];
    uke_u8 body[1] = { 0x6E };
    uke_u8 motion[20];

    UkePenReset(&st);
    memset(motion, 0xAA, sizeof motion);
    PutPressure(pressure, 0x1234);

    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(100)), 1);
    CHECK_EQ(st.BleLastRaw, 0x1234);
    CHECK_EQ(st.BlePressureSamples, 1);
    CHECK_EQ(st.BleConnected, 1);

    /* Replay at the same or older timestamp is rejected. */
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(100)), 0);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(99)), 0);
    CHECK_EQ(st.BleRejectedReplay, 2);

    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(101)), 1);

    /* Wrong length / unknown id / short body. */
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 13, MS(102)), 0);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 15, MS(102)), 0);
    CHECK_EQ(UkePenBleAccept(&st, 9, pressure, 14, MS(102)), 0);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body, 2, MS(102)), 0);
    CHECK_EQ(st.BleRejectedLength, 4);

    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body, 1, MS(103)), 1);
    CHECK_EQ(st.BleBodySamples, 1);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_MOTION, motion, 20, MS(104)), 1);
    CHECK_EQ(st.BleMotionSamples, 1);
}

static void TestStrokeFusion(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 pressure[14];
    uke_u8 packed[UKE_PEN_REPORT_LEN];

    UkePenReset(&st);
    PutPressure(pressure, 0x2000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(100)), 1);

    /* Touch down 2 ms after the pressure sample. */
    CHECK_EQ(UkePenPanelSample(&st, 1000, 2000, 1, 0, MS(102), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(rep.Pressure, 8192);
    CHECK_EQ(rep.X, 1000);
    CHECK_EQ(rep.Y, 2000);

    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[0], 1);
    CHECK_EQ(packed[1], 0x03);
    CHECK_EQ(packed[2] | (packed[3] << 8), 1000);
    CHECK_EQ(packed[4] | (packed[5] << 8), 2000);
    CHECK_EQ(packed[6] | (packed[7] << 8), 8192);

    /* Identical position and pressure: no duplicate report. */
    CHECK_EQ(UkePenPanelSample(&st, 1000, 2000, 1, 0, MS(110), &rep), 0);

    /* Keep the panel contact alive, then let the pressure age out (240 ms)
     * while the tip stays down. */
    CHECK_EQ(UkePenPanelSample(&st, 1000, 2000, 1, 0, MS(340), &rep), 0);
    CHECK_EQ(UkePenTick(&st, MS(350), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.Pressure, 0);

    /* Fresh pressure resumes within the same stroke. */
    PutPressure(pressure, 0x1000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(360)), 1);
    UkePenBuildReport(&st, MS(360), &rep);
    CHECK_EQ(rep.Pressure, 4096);

    /* Lift: tip clears immediately, InRange is held for the confirm window. */
    CHECK_EQ(UkePenPanelSample(&st, 1000, 2000, 0, 0, MS(370), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(rep.Pressure, 0);
    CHECK_EQ(UkePenTick(&st, MS(380), &rep), 0);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(UkePenTick(&st, MS(390), &rep), 1);
    CHECK_EQ(rep.InRange, 0);

    /* A stale sample from the previous stroke must not leak into a new one. */
    CHECK_EQ(UkePenPanelSample(&st, 1200, 2200, 1, 0, MS(400), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.Pressure, 0); /* sample at 360 ms predates the 370 ms lift */

    PutPressure(pressure, 0x0400);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(401)), 1);
    UkePenBuildReport(&st, MS(401), &rep);
    CHECK_EQ(rep.Pressure, 1024);
}

static void TestPanelTimeoutAndClamp(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;

    UkePenReset(&st);
    CHECK_EQ(UkePenPanelSample(&st, 40000, 30000, 1, 0, MS(10), &rep), 1);
    CHECK_EQ(rep.X, UKE_PEN_X_MAX);
    CHECK_EQ(rep.Y, UKE_PEN_Y_MAX);
    CHECK_EQ(st.PanelClamped, 2);

    CHECK_EQ(UkePenTick(&st, MS(70), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(st.PanelTimeouts, 1);

    /* Stale sample is ignored. */
    CHECK_EQ(UkePenPanelSample(&st, 10, 10, 1, 0, MS(5), &rep), 0);
}

static void TestHoverAndBleDisconnect(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 pressure[14];

    UkePenReset(&st);
    PutPressure(pressure, 0x0800);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(100)), 1);
    CHECK_EQ(UkePenPanelSample(&st, 500, 600, 0, 1, MS(101), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(rep.Pressure, 0);
    CHECK_EQ(UkePenTick(&st, MS(220), &rep), 1);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(st.PanelTimeouts, 1);

    CHECK_EQ(UkePenPanelSample(&st, 700, 800, 1, 0, MS(300), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.Pressure, 0); /* old BLE sample is 200 ms old */

    PutPressure(pressure, 0x2000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(301)), 1);
    UkePenBuildReport(&st, MS(301), &rep);
    CHECK_EQ(rep.Pressure, 8192);

    CHECK_EQ(UkePenBleDisconnect(&st, MS(310), &rep), 1);
    CHECK_EQ(st.BleDisconnects, 1);
    CHECK_EQ(st.BleConnected, 0);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.Pressure, 0);

    /* A frame after disconnect is treated as a fresh connection. */
    PutPressure(pressure, 0x0100);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(320)), 1);
    CHECK_EQ(st.BleConnected, 1);
    UkePenBuildReport(&st, MS(320), &rep);
    CHECK_EQ(rep.Pressure, 256);
}

static void TestTimeWrap(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 pressure[14];
    const uke_u64 base = 0xFFFFFFFF00000000ULL;

    UkePenReset(&st);
    PutPressure(pressure, 0x1000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, base), 1);
    CHECK_EQ(UkePenPanelSample(&st, 1, 2, 1, 0, base + MS(1), &rep), 1);
    CHECK_EQ(UkePenPanelSample(&st, 3, 4, 1, 0, base + MS(2), &rep), 1);
    CHECK_EQ(rep.Pressure, 4096);
}

static void TestPressureEdgeSelection(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 pressure[14];

    /* Sample more than 8 ms before onset is not adopted. */
    UkePenReset(&st);
    PutPressure(pressure, 0x3000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(100)), 1);
    CHECK_EQ(UkePenPanelSample(&st, 10, 20, 1, 0, MS(120), &rep), 1);
    CHECK_EQ(rep.Pressure, 0);

    /* A sample arriving within 16 ms after onset is adopted. */
    PutPressure(pressure, 0x3000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(130)), 1);
    UkePenBuildReport(&st, MS(130), &rep);
    CHECK_EQ(rep.Pressure, 12287);
}

static void TestReportPacking23(void)
{
    UKE_PEN_REPORT rep;
    uke_u8 packed[UKE_PEN_REPORT_LEN];

    memset(&rep, 0, sizeof rep);
    rep.X = 0x1234U;
    rep.Y = 0x5678U;
    rep.Pressure = 0x3FFFU;
    rep.Tip = 1U;
    rep.InRange = 1U;
    rep.Barrel = 0U;
    rep.TiltX = -30;
    rep.TiltY = 45;
    rep.Twist = 12345U;
    rep.ScanTime = 0xABCDU;
    rep.TransducerSerial = 0x11223344U;
    rep.TransducerVendorId = 0x2717U;
    rep.BatteryStrength = 87U;

    memset(packed, 0xAA, sizeof packed);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[0], 1U);
    CHECK_EQ(packed[1], 0x03U);
    CHECK_EQ(packed[2], 0x34U);
    CHECK_EQ(packed[3], 0x12U);
    CHECK_EQ(packed[4], 0x78U);
    CHECK_EQ(packed[5], 0x56U);
    CHECK_EQ(packed[6], 0xFFU);
    CHECK_EQ(packed[7], 0x3FU);
    CHECK_EQ(packed[8], 0x48U);  /* -3000 = 0xF448 LE */
    CHECK_EQ(packed[9], 0xF4U);
    CHECK_EQ(packed[10], 0x94U); /* +4500 = 0x1194 LE */
    CHECK_EQ(packed[11], 0x11U);
    CHECK_EQ(packed[12], 0x39U); /* 12345 = 0x3039 LE */
    CHECK_EQ(packed[13], 0x30U);
    CHECK_EQ(packed[14], 0xCDU);
    CHECK_EQ(packed[15], 0xABU);
    CHECK_EQ(packed[16], 0x44U);
    CHECK_EQ(packed[17], 0x33U);
    CHECK_EQ(packed[18], 0x22U);
    CHECK_EQ(packed[19], 0x11U);
    CHECK_EQ(packed[20], 0x17U);
    CHECK_EQ(packed[21], 0x27U);
    CHECK_EQ(packed[22], 87U);

    memset(&rep, 0, sizeof rep);
    rep.X = 1U;
    rep.Y = 2U;
    rep.Pressure = 3U;
    rep.InRange = 1U;
    rep.Invert = 1U;
    rep.Eraser = 1U;
    rep.SecondaryBarrel = 1U;
    rep.Barrel = 1U;
    rep.TiltXCenti = -6550;
    rep.TiltYCenti = 6550;
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], 0x3DU); /* InRange|Barrel|Invert|Eraser|SecondaryBarrel */
    CHECK_EQ(packed[8], 0x6AU); /* -6550 = 0xE66A */
    CHECK_EQ(packed[9], 0xE6U);
    CHECK_EQ(packed[10], 0x96U); /* +6550 = 0x1996 */
    CHECK_EQ(packed[11], 0x19U);
}

static void TestTiltClampAndPanelPressure(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    UKE_PEN_PEN_SAMPLE sample;
    uke_u8 packed[UKE_PEN_REPORT_LEN];
    uke_u8 pressure[14];

    memset(&sample, 0, sizeof sample);
    UkePenReset(&st);

    /* In-range bit clear on a fresh state: no contact, no tilt. */
    sample.X = 100U;
    sample.Y = 200U;
    sample.Pressure = 12000U;
    sample.TiltX = 30;
    sample.TiltY = 40;
    (void)UkePenPanelPenSample(&st, &sample, MS(5), &rep);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(rep.Pressure, 0);
    CHECK_EQ(rep.TiltX, 0);
    CHECK_EQ(rep.TiltY, 0);

    /* Tip with out-of-range tilt clamps to the HID limits.  Without BLE the
     * panel pressure is reported. */
    sample.Tip = 1U;
    sample.InRange = 1U;
    sample.TiltX = 200;
    sample.TiltY = -200;
    CHECK_EQ(UkePenPanelPenSample(&st, &sample, MS(10), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(rep.X, 100);
    CHECK_EQ(rep.Y, 200);
    CHECK_EQ(rep.Pressure, 12000);
    CHECK_EQ(rep.TiltX, UKE_PEN_TILT_MAX);
    CHECK_EQ(rep.TiltY, -UKE_PEN_TILT_MAX);

    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[8], 0x70U);  /* +6000 = 0x1770 LE */
    CHECK_EQ(packed[9], 0x17U);
    CHECK_EQ(packed[10], 0x90U); /* -6000 = 0xE890 LE */
    CHECK_EQ(packed[11], 0xE8U);

    /* Pressure above the logical maximum is clamped, not wrapped. */
    {
        UKE_PEN_STATE clampState;
        UKE_PEN_PEN_SAMPLE clampSample = sample;

        clampSample.Pressure = 0xFFFFU;
        UkePenReset(&clampState);
        CHECK_EQ(UkePenPanelPenSample(&clampState, &clampSample, MS(12), &rep), 1);
        CHECK_EQ(rep.Pressure, UKE_PEN_PRESSURE_HID_MAX);
    }

    /* A fresh BLE sample overrides the panel pressure. */
    PutPressure(pressure, 0x2000);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pressure, 14, MS(11)), 1);
    UkePenBuildReport(&st, MS(11), &rep);
    CHECK_EQ(rep.Pressure, 8192);

    /* Dropping InRange releases the tip; tilt disappears after the lift
     * confirm window. */
    sample.Tip = 1U;
    sample.InRange = 0U;
    CHECK_EQ(UkePenPanelPenSample(&st, &sample, MS(20), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.Pressure, 0);
    CHECK_EQ(UkePenTick(&st, MS(40), &rep), 1);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(rep.TiltX, 0);
    CHECK_EQ(rep.TiltY, 0);
}

static void TestPanelSourceDefault(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 packed[UKE_PEN_REPORT_LEN];

    CHECK_EQ(UkePenPanelSourceFromRegistry(0), UKE_PEN_PANEL_SOURCE_BRIDGE);
    CHECK_EQ(UkePenPanelSourceFromRegistry(1), UKE_PEN_PANEL_SOURCE_TOUCH);
    CHECK_EQ(UkePenPanelSourceFromRegistry(2), UKE_PEN_PANEL_SOURCE_BRIDGE);
    CHECK_EQ(UkePenPanelSourceFromRegistry(0xFFFFFFFFU), UKE_PEN_PANEL_SOURCE_BRIDGE);

    /* PenPanelSource=0 keeps the historical bridge submit path: no producer
     * polling, no tilt, same tip/hover semantics. */
    UkePenReset(&st);
    CHECK_EQ(UkePenPanelSample(&st, 321, 654, 1, 0, MS(10), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.InRange, 1);
    CHECK_EQ(rep.Pressure, 0);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[8], 0U);
    CHECK_EQ(packed[9], 0U);

    CHECK_EQ(UkePenPanelSample(&st, 321, 654, 0, 0, MS(20), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 1); /* lift confirm window */
    CHECK_EQ(UkePenTick(&st, MS(40), &rep), 1);
    CHECK_EQ(rep.InRange, 0);
}

static void TestSequenceDedup(void)
{
    UKE_PEN_PANEL_POLL poll;

    UkePenPanelPollReset(&poll);
    CHECK_EQ(poll.SequenceValid, 0);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(10)), 1);
    CHECK_EQ(poll.FramesAccepted, 1);

    /* Byte-identical republish still gets a new Sequence; the same Sequence
     * is the dedup key and must not refresh the sample time. */
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(15)), 0);
    CHECK_EQ(poll.FramesDuplicate, 1);
    CHECK_EQ(poll.LastFrameTime, MS(10));

    CHECK_EQ(UkePenPanelPollAccept(&poll, 2U, MS(20)), 1);
    CHECK_EQ(poll.LastFrameTime, MS(20));
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(21)), 0);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 3U, MS(19)), 0);
    CHECK_EQ(poll.LastFrameTime, MS(20));
    UkePenPanelPollReset(&poll);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 0xFFFFFFFFU, MS(30)), 1);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(40)), 1); /* 32-bit wrap */
    CHECK_EQ(poll.FramesAccepted, 2);
}

static void TestStaleTimeoutAndProducerMissing(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    UKE_PEN_PEN_SAMPLE sample;
    UKE_PEN_PANEL_POLL poll;

    memset(&sample, 0, sizeof sample);
    UkePenReset(&st);
    UkePenPanelPollReset(&poll);

    /* Producer never appeared: no phantom report and no timeout. */
    CHECK_EQ(UkePenPanelPollAge(&st, &poll, MS(1000), &rep), 0);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(poll.StaleReleases, 0);
    CHECK_EQ(st.PanelTimeouts, 0);

    /* A live frame holds the tip; duplicate sequences alone must not keep a
     * dead producer's contact alive. */
    sample.X = 50U;
    sample.Y = 60U;
    sample.Pressure = 700U;
    sample.Tip = 1U;
    sample.InRange = 1U;
    sample.TiltX = 7;
    sample.TiltY = -7;
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(100)), 1);
    CHECK_EQ(UkePenPanelPenSample(&st, &sample, MS(100), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(130)), 0);
    CHECK_EQ(UkePenPanelPollAge(&st, &poll, MS(150), &rep), 0);
    CHECK_EQ(rep.Tip, 1); /* exactly 50 ms is not stale yet */

    CHECK_EQ(UkePenPanelPollAge(&st, &poll, MS(151), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(rep.Pressure, 0);
    CHECK_EQ(rep.TiltX, 0);
    CHECK_EQ(rep.TiltY, 0);
    CHECK_EQ(poll.StaleReleases, 1);
    CHECK_EQ(st.PanelTimeouts, 1);
    CHECK_EQ(UkePenPanelPollAge(&st, &poll, MS(300), &rep), 0);
    CHECK_EQ(poll.StaleReleases, 1);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(320)), 0);

    /* The producer returns with a new sequence: contact re-engages. */
    sample.Pressure = 900U;
    CHECK_EQ(UkePenPanelPollAccept(&poll, 2U, MS(400)), 1);
    CHECK_EQ(UkePenPanelPenSample(&st, &sample, MS(400), &rep), 1);
    CHECK_EQ(rep.Tip, 1);
    CHECK_EQ(rep.Pressure, 900);

    /* The timer's UkePenTick also releases a kernel-sourced tip when the poll
     * path stops running (e.g. the touch interface failed to open). */
    UkePenReset(&st);
    UkePenPanelPollReset(&poll);
    CHECK_EQ(UkePenPanelPollAccept(&poll, 1U, MS(500)), 1);
    CHECK_EQ(UkePenPanelPenSample(&st, &sample, MS(500), &rep), 1);
    CHECK_EQ(UkePenTick(&st, MS(560), &rep), 1);
    CHECK_EQ(rep.Tip, 0);
    CHECK_EQ(rep.InRange, 0);
    CHECK_EQ(st.PanelTimeouts, 1);
}

static int Replay(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[512];
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep = {0};

    if (!f) {
        printf("cannot open %s\n", path);
        return 2;
    }
    UkePenReset(&st);
    while (fgets(line, sizeof line, f)) {
        char kind = 0;
        unsigned long long t = 0;
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') {
            continue;
        }
        if (sscanf(line, " %c %llu", &kind, &t) < 2) {
            continue;
        }
        if (kind == 'P') {
            unsigned x = 0, y = 0, tip = 0, hover = 0;
            if (sscanf(line, " P %llu %u %u %u %u", &t, &x, &y, &tip, &hover) == 5) {
                (void)UkePenPanelSample(&st, (uke_u16)x, (uke_u16)y,
                                        (uke_u8)tip, (uke_u8)hover, t, &rep);
            }
        } else if (kind == 'B') {
            unsigned id = 0;
            char hex[128] = {0};
            if (sscanf(line, " B %llu %u %120s", &t, &id, hex) == 3) {
                uke_u8 body[32];
                size_t n = strlen(hex) / 2;
                size_t i;
                if (n > sizeof body) {
                    n = sizeof body;
                }
                for (i = 0; i < n; ++i) {
                    unsigned v = 0;
                    if (sscanf(hex + i * 2, "%2x", &v) != 1) {
                        break;
                    }
                    body[i] = (uke_u8)v;
                }
                (void)UkePenBleAccept(&st, (uke_u8)id, body, (uke_u32)n, t);
                UkePenBuildReport(&st, t, &rep);
            }
        } else if (kind == 'D') {
            (void)UkePenBleDisconnect(&st, t, &rep);
        } else if (kind == 'T') {
            (void)UkePenTick(&st, t, &rep);
        } else {
            continue;
        }
        printf("{\"t\":%llu,\"x\":%u,\"y\":%u,\"tip\":%u,\"inrange\":%u,"
               "\"pressure\":%u,\"changed\":%u,\"emitted\":%llu}\n",
               t, rep.X, rep.Y, rep.Tip, rep.InRange, rep.Pressure,
               rep.Changed, (unsigned long long)st.ReportsEmitted);
    }
    fclose(f);
    return 0;
}

static void TestFlagBitOrder(void)
{
    UKE_PEN_REPORT rep;
    uke_u8 packed[UKE_PEN_REPORT_LEN];

    CHECK_EQ(UKE_PEN_FLAG_INRANGE, 0x01U);
    CHECK_EQ(UKE_PEN_FLAG_TIP, 0x02U);
    CHECK_EQ(UKE_PEN_FLAG_BARREL, 0x04U);
    CHECK_EQ(UKE_PEN_STATUS_V1_SIZE, 240U);

    memset(&rep, 0, sizeof(rep));
    rep.InRange = 1U;
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], 0x01U); /* descriptor: In Range is bit0, Tip bit1 */

    rep.Tip = 1U;
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], 0x03U); /* contact: both bits, unchanged */
}

static void TestHandContactRequiresPressure(void)
{
    UKE_PEN_STATE state;
    uke_u8 body[UKE_PEN_BLE_BODY_LEN_PRESSURE] = {0};
    UkePenReset(&state);
    CHECK_EQ(UkePenHandPressureTip(&state, 1), 0);
    body[0] = 12;
    CHECK_EQ(UkePenBleAccept(&state, UKE_PEN_BLE_ID_PRESSURE, body, sizeof(body), 10), 1);
    CHECK_EQ(UkePenHandPressureTip(&state, 9), 0);
    CHECK_EQ(UkePenHandPressureTip(&state, 10), 1);
    CHECK_EQ(UkePenHandPressureTip(&state, 10 + UKE_PEN_PRESSURE_INPUT_MAX_AGE + 1), 0);
    state.LiftTime = 11;
    CHECK_EQ(UkePenHandPressureTip(&state, 11), 0);
    body[0] = 0;
    CHECK_EQ(UkePenBleAccept(&state, UKE_PEN_BLE_ID_PRESSURE, body, sizeof(body), 12), 1);
    CHECK_EQ(UkePenHandPressureTip(&state, 12), 0);
    body[0] = 9;
    CHECK_EQ(UkePenBleAccept(&state, UKE_PEN_BLE_ID_PRESSURE, body, sizeof(body), 13), 1);
    UkePenBleDisconnect(&state, 14, NULL);
    CHECK_EQ(UkePenHandPressureTip(&state, 14), 0);
}

static void PutReport5(uke_u8 body[14], uke_u16 raw, uke_u32 tickMs)
{
    memset(body, 0, 14);
    body[0] = (uke_u8)(raw & 0xFFU);
    body[1] = (uke_u8)((raw >> 8) & 0xFFU);
    /* Real Pad 7 Focus Pen tx1=28571 (0x6F9B), tx2=17391 (0x43EF), const=0x38 0xA2 */
    body[4] = 0x9BU; body[5] = 0x6FU;
    body[6] = 0xEFU; body[7] = 0x43U;
    body[8] = (uke_u8)(tickMs & 0xFFU);
    body[9] = (uke_u8)((tickMs >> 8) & 0xFFU);
    body[10] = (uke_u8)((tickMs >> 16) & 0xFFU);
    body[11] = (uke_u8)((tickMs >> 24) & 0xFFU);
    body[12] = 0x38U; body[13] = 0xA2U;
}

static void TestAndroidReport5FifoAndTransitions(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 body[14];
    uke_u8 packed[UKE_PEN_REPORT_LEN];
    unsigned i;

    UkePenReset(&st);
    UkePenSetBlePressureMax(&st, UKE_PEN_PRESSURE_M80P_RAW_MAX);

    /* 1. Away -> Hover (BLE streaming raw=0 at ~70 Hz) */
    PutReport5(body, 0U, 1000U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(100)), 1);
    CHECK_EQ(st.BleLastTx1Freq, 28571U);
    CHECK_EQ(st.BleLastTx2Freq, 17391U);
    CHECK_EQ(st.BleLastPenTickMs, 1000U);
    CHECK_EQ(st.BarrelPressed, 0U); /* Report 5 never sets barrel */

    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 16000U, 10000U, 12, -15, MS(104), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.Pressure, 0U);
    CHECK_EQ(rep.X, 16000U);
    CHECK_EQ(rep.Y, 10000U);
    CHECK_EQ(rep.TiltX, 12);
    CHECK_EQ(rep.TiltY, -15);
    CHECK_EQ(rep.Barrel, 0U);

    /* 2. Hover -> Light Press BEFORE BLE pressure arrives (~10ms lead):
     * Android guarantees instant Tip=1 with raw_out_p = 1 (M80p scaled = 2). */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 16050U, 10020U, 12, -15, MS(108), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(1U));
    CHECK(rep.Pressure > 0U);

    /* 3. Light Press -> Heavy Press: BLE Report 5 arrives (FIFO push + pop + retain) */
    PutReport5(body, 300U, 1010U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(112)), 1);
    PutReport5(body, 2064U, 1017U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(114)), 1);
    CHECK_EQ(st.BleFifoCount, 2U);

    /* First hand frame pops 300 -> M80p scaled 600 */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 16100U, 10040U, 14, -14, MS(116), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(300U));
    CHECK_EQ(st.BleFifoCount, 1U);

    /* Second hand frame pops 2064 -> M80p scaled 4128 */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 16150U, 10060U, 15, -13, MS(120), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(2064U));
    CHECK_EQ(st.BleFifoCount, 0U);

    /* Third hand frame (FIFO empty, 240Hz SPI between 150Hz BLE): retains cur_p=2064 */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 16200U, 10080U, 15, -13, MS(124), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(2064U));

    /* Full M80p max 8191 scales cleanly to HID max 16383 */
    PutReport5(body, 8191U, 1025U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(126)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 16250U, 10100U, 15, -13, MS(128), &rep), 1);
    CHECK_EQ(rep.Pressure, UKE_PEN_PRESSURE_HID_MAX);

    /* 4. FIFO overflow cap 10 drops oldest + zero-flush eliminates lift lag */
    for (i = 0U; i < 12U; ++i) {
        PutReport5(body, (uke_u16)(1000U + i * 100U), 1030U + i);
        CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(130 + i)), 1);
    }
    CHECK_EQ(st.BleFifoCount, UKE_PEN_BLE_FIFO_CAP);
    /* Non-zero -> 0 immediately flushes all 10 queued entries and pushes single 0 */
    PutReport5(body, 0U, 1050U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(145)), 1);
    CHECK_EQ(st.BleFifoCount, 1U);
    CHECK_EQ(st.BleLastPushed, 0U);

    /* 5. Lift to Hover: Tip=0, InRange=1, Pressure=0 (even if stale pressure existed) */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 16260U, 10110U, 10, -10, MS(150), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.Pressure, 0U);
    CHECK_EQ(st.BleCurPressure, 0U);

    /* Even if BLE still has queued positive pressure while header says hover=1, hover masks it */
    PutReport5(body, 1500U, 1060U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(152)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 16270U, 10120U, 10, -10, MS(154), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.Pressure, 0U);

    /* 6. Barrel button mapping: active while InRange, cleared when Away or disconnected */
    UkePenSetBarrel(&st, 1U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 16270U, 10120U, 10, -10, MS(158), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Barrel, 1U);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], UKE_PEN_FLAG_INRANGE | UKE_PEN_FLAG_BARREL);

    /* 7. Hover -> Away (present==0): immediate Out-of-Range (InRange=0, Tip=0, Pressure=0, Tilt=0, Barrel=0) */
    CHECK_EQ(UkePenHandFuse(&st, 0U, 1U, 0U, 0U, 0, 0, MS(162), &rep), 1);
    CHECK_EQ(rep.InRange, 0U);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.Pressure, 0U);
    CHECK_EQ(rep.TiltX, 0);
    CHECK_EQ(rep.TiltY, 0);
    CHECK_EQ(rep.Barrel, 0U);

    /* 8. Pressure freshness timeout (>240ms) + BLE disconnect fallback */
    UkePenSetBarrel(&st, 0U);
    PutReport5(body, 4096U, 1100U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(200)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 10000U, 8000U, 0, 0, MS(205), &rep), 1);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(4096U));
    /* At 200 + 241ms = 441ms: stale BLE pressure expires -> drops to minimum tip pressure scale(1) */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 10010U, 8000U, 0, 0, MS(441), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(1U));

    /* Fresh BLE resumes, then BLE disconnect clears FIFO and drops to minimum tip pressure */
    PutReport5(body, 3000U, 1200U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(450)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 10020U, 8000U, 0, 0, MS(454), &rep), 1);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(3000U));
    CHECK_EQ(UkePenBleDisconnect(&st, MS(458), &rep), 1);
    CHECK_EQ(st.BleConnected, 0U);
    CHECK_EQ(st.BleFifoCount, 0U);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, UkePenScalePressureM80p(1U));

    /* 9. P81c (Focus Pen Pro 0x5081, raw max 16383) 1:1 scaling */
    UkePenReset(&st);
    UkePenSetBlePressureMax(&st, UKE_PEN_PRESSURE_P81C_RAW_MAX);
    PutReport5(body, 8192U, 2000U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(10)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 5000U, 5000U, 0, 0, MS(14), &rep), 1);
    CHECK_EQ(rep.Pressure, 8192U);
    PutReport5(body, 16383U, 2010U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, body, 14, MS(18)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 5010U, 5000U, 0, 0, MS(22), &rep), 1);
    CHECK_EQ(rep.Pressure, 16383U);
}

static void TestNativeStrokeContinuity(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 pbody[14];

    /* 1. OnsetWaitEnabled defers Tip=1 up to 16ms until BLE pressure arrives or 16ms expires. */
    UkePenReset(&st);
    UkePenSetBlePressureMax(&st, UKE_PEN_PRESSURE_P81C_RAW_MAX);
    UkePenSetOnsetWait(&st, 1U);
    UkePenSetBleConnected(&st, 1U, MS(5));
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1000U, 1000U, 0, 0, MS(10), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Tip, 0U);
    /* BLE pressure arrives within 16ms onset window -> immediate Tip=1. */
    PutReport5(pbody, 4000U, 100U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pbody, 14, MS(14)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1005U, 1005U, 0, 0, MS(15), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(rep.Pressure, 4000U);

    /* 2. Confirmed BLE lift (16ms continuous zero): drops Tip=1 to hover without panel hover flag. */
    PutReport5(pbody, 0U, 110U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pbody, 14, MS(20)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1010U, 1010U, 0, 0, MS(24), &rep), 1);
    /* Flush FIFO consumed the 0 -> curP == 0, still <16ms since MS(20) so Tip holds. */
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1015U, 1015U, 0, 0, MS(37), &rep), 1);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.InRange, 1U);

    /* 3. Edge lift deferral (32ms at outer 48px) + freeze-point-on-lift when present==0. */
    UkePenReset(&st);
    UkePenSetBlePressureMax(&st, UKE_PEN_PRESSURE_P81C_RAW_MAX);
    PutReport5(pbody, 5000U, 200U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pbody, 14, MS(10)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 20U, 500U, 0, 0, MS(12), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    CHECK_EQ(st.EdgeStrokeActive, 1U);
    /* Hover jitter at MS(20) (<32ms) holds Tip=1 at bezel edge. */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 20U, 505U, 0, 0, MS(20), &rep), 1);
    CHECK_EQ(rep.Tip, 1U);
    /* Past 32ms from MS(20) (at MS(53)): releases to hover. */
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 20U, 505U, 0, 0, MS(53), &rep), 1);
    CHECK_EQ(rep.Tip, 0U);
    CHECK_EQ(rep.InRange, 1U);

    /* Sudden present==0 during active stroke freezes LastContact coordinates instead of snapping to 0,0. */
    PutReport5(pbody, 6000U, 300U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pbody, 14, MS(60)), 1);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1234U, 5678U, 0, 0, MS(62), &rep), 1);
    CHECK_EQ(UkePenHandFuse(&st, 0U, 1U, 0U, 0U, 0, 0, MS(66), &rep), 1);
    CHECK_EQ(rep.InRange, 0U);
    CHECK_EQ(rep.X, 1234U);
    CHECK_EQ(rep.Y, 5678U);
}

static void TestNativeGesturesAndRadial(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    UKE_PEN_AUX_REPORT aux;
    uke_u8 body1[1];
    uke_u8 pbody[14];

    UkePenReset(&st);
    UkePenSetBlePressureMax(&st, UKE_PEN_PRESSURE_P81C_RAW_MAX);

    /* Squeeze down/up maps to Barrel and auto-clears after 5s timeout if release is lost. */
    UkePenSetConfig(&st, UKE_PEN_DOUBLE_TAP_ERASER, UKE_PEN_SLIDE_RADIAL, 1U, 0U);
    body1[0] = 0x01U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body1, 1U, MS(10)), 1);
    CHECK_EQ(st.SqueezeDown, 1U);
    CHECK_EQ(st.BarrelPressed, 1U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 1000U, 1000U, 0, 0, MS(12), &rep), 1);
    CHECK_EQ(rep.Barrel, 1U);
    CHECK_EQ(UkePenTick(&st, MS(5020), &rep), 1);
    CHECK_EQ(st.SqueezeDown, 0U);
    CHECK_EQ(rep.Barrel, 0U);

    /* Legacy Eraser mode still sets Invert=1, Eraser=1, Tip=0 on contact. */
    PutReport5(pbody, 5000U, 100U);
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_PRESSURE, pbody, 14, MS(5030)), 1);
    body1[0] = 0x02U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body1, 1U, MS(5040)), 1);
    CHECK_EQ(st.EraserMode, 1U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 0U, 1000U, 1000U, 0, 0, MS(5045), &rep), 1);
    CHECK_EQ(rep.InRange, 1U);
    CHECK_EQ(rep.Invert, 1U);
    CHECK_EQ(rep.Eraser, 1U);
    CHECK_EQ(rep.Tip, 0U);

    /* Slide up (0x03) / down (0x04) emits Radial Controller Report 3 (+150 / -150 dial ticks). */
    body1[0] = 0x03U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body1, 1U, MS(5060)), 1);
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Len, UKE_PEN_RADIAL_REPORT_LEN);
    CHECK_EQ(aux.Data[0], UKE_PEN_RADIAL_REPORT_ID);
    /* dial = +150 -> (150 << 1) = 300 = 0x012C */
    CHECK_EQ(aux.Data[1], 0x2CU);
    CHECK_EQ(aux.Data[2], 0x01U);

    /* Negative dial delta -150 packs cleanly without UB. */
    body1[0] = 0x04U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body1, 1U, MS(5070)), 1);
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Data[0], UKE_PEN_RADIAL_REPORT_ID);

    /* SlideMode Zoom emits Keyboard Report 2 press + release pairs. */
    UkePenSetConfig(&st, UKE_PEN_DOUBLE_TAP_SECONDARY, UKE_PEN_SLIDE_ZOOM, 1U, 0U);
    CHECK_EQ(st.EraserMode, 0U);
    body1[0] = 0x03U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_BODY, body1, 1U, MS(5080)), 1);
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Data[0], UKE_PEN_KEY_REPORT_ID);
    CHECK_EQ(aux.Data[1], 0x01U); /* LCtrl */
    CHECK_EQ(aux.Data[2], 0x2EU); /* =/+ */
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Data[1], 0U);
    CHECK_EQ(aux.Data[2], 0U);

    CHECK_EQ(st.AuxCount, 0U);
}

static void TestMap(void)
{
    UKE_PEN_STATE s;
    UKE_BUTTON_RUNTIME r = {0};
    UKE_BUTTON_MAP m = {sizeof(m), 1, 0, 0, 300, 500, 30};
    UKE_PEN_AUX_REPORT a;
    UKE_BINDING keys[] = {{110, UkeClick, UkeKeyboard, 9, 110},
                          {110, UkeDouble, UkeConsumer, 0, 233},
                          {110, UkeHold, UkeNotify, 0, 77}};
    UkePenReset(&s);
    CHECK(UkeMapValid(&m));
    UkeMapStep(&s,&m,&r,110,MS(1));
    UkeMapStep(&s,&m,&r,0,MS(2));
    CHECK_EQ(s.AuxCount,0U);
    memcpy(m.Entries,keys,sizeof(keys));
    m.Count = 3;
    CHECK(UkeMapValid(&m));
    m.Count = 33;
    CHECK(!UkeMapValid(&m));
    m.Count = 3;
    m.Entries[1].Trigger = UkeClick;
    CHECK(!UkeMapValid(&m));
    m.Entries[1].Trigger = UkeDouble;
    UkeMapStep(&s,&m,&r,110,MS(100));
    UkeMapStep(&s,&m,&r,110,MS(120));
    UkeMapStep(&s,&m,&r,0,MS(150));
    CHECK_EQ(s.AuxCount,0U);
    UkeMapStep(&s,&m,&r,-1,MS(451));
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[0],2U);
    CHECK_EQ(a.Data[1],9U);
    CHECK_EQ(a.Data[2],110U);
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[1] | a.Data[2],0);
    UkeMapStep(&s,&m,&r,110,MS(500));
    UkeMapStep(&s,&m,&r,0,MS(560));
    UkeMapStep(&s,&m,&r,110,MS(600));
    UkeMapStep(&s,&m,&r,0,MS(650));
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[0],7U);
    CHECK_EQ(a.Data[1],233U);
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[1],0U);
    UkeMapStep(&s,&m,&r,110,MS(800));
    UkeMapStep(&s,&m,&r,-1,MS(1300));
    UkeMapStep(&s,&m,&r,0,MS(1400));
    CHECK_EQ(r.Count,1U);
    CHECK_EQ(r.Events[0],77U);
    CHECK_EQ(s.AuxCount,0U);
    m.Count = 1;
    m.Entries[0].Usage = 0;
    CHECK(!UkeMapValid(&m));
    m.Entries[0].Usage = 29;
    m.Entries[0].Modifiers = 1;
    CHECK(UkeMapValid(&m));
    UkeMapStep(&s,&m,&r,110,MS(1500));
    UkeMapStep(&s,&m,&r,0,MS(1510));
    UkeMapStep(&s,&m,&r,110,MS(1515));
    UkeMapStep(&s,&m,&r,0,MS(1520));
    CHECK_EQ(s.AuxCount,2U);
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[1],1U);
    CHECK_EQ(a.Data[2],29U);
    CHECK(UkePenAuxPop(&s,&a));
    CHECK_EQ(a.Data[1] | a.Data[2],0);
    UkeMapStep(&s,&m,&r,110,MS(1600));
    UkeMapStep(&s,&m,&r,-1,MS(6700));
    UkeMapStep(&s,&m,&r,0,MS(6800));
    CHECK_EQ(s.AuxCount,0U);
}

static void TestP81cSideButtons(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    UKE_PEN_AUX_REPORT aux;
    UKE_PEN_HAPTIC_ITEM haptic;
    const uke_u8 squeeze = 0x6EU, doubleTap = 0x58U, release = 0U;
    const uke_u8 slideUp = 0x61U, slideDown = 0x5BU, pageUp = 0x4BU, pageDown = 0x4EU;
    const uke_u8 legacyShortcut[] = {0x05U, 0x06U};
    uke_u8 packed[UKE_PEN_REPORT_LEN];

    UkePenReset(&st);
    st.BleModel = UKE_PEN_MODEL_P81C;
    CHECK_EQ(st.DoubleTapMode, UKE_PEN_DOUBLE_TAP_SECONDARY);
    UkePenSetConfig(&st, 3U, UKE_PEN_SLIDE_RADIAL, 1U, UKE_PEN_TWIST_DEFAULT);
    CHECK_EQ(st.DoubleTapMode, UKE_PEN_DOUBLE_TAP_SECONDARY); /* Upgrade from 1.0.0.14. */
    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(10)), 1);
    CHECK(UkePenNextDeadline(&st) == MS(5010));
    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(30)), 1);
    CHECK(UkePenNextDeadline(&st) == MS(5010));
    UkePenBuildReport(&st, MS(30), &rep);
    CHECK_EQ(rep.InRange, 0U);
    CHECK_EQ(rep.Barrel, 0U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 1000U, 1000U, 0, 0, MS(40), &rep), 1);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], UKE_PEN_FLAG_INRANGE | UKE_PEN_FLAG_BARREL);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(50)), 1);
    UkePenBuildReport(&st, MS(50), &rep);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], UKE_PEN_FLAG_INRANGE);
    CHECK_EQ(st.HapticCount, 0U);
    CHECK_EQ(st.AuxCount, 0U);

    /* Holding a squeeze past the old shortcut threshold stays a barrel press. */
    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(600)), 1);
    (void)UkePenHandFuse(&st, 1U, 1U, 1000U, 1000U, 0, 0, MS(1099), &rep);
    (void)UkePenTick(&st, MS(1100), &rep);
    CHECK_EQ(rep.Barrel, 1U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(1150)), 1);
    UkePenBuildReport(&st, MS(1150), &rep);
    CHECK_EQ(rep.Barrel, 0U);
    CHECK_EQ(st.AuxCount, 0U);

    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(1800)), 1);
    (void)UkePenTick(&st, MS(6800), &rep);
    CHECK_EQ(st.SqueezeDown, 0U);
    CHECK(UkePenNextDeadline(&st) == 0U);
    CHECK_EQ(st.AuxCount, 0U);

    (void)UkePenHandFuse(&st, 1U, 1U, 1000U, 1000U, 0, 0, MS(6999), &rep);
    CHECK_EQ(UkePenBleAccept(&st, 2, &doubleTap, 1, MS(7000)), 1);
    CHECK_EQ(st.LastBodyCode, 0x58U);
    CHECK_EQ(st.EraserMode, 0U);
    UkePenBuildReport(&st, MS(7000), &rep);
    UkePenPackReport(&rep, packed);
    CHECK_EQ(packed[1], UKE_PEN_FLAG_INRANGE | UKE_PEN_FLAG_SECONDARY_BARREL);
    CHECK_EQ(UkePenHapticsDequeue(&st, MS(7001), &haptic), 1);
    CHECK_EQ(haptic.Fe11Texture, UKE_PEN_HAPTIC_DOUBLE_TAP);
    CHECK_EQ(UkePenBleAccept(&st, 2, &doubleTap, 1, MS(7020)), 1);
    CHECK_EQ(st.AuxCount, 0U);
    CHECK_EQ(st.HapticCount, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(7070)), 1);
    UkePenBuildReport(&st, MS(7070), &rep);
    CHECK_EQ(rep.SecondaryBarrel, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &slideUp, 1, MS(7080)), 1);
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Data[0], 3U);
    CHECK_EQ(aux.Data[1], 0x2CU);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(7100)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &slideDown, 1, MS(7120)), 1);
    CHECK_EQ(UkePenAuxPop(&st, &aux), 1);
    CHECK_EQ(aux.Data[0], 3U);
    CHECK_EQ(aux.Data[1], 0xD4U);

    /* A missing release and a disconnect both clear the secondary button. */
    UkePenReset(&st);
    st.BleModel = UKE_PEN_MODEL_P81C;
    CHECK_EQ(UkePenBleAccept(&st, 2, &doubleTap, 1, MS(7200)), 1);
    CHECK(UkePenNextDeadline(&st) == MS(7300));
    (void)UkePenHandFuse(&st, 1U, 1U, 1000U, 1000U, 0, 0, MS(7299), &rep);
    CHECK_EQ(rep.SecondaryBarrel, 1U);
    CHECK_EQ(UkePenTick(&st, MS(7300), &rep), 1);
    CHECK_EQ(rep.SecondaryBarrel, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(7310)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &doubleTap, 1, MS(7320)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(7330)), 1);
    (void)UkePenBleDisconnect(&st, MS(7340), &rep);
    CHECK_EQ(st.BarrelPressed, 0U);
    CHECK_EQ(st.SecondaryBarrel, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &legacyShortcut[0], 1, MS(7350)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &legacyShortcut[1], 1, MS(7360)), 1);
    CHECK_EQ(st.AuxCount, 0U);
    st.BleModel = UKE_PEN_MODEL_M80P;
    CHECK_EQ(UkePenBleAccept(&st, 2, &squeeze, 1, MS(8000)), 1);
    CHECK_EQ(st.AuxCount, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(8100)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &pageUp, 1, MS(8200)), 1);
    CHECK_EQ(st.AuxCount, 0U);
    CHECK_EQ(UkePenBleAccept(&st, 2, &release, 1, MS(8300)), 1);
    CHECK_EQ(UkePenBleAccept(&st, 2, &pageDown, 1, MS(8400)), 1);
    CHECK_EQ(st.AuxCount, 0U);
}

static void TestHapticsProtocolAndQueue(void)
{
    UKE_PEN_STATE st;
    uke_u8 caps[UKE_PEN_HAPTICS_CAPS_LEN];
    uke_u8 out[UKE_PEN_HAPTICS_OUT_LEN];
    UKE_PEN_HAPTIC_ITEM item;

    UkePenReset(&st);
    UkePenPackHapticsCaps(caps);
    CHECK_EQ(caps[0], UKE_PEN_HAPTICS_CAPS_REPORT_ID);
    /* Ordinal 1 = None (0x1001), Ordinal 2 = Stop (0x1002), Ordinal 3 = Click (0x1003). */
    CHECK_EQ((uke_u16)(caps[1] | (caps[2] << 8)), 0x1001U);
    CHECK_EQ((uke_u16)(caps[3] | (caps[4] << 8)), 0x1002U);
    CHECK_EQ((uke_u16)(caps[5] | (caps[6] << 8)), 0x1003U);
    /* Cutoff time = 5000 ms at bytes 49..50. */
    CHECK_EQ((uke_u16)(caps[49] | (caps[50] << 8)), 5000U);

    /* Manual trigger using Ordinal 3 (Click) at t=100ms. */
    out[0] = UKE_PEN_HAPTICS_OUT_REPORT_ID;
    out[1] = 3U; out[2] = 0U;
    out[3] = 85U;
    out[4] = 1U;
    out[5] = 0U; out[6] = 0U;
    CHECK_EQ(UkePenHapticsHandleOutput(&st, out, sizeof(out), MS(100)), 1);
    CHECK_EQ(UkePenHapticsDequeue(&st, MS(100), &item), 1);
    CHECK_EQ(item.Waveform, 0x1003U);
    CHECK_EQ(item.Intensity, 85U);
    CHECK_EQ(item.Fe11Texture, 0x14U);

    /* Within 60ms cooldown (t=120ms), direct Usage ID 0x1004 queues but waits. */
    out[1] = 0x04U; out[2] = 0x10U;
    CHECK_EQ(UkePenHapticsHandleOutput(&st, out, sizeof(out), MS(120)), 1);
    CHECK_EQ(UkePenHapticsDequeue(&st, MS(120), &item), 0);
    /* Rapid trigger at t=130ms (0x100B Ink) coalesces onto pending item. */
    out[1] = 0x0BU; out[2] = 0x10U;
    CHECK_EQ(UkePenHapticsHandleOutput(&st, out, sizeof(out), MS(130)), 1);
    CHECK_EQ(st.HapticCount, 1U);
    /* After 60ms cooldown expires (t=165ms, <125ms expiry), dequeues coalesced item. */
    CHECK_EQ(UkePenHapticsDequeue(&st, MS(165), &item), 1);
    CHECK_EQ(item.Waveform, 0x100BU);
    CHECK_EQ(item.Fe11Texture, 0x11U);

    /* Expiry check (>125ms): enqueue at 300ms, attempt dequeue at 430ms -> dropped. */
    out[1] = 3U; out[2] = 0U;
    CHECK_EQ(UkePenHapticsHandleOutput(&st, out, sizeof(out), MS(300)), 1);
    CHECK_EQ(UkePenHapticsDequeue(&st, MS(430), &item), 0);
    CHECK_EQ(st.HapticCount, 0U);
}

static void TestMotionTwistAndBattery(void)
{
    UKE_PEN_STATE st;
    UKE_PEN_REPORT rep;
    uke_u8 motion[UKE_PEN_BLE_BODY_LEN_MOTION];

    UkePenReset(&st);
    UkePenSetBattery(&st, 64U, 1U, 1U, 0x0ABCDEF1U, 0x2717U);
    UkePenSetConfig(&st, UKE_PEN_DOUBLE_TAP_ERASER, UKE_PEN_SLIDE_RADIAL,
                    1U, UKE_PEN_TWIST_IMU);
    memset(motion, 0, sizeof(motion));
    /* Axis X = +1000, Axis Y = +1000 -> 45 deg = 4500 centi-deg */
    motion[0] = 0xE8U; motion[1] = 0x03U;
    motion[2] = 0xE8U; motion[3] = 0x03U;
    CHECK_EQ(UkePenBleAccept(&st, UKE_PEN_BLE_ID_MOTION, motion, sizeof(motion), MS(10)), 1);
    CHECK_EQ(st.MotionValid, 1U);
    CHECK_EQ(UkePenHandFuse(&st, 1U, 1U, 4000U, 3000U, 0, 0, MS(12), &rep), 1);
    CHECK_EQ(rep.Twist, 4500U);
    CHECK_EQ(rep.BatteryStrength, 64U);
    CHECK_EQ(rep.TransducerSerial, 0x0ABCDEF1U);
    CHECK_EQ(rep.TransducerVendorId, 0x2717U);
    CHECK_EQ((uke_u32)sizeof(UKE_PEN_HAPTIC_EVENT), 32U);
    CHECK_EQ((uke_u32)sizeof(UKE_PEN_BATTERY_INFO), 24U);
    CHECK_EQ((uke_u32)sizeof(UKE_PEN_CONFIG_INFO), 24U);
}

static void TestEventDeadlines(void)
{
    UKE_PEN_STATE state = {0};
    UKE_PEN_PANEL_POLL poll = {0};
    UKE_PEN_REPORT report;
    const uke_u64 t = 10U * UKE_PEN_MS;

    CHECK(UkePenNextDeadline(&state) == 0U);
    CHECK(UkePenPanelPollAccept(&poll, 7U, t) != 0);
    CHECK(UkePenPanelPollAccept(&poll, 7U, t + 1U) == 0);
    CHECK(UkePenPanelPollAccept(&poll, 8U, t + 2U) != 0);
    state.PanelValid = 1;
    state.PanelLastTime = t;
    state.SqueezeDown = 1;
    state.SqueezePressTime = t;
    CHECK(UkePenNextDeadline(&state) == t + UKE_PEN_PANEL_TIMEOUT + 1U);
    (void)UkePenTick(&state, t + UKE_PEN_PANEL_TIMEOUT + 1U, &report);
    CHECK(UkePenNextDeadline(&state) == t + UKE_PEN_SQUEEZE_TIMEOUT);
    (void)UkePenTick(&state, t + UKE_PEN_SQUEEZE_TIMEOUT, &report);
    CHECK(UkePenNextDeadline(&state) == 0U);

    state.PanelValid = 1;
    state.PanelHover = 1;
    state.PanelLastTime = t;
    state.StrokeStart = t;
    state.OnsetPending = 1;
    state.OnsetWaitEnabled = 1;
    state.BleConnected = 1;
    state.PanelX = 1000;
    state.PanelY = 1000;
    CHECK(UkePenNextDeadline(&state) == t + UKE_PEN_PRESSURE_START_WAIT);
    (void)UkePenTick(&state, t + UKE_PEN_PRESSURE_START_WAIT, &report);
    CHECK(state.OnsetPending == 0U && state.PanelLastTime == t);
}

static void TestTouchLeaseScheduling(void)
{
    UKE_PEN_TOUCH_SYNC sync = {0};
    CHECK(!UkePenTouchSyncDue(&sync, 0, MS(1)));
    CHECK(UkePenTouchSyncDue(&sync, 1, MS(100)));
    UkePenTouchSyncComplete(&sync, 1, 1, MS(100));
    for (uke_u64 t = MS(175); t <= MS(3100); t += UKE_PEN_TOUCH_RENEW_INTERVAL) {
        CHECK(!UkePenTouchSyncDue(&sync, 1, t - 1));
        CHECK(UkePenTouchSyncDue(&sync, 1, t));
        UkePenTouchSyncComplete(&sync, 1, 1, t);
    }
    CHECK(UkePenTouchSyncDue(&sync, 0, MS(3110)));
    UkePenTouchSyncComplete(&sync, 0, 0, MS(3110));
    CHECK(!UkePenTouchSyncDue(&sync, 0, MS(3184)));
    CHECK(UkePenTouchSyncDue(&sync, 0, MS(3185)));
    CHECK(UkePenTouchSyncDue(&sync, 1, MS(3120)));
    UkePenTouchSyncComplete(&sync, 1, 1, MS(3120));
    CHECK(UkePenTouchSyncDue(&sync, 0, MS(3140)));
    UkePenTouchSyncComplete(&sync, 0, 1, MS(3140));
    CHECK(!UkePenTouchSyncDue(&sync, 0, MS(6000)) && sync.NextAttempt == 0);
    UkePenTouchSyncComplete(&sync, 1, 0, MS(6010));
    UkePenTouchSyncComplete(&sync, 0, 0, MS(6020));
    CHECK(!UkePenTouchSyncDue(&sync, 0, MS(6300)) && sync.NextAttempt == 0);
    UkePenTouchSyncComplete(&sync, 1, 1, MS(6300));
    UkePenTouchSyncComplete(&sync, 0, 0, MS(6310));
    CHECK(UkePenTouchSyncDue(&sync, 0, MS(6385)));
    UkePenTouchSyncComplete(&sync, 0, 0, MS(6385));
    CHECK(!UkePenTouchSyncDue(&sync, 0, MS(6500)) && sync.NextAttempt == 0);
}

int main(int argc, char **argv)
{
    TestEventDeadlines();
    TestTouchLeaseScheduling();
    if (argc == 3 && strcmp(argv[1], "--replay") == 0) {
        return Replay(argv[2]);
    }

    TestDescriptor();
    TestHandContactRequiresPressure();
    TestAbiV2();
    TestPressureScale();
    TestBleAccept();
    TestStrokeFusion();
    TestPanelTimeoutAndClamp();
    TestHoverAndBleDisconnect();
    TestTimeWrap();
    TestPressureEdgeSelection();
    TestReportPacking23();
    TestTiltClampAndPanelPressure();
    TestPanelSourceDefault();
    TestSequenceDedup();
    TestStaleTimeoutAndProducerMissing();
    TestFlagBitOrder();
    TestAndroidReport5FifoAndTransitions();
    TestNativeStrokeContinuity();
    TestNativeGesturesAndRadial();
    TestMap();
    TestP81cSideButtons();
    TestHapticsProtocolAndQueue();
    TestMotionTwistAndBattery();

    printf("UKE_PEN_HOST_TEST checks=%u failures=%u\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("UKE_PEN_HOST_TEST=PASS (%u assertions)\n", g_checks);
        return 0;
    }
    printf("UKE_PEN_HOST_TEST=FAIL\n");
    return 1;
}
