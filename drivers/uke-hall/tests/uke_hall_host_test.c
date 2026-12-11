// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "uke_hall_proto.h"

#define CHECK(cond) \
    do { \
        if (cond) { \
            (*passCount)++; \
        } else { \
            printf("FAIL line %d: %s\n", __LINE__, #cond); \
            (*failCount)++; \
        } \
    } while (0)

static void TestDescriptorGeometry(int *passCount, int *failCount)
{
    CHECK(sizeof(g_UkeHallHidDescriptor) == UKE_HALL_HID_DESC_LEN);
    CHECK(g_UkeHallHidDescriptor[0] == 0x06U && g_UkeHallHidDescriptor[1] == 0x00U && g_UkeHallHidDescriptor[2] == 0xFFU);
    CHECK(g_UkeHallHidDescriptor[54] == 0xC0U);
    CHECK(g_UkeHallHidDescriptor[55] == 0x05U && g_UkeHallHidDescriptor[56] == 0x01U && g_UkeHallHidDescriptor[58] == 0x80U);
    CHECK(g_UkeHallHidDescriptor[UKE_HALL_HID_DESC_LEN - 1U] == 0xC0U);
}

static void TestPolarityAndCombinations(int *passCount, int *failCount)
{
    UKE_HALL_STATE st;

    /* Active-low polarity matching xiaomi_hall.ko: raw 0 -> asserted (1), raw 1 -> open (0) */
    CHECK(UkeHallApplyPolarity(0U, 1U) == 1U);
    CHECK(UkeHallApplyPolarity(1U, 1U) == 0U);
    CHECK(UkeHallApplyPolarity(5U, 1U) == 0U);
    CHECK(UkeHallApplyPolarity(0U, 0U) == 0U);
    CHECK(UkeHallApplyPolarity(1U, 0U) == 1U);

    /* Case 1: Both high (no magnet) -> open & non-tablet */
    UkeHallDecodeRawPins(1U, 1U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.LidClosed == 0U && st.TabletMode == 0U && st.PackedRaw == 0x03U &&
          st.Flags == (UKE_HALL_FLAG_LID_VALID | UKE_HALL_FLAG_TABLE_VALID));

    /* Case 2: Lid pin 99 low, Table pin 100 high -> lid closed */
    UkeHallDecodeRawPins(0U, 1U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.LidClosed == 1U && st.TabletMode == 0U && st.PackedRaw == 0x02U &&
          st.Flags == (UKE_HALL_FLAG_LID_CLOSED | UKE_HALL_FLAG_LID_VALID | UKE_HALL_FLAG_TABLE_VALID));

    /* Case 3: Lid pin 99 high, Table pin 100 low -> tablet mode active */
    UkeHallDecodeRawPins(1U, 0U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.LidClosed == 0U && st.TabletMode == 1U && st.PackedRaw == 0x01U &&
          st.Flags == (UKE_HALL_FLAG_TABLET_MODE | UKE_HALL_FLAG_LID_VALID | UKE_HALL_FLAG_TABLE_VALID));

    /* Case 4: Both low -> lid closed + tablet mode */
    UkeHallDecodeRawPins(0U, 0U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.LidClosed == 1U && st.TabletMode == 1U && st.PackedRaw == 0x00U &&
          st.Flags == (UKE_HALL_FLAG_LID_CLOSED | UKE_HALL_FLAG_TABLET_MODE | UKE_HALL_FLAG_LID_VALID | UKE_HALL_FLAG_TABLE_VALID));

    /* Single combined GpioIo target (bit0=99, bit1=100) vs dual targets */
    UkeHallDecodeGpioMasks(1U, 0x02U, 0xFFU, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.RawLid == 0U && st.RawTable == 1U && st.LidClosed == 1U && st.TabletMode == 0U);

    UkeHallDecodeGpioMasks(1U, 0x01U, 0x00U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.RawLid == 1U && st.RawTable == 0U && st.LidClosed == 0U && st.TabletMode == 1U);

    UkeHallDecodeGpioMasks(2U, 0x00U, 0x01U, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.RawLid == 0U && st.RawTable == 1U && st.LidClosed == 1U && st.TabletMode == 0U);

    UkeHallDecodeGpioMasks(0U, 0xFFU, 0xFFU, UKE_HALL_DEFAULT_ACTIVE_LOW, &st);
    CHECK(st.Flags == 0U && st.LidValid == 0U && st.TableValid == 0U);
}

static void TestTransitionsSleepAndReports(int *passCount, int *failCount)
{
    UKE_HALL_STATE openSt;
    UKE_HALL_STATE closedSt;
    UKE_HALL_STATE tabletSt;
    uke_u8 buf[UKE_HALL_MAX_REPORT_LEN];
    uke_u32 written = 0U;
    int lidChanged = 0;
    int tableChanged = 0;

    UkeHallDecodeRawPins(1U, 1U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &openSt);
    UkeHallDecodeRawPins(0U, 1U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &closedSt);
    UkeHallDecodeRawPins(1U, 0U, 1U, 1U, UKE_HALL_DEFAULT_ACTIVE_LOW, &tabletSt);

    /* Unchanged state suppresses bounce reports */
    CHECK(UkeHallDetectTransition(&openSt, &openSt, &lidChanged, &tableChanged) == 0);
    CHECK(lidChanged == 0 && tableChanged == 0);

    /* Lid closure triggers lidChanged only */
    CHECK(UkeHallDetectTransition(&openSt, &closedSt, &lidChanged, &tableChanged) == 1);
    CHECK(lidChanged == 1 && tableChanged == 0);

    /* Tablet flip triggers tableChanged only */
    CHECK(UkeHallDetectTransition(&openSt, &tabletSt, &lidChanged, &tableChanged) == 1);
    CHECK(lidChanged == 0 && tableChanged == 1);

    /* Sleep safety gating: never on boot, never when disabled, only 0->1 edge when enabled */
    CHECK(UkeHallShouldTriggerSleep(1U, 0, &openSt, &closedSt) == 0);
    CHECK(UkeHallShouldTriggerSleep(0U, 1, &openSt, &closedSt) == 0);
    CHECK(UkeHallShouldTriggerSleep(1U, 1, &closedSt, &closedSt) == 0);
    CHECK(UkeHallShouldTriggerSleep(1U, 1, &closedSt, &openSt) == 0);
    CHECK(UkeHallShouldTriggerSleep(1U, 1, &openSt, &closedSt) == 1);

    /* ConvertibleSlateMode mapping: 0=TabletMode active (pin 100 low), 1=Normal/Open (pin 100 high) */
    CHECK(UkeHallComputeConvertibleSlateMode(&openSt) == 1);
    CHECK(UkeHallComputeConvertibleSlateMode(&closedSt) == 1);
    CHECK(UkeHallComputeConvertibleSlateMode(&tabletSt) == 0);
    {
        UKE_HALL_STATE invalidSt;
        UkeHallDecodeGpioMasks(0U, 0U, 0U, UKE_HALL_DEFAULT_ACTIVE_LOW, &invalidSt);
        CHECK(UkeHallComputeConvertibleSlateMode(&invalidSt) == -1);
        CHECK(UkeHallComputeConvertibleSlateMode(NULL) == -1);
    }

    /* Debounce clamp */
    CHECK(UkeHallClampDebounceMs(0U) == 0U);
    CHECK(UkeHallClampDebounceMs(15U) == 15U);
    CHECK(UkeHallClampDebounceMs(500U) == UKE_HALL_MAX_DEBOUNCE_MS);

    /* Input report (0x01, 6B) */
    memset(buf, 0xAA, sizeof(buf));
    CHECK(UkeHallBuildStateInputReport(&closedSt, buf, sizeof(buf), &written) == 1);
    CHECK(written == UKE_HALL_STATE_REPORT_LEN &&
          buf[0] == 0x01U && buf[1] == closedSt.Flags &&
          buf[2] == 1U && buf[3] == 0U && buf[4] == 0U && buf[5] == 1U);
    CHECK(UkeHallBuildStateInputReport(&closedSt, buf, 5U, &written) == 0 && written == 0U);

    /* Feature report (0x02, 10B) */
    memset(buf, 0xAA, sizeof(buf));
    CHECK(UkeHallBuildFeatureReport(
        UKE_HALL_REPORT_ID_FEATURE,
        &tabletSt,
        0x03U,
        0x1234U,
        (UKE_HALL_HW_DUAL_GPIO_IO | UKE_HALL_HW_HAS_INTERRUPTS),
        buf,
        sizeof(buf),
        &written
    ) == 1);
    CHECK(written == UKE_HALL_FEATURE_REPORT_LEN &&
          buf[0] == 0x02U && buf[1] == UKE_HALL_PROTO_VERSION &&
          buf[2] == tabletSt.Flags && buf[3] == 0U && buf[4] == 1U &&
          buf[5] == 1U && buf[6] == 0U &&
          buf[7] == 0x34U && buf[8] == 0x12U &&
          buf[9] == (0x03U | UKE_HALL_HW_DUAL_GPIO_IO | UKE_HALL_HW_HAS_INTERRUPTS));
    CHECK(UkeHallBuildFeatureReport(0x01U, &tabletSt, 0U, 0U, 0U, buf, sizeof(buf), &written) == 0);
    CHECK(UkeHallBuildFeatureReport(0x02U, &tabletSt, 0U, 0U, 0U, buf, 9U, &written) == 0);

    /* System Control Sleep report (0x03, 2B) */
    CHECK(UkeHallBuildSysCtlReport(1U, buf, sizeof(buf), &written) == 1 && written == 2U && buf[0] == 0x03U && buf[1] == 0x01U);
    CHECK(UkeHallBuildSysCtlReport(0U, buf, sizeof(buf), &written) == 1 && written == 2U && buf[0] == 0x03U && buf[1] == 0x00U);
    CHECK(UkeHallBuildSysCtlReport(1U, buf, 1U, &written) == 0 && written == 0U);
}

static void TestNativeLidAndDebounce(int *passCount, int *failCount)
{
    UKE_HALL_DEBOUNCE db;

    /* Native Windows SYS_BUTTON_LID event masks */
    CHECK(UkeHallBuildLidEventMask(1, 0U) == (UKE_SYS_BUTTON_LID | UKE_SYS_BUTTON_LID_INITIAL | UKE_SYS_BUTTON_LID_OPEN));
    CHECK(UkeHallBuildLidEventMask(1, 1U) == (UKE_SYS_BUTTON_LID | UKE_SYS_BUTTON_LID_INITIAL | UKE_SYS_BUTTON_LID_CLOSED));
    CHECK(UkeHallBuildLidEventMask(0, 0U) == (UKE_SYS_BUTTON_LID | UKE_SYS_BUTTON_LID_CHANGED | UKE_SYS_BUTTON_LID_OPEN));
    CHECK(UkeHallBuildLidEventMask(0, 1U) == (UKE_SYS_BUTTON_LID | UKE_SYS_BUTTON_LID_CHANGED | UKE_SYS_BUTTON_LID_CLOSED));

    /* Stability debounce: single glitch is rejected; 2 consecutive matching samples commit */
    memset(&db, 0, sizeof(db));
    CHECK(UkeHallDebounceSample(&db, 0x03U, 0x03U, UKE_HALL_STABLE_SAMPLES) == 0);
    CHECK(UkeHallDebounceSample(&db, 0x03U, 0x02U, UKE_HALL_STABLE_SAMPLES) == 0);
    CHECK(UkeHallDebounceSample(&db, 0x03U, 0x03U, UKE_HALL_STABLE_SAMPLES) == 0); /* glitch cleared */
    CHECK(UkeHallDebounceSample(&db, 0x03U, 0x02U, UKE_HALL_STABLE_SAMPLES) == 0); /* streak=1 */
    CHECK(UkeHallDebounceSample(&db, 0x03U, 0x02U, UKE_HALL_STABLE_SAMPLES) == 1); /* streak=2 -> commit */
    CHECK(UkeHallDebounceSample(&db, 0x02U, 0x02U, UKE_HALL_STABLE_SAMPLES) == 0);

    /* Changing candidate resets streak cleanly */
    CHECK(UkeHallDebounceSample(&db, 0x02U, 0x00U, UKE_HALL_STABLE_SAMPLES) == 0);
    CHECK(UkeHallDebounceSample(&db, 0x02U, 0x03U, UKE_HALL_STABLE_SAMPLES) == 0);
    CHECK(UkeHallDebounceSample(&db, 0x02U, 0x03U, UKE_HALL_STABLE_SAMPLES) == 1);
}

static void TestD0Polling(int *passCount, int *failCount)
{
    CHECK(!UkeHallD0NeedsSample(0, 1, 0)); /* first D0Entry leaves start to SelfManagedIoInit */
    CHECK(UkeHallD0NeedsSample(1, 1, 0));  /* subsequent D0Entry queues a sample */
    CHECK(!UkeHallD0NeedsSample(1, 0, 0)); /* do not restart a disabled timer */
    CHECK(UkeHallD0NeedsSample(1, 0, 1));  /* preserve unreported initial sample */
    CHECK(UkeHallPollDelay(1, 1, 0, 0) == 100U); /* initial D0 */
    CHECK(UkeHallPollDelay(1, 1, 1, 0) == 500U); /* connected standby in D0 */
    CHECK(UkeHallPollDelay(1, 1, 1, 1) == 100U); /* confirm lid change promptly */
    CHECK(UkeHallPollDelay(0, 1, 1, 0) == 0U);   /* D0Exit */
    CHECK(UkeHallPollDelay(1, 1, 1, 0) == 500U); /* resumed D0 */
    CHECK(UkeHallPollDelay(1, 0, 0, 0) == 0U);   /* diagnostic timer disable */
}

int main(void)
{
    int passCount = 0;
    int failCount = 0;

    TestDescriptorGeometry(&passCount, &failCount);
    TestPolarityAndCombinations(&passCount, &failCount);
    TestTransitionsSleepAndReports(&passCount, &failCount);
    TestNativeLidAndDebounce(&passCount, &failCount);

    TestD0Polling(&passCount, &failCount);

    if (failCount != 0) {
        printf("UKE_HALL_HOST_TEST=FAIL (pass=%d fail=%d)\n", passCount, failCount);
        return 1;
    }

    printf("UKE_HALL_HOST_TEST=PASS (%d assertions passed)\n", passCount);
    return 0;
}
