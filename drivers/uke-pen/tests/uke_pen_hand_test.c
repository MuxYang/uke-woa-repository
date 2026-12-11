/* SPDX-License-Identifier: MIT */
/*
 * Host tests for the Android-verified uke subtype-0x1D hand-packet parser.
 *
 * Matrix layout (o82_nova_thp_config.ini + libtouchreport.so):
 *   A1 (+0x164): 40 rows x 12 coarse Y-bands (TIP portrait X)
 *   A2 (+0x524):  8 coarse X-bands x 60 cols (TIP portrait Y)
 *   A3 (+0x8E4): 40 rows x 12 coarse Y-bands (RING portrait X)
 *   A4 (+0xCA4):  8 coarse X-bands x 60 cols (RING portrait Y)
 */
#include "uke_pen_hand.h"
#include "uke_pen_proto.h"

#include <stdio.h>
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
    long long _a = (long long)(a); \
    long long _b = (long long)(b); \
    g_checks++; \
    if (_a != _b) { \
        g_failures++; \
        printf("FAIL %s:%d: %s=%lld expected %s=%lld\n", \
               __FILE__, __LINE__, #a, _a, #b, _b); \
    } \
} while (0)

static uke_u8 g_frame[UKE_PEN_HAND_RAW_FRAME_SIZE];

static void MakeHandFrame(uke_u8 hover, uke_u16 marker)
{
    memset(g_frame, 0, sizeof g_frame);
    g_frame[UKE_PEN_HAND_SUBTYPE_OFFSET] = (uke_u8)UKE_PEN_HAND_SUBTYPE;
    g_frame[UKE_PEN_HAND_HOVER_OFFSET] = hover;
    g_frame[UKE_PEN_HAND_MARKER_OFFSET] = (uke_u8)(marker & 0xFFU);
    g_frame[UKE_PEN_HAND_MARKER_OFFSET + 1U] = (uke_u8)((marker >> 8) & 0xFFU);
}

static void PutMatrixCell(unsigned base, unsigned cols,
                          unsigned row, unsigned col, int value)
{
    size_t offset = (size_t)base + (2U * ((size_t)row * cols + col));
    unsigned bits = (unsigned)value;
    g_frame[offset] = (uke_u8)(bits & 0xFFU);
    g_frame[offset + 1U] = (uke_u8)((bits >> 8) & 0xFFU);
}

static void FillMatrix(unsigned base, int value)
{
    unsigned i;
    unsigned bits = (unsigned)value;
    for (i = 0U; i < UKE_PEN_HAND_MATRIX_SAMPLES; ++i) {
        g_frame[base + i * 2U] = (uke_u8)(bits & 0xFFU);
        g_frame[base + i * 2U + 1U] = (uke_u8)((bits >> 8) & 0xFFU);
    }
}

static void PutTip(unsigned portRow, unsigned bandY, int valX,
                   unsigned bandX, unsigned portCol, int valY)
{
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, portRow, bandY, valX);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, bandX, portCol, valY);
}

static void PutRing(unsigned portRow, unsigned bandY, int valX,
                    unsigned bandX, unsigned portCol, int valY)
{
    PutMatrixCell(UKE_PEN_HAND_A3_OFFSET, UKE_PEN_HAND_X_BANDS, portRow, bandY, valX);
    PutMatrixCell(UKE_PEN_HAND_A4_OFFSET, UKE_PEN_HAND_Y_CHANNELS, bandX, portCol, valY);
}

static void TestConstants(void)
{
    CHECK_EQ(UKE_PEN_HAND_RAW_FRAME_SIZE, 5432U);
    CHECK_EQ(UKE_PEN_HAND_SUBTYPE_OFFSET, 0x138U);
    CHECK_EQ(UKE_PEN_HAND_SUBTYPE, 0x1DU);
    CHECK_EQ(UKE_PEN_HAND_PACKET_OFFSET, 0x140U);
    CHECK_EQ(UKE_PEN_HAND_PACKET_SIZE, 0xF38U);
    CHECK_EQ(UKE_PEN_HAND_PACKET_END, 0x1078U);
    CHECK_EQ(UKE_PEN_HAND_MARKER_OFFSET, 0x144U);
    CHECK_EQ(UKE_PEN_HAND_HOVER_OFFSET, 0x150U);
    CHECK_EQ(UKE_PEN_HAND_A1_OFFSET, 0x164U);
    CHECK_EQ(UKE_PEN_HAND_A2_OFFSET, 0x524U);
    CHECK_EQ(UKE_PEN_HAND_A3_OFFSET, 0x8E4U);
    CHECK_EQ(UKE_PEN_HAND_A4_OFFSET, 0xCA4U);
    CHECK_EQ(UKE_PEN_HAND_ARRAYS_END, 0x1064U);
    CHECK_EQ(UKE_PEN_HAND_X_CHANNELS, 40U);
    CHECK_EQ(UKE_PEN_HAND_X_BANDS, 12U);
    CHECK_EQ(UKE_PEN_HAND_Y_BANDS, 8U);
    CHECK_EQ(UKE_PEN_HAND_Y_CHANNELS, 60U);
    CHECK_EQ(UKE_PEN_HAND_UP_THRESHOLD, 200);
    CHECK_EQ(UKE_PEN_HAND_ENTER_THRESHOLD, 260);
    CHECK_EQ(UKE_PEN_HAND_RING_THRESHOLD, 200);
    CHECK_EQ(UKE_PEN_HAND_BARY_CHANNEL_MIN, 100);
}

static void TestRegistryGatingAndValidation(void)
{
    UKE_PEN_HAND_RESULT result;
    UKE_PEN_HAND_CONFIG config = UkePenHandDefaultConfig();

    CHECK_EQ(UkePenHandParseEnabled(0U, 1U), 0U);
    CHECK_EQ(UkePenHandParseEnabled(1U, 0U), 0U);
    CHECK_EQ(UkePenHandParseEnabled(0U, 0U), 0U);
    CHECK_EQ(UkePenHandParseEnabled(1U, 1U), 1U);
    CHECK_EQ(UkePenHandParseEnabled(2U, 1U), 0U);
    CHECK_EQ(UkePenHandParseEnabled(1U, 2U), 0U);

    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    CHECK_EQ(UkePenHandValidate(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE), 1);
    CHECK_EQ(UkePenHandValidate(0, UKE_PEN_HAND_RAW_FRAME_SIZE), 0);
    CHECK_EQ(UkePenHandValidate(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE - 1U), 0);
    CHECK_EQ(UkePenHandParse(0, UKE_PEN_HAND_RAW_FRAME_SIZE, &config, &result), 0);
    CHECK_EQ(UkePenHandParse(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE, &config, 0), 0);

    g_frame[UKE_PEN_HAND_SUBTYPE_OFFSET] = 0x03U;
    CHECK_EQ(UkePenHandParse(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE, &config, &result), 0);
    g_frame[UKE_PEN_HAND_SUBTYPE_OFFSET] = 0x11U;
    CHECK_EQ(UkePenHandParse(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE, &config, &result), 0);

    g_frame[UKE_PEN_HAND_SUBTYPE_OFFSET] = UKE_PEN_HAND_SUBTYPE;
    CHECK_EQ(UkePenHandParse(g_frame, UKE_PEN_HAND_RAW_FRAME_SIZE, &config, &result), 1);
    CHECK_EQ(result.valid, 0U);
}

static void TestCoordinateMappingAndLandscapeRotation(void)
{
    UKE_PEN_HAND_RESULT r;

    /* Corner 0: portrait row 0 (mapX[0]=27 -> 270), col 0 (mapY[0]=27 -> 270).
     * With Android 0xa7194 edge extrapolation (vAdj=0 -> 1, off clamped to pitch=534),
     * coord = 270 + 267 - 534 = 3; Landscape: winX = 3, winY = 21359 - 3 = 21356. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(0U, 0U, 800, 0U, 0U, 800);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.tip, 1U);
    CHECK_EQ(r.hover, 0U);
    CHECK_EQ(r.marker, UKE_PEN_HAND_MARKER_CONTACT);
    CHECK_EQ(r.x, 3U);
    CHECK_EQ(r.y, 21359U - 3U);
    CHECK_EQ(r.pressure, 0U);
    CHECK_EQ(r.ring_valid, 0U);
    CHECK_EQ(r.tilt_x, 0);
    CHECK_EQ(r.tilt_y, 0);

    /* Opposite corner: portrait row 39 (21090), col 59 (31730).
     * Edge extrapolation: portX = 21090 - 267 + 534 = 21357, portY = 31730 - 267 + 534 = 31997.
     * Landscape: winX = 31997, winY = 21359 - 21357 = 2. */
    MakeHandFrame(1U, UKE_PEN_HAND_MARKER_HOVER);
    PutTip(39U, 11U, 600, 7U, 59U, 600);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.tip, 0U);     /* hover=1 -> tip=0 */
    CHECK_EQ(r.hover, 1U);
    CHECK_EQ(r.marker, UKE_PEN_HAND_MARKER_HOVER);
    CHECK_EQ(r.x, 31997U);
    CHECK_EQ(r.y, 2U);

    /* Multi-channel Android 0xa7194 slope estimator (contact w2=8) around row 20
     * (mapX[20]=1094 -> 10940) and col 30 (mapY[30]=1626 -> 16260):
     * vL=200, v0=600, vR=400, vR2=0 -> diff=-200, sIn=-400, sOut=-400,
     * denom=-800, off = (-200 * 534) / -800 = +133. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 19U, 5U, 200);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 20U, 5U, 600);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 21U, 5U, 400);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 3U, 29U, 200);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 3U, 30U, 600);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 3U, 31U, 400);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.x_s3, 1200);
    CHECK_EQ(r.y_s3, 1200);
    /* portY = 16260 + 133 = 16393 */
    CHECK_EQ(r.x, 16393U);
    /* portX = 10940 + 133 = 11073; winY = 21359 - 11073 = 10286 */
    CHECK_EQ(r.y, 10286U);
}

static void TestBaselineAndAdjacentBandBlending(void)
{
    UKE_PEN_HAND_RESULT r;

    /* Realistic constant baseline (+50 / -300) across A1 & A2 subtracts out cleanly. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    FillMatrix(UKE_PEN_HAND_A1_OFFSET, 50);
    FillMatrix(UKE_PEN_HAND_A2_OFFSET, -300);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 10U, 4U, 50 + 400);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 2U, 20U, -300 + 450);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.x_s3, 400);
    CHECK_EQ(r.y_s3, 450);
    CHECK_EQ(r.x, 10960U);            /* mapY[20] = 1096 -> 10960 */
    CHECK_EQ(r.y, 21359U - 5640U);    /* mapX[10] = 564 -> 5640 */

    /* Adjacent band blending: primary band has 300, adjacent band has 200 (> 300/3 = 100),
     * so blended value at peak = 300 + (200 - 100) = 400! */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 10U, 4U, 300);
    PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 10U, 5U, 200);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 2U, 20U, 300);
    PutMatrixCell(UKE_PEN_HAND_A2_OFFSET, UKE_PEN_HAND_Y_CHANNELS, 1U, 20U, 180);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.x_s3, 400);
    CHECK_EQ(r.y_s3, 380);
}

static void TestPresenceHysteresis(void)
{
    UKE_PEN_HAND_RESULT r;

    /* 259 < 260: rejected when prevPresent == 0 (enter threshold). */
    MakeHandFrame(1U, UKE_PEN_HAND_MARKER_HOVER);
    PutTip(15U, 4U, 259, 3U, 25U, 300);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, 0, 0U, &r), 1);
    CHECK_EQ(r.valid, 0U);

    /* 259 >= 200: accepted when prevPresent == 1 (stay threshold). */
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, 0, 1U, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.hover, 1U);
    CHECK_EQ(r.tip, 0U);

    /* 260 on both axes: enters presence even when prevPresent == 0. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(15U, 4U, 260, 3U, 25U, 260);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, 0, 0U, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.tip, 1U);

    /* 200 stays present when prevPresent == 1; 199 drops out. */
    MakeHandFrame(1U, UKE_PEN_HAND_MARKER_HOVER);
    PutTip(15U, 4U, 200, 3U, 25U, 200);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, 0, 1U, &r), 1);
    CHECK_EQ(r.valid, 1U);

    PutTip(15U, 4U, 199, 3U, 25U, 200);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, 0, 1U, &r), 1);
    CHECK_EQ(r.valid, 0U);
}

static void TestTiltLutAndRotation(void)
{
    UKE_PEN_HAND_RESULT r;

    /* Exact M80p LUT breakpoints */
    CHECK_EQ(UkePenHandTiltFromDiff(0), 0);
    CHECK_EQ(UkePenHandTiltFromDiff(450), 15);
    CHECK_EQ(UkePenHandTiltFromDiff(-450), -15);
    CHECK_EQ(UkePenHandTiltFromDiff(740), 30);
    CHECK_EQ(UkePenHandTiltFromDiff(960), 45);
    CHECK_EQ(UkePenHandTiltFromDiff(1140), 60);
    CHECK_EQ(UkePenHandTiltFromDiff(1260), 70);
    CHECK_EQ(UkePenHandTiltFromDiff(5000), 70);
    CHECK_EQ(UkePenHandTiltFromDiff(-5000), -70);
    /* Midpoint between 0 and 450 -> 225 -> ~8 deg */
    CHECK_EQ(UkePenHandTiltFromDiff(225), 8);

    /* Ring offset in portrait +Y -> winTiltX > 0; ring offset in portrait +X -> winTiltY < 0.
     * Tip at row 20 (mapX=1094 -> 10940), col 30 (mapY=1626 -> 16260).
     * Ring at row 21 (mapX=1147 -> 11470, diffX=+530 -> tiltPortX=+19 deg -> winTiltY=-19 deg),
     *         col 32 (mapY=1732 -> 17320, diffY=+1060 -> tiltPortY=+53 deg -> winTiltX=+53 deg). */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    PutRing(21U, 5U, 600, 3U, 32U, 600);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.ring_valid, 1U);
    CHECK_EQ(r.tilt_x, UkePenHandTiltFromDiff(17320 - 16260));
    CHECK_EQ(r.tilt_y, -UkePenHandTiltFromDiff(11470 - 10940));
    CHECK(r.tilt_x > 45 && r.tilt_x <= 60);
    CHECK(r.tilt_y < -15 && r.tilt_y >= -30);

    {
        UKE_PEN_HAND_CONFIG pro = UkePenHandDefaultConfig();
        pro.model = UKE_PEN_MODEL_P81C;
        CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, &pro, &r), 1);
        CHECK_EQ(r.ring_valid, 1U);
        CHECK_EQ(r.tilt_x, 60);
        CHECK_EQ(r.tilt_y, -42);
        MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
        PutTip(20U, 5U, 900, 3U, 30U, 900);
        PutMatrixCell(UKE_PEN_HAND_A1_OFFSET, UKE_PEN_HAND_X_BANDS, 21U, 5U, 310);
        CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, &pro, &r), 1);
        CHECK_EQ(r.x, 16260);
        CHECK_EQ(r.y, 10274);
    }

    /* Large ring offset (>1260 -> 70 deg) clamps to HID +/-60 deg. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    PutRing(25U, 5U, 600, 3U, 35U, 600);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.ring_valid, 1U);
    CHECK_EQ(r.tilt_x, 60);
    CHECK_EQ(r.tilt_y, -60);

    /* Weak ring below stylus_ring_threshold=200 produces ring_valid=0 and 0 tilt. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    PutRing(25U, 5U, 150, 3U, 35U, 150);
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.ring_valid, 0U);
    CHECK_EQ(r.tilt_x, 0);
    CHECK_EQ(r.tilt_y, 0);

    /* 0xaa060 ring noise guard: stray spike >2 channels away on another band forces Tip's band. */
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    PutRing(20U, 5U, 500, 3U, 30U, 500);   /* real ring at zero tilt on tip's band */
    PutRing(2U, 0U, 1200, 0U, 5U, 1200);   /* stray noise spike far away on band 0 */
    CHECK_EQ(UkePenHandParse(g_frame, sizeof g_frame, 0, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK_EQ(r.ring_valid, 1U);
    CHECK_EQ(r.tilt_x, 0);
    CHECK_EQ(r.tilt_y, 0);
}

static void TestCentiDegreeAndPanelCalibration(void)
{
    UKE_PEN_HAND_CONFIG cfg = UkePenHandDefaultConfig();
    UKE_PEN_HAND_RESULT r;
    uke_u16 outX = 0U;
    uke_u16 outY = 0U;

    /* Centi-degree tilt clamping (-7000..+7000). */
    CHECK_EQ(UkePenHandTiltCentiFromDiff(0, UKE_PEN_MODEL_P81C), 0);
    CHECK_EQ(UkePenHandTiltCentiFromDiff(10000, UKE_PEN_MODEL_P81C), 7000);
    CHECK_EQ(UkePenHandTiltCentiFromDiff(-10000, UKE_PEN_MODEL_P81C), -7000);

    /* CSOT corner calibration pulls in border points cleanly and stays bounded. */
    UkePenHandCalibratePanelPoint(0U, 0U, UKE_PEN_X_MAX, UKE_PEN_Y_MAX,
                                  UKE_PEN_PANEL_CALIB_CSOT, &outX, &outY);
    CHECK_EQ(outX, 0U);
    CHECK_EQ(outY, 0U);

    UkePenHandCalibratePanelPoint(250U, 260U, UKE_PEN_X_MAX, UKE_PEN_Y_MAX,
                                  UKE_PEN_PANEL_CALIB_CSOT, &outX, &outY);
    CHECK(outX < 250U);
    CHECK(outY < 260U);

    UkePenHandCalibratePanelPoint(UKE_PEN_X_MAX, UKE_PEN_Y_MAX,
                                  UKE_PEN_X_MAX, UKE_PEN_Y_MAX,
                                  UKE_PEN_PANEL_CALIB_CSOT, &outX, &outY);
    CHECK_EQ(outX, UKE_PEN_X_MAX);
    CHECK_EQ(outY, UKE_PEN_Y_MAX);

    /* Midpoint remains invariant for both Tianma and CSOT panels. */
    UkePenHandCalibratePanelPoint(UKE_PEN_X_MAX / 2U, UKE_PEN_Y_MAX / 2U,
                                  UKE_PEN_X_MAX, UKE_PEN_Y_MAX,
                                  UKE_PEN_PANEL_CALIB_TIANMA, &outX, &outY);
    CHECK_EQ(outX, UKE_PEN_X_MAX / 2U);
    CHECK_EQ(outY, UKE_PEN_Y_MAX / 2U);

    /* P81c CSOT parse emits centi-degree fields as well as whole-degree fields. */
    cfg.model = UKE_PEN_MODEL_P81C;
    cfg.panel_type = UKE_PEN_PANEL_CALIB_CSOT;
    MakeHandFrame(0U, UKE_PEN_HAND_MARKER_CONTACT);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    PutRing(22U, 5U, 500, 3U, 31U, 500);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, &cfg, 0U, &r), 1);
    CHECK_EQ(r.valid, 1U);
    CHECK(r.tilt_x_centi != 0 || r.tilt_y_centi != 0);
}

static void TestSideButtonAfterPanelLeavesRange(void)
{
    UKE_PEN_HAND_CONFIG cfg = UkePenHandDefaultConfig();
    UKE_PEN_HAND_RESULT hand;
    UKE_PEN_STATE pen;
    UKE_PEN_REPORT report;
    const uke_u8 doubleTap = 0x58U, release = 0U;

    cfg.model = UKE_PEN_MODEL_P81C;
    MakeHandFrame(1U, UKE_PEN_HAND_MARKER_HOVER);
    PutTip(20U, 5U, 900, 3U, 30U, 900);
    CHECK_EQ(UkePenHandParseEx(g_frame, sizeof g_frame, &cfg, 0U, &hand), 1);
    CHECK_EQ(hand.valid, 1U);
    CHECK_EQ(hand.hover, 1U);
    UkePenReset(&pen);
    pen.BleModel = UKE_PEN_MODEL_P81C;
    (void)UkePenHandFuse(&pen, hand.valid, hand.hover, hand.x, hand.y,
                         hand.tilt_x, hand.tilt_y, 10U * UKE_PEN_MS, &report);
    CHECK_EQ(report.InRange, 1U);
    (void)UkePenTick(&pen, 100U * UKE_PEN_MS, &report);
    CHECK_EQ(report.InRange, 0U);
    CHECK_EQ(UkePenBleAccept(&pen, 2U, &doubleTap, 1U, 110U * UKE_PEN_MS), 1);
    UkePenBuildReport(&pen, 110U * UKE_PEN_MS, &report);
    CHECK_EQ(report.SecondaryBarrel, 0U);
    CHECK_EQ(pen.AuxCount, 0U);
    CHECK_EQ(UkePenBleAccept(&pen, 2U, &release, 1U, 120U * UKE_PEN_MS), 1);
    (void)UkePenHandFuse(&pen, hand.valid, hand.hover, hand.x, hand.y,
                         hand.tilt_x, hand.tilt_y, 130U * UKE_PEN_MS, &report);
    CHECK_EQ(report.InRange, 1U);
    CHECK_EQ(report.SecondaryBarrel, 0U);
}

int main(void)
{
    TestConstants();
    TestRegistryGatingAndValidation();
    TestCoordinateMappingAndLandscapeRotation();
    TestBaselineAndAdjacentBandBlending();
    TestPresenceHysteresis();
    TestTiltLutAndRotation();
    TestCentiDegreeAndPanelCalibration();
    TestSideButtonAfterPanelLeavesRange();

    printf("UKE_PEN_HAND_TEST checks=%u failures=%u\n", g_checks, g_failures);
    if (g_failures == 0U) {
        printf("UKE_PEN_HAND_TEST=PASS (%u assertions)\n", g_checks);
        return 0;
    }
    printf("UKE_PEN_HAND_TEST=FAIL\n");
    return 1;
}
