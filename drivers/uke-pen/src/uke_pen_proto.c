/* SPDX-License-Identifier: MIT */
#include "uke_pen_proto.h"

/*
 * Native Focus Pen Pro (P81c) + Focus Pen (M80p) integrated HID descriptor:
 *   Collection 1 (0x0D / 0x02): Integrated Pen, Input Report ID 1 (23 bytes)
 *     - Logical Simple Haptics Controller (0x0E / 0x01):
 *         Feature Report ID 4 (51 bytes: Waveform List + Duration List + Cutoff)
 *         Output  Report ID 5 (7 bytes: Manual Trigger + Intensity + Repeat + Retrigger)
 *   Collection 2 (0x01 / 0x06): Auxiliary Keyboard, Input Report ID 2 (3 bytes)
 *   Collection 3 (0x01 / 0x0E): Radial Controller (Interactive Control), Input Report ID 3 (3 bytes)
 */
const uke_u8 g_UkePenHidDescriptor[UKE_PEN_DESC_LEN] = {
    /* --- Collection 1: Digitizer / Pen (Report ID 1: 23 bytes) --- */
    0x05U, 0x0DU,                         /* Usage Page (Digitizer) */
    0x09U, 0x02U,                         /* Usage (Pen) */
    0xA1U, 0x01U,                         /* Collection (Application) */
    0x85U, 0x01U,                         /*   Report ID (1) */
    0x09U, 0x20U,                         /*   Usage (Stylus) */
    0xA1U, 0x00U,                         /*   Collection (Physical) */
    0x09U, 0x32U,                         /*     Usage (In Range) */
    0x09U, 0x42U,                         /*     Usage (Tip Switch) */
    0x09U, 0x44U,                         /*     Usage (Barrel Switch) */
    0x09U, 0x3CU,                         /*     Usage (Invert) */
    0x09U, 0x45U,                         /*     Usage (Eraser) */
    0x09U, 0x5AU,                         /*     Usage (Secondary Barrel Switch) */
    0x15U, 0x00U,                         /*     Logical Minimum (0) */
    0x25U, 0x01U,                         /*     Logical Maximum (1) */
    0x75U, 0x01U,                         /*     Report Size (1) */
    0x95U, 0x06U,                         /*     Report Count (6) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */
    0x95U, 0x02U,                         /*     Report Count (2) */
    0x81U, 0x03U,                         /*     Input (Const,Var,Abs) */

    0x05U, 0x01U,                         /*     Usage Page (Generic Desktop) */
    0x09U, 0x30U,                         /*     Usage (X) */
    0x26U, 0xFFU, 0x7CU,                  /*     Logical Maximum (31999) */
    0x55U, 0x0EU,                         /*     Unit Exponent (-2) */
    0x65U, 0x11U,                         /*     Unit (cm) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x46U, 0x36U, 0x09U,                  /*     Physical Maximum (2358 = 23.58 cm) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x09U, 0x31U,                         /*     Usage (Y) */
    0x26U, 0x6FU, 0x53U,                  /*     Logical Maximum (21359) */
    0x46U, 0x26U, 0x06U,                  /*     Physical Maximum (1574 = 15.74 cm) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x55U, 0x00U,                         /*     Unit Exponent (0) */
    0x65U, 0x00U,                         /*     Unit (None) */
    0x45U, 0x00U,                         /*     Physical Maximum (0) */
    0x05U, 0x0DU,                         /*     Usage Page (Digitizer) */
    0x09U, 0x30U,                         /*     Usage (Tip Pressure) */
    0x26U, 0xFFU, 0x3FU,                  /*     Logical Maximum (16383) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x09U, 0x3DU,                         /*     Usage (X Tilt) */
    0x16U, 0xA8U, 0xE4U,                  /*     Logical Minimum (-7000) */
    0x26U, 0x58U, 0x1BU,                  /*     Logical Maximum (7000) */
    0x36U, 0xA8U, 0xE4U,                  /*     Physical Minimum (-7000) */
    0x46U, 0x58U, 0x1BU,                  /*     Physical Maximum (7000) */
    0x65U, 0x14U,                         /*     Unit (Degrees) */
    0x55U, 0x0EU,                         /*     Unit Exponent (-2 => -70.00..70.00 deg) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */
    0x09U, 0x3EU,                         /*     Usage (Y Tilt) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x09U, 0x41U,                         /*     Usage (Twist) */
    0x15U, 0x00U,                         /*     Logical Minimum (0) */
    0x27U, 0x9FU, 0x8CU, 0x00U, 0x00U,    /*     Logical Maximum (35999) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x47U, 0x9FU, 0x8CU, 0x00U, 0x00U,    /*     Physical Maximum (35999) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x09U, 0x56U,                         /*     Usage (Scan Time) */
    0x15U, 0x00U,                         /*     Logical Minimum (0) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Logical Maximum (65535) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x47U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Physical Maximum (65535) */
    0x55U, 0x0CU,                         /*     Unit Exponent (-4 => 100 us) */
    0x66U, 0x01U, 0x10U,                  /*     Unit (Seconds) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x55U, 0x00U,                         /*     Unit Exponent (0) */
    0x65U, 0x00U,                         /*     Unit (None) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x45U, 0x00U,                         /*     Physical Maximum (0) */
    0x09U, 0x5BU,                         /*     Usage (Transducer Serial Number) */
    0x27U, 0xFFU, 0xFFU, 0xFFU, 0x7FU,    /*     Logical Maximum (0x7FFFFFFF) */
    0x75U, 0x20U,                         /*     Report Size (32) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x09U, 0x91U,                         /*     Usage (Transducer Vendor ID) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Logical Maximum (65535) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */

    0x05U, 0x06U,                         /*     Usage Page (Generic Device Controls) */
    0x09U, 0x20U,                         /*     Usage (Battery Strength) */
    0x15U, 0x00U,                         /*     Logical Minimum (0) */
    0x25U, 0x64U,                         /*     Logical Maximum (100) */
    0x75U, 0x08U,                         /*     Report Size (8) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x81U, 0x02U,                         /*     Input (Data,Var,Abs) */
    0xC0U,                                /*   End Collection (Stylus) */

    /* --- Nested Simple Haptics Controller (Reports 4 & 5) --- */
    0x05U, 0x0EU,                         /*   Usage Page (Haptics) */
    0x09U, 0x01U,                         /*   Usage (Simple Haptics Controller) */
    0xA1U, 0x02U,                         /*   Collection (Logical) */
    0x85U, 0x04U,                         /*     Report ID (4) */
    0x09U, 0x10U,                         /*     Usage (Waveform List) */
    0xA1U, 0x02U,                         /*     Collection (Logical) */
    0x05U, 0x0AU,                         /*       Usage Page (Ordinal) */
    0x19U, 0x01U,                         /*       Usage Minimum (1) */
    0x29U, 0x0CU,                         /*       Usage Maximum (12) */
    0x15U, 0x00U,                         /*       Logical Minimum (0) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*       Logical Maximum (65535) */
    0x75U, 0x10U,                         /*       Report Size (16) */
    0x95U, 0x0CU,                         /*       Report Count (12) */
    0xB1U, 0x02U,                         /*       Feature (Data,Var,Abs) */
    0xC0U,                                /*     End Collection (Waveform List) */

    0x05U, 0x0EU,                         /*     Usage Page (Haptics) */
    0x09U, 0x11U,                         /*     Usage (Duration List) */
    0xA1U, 0x02U,                         /*     Collection (Logical) */
    0x05U, 0x0AU,                         /*       Usage Page (Ordinal) */
    0x19U, 0x01U,                         /*       Usage Minimum (1) */
    0x29U, 0x0CU,                         /*       Usage Maximum (12) */
    0x55U, 0x0DU,                         /*       Unit Exponent (-3 => ms) */
    0x66U, 0x01U, 0x10U,                  /*       Unit (Seconds) */
    0x15U, 0x00U,                         /*       Logical Minimum (0) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*       Logical Maximum (65535) */
    0x35U, 0x00U,                         /*       Physical Minimum (0) */
    0x47U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*       Physical Maximum (65535) */
    0x75U, 0x10U,                         /*       Report Size (16) */
    0x95U, 0x0CU,                         /*       Report Count (12) */
    0xB1U, 0x02U,                         /*       Feature (Data,Var,Abs) */
    0xC0U,                                /*     End Collection (Duration List) */

    0x05U, 0x0EU,                         /*     Usage Page (Haptics) */
    0x09U, 0x28U,                         /*     Usage (Waveform Cutoff Time) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0xB1U, 0x02U,                         /*     Feature (Data,Var,Abs) */

    0x85U, 0x05U,                         /*     Report ID (5) */
    0x55U, 0x00U,                         /*     Unit Exponent (0) */
    0x65U, 0x00U,                         /*     Unit (None) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x45U, 0x00U,                         /*     Physical Maximum (0) */
    0x09U, 0x21U,                         /*     Usage (Manual Trigger) */
    0x15U, 0x00U,                         /*     Logical Minimum (0) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Logical Maximum (65535) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x95U, 0x01U,                         /*     Report Count (1) */
    0x91U, 0x02U,                         /*     Output (Data,Var,Abs) */
    0x09U, 0x23U,                         /*     Usage (Intensity) */
    0x25U, 0x64U,                         /*     Logical Maximum (100) */
    0x75U, 0x08U,                         /*     Report Size (8) */
    0x91U, 0x02U,                         /*     Output (Data,Var,Abs) */
    0x09U, 0x24U,                         /*     Usage (Repeat Count) */
    0x26U, 0xFFU, 0x00U,                  /*     Logical Maximum (255) */
    0x91U, 0x02U,                         /*     Output (Data,Var,Abs) */
    0x09U, 0x25U,                         /*     Usage (Retrigger Period) */
    0x55U, 0x0DU,                         /*     Unit Exponent (-3) */
    0x66U, 0x01U, 0x10U,                  /*     Unit (Seconds) */
    0x27U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Logical Maximum (65535) */
    0x35U, 0x00U,                         /*     Physical Minimum (0) */
    0x47U, 0xFFU, 0xFFU, 0x00U, 0x00U,    /*     Physical Maximum (65535) */
    0x75U, 0x10U,                         /*     Report Size (16) */
    0x91U, 0x02U,                         /*     Output (Data,Var,Abs) */
    0xC0U,                                /*   End Collection (Simple Haptics) */
    0xC0U,                                /* End Collection (Digitizer Pen) */

    /* --- Collection 2: Auxiliary Keyboard (Report ID 2: 3 bytes) --- */
    0x05U, 0x01U,                         /* Usage Page (Generic Desktop) */
    0x09U, 0x06U,                         /* Usage (Keyboard) */
    0xA1U, 0x01U,                         /* Collection (Application) */
    0x85U, 0x02U,                         /*   Report ID (2) */
    0x55U, 0x00U,                         /*   Unit Exponent (0) */
    0x65U, 0x00U,                         /*   Unit (None) */
    0x35U, 0x00U,                         /*   Physical Minimum (0) */
    0x45U, 0x00U,                         /*   Physical Maximum (0) */
    0x05U, 0x07U,                         /*   Usage Page (Keyboard/Keypad) */
    0x19U, 0xE0U,                         /*   Usage Minimum (Left Control) */
    0x29U, 0xE7U,                         /*   Usage Maximum (Right GUI) */
    0x15U, 0x00U,                         /*   Logical Minimum (0) */
    0x25U, 0x01U,                         /*   Logical Maximum (1) */
    0x75U, 0x01U,                         /*   Report Size (1) */
    0x95U, 0x08U,                         /*   Report Count (8) */
    0x81U, 0x02U,                         /*   Input (Data,Var,Abs) */
    0x26U, 0xFFU, 0x00U,                  /*   Logical Maximum (255) */
    0x19U, 0x00U,                         /*   Usage Minimum (0) */
    0x2AU, 0xFFU, 0x00U,                  /*   Usage Maximum (255) */
    0x75U, 0x08U,                         /*   Report Size (8) */
    0x95U, 0x01U,                         /*   Report Count (1) */
    0x81U, 0x00U,                         /*   Input (Data,Array,Abs) */
    0xC0U,                                /* End Collection (Keyboard) */

    /* --- Collection 3: Radial Controller (Report ID 3: 3 bytes) --- */
    0x05U, 0x01U,                         /* Usage Page (Generic Desktop) */
    0x09U, 0x0EU,                         /* Usage (Interactive Control) */
    0xA1U, 0x01U,                         /* Collection (Application) */
    0x85U, 0x03U,                         /*   Report ID (3) */
    0x05U, 0x09U,                         /*   Usage Page (Button) */
    0x09U, 0x01U,                         /*   Usage (Button 1) */
    0x15U, 0x00U,                         /*   Logical Minimum (0) */
    0x25U, 0x01U,                         /*   Logical Maximum (1) */
    0x75U, 0x01U,                         /*   Report Size (1) */
    0x95U, 0x01U,                         /*   Report Count (1) */
    0x81U, 0x02U,                         /*   Input (Data,Var,Abs) */
    0x05U, 0x01U,                         /*   Usage Page (Generic Desktop) */
    0x09U, 0x37U,                         /*   Usage (Dial) */
    0x16U, 0xF0U, 0xF1U,                  /*   Logical Minimum (-3600) */
    0x26U, 0x10U, 0x0EU,                  /*   Logical Maximum (3600) */
    0x36U, 0xF0U, 0xF1U,                  /*   Physical Minimum (-3600) */
    0x46U, 0x10U, 0x0EU,                  /*   Physical Maximum (3600) */
    0x55U, 0x0FU,                         /*   Unit Exponent (-1 => 0.1 deg) */
    0x65U, 0x14U,                         /*   Unit (Degrees) */
    0x75U, 0x0FU,                         /*   Report Size (15) */
    0x95U, 0x01U,                         /*   Report Count (1) */
    0x81U, 0x06U,                         /*   Input (Data,Var,Rel) */
    0xC0U                                 /* End Collection (Radial Controller) */
};

typedef char uke_pen_desc_size_assert[
    (sizeof(g_UkePenHidDescriptor) == UKE_PEN_DESC_LEN) ? 1 : -1];

#define UKE_PEN_WAVEFORM_COUNT 12U

static const uke_u16 g_UkePenWaveformList[UKE_PEN_WAVEFORM_COUNT] = {
    0x1001U, /* Ordinal 1: None */
    0x1002U, /* Ordinal 2: Stop */
    0x1003U, /* Ordinal 3: Click */
    0x1004U, /* Ordinal 4: Buzz */
    0x1005U, /* Ordinal 5: Rumble */
    0x1006U, /* Ordinal 6: Press */
    0x1007U, /* Ordinal 7: Release */
    0x1009U, /* Ordinal 8: Success */
    0x100AU, /* Ordinal 9: Error */
    0x100BU, /* Ordinal 10: Ink Continuous */
    0x100CU, /* Ordinal 11: Pencil Continuous */
    0x1010U  /* Ordinal 12: Eraser Continuous */
};

static const uke_u16 g_UkePenDurationMsList[UKE_PEN_WAVEFORM_COUNT] = {
    0U, 0U, 20U, 40U, 60U, 15U, 15U, 25U, 45U, 0U, 0U, 0U
};

static uke_i32 UkePenClampTiltCenti(uke_i32 v)
{
    if (v > UKE_PEN_TILT_CENTI_MAX) {
        return UKE_PEN_TILT_CENTI_MAX;
    }
    if (v < UKE_PEN_TILT_CENTI_MIN) {
        return UKE_PEN_TILT_CENTI_MIN;
    }
    return v;
}

uke_u16 UkePenScalePressureRange(uke_u16 raw, uke_u16 rawMax)
{
    uke_u32 scaled;

    if (rawMax == 0U) {
        rawMax = (uke_u16)UKE_PEN_PRESSURE_RAW_MAX;
    }
    if (raw == 0U) {
        return 0U;
    }
    if (raw >= rawMax) {
        return (uke_u16)UKE_PEN_PRESSURE_HID_MAX;
    }
    scaled = ((uke_u32)raw * UKE_PEN_PRESSURE_HID_MAX +
              (uke_u32)(rawMax / 2U)) / (uke_u32)rawMax;
    if (scaled > UKE_PEN_PRESSURE_HID_MAX) {
        scaled = UKE_PEN_PRESSURE_HID_MAX;
    }
    return (uke_u16)scaled;
}

uke_u16 UkePenScalePressure(uke_u16 raw)
{
    return UkePenScalePressureRange(raw, (uke_u16)UKE_PEN_PRESSURE_RAW_MAX);
}

uke_u16 UkePenScalePressureM80p(uke_u16 raw)
{
    return UkePenScalePressureRange(raw, (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX);
}

static uke_u32 UkePenBleBodyLength(uke_u8 reportId)
{
    switch (reportId) {
    case UKE_PEN_BLE_ID_BODY:
        return UKE_PEN_BLE_BODY_LEN_BODY;
    case UKE_PEN_BLE_ID_PRESSURE:
        return UKE_PEN_BLE_BODY_LEN_PRESSURE;
    case UKE_PEN_BLE_ID_MOTION:
        return UKE_PEN_BLE_BODY_LEN_MOTION;
    default:
        return 0U;
    }
}

static uke_u32 UkePenBleSlot(uke_u8 reportId)
{
    switch (reportId) {
    case UKE_PEN_BLE_ID_BODY:
        return 0U;
    case UKE_PEN_BLE_ID_PRESSURE:
        return 1U;
    default:
        return 2U;
    }
}

static void UkePenRecordBleHistory(UKE_PEN_STATE *state, uke_u16 raw, uke_u64 now)
{
    uke_u8 idx = (uke_u8)(state->BleHistHead % UKE_PEN_BLE_HISTORY_CAP);
    state->BleHist[idx].Time = now;
    state->BleHist[idx].Pressure = raw;
    state->BleHist[idx].Valid = 1U;
    state->BleHistHead = (uke_u8)((idx + 1U) % UKE_PEN_BLE_HISTORY_CAP);
}

static uke_u16 UkePenFindRecentBleHistory(
    const UKE_PEN_STATE *state,
    uke_u64 windowStart,
    uke_u64 windowEnd)
{
    uke_u32 i;
    uke_u64 bestTime = 0U;
    uke_u16 bestPressure = 0U;

    for (i = 0U; i < UKE_PEN_BLE_HISTORY_CAP; ++i) {
        const UKE_PEN_BLE_HIST_ENTRY *e = &state->BleHist[i];
        if (!e->Valid || e->Pressure == 0U) {
            continue;
        }
        if (e->Time < windowStart || e->Time > windowEnd) {
            continue;
        }
        if (state->LiftTime != 0U && e->Time < state->LiftTime) {
            continue;
        }
        if (e->Time >= bestTime) {
            bestTime = e->Time;
            bestPressure = e->Pressure;
        }
    }
    return bestPressure;
}

static int UkePenBlePressureFresh(const UKE_PEN_STATE *state, uke_u64 now)
{
    if (!state->BlePressureSeen) {
        return 0;
    }
    if (state->BleLastRawTime == 0U || state->BleLastRawTime > now) {
        return 0;
    }
    if (state->LiftTime != 0U && state->BleLastRawTime < state->LiftTime) {
        return 0;
    }
    if (state->BleLastRawTime < state->StrokeStart &&
        state->StrokeStart - state->BleLastRawTime > UKE_PEN_PRESSURE_LEAD) {
        return 0;
    }
    if (now - state->BleLastRawTime > UKE_PEN_PRESSURE_MAX_AGE) {
        return 0;
    }
    return 1;
}

static uke_u16 UkePenFusedPressure(const UKE_PEN_STATE *state, uke_u64 now)
{
    if (!state->PanelTip) {
        return 0U;
    }
    if (state->HandFusionActive) {
        return state->PanelPressure;
    }
    if (UkePenBlePressureFresh(state, now)) {
        return UkePenScalePressure(state->BleLastRaw);
    }
    if (state->PanelPressureSeen) {
        return state->PanelPressure;
    }
    return 0U;
}

static void UkePenClearBleFifo(UKE_PEN_STATE *state)
{
    state->BleFifoHead = 0U;
    state->BleFifoCount = 0U;
    state->BleLastPushed = 0U;
    state->BleCurPressure = 0U;
    state->BleCurPressureTime = 0U;
    state->BleZeroStartTime = 0U;
}

static void UkePenAuxPush(UKE_PEN_STATE *state, const uke_u8 *data, uke_u8 len)
{
    uke_u32 tail;
    uke_u32 i;

    if (state == 0 || data == 0 || len == 0U || len > UKE_PEN_KEY_REPORT_LEN) {
        return;
    }
    if (state->AuxCount >= UKE_PEN_AUX_QUEUE_CAP) {
        state->AuxHead = (uke_u8)((state->AuxHead + 1U) % UKE_PEN_AUX_QUEUE_CAP);
        state->AuxCount--;
    }
    tail = ((uke_u32)state->AuxHead + (uke_u32)state->AuxCount) % UKE_PEN_AUX_QUEUE_CAP;
    state->AuxQueue[tail].Len = len;
    for (i = 0U; i < UKE_PEN_KEY_REPORT_LEN; ++i) {
        state->AuxQueue[tail].Data[i] = (i < len) ? data[i] : 0U;
    }
    state->AuxCount++;
}

static void UkePenAuxPushKeyTap(UKE_PEN_STATE *state, uke_u8 modifiers, uke_u8 keycode)
{
    uke_u8 press[UKE_PEN_KEY_REPORT_LEN];
    uke_u8 release[UKE_PEN_KEY_REPORT_LEN];

    UkePenPackKeyReport(modifiers, keycode, press);
    UkePenPackKeyReport(0U, 0U, release);
    UkePenAuxPush(state, press, UKE_PEN_KEY_REPORT_LEN);
    UkePenAuxPush(state, release, UKE_PEN_KEY_REPORT_LEN);
}

static void UkePenAuxPushRadialStep(UKE_PEN_STATE *state, uke_i32 dialDelta)
{
    uke_u8 radial[UKE_PEN_RADIAL_REPORT_LEN];

    UkePenPackRadialReport(0U, dialDelta, radial);
    UkePenAuxPush(state, radial, UKE_PEN_RADIAL_REPORT_LEN);
}

static uke_u16 UkePenTwistFromMotionBody(const uke_u8 *body)
{
    /* Compute a deterministic integer angle (0..35999 centi-degrees) from the
     * first two signed 16-bit motion axes without floating point. */
    uke_i32 x = (uke_i32)(uke_i8)body[1] * 256 + (uke_i32)body[0];
    uke_i32 y = (uke_i32)(uke_i8)body[3] * 256 + (uke_i32)body[2];
    uke_i32 ax = (x < 0) ? -x : x;
    uke_i32 ay = (y < 0) ? -y : y;
    uke_i32 angleCenti;

    if (ax == 0 && ay == 0) {
        return 0U;
    }
    if (ax >= ay) {
        angleCenti = (ay * 4500) / ax;
    } else {
        angleCenti = 9000 - (ax * 4500) / ay;
    }
    if (x < 0) {
        angleCenti = 18000 - angleCenti;
    }
    if (y < 0) {
        angleCenti = 36000 - angleCenti;
    }
    while (angleCenti < 0) {
        angleCenti += 36000;
    }
    while (angleCenti >= 36000) {
        angleCenti -= 36000;
    }
    return (uke_u16)angleCenti;
}

static void UkePenReleaseSqueeze(UKE_PEN_STATE *state)
{
    state->SqueezeDown = 0U;
    state->SqueezePressTime = 0U;
    state->BarrelPressed = 0U;
}

void UkePenReleaseSideButtons(UKE_PEN_STATE *state)
{
    UkePenReleaseSqueeze(state);
    state->SecondaryBarrel = 0U;
}

static void UkePenHandleBodyGesture(UKE_PEN_STATE *state, uke_u8 code,
                                    uke_u64 now, uke_u64 previousTime)
{
    uke_u8 previous = state->LastBodyCode;
    state->LastBodyCode = code;

    /* Real keyboard reports carry a usage and a zero release. The legacy
     * protocol uses discrete action codes, with a paired release for squeeze. */
    if (code >= 0x4BU && code == previous &&
        now - previousTime < UKE_PEN_SQUEEZE_TIMEOUT) {
        return;
    }
    /* Report 2 carries one usage at a time. A new gesture also ends the
     * previous secondary button press if the zero report was lost. */
    state->SecondaryBarrel = 0U;
    if (code == 0x6EU) {
        code = (state->BleModel == UKE_PEN_MODEL_M80P) ? 0x05U : 0x01U;
    } else if (state->BleModel != UKE_PEN_MODEL_M80P) {
        switch (code) {
        case 0x58U: code = 0x02U; break;
        case 0x61U: code = 0x03U; break;
        case 0x5BU: code = 0x04U; break;
        default: break;
        }
    }

    switch (code) {
    case 0x00U:
        UkePenReleaseSideButtons(state);
        break;
    case 0x01U:
        if (!state->SqueezeDown) {
            state->SqueezeDown = 1U;
            state->SqueezePressTime = now;
            state->BarrelPressed = 1U;
        }
        break;
    case 0x02U: /* Double-tap on pen body */
        if (state->DoubleTapMode == UKE_PEN_DOUBLE_TAP_ERASER) {
            state->EraserMode = (state->EraserMode == 0U) ? 1U : 0U;
            if (state->HapticsEnabled) {
                (void)UkePenHapticsEnqueue(state, 0x1003U, 80U, 1U, 0U, UKE_PEN_HAPTIC_DOUBLE_TAP, now);
            }
        } else if (state->DoubleTapMode == UKE_PEN_DOUBLE_TAP_SECONDARY) {
            state->SecondaryBarrel = 1U;
            if (state->HapticsEnabled) {
                (void)UkePenHapticsEnqueue(state, 0x1003U, 70U, 1U, 0U, UKE_PEN_HAPTIC_DOUBLE_TAP, now);
            }
        } else if (state->DoubleTapMode == UKE_PEN_DOUBLE_TAP_SHORTCUT) {
            UkePenAuxPushKeyTap(state, 0x08U, 0x6EU); /* Win+F19 */
            (void)UkePenHapticsEnqueue(state, 0x1003U, 80U, 1U, 0U, UKE_PEN_HAPTIC_DOUBLE_TAP, now);
        }
        break;
    case 0x03U: /* Touch-zone swipe UP / forward */
    case 0x04U: /* Touch-zone swipe DOWN / back */
        if (state->SlideMode == UKE_PEN_SLIDE_RADIAL) {
            UkePenAuxPushRadialStep(state, (code == 0x03U) ? 150 : -150);
        } else if (state->SlideMode == UKE_PEN_SLIDE_ZOOM) {
            UkePenAuxPushKeyTap(state, 0x01U, (code == 0x03U) ? 0x2EU : 0x2DU); /* Ctrl + =/- */
        } else if (state->SlideMode == UKE_PEN_SLIDE_UNDO_REDO) {
            UkePenAuxPushKeyTap(state, 0x01U, (code == 0x03U) ? 0x1CU : 0x1DU); /* Ctrl + Y / Ctrl + Z */
        } else if (state->SlideMode == UKE_PEN_SLIDE_PAGE_NAV) {
            UkePenAuxPushKeyTap(state, 0x00U, (code == 0x03U) ? 0x4BU : 0x4EU); /* PageUp / PageDown */
        }
        if (state->SlideMode != UKE_PEN_SLIDE_DISABLED && state->HapticsEnabled) {
            (void)UkePenHapticsEnqueue(state, 0x1003U, 60U, 1U, 0U, 0x14U, now);
        }
        break;
    case 0x05U: /* Legacy M80p Focus button */
    case 0x06U: /* Legacy M80p secondary action */
        if (state->BleModel == UKE_PEN_MODEL_M80P) {
            UkePenAuxPushKeyTap(state, 0x08U, (code == 0x05U) ? 0x6EU : 0x6FU);
        }
        break;
    case 0x4BU: /* M80p screenshot button */
    case 0x4EU: /* M80p writing button */
        if (state->BleModel == UKE_PEN_MODEL_M80P) {
            UkePenAuxPushKeyTap(state, 0x08U, (code == 0x4BU) ? 0x6FU : 0x6DU);
        }
        break;
    case 0x4BU: /* M80p screenshot button */
    case 0x4EU: /* M80p writing button */
        if (state->BleModel == UKE_PEN_MODEL_M80P) {
            UkePenAuxPushKeyTap(state, 0x08U, (code == 0x4BU) ? 0x6FU : 0x6DU);
        }
        break;
    default:
        break;
    }
}

void UkePenSetBlePressureMax(UKE_PEN_STATE *state, uke_u16 rawMax)
{
    if (state == 0) {
        return;
    }
    state->BlePressureRawMax = rawMax;
}

void UkePenSetBarrel(UKE_PEN_STATE *state, uke_u8 pressed)
{
    if (state == 0) {
        return;
    }
    state->BarrelPressed = (pressed != 0U) ? 1U : 0U;
}

void UkePenSetOnsetWait(UKE_PEN_STATE *state, uke_u8 enabled)
{
    if (state == 0) {
        return;
    }
    state->OnsetWaitEnabled = (enabled != 0U) ? 1U : 0U;
}

void UkePenSetPanelPixels(UKE_PEN_STATE *state, uke_u16 maxX, uke_u16 maxY)
{
    if (state == 0) {
        return;
    }
    state->PanelMaxX = (maxX != 0U) ? maxX : (uke_u16)UKE_PEN_X_MAX;
    state->PanelMaxY = (maxY != 0U) ? maxY : (uke_u16)UKE_PEN_Y_MAX;
}

int UkePenAtPanelEdge(const UKE_PEN_STATE *state, uke_u16 x, uke_u16 y)
{
    uke_u16 maxX = (state != 0 && state->PanelMaxX != 0U)
        ? state->PanelMaxX
        : (uke_u16)UKE_PEN_X_MAX;
    uke_u16 maxY = (state != 0 && state->PanelMaxY != 0U)
        ? state->PanelMaxY
        : (uke_u16)UKE_PEN_Y_MAX;

    if (x < UKE_PEN_EDGE_INSET_PX || y < UKE_PEN_EDGE_INSET_PX) {
        return 1;
    }
    if (maxX > UKE_PEN_EDGE_INSET_PX && x > maxX - UKE_PEN_EDGE_INSET_PX) {
        return 1;
    }
    if (maxY > UKE_PEN_EDGE_INSET_PX && y > maxY - UKE_PEN_EDGE_INSET_PX) {
        return 1;
    }
    return 0;
}

void UkePenSetBattery(
    UKE_PEN_STATE *state,
    uke_u8 batteryPct,
    uke_u8 charging,
    uke_u8 docked,
    uke_u32 serial,
    uke_u16 vendorId)
{
    if (state == 0) {
        return;
    }
    state->BatteryPct = (batteryPct > 100U) ? 100U : batteryPct;
    state->BatteryCharging = (charging != 0U) ? 1U : 0U;
    state->Docked = (docked != 0U) ? 1U : 0U;
    if (serial != 0U) {
        state->TransducerSerial = serial;
    }
    if (vendorId != 0U) {
        state->TransducerVendorId = vendorId;
    }
}

void UkePenSetConfig(
    UKE_PEN_STATE *state,
    uke_u8 doubleTapMode,
    uke_u8 slideMode,
    uke_u8 hapticsEnabled,
    uke_u8 twistMode)
{
    if (state == 0) {
        return;
    }
    /* Retired shortcut mode (3) is still present in older configurations. */
    state->DoubleTapMode = (doubleTapMode <= UKE_PEN_DOUBLE_TAP_DISABLED)
        ? doubleTapMode
        : UKE_PEN_DOUBLE_TAP_SECONDARY;
    state->SlideMode = (slideMode <= UKE_PEN_SLIDE_DISABLED)
        ? slideMode
        : UKE_PEN_SLIDE_RADIAL;
    state->HapticsEnabled = (hapticsEnabled != 0U) ? 1U : 0U;
    state->TwistMode = (twistMode == UKE_PEN_TWIST_IMU)
        ? UKE_PEN_TWIST_IMU
        : UKE_PEN_TWIST_DEFAULT;
    if (state->DoubleTapMode != UKE_PEN_DOUBLE_TAP_ERASER) {
        state->EraserMode = 0U;
    }
    if (state->DoubleTapMode != UKE_PEN_DOUBLE_TAP_SECONDARY) {
        state->SecondaryBarrel = 0U;
    }
}

void UkePenSetSqueezeMode(UKE_PEN_STATE *state, uke_u8 mode)
{
    mode = (mode == UKE_PEN_SQUEEZE_BARREL) ? mode : UKE_PEN_SQUEEZE_SHORTCUT;
    if (state->SqueezeMode != mode) {
        UkePenCancelSqueeze(state);
        state->SqueezeMode = mode;
    }
}

void UkePenReset(UKE_PEN_STATE *state)
{
    if (state == 0) {
        return;
    }
    *state = (UKE_PEN_STATE){0};
    state->PanelMaxX = (uke_u16)UKE_PEN_X_MAX;
    state->PanelMaxY = (uke_u16)UKE_PEN_Y_MAX;
    state->DoubleTapMode = UKE_PEN_DOUBLE_TAP_SECONDARY;
    state->SlideMode = UKE_PEN_SLIDE_RADIAL;
    state->HapticsEnabled = 1U;
    state->TwistMode = UKE_PEN_TWIST_DEFAULT;
    state->BatteryPct = 100U;
    state->TransducerVendorId = UKE_PEN_VENDOR_ID_XIAOMI;
    state->LastReport[0] = UKE_PEN_REPORT_ID;
    state->LastReport[20] = (uke_u8)(state->TransducerVendorId & 0xFFU);
    state->LastReport[21] = (uke_u8)((state->TransducerVendorId >> 8) & 0xFFU);
    state->LastReport[22] = state->BatteryPct;
}

static void UkePenFillReport(
    UKE_PEN_STATE *state,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    uke_u8 tip = 0U;
    uke_u8 inRange = 0U;
    uke_u8 hover = 0U;
    uke_u8 invert = 0U;
    uke_u8 eraser = 0U;
    uke_u16 pressure = 0U;

    if (state->PanelValid) {
        uke_u64 age = (now >= state->PanelLastTime) ? now - state->PanelLastTime : 0U;

        if (state->PanelTip && age <= UKE_PEN_PANEL_TIMEOUT) {
            tip = 1U;
        }
        if (state->PanelHover && age <= UKE_PEN_HOVER_MAX_AGE) {
            hover = 1U;
        }
        if (state->LiftPending &&
            now >= state->LiftTime &&
            now - state->LiftTime < UKE_PEN_LIFT_CONFIRM) {
            hover = 1U;
        }
    }

    if (tip) {
        inRange = 1U;
        pressure = UkePenFusedPressure(state, now);
    } else {
        inRange = hover ? 1U : 0U;
    }

    if (inRange != 0U && state->EraserMode != 0U) {
        invert = 1U;
        if (tip != 0U) {
            eraser = 1U;
            tip = 0U;
        }
    }

    out->Time = now;
    out->X = state->PanelX;
    out->Y = state->PanelY;
    out->Pressure = pressure;
    out->Tip = tip;
    out->InRange = inRange;
    out->Barrel = (inRange != 0U) ? state->BarrelPressed : 0U;
    out->Invert = invert;
    out->Eraser = eraser;
    out->SecondaryBarrel = (inRange != 0U) ? state->SecondaryBarrel : 0U;
    out->Changed = 0U;
    out->TiltX = (inRange != 0U) ? state->PanelTiltX : 0;
    out->TiltY = (inRange != 0U) ? state->PanelTiltY : 0;
    if (inRange != 0U) {
        out->TiltXCenti = (state->PanelTiltXCenti != 0)
            ? state->PanelTiltXCenti
            : (state->PanelTiltX * 100);
        out->TiltYCenti = (state->PanelTiltYCenti != 0)
            ? state->PanelTiltYCenti
            : (state->PanelTiltY * 100);
        out->Twist = state->PanelTwist;
    } else {
        out->TiltXCenti = 0;
        out->TiltYCenti = 0;
        out->Twist = 0U;
    }
    out->ScanTime = (inRange != 0U) ? (uke_u16)((now / 1000ULL) & 0xFFFFU) : 0U;
    out->TransducerSerial = state->TransducerSerial;
    out->TransducerVendorId = (state->TransducerVendorId != 0U)
        ? state->TransducerVendorId
        : UKE_PEN_VENDOR_ID_XIAOMI;
    out->BatteryStrength = (state->BatteryPct > 100U) ? 100U : state->BatteryPct;

    {
        uke_u8 packed[UKE_PEN_REPORT_LEN];
        uke_u32 i;
        uke_u8 changed = 0U;

        UkePenPackReport(out, packed);
        for (i = 0U; i < UKE_PEN_REPORT_LEN; ++i) {
            /* ScanTime (bytes 14..15) tracks frame timestamp when emitted, but
             * clock progression alone must not emit idle/duplicate HID reports. */
            if (i == 14U || i == 15U) {
                continue;
            }
            if (packed[i] != state->LastReport[i]) {
                changed = 1U;
                break;
            }
        }
        if (changed) {
            for (i = 0U; i < UKE_PEN_REPORT_LEN; ++i) {
                state->LastReport[i] = packed[i];
            }
            state->ReportsEmitted++;
            state->LastEmitTime = now;
            state->EmitPressure = pressure;
        }
        out->Changed = changed;
    }
}

int UkePenBleAccept(
    UKE_PEN_STATE *state,
    uke_u8 reportId,
    const uke_u8 *body,
    uke_u32 bodyLen,
    uke_u64 now)
{
    uke_u32 expected;
    uke_u32 slot;
    uke_u64 previousTime;

    if (state == 0 || body == 0) {
        if (state != 0) {
            state->BleRejectedLength++;
        }
        return 0;
    }

    expected = UkePenBleBodyLength(reportId);
    if (expected == 0U || bodyLen != expected) {
        state->BleRejectedLength++;
        return 0;
    }

    slot = UkePenBleSlot(reportId);
    previousTime = state->BleLastTime[slot];
    if (previousTime != 0U && now <= previousTime) {
        state->BleRejectedReplay++;
        return 0;
    }
    state->BleLastTime[slot] = now;
    state->BleSamples++;
    state->BleConnected = 1U;

    if (reportId == UKE_PEN_BLE_ID_PRESSURE) {
        uke_u16 raw = (uke_u16)((uke_u16)body[0] | ((uke_u16)body[1] << 8));
        state->BlePressureSamples++;
        state->BleLastRaw = raw;
        state->BleLastRawTime = now;
        state->BlePressureSeen = 1U;
        state->BleLastTx1Freq = (uke_u16)((uke_u16)body[4] | ((uke_u16)body[5] << 8));
        state->BleLastTx2Freq = (uke_u16)((uke_u16)body[6] | ((uke_u16)body[7] << 8));
        state->BleLastPenTickMs =
            (uke_u32)body[8] |
            ((uke_u32)body[9] << 8) |
            ((uke_u32)body[10] << 16) |
            ((uke_u32)body[11] << 24);

        UkePenRecordBleHistory(state, raw, now);

        if (raw > 0U) {
            uke_u32 tail;
            state->BleZeroStartTime = 0U;
            if (state->BleFifoCount >= UKE_PEN_BLE_FIFO_CAP) {
                state->BleFifoHead =
                    (uke_u8)((state->BleFifoHead + 1U) % UKE_PEN_BLE_FIFO_CAP);
                state->BleFifoCount--;
            }
            tail = ((uke_u32)state->BleFifoHead + (uke_u32)state->BleFifoCount) %
                   UKE_PEN_BLE_FIFO_CAP;
            state->BleFifoRaw[tail] = raw;
            state->BleFifoTime[tail] = now;
            state->BleFifoCount++;
            state->BleLastPushed = raw;
        } else {
            if (state->BleZeroStartTime == 0U) {
                state->BleZeroStartTime = now;
            }
            if (state->BleLastPushed != 0U) {
                state->BleFifoHead = 0U;
                state->BleFifoCount = 1U;
                state->BleFifoRaw[0] = 0U;
                state->BleFifoTime[0] = now;
                state->BleLastPushed = 0U;
            } else {
                state->BleCurPressure = 0U;
                state->BleCurPressureTime = now;
            }
        }
    } else if (reportId == UKE_PEN_BLE_ID_BODY) {
        state->BleBodySamples++;
        UkePenHandleBodyGesture(state, body[0], now, previousTime);
    } else {
        uke_u32 i;
        state->BleMotionSamples++;
        for (i = 0U; i < UKE_PEN_BLE_BODY_LEN_MOTION; ++i) {
            state->LastMotionReport[i] = body[i];
        }
        state->MotionValid = 1U;
        if (state->TwistMode == UKE_PEN_TWIST_IMU) {
            state->PanelTwist = UkePenTwistFromMotionBody(body);
        }
    }

    return 1;
}

static int UkePenPanelApply(
    UKE_PEN_STATE *state,
    uke_u16 x,
    uke_u16 y,
    uke_u8 tip,
    uke_u8 inRange,
    uke_u16 pressure,
    uke_i32 tiltX,
    uke_i32 tiltY,
    uke_u8 penFieldsValid,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    UKE_PEN_REPORT scratch;
    uke_u8 tipBit;
    uke_u8 hoverBit;

    if (state == 0) {
        return 0;
    }
    if (out == 0) {
        out = &scratch;
    }

    if (x > UKE_PEN_X_MAX) {
        x = (uke_u16)UKE_PEN_X_MAX;
        state->PanelClamped++;
    }
    if (y > UKE_PEN_Y_MAX) {
        y = (uke_u16)UKE_PEN_Y_MAX;
        state->PanelClamped++;
    }
    if (now < state->PanelLastTime) {
        return 0;
    }

    tipBit = (tip != 0U && inRange != 0U) ? 1U : 0U;
    hoverBit = (tipBit == 0U && inRange != 0U) ? 1U : 0U;

    if (tipBit != 0U && state->WasTip == 0U) {
        state->StrokeStart = now;
        state->LiftPending = 0U;
    } else if (tipBit == 0U && state->WasTip != 0U) {
        state->LiftTime = now;
        state->LiftPending = 1U;
        state->StrokeLastContact = state->PanelLastTime;
    }

    if (tipBit != 0U) {
        state->StrokeLastContact = now;
        state->LastContactX = x;
        state->LastContactY = y;
    }

    state->PanelSamples++;
    state->PanelX = x;
    state->PanelY = y;
    state->PanelTip = tipBit;
    state->PanelHover = hoverBit;
    state->PanelLastTime = now;
    state->PanelValid = 1U;
    state->WasTip = tipBit;

    if (penFieldsValid != 0U) {
        if (pressure > UKE_PEN_PRESSURE_HID_MAX) {
            pressure = (uke_u16)UKE_PEN_PRESSURE_HID_MAX;
        }
        if (tiltX > UKE_PEN_TILT_MAX) {
            tiltX = UKE_PEN_TILT_MAX;
        }
        if (tiltX < UKE_PEN_TILT_MIN) {
            tiltX = UKE_PEN_TILT_MIN;
        }
        if (tiltY > UKE_PEN_TILT_MAX) {
            tiltY = UKE_PEN_TILT_MAX;
        }
        if (tiltY < UKE_PEN_TILT_MIN) {
            tiltY = UKE_PEN_TILT_MIN;
        }
        state->PanelPressure = pressure;
        state->PanelPressureSeen = 1U;
        state->PanelTiltX = tiltX;
        state->PanelTiltY = tiltY;
        state->PanelTiltXCenti = UkePenClampTiltCenti(tiltX * 100);
        state->PanelTiltYCenti = UkePenClampTiltCenti(tiltY * 100);
    }

    UkePenFillReport(state, now, out);
    return (int)out->Changed;
}

int UkePenPanelSample(
    UKE_PEN_STATE *state,
    uke_u16 x,
    uke_u16 y,
    uke_u8 tip,
    uke_u8 hover,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    uke_u8 inRange = (tip != 0U || hover != 0U) ? 1U : 0U;

    return UkePenPanelApply(state, x, y, tip, inRange, 0U, 0, 0, 0U, now, out);
}

uke_u8 UkePenHandPressureTip(const UKE_PEN_STATE *state, uke_u64 now)
{
    return (uke_u8)(state != 0 && state->BleConnected && state->BlePressureSeen &&
                    state->BleLastRaw > 0 && state->BleLastRawTime > 0 &&
                    state->BleLastRawTime <= now &&
                    now - state->BleLastRawTime <= UKE_PEN_PRESSURE_INPUT_MAX_AGE &&
                    state->BleLastRawTime >= state->LiftTime);
}

uke_u16 UkePenConsumeBlePressure(UKE_PEN_STATE *state, uke_u64 now)
{
    if (state == 0) {
        return 0U;
    }
    if (state->BleFifoCount > 0U) {
        state->BleCurPressure = state->BleFifoRaw[state->BleFifoHead];
        state->BleCurPressureTime = state->BleFifoTime[state->BleFifoHead];
        state->BleFifoHead =
            (uke_u8)((state->BleFifoHead + 1U) % UKE_PEN_BLE_FIFO_CAP);
        state->BleFifoCount--;
    }
    if (!state->BleConnected ||
        state->BleCurPressureTime == 0U ||
        state->BleCurPressureTime > now ||
        state->BleCurPressureTime < state->LiftTime ||
        (now - state->BleCurPressureTime) > UKE_PEN_PRESSURE_MAX_AGE) {
        state->BleCurPressure = 0U;
        return 0U;
    }
    return state->BleCurPressure;
}

int UkePenHandFuseEx(
    UKE_PEN_STATE *state,
    uke_u8 present,
    uke_u8 hover,
    uke_u16 x,
    uke_u16 y,
    uke_i32 tiltX,
    uke_i32 tiltY,
    uke_i32 tiltXCenti,
    uke_i32 tiltYCenti,
    uke_u16 twist,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    UKE_PEN_REPORT scratch;
    uke_u16 curP;
    uke_u16 rawMax;

    if (state == 0) {
        return 0;
    }
    if (out == 0) {
        out = &scratch;
    }
    if (now < state->PanelLastTime) {
        return 0;
    }

    state->HandFusionActive = 1U;
    curP = UkePenConsumeBlePressure(state, now);
    rawMax = (state->BlePressureRawMax != 0U)
        ? state->BlePressureRawMax
        : (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX;

    if (present == 0U) {
        if (state->WasTip != 0U) {
            state->LiftTime = now;
            state->StrokeLastContact = state->PanelLastTime;
            /* Freeze last valid contact coordinates on sudden disappearance. */
            if (state->LastContactX != 0U || state->LastContactY != 0U) {
                state->PanelX = state->LastContactX;
                state->PanelY = state->LastContactY;
            }
        }
        state->PanelSamples++;
        state->PanelLastTime = now;
        state->PanelValid = 0U;
        state->PanelTip = 0U;
        state->PanelHover = 0U;
        state->WasTip = 0U;
        state->LiftPending = 0U;
        state->EdgeStrokeActive = 0U;
        state->EdgeHoverStartTime = 0U;
        state->OnsetPending = 0U;
        state->PanelPressure = 0U;
        state->PanelPressureSeen = 0U;
        state->PanelTiltX = 0;
        state->PanelTiltY = 0;
        state->PanelTiltXCenti = 0;
        state->PanelTiltYCenti = 0;
        UkePenFillReport(state, now, out);
        return (int)out->Changed;
    }

    if (x > UKE_PEN_X_MAX) {
        x = (uke_u16)UKE_PEN_X_MAX;
        state->PanelClamped++;
    }
    if (y > UKE_PEN_Y_MAX) {
        y = (uke_u16)UKE_PEN_Y_MAX;
        state->PanelClamped++;
    }
    if (tiltX > UKE_PEN_TILT_MAX) {
        tiltX = UKE_PEN_TILT_MAX;
    } else if (tiltX < UKE_PEN_TILT_MIN) {
        tiltX = UKE_PEN_TILT_MIN;
    }
    if (tiltY > UKE_PEN_TILT_MAX) {
        tiltY = UKE_PEN_TILT_MAX;
    } else if (tiltY < UKE_PEN_TILT_MIN) {
        tiltY = UKE_PEN_TILT_MIN;
    }
    if (tiltXCenti == 0 && tiltX != 0) {
        tiltXCenti = tiltX * 100;
    }
    if (tiltYCenti == 0 && tiltY != 0) {
        tiltYCenti = tiltY * 100;
    }
    tiltXCenti = UkePenClampTiltCenti(tiltXCenti);
    tiltYCenti = UkePenClampTiltCenti(tiltYCenti);
    if (twist >= 36000U) {
        twist = (uke_u16)(twist % 36000U);
    }

    state->PanelSamples++;
    state->PanelX = x;
    state->PanelY = y;
    state->PanelTiltX = tiltX;
    state->PanelTiltY = tiltY;
    state->PanelTiltXCenti = tiltXCenti;
    state->PanelTiltYCenti = tiltYCenti;
    if (state->TwistMode != UKE_PEN_TWIST_IMU || !state->MotionValid) {
        state->PanelTwist = twist;
    }
    state->PanelLastTime = now;
    state->PanelValid = 1U;
    state->LiftPending = 0U;

    /* Confirmed BLE lift: if BLE zero has persisted >= 16ms during contact,
     * drop Tip cleanly to hover even before the panel marker flips. */
    if (hover == 0U &&
        state->WasTip != 0U &&
        state->BleConnected &&
        curP == 0U &&
        state->BleZeroStartTime != 0U &&
        now >= state->BleZeroStartTime &&
        (now - state->BleZeroStartTime) >= UKE_PEN_LIFT_CONFIRM) {
        hover = 1U;
    }

    /* Edge lift deferral (32 ms at outer 48 px) prevents accidental stroke splits
     * near display bezels where panel hover jitter is common. */
    if (hover != 0U && state->WasTip != 0U && state->EdgeStrokeActive != 0U) {
        if (state->EdgeHoverStartTime == 0U) {
            state->EdgeHoverStartTime = now;
        }
        if (now >= state->EdgeHoverStartTime &&
            (now - state->EdgeHoverStartTime) < UKE_PEN_EDGE_LIFT_CONFIRM) {
            uke_u16 holdRaw = (curP != 0U) ? curP : 1U;
            state->StrokeLastContact = now;
            state->PanelTip = 1U;
            state->PanelHover = 0U;
            state->WasTip = 1U;
            state->PanelPressure = UkePenScalePressureRange(holdRaw, rawMax);
            state->PanelPressureSeen = 1U;
            UkePenFillReport(state, now, out);
            return (int)out->Changed;
        }
    }

    if (hover != 0U) {
        if (state->WasTip != 0U) {
            state->LiftTime = now;
            state->StrokeLastContact = state->PanelLastTime;
        }
        state->EdgeStrokeActive = 0U;
        state->EdgeHoverStartTime = 0U;
        state->OnsetPending = 0U;
        state->PanelTip = 0U;
        state->PanelHover = 1U;
        state->WasTip = 0U;
        state->PanelPressure = 0U;
        state->PanelPressureSeen = 1U;
    } else {
        uke_u16 rawOut = curP;

        state->EdgeHoverStartTime = 0U;

        if (state->WasTip == 0U && rawOut == 0U) {
            /* Check 32-entry BLE history for a leading sample before StrokeStart. */
            uke_u64 leadStart = (now > UKE_PEN_PRESSURE_LEAD)
                ? (now - UKE_PEN_PRESSURE_LEAD)
                : 0U;
            rawOut = UkePenFindRecentBleHistory(state, leadStart, now);
        }

        if (state->WasTip == 0U &&
            state->OnsetWaitEnabled != 0U &&
            state->BleConnected != 0U &&
            rawOut == 0U) {
            if (state->OnsetPending == 0U) {
                state->OnsetPending = 1U;
                state->StrokeStart = now;
            }
            if (now >= state->StrokeStart &&
                (now - state->StrokeStart) < UKE_PEN_PRESSURE_START_WAIT) {
                state->PanelTip = 0U;
                state->PanelHover = 1U;
                state->PanelPressure = 0U;
                state->PanelPressureSeen = 1U;
                UkePenFillReport(state, now, out);
                return (int)out->Changed;
            }
        }

        state->OnsetPending = 0U;
        if (rawOut == 0U) {
            rawOut = 1U;
        }
        if (state->WasTip == 0U) {
            state->StrokeStart = now;
        }
        state->StrokeLastContact = now;
        state->LastContactX = x;
        state->LastContactY = y;
        state->EdgeStrokeActive = (uke_u8)(UkePenAtPanelEdge(state, x, y) != 0);
        state->PanelTip = 1U;
        state->PanelHover = 0U;
        state->WasTip = 1U;
        state->PanelPressure = UkePenScalePressureRange(rawOut, rawMax);
        state->PanelPressureSeen = 1U;
    }

    UkePenFillReport(state, now, out);
    return (int)out->Changed;
}

int UkePenHandFuse(
    UKE_PEN_STATE *state,
    uke_u8 present,
    uke_u8 hover,
    uke_u16 x,
    uke_u16 y,
    uke_i32 tiltX,
    uke_i32 tiltY,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    return UkePenHandFuseEx(state, present, hover, x, y, tiltX, tiltY,
                            tiltX * 100, tiltY * 100, 0U, now, out);
}

int UkePenPanelPenSample(
    UKE_PEN_STATE *state,
    const UKE_PEN_PEN_SAMPLE *sample,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    if (state == 0 || sample == 0) {
        return 0;
    }
    return UkePenPanelApply(state, sample->X, sample->Y, sample->Tip,
                            sample->InRange, sample->Pressure,
                            sample->TiltX, sample->TiltY, 1U, now, out);
}

uke_u8 UkePenPanelSourceFromRegistry(uke_u32 registryValue)
{
    return (uke_u8)((registryValue == UKE_PEN_PANEL_SOURCE_TOUCH)
                        ? UKE_PEN_PANEL_SOURCE_TOUCH
                        : UKE_PEN_PANEL_SOURCE_BRIDGE);
}

void UkePenPanelPollReset(UKE_PEN_PANEL_POLL *poll)
{
    if (poll == 0) {
        return;
    }
    *poll = (UKE_PEN_PANEL_POLL){0};
}

int UkePenPanelPollAccept(UKE_PEN_PANEL_POLL *poll, uke_u32 sequence, uke_u64 now)
{
    if (poll == 0) {
        return 0;
    }
    if (poll->SequenceValid != 0U) {
        uke_u32 distance = sequence - poll->LastSequence;
        if (distance == 0U || distance >= 0x80000000U || now < poll->LastFrameTime) {
            poll->FramesDuplicate++;
            return 0;
        }
    }

    poll->LastSequence = sequence;
    poll->SequenceValid = 1U;
    poll->FrameSeen = 1U;
    poll->LastFrameTime = now;
    poll->FramesAccepted++;
    return 1;
}

int UkePenPanelPollAge(
    UKE_PEN_STATE *state,
    UKE_PEN_PANEL_POLL *poll,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    UKE_PEN_REPORT scratch;

    if (state == 0) {
        return 0;
    }
    if (out == 0) {
        out = &scratch;
    }
    if (poll == 0 || poll->FrameSeen == 0U) {
        UkePenBuildReport(state, now, out);
        return (int)out->Changed;
    }
    if (now < poll->LastFrameTime ||
        now - poll->LastFrameTime <= UKE_PEN_PANEL_SOURCE_STALE) {
        UkePenBuildReport(state, now, out);
        return (int)out->Changed;
    }

    poll->FrameSeen = 0U;
    if (state->PanelValid != 0U) {
        state->PanelValid = 0U;
        state->PanelTip = 0U;
        state->PanelHover = 0U;
        state->WasTip = 0U;
        state->LiftPending = 0U;
        state->EdgeStrokeActive = 0U;
        state->EdgeHoverStartTime = 0U;
        state->OnsetPending = 0U;
        state->PanelPressure = 0U;
        state->PanelPressureSeen = 0U;
        state->PanelTiltX = 0;
        state->PanelTiltY = 0;
        state->PanelTiltXCenti = 0;
        state->PanelTiltYCenti = 0;
        state->PanelTimeouts++;
        poll->StaleReleases++;
    }

    UkePenFillReport(state, now, out);
    return (int)out->Changed;
}

static void UkePenConsiderDeadline(uke_u64 *deadline, uke_u64 candidate)
{
    if (*deadline == 0U || candidate < *deadline) {
        *deadline = candidate;
    }
}

int UkePenTouchSyncDue(const UKE_PEN_TOUCH_SYNC *sync, uke_u8 inRange, uke_u64 now)
{
    return inRange != sync->LastAttemptInRange ||
           (sync->NextAttempt != 0U && now >= sync->NextAttempt);
}

void UkePenTouchSyncComplete(UKE_PEN_TOUCH_SYNC *sync, uke_u8 inRange, int success, uke_u64 now)
{
    /* Retry a failed release once. The touch driver's previous lease expires
     * on its own if the target stays unavailable after the pen leaves range. */
    const int retryRelease = !inRange && !success && sync->LastAttemptInRange &&
                             sync->SyncedInRange;
    sync->LastAttemptInRange = inRange;
    if (success) {
        sync->SyncedInRange = inRange;
    }
    sync->NextAttempt = (inRange || retryRelease)
        ? now + UKE_PEN_TOUCH_RENEW_INTERVAL : 0U;
}

uke_u64 UkePenNextDeadline(const UKE_PEN_STATE *state)
{
    uke_u64 deadline = 0;
    if (state->PanelValid != 0U) {
        UkePenConsiderDeadline(&deadline, state->PanelLastTime + UKE_PEN_PANEL_TIMEOUT + 1U);
        if (state->OnsetPending != 0U) {
            UkePenConsiderDeadline(&deadline, state->StrokeStart + UKE_PEN_PRESSURE_START_WAIT);
        }
    }
    if (state->LiftPending != 0U) {
        UkePenConsiderDeadline(&deadline, state->LiftTime + UKE_PEN_LIFT_CONFIRM);
    }
    if (state->SqueezeDown != 0U) {
        UkePenConsiderDeadline(&deadline, state->SqueezePressTime + UKE_PEN_SQUEEZE_TIMEOUT);
    }
    if (state->SecondaryBarrel != 0U) {
        UkePenConsiderDeadline(&deadline, state->BleLastTime[UkePenBleSlot(UKE_PEN_BLE_ID_BODY)] +
                                           UKE_PEN_SECONDARY_BUTTON_TIMEOUT);
    }
    return deadline;
}

int UkePenTick(
    UKE_PEN_STATE *state,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    UKE_PEN_REPORT scratch;

    if (state == 0) {
        return 0;
    }
    if (out == 0) {
        out = &scratch;
    }

    if (state->SqueezeDown && now >= state->SqueezePressTime + UKE_PEN_SQUEEZE_TIMEOUT) {
        UkePenReleaseSqueeze(state);
    }
    if (state->SecondaryBarrel && now >= state->BleLastTime[UkePenBleSlot(UKE_PEN_BLE_ID_BODY)] +
                                         UKE_PEN_SECONDARY_BUTTON_TIMEOUT) {
        state->SecondaryBarrel = 0U;
    }

    if (state->PanelValid &&
        now >= state->PanelLastTime &&
        now - state->PanelLastTime > UKE_PEN_PANEL_TIMEOUT) {
        state->PanelValid = 0U;
        state->PanelTip = 0U;
        state->PanelHover = 0U;
        state->WasTip = 0U;
        state->LiftPending = 0U;
        state->EdgeStrokeActive = 0U;
        state->EdgeHoverStartTime = 0U;
        state->OnsetPending = 0U;
        state->PanelPressure = 0U;
        state->PanelPressureSeen = 0U;
        state->PanelTiltX = 0;
        state->PanelTiltY = 0;
        state->PanelTiltXCenti = 0;
        state->PanelTiltYCenti = 0;
        state->PanelTimeouts++;
    }

    if (state->LiftPending &&
        now >= state->LiftTime &&
        now - state->LiftTime >= UKE_PEN_LIFT_CONFIRM) {
        state->LiftPending = 0U;
    }

    if (state->PanelValid && state->OnsetPending &&
        now >= state->StrokeStart && now - state->StrokeStart >= UKE_PEN_PRESSURE_START_WAIT) {
        uke_u64 lastCapture = state->PanelLastTime;
        uke_i32 tiltX = state->PanelTiltXCenti;
        uke_i32 tiltY = state->PanelTiltYCenti;
        (void)UkePenHandFuseEx(state, 1U, 0U, state->PanelX, state->PanelY,
                             state->PanelTiltX, state->PanelTiltY, tiltX, tiltY, 0U, now, out);
        state->PanelLastTime = lastCapture;
        return (int)out->Changed;
    }

    UkePenFillReport(state, now, out);
    return (int)out->Changed;
}

int UkePenBleDisconnect(
    UKE_PEN_STATE *state,
    uke_u64 now,
    UKE_PEN_REPORT *out)
{
    UKE_PEN_REPORT scratch;

    if (state == 0) {
        return 0;
    }
    if (out == 0) {
        out = &scratch;
    }

    state->BleDisconnects++;
    state->BleConnected = 0U;
    state->BlePressureSeen = 0U;
    state->BleLastRaw = 0U;
    state->BleLastRawTime = 0U;
    state->BleLastTime[0] = 0U;
    state->BleLastTime[1] = 0U;
    state->BleLastTime[2] = 0U;
    UkePenReleaseSideButtons(state);
    state->LastBodyCode = 0U;
    UkePenClearBleFifo(state);
    if (state->HandFusionActive && state->PanelTip) {
        uke_u16 rawMax = (state->BlePressureRawMax != 0U)
            ? state->BlePressureRawMax
            : (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX;
        state->PanelPressure = UkePenScalePressureRange(1U, rawMax);
    }

    UkePenFillReport(state, now, out);
    return (int)out->Changed;
}

void UkePenSetBleConnected(
    UKE_PEN_STATE *state,
    uke_u8 connected,
    uke_u64 now)
{
    if (state == 0) {
        return;
    }
    if (connected == 0U && state->BleConnected != 0U) {
        state->BleDisconnects++;
        state->BlePressureSeen = 0U;
        state->BleLastRaw = 0U;
        state->BleLastRawTime = 0U;
        state->BleLastTime[0] = 0U;
        state->BleLastTime[1] = 0U;
        state->BleLastTime[2] = 0U;
        UkePenReleaseSideButtons(state);
        state->LastBodyCode = 0U;
        UkePenClearBleFifo(state);
        if (state->HandFusionActive && state->PanelTip) {
            uke_u16 rawMax = (state->BlePressureRawMax != 0U)
                ? state->BlePressureRawMax
                : (uke_u16)UKE_PEN_PRESSURE_M80P_RAW_MAX;
            state->PanelPressure = UkePenScalePressureRange(1U, rawMax);
        }
    }
    state->BleConnected = (connected != 0U) ? 1U : 0U;
    state->LastTickStatus = now;
}

void UkePenBuildReport(UKE_PEN_STATE *state, uke_u64 now, UKE_PEN_REPORT *out)
{
    if (state == 0 || out == 0) {
        return;
    }
    UkePenFillReport(state, now, out);
}

void UkePenPackReport(const UKE_PEN_REPORT *report, uke_u8 out[UKE_PEN_REPORT_LEN])
{
    uke_u8 flags = 0U;
    uke_i32 tiltXCenti;
    uke_i32 tiltYCenti;
    uke_u16 tx;
    uke_u16 ty;
    uke_u16 twist;
    uke_u32 serial;
    uke_u16 vendorId;
    uke_u8 battery;

    if (report == 0 || out == 0) {
        return;
    }
    if (report->InRange) {
        flags |= UKE_PEN_FLAG_INRANGE;
    }
    if (report->Tip) {
        flags |= UKE_PEN_FLAG_TIP;
    }
    if (report->Barrel) {
        flags |= UKE_PEN_FLAG_BARREL;
    }
    if (report->Invert) {
        flags |= UKE_PEN_FLAG_INVERT;
    }
    if (report->Eraser) {
        flags |= UKE_PEN_FLAG_ERASER;
    }
    if (report->SecondaryBarrel) {
        flags |= UKE_PEN_FLAG_SECONDARY_BARREL;
    }

    tiltXCenti = (report->TiltXCenti != 0)
        ? report->TiltXCenti
        : (report->TiltX * 100);
    tiltYCenti = (report->TiltYCenti != 0)
        ? report->TiltYCenti
        : (report->TiltY * 100);
    tiltXCenti = UkePenClampTiltCenti(tiltXCenti);
    tiltYCenti = UkePenClampTiltCenti(tiltYCenti);
    tx = (uke_u16)(uke_i32)tiltXCenti;
    ty = (uke_u16)(uke_i32)tiltYCenti;

    twist = (report->Twist >= 36000U) ? (uke_u16)(report->Twist % 36000U) : report->Twist;
    serial = report->TransducerSerial & 0x7FFFFFFFU;
    vendorId = report->TransducerVendorId;
    battery = (report->BatteryStrength > 100U) ? 100U : report->BatteryStrength;

    out[0] = UKE_PEN_REPORT_ID;
    out[1] = flags;
    out[2] = (uke_u8)(report->X & 0xFFU);
    out[3] = (uke_u8)((report->X >> 8) & 0xFFU);
    out[4] = (uke_u8)(report->Y & 0xFFU);
    out[5] = (uke_u8)((report->Y >> 8) & 0xFFU);
    out[6] = (uke_u8)(report->Pressure & 0xFFU);
    out[7] = (uke_u8)((report->Pressure >> 8) & 0xFFU);
    out[8] = (uke_u8)(tx & 0xFFU);
    out[9] = (uke_u8)((tx >> 8) & 0xFFU);
    out[10] = (uke_u8)(ty & 0xFFU);
    out[11] = (uke_u8)((ty >> 8) & 0xFFU);
    out[12] = (uke_u8)(twist & 0xFFU);
    out[13] = (uke_u8)((twist >> 8) & 0xFFU);
    out[14] = (uke_u8)(report->ScanTime & 0xFFU);
    out[15] = (uke_u8)((report->ScanTime >> 8) & 0xFFU);
    out[16] = (uke_u8)(serial & 0xFFU);
    out[17] = (uke_u8)((serial >> 8) & 0xFFU);
    out[18] = (uke_u8)((serial >> 16) & 0xFFU);
    out[19] = (uke_u8)((serial >> 24) & 0xFFU);
    out[20] = (uke_u8)(vendorId & 0xFFU);
    out[21] = (uke_u8)((vendorId >> 8) & 0xFFU);
    out[22] = battery;
}

int UkePenAuxPop(UKE_PEN_STATE *state, UKE_PEN_AUX_REPORT *out)
{
    if (state == 0 || out == 0 || state->AuxCount == 0U) {
        return 0;
    }
    *out = state->AuxQueue[state->AuxHead];
    state->AuxHead = (uke_u8)((state->AuxHead + 1U) % UKE_PEN_AUX_QUEUE_CAP);
    state->AuxCount--;
    return 1;
}

void UkePenPackKeyReport(uke_u8 modifiers, uke_u8 keycode, uke_u8 out[UKE_PEN_KEY_REPORT_LEN])
{
    if (out == 0) {
        return;
    }
    out[0] = UKE_PEN_KEY_REPORT_ID;
    out[1] = modifiers;
    out[2] = keycode;
}

void UkePenPackRadialReport(uke_u8 button, uke_i32 dialDelta, uke_u8 out[UKE_PEN_RADIAL_REPORT_LEN])
{
    uke_u16 packed;

    if (out == 0) {
        return;
    }
    if (dialDelta > 3600) {
        dialDelta = 3600;
    } else if (dialDelta < -3600) {
        dialDelta = -3600;
    }
    /* Avoid signed left-shift UB by masking to 15-bit two's complement before shifting. */
    packed = (uke_u16)(((button != 0U) ? 1U : 0U) | (((uke_u32)dialDelta & 0x7FFFU) << 1));
    out[0] = UKE_PEN_RADIAL_REPORT_ID;
    out[1] = (uke_u8)(packed & 0xFFU);
    out[2] = (uke_u8)((packed >> 8) & 0xFFU);
}

void UkePenPackHapticsCaps(uke_u8 out[UKE_PEN_HAPTICS_CAPS_LEN])
{
    uke_u32 i;
    uke_u32 pos = 0U;

    if (out == 0) {
        return;
    }
    out[pos++] = UKE_PEN_HAPTICS_CAPS_REPORT_ID;
    for (i = 0U; i < UKE_PEN_WAVEFORM_COUNT; ++i) {
        out[pos++] = (uke_u8)(g_UkePenWaveformList[i] & 0xFFU);
        out[pos++] = (uke_u8)((g_UkePenWaveformList[i] >> 8) & 0xFFU);
    }
    for (i = 0U; i < UKE_PEN_WAVEFORM_COUNT; ++i) {
        out[pos++] = (uke_u8)(g_UkePenDurationMsList[i] & 0xFFU);
        out[pos++] = (uke_u8)((g_UkePenDurationMsList[i] >> 8) & 0xFFU);
    }
    /* Waveform Cutoff Time = 5000 ms (0x1388). */
    out[pos++] = 0x88U;
    out[pos] = 0x13U;
}

static uke_u8 UkePenMapWaveformToFe11Texture(uke_u16 waveform)
{
    switch (waveform) {
    case 0x1003U: /* Click */
    case 0x1006U: /* Press */
    case 0x1009U: /* Success */
        return 0x14U;
    case 0x1004U: /* Buzz */
    case 0x100AU: /* Error */
        return 0x15U;
    case 0x1005U: /* Rumble */
        return 0x16U;
    case 0x1007U: /* Release */
        return 0x13U;
    case 0x100BU: /* Ink Continuous */
    case 0x100CU: /* Pencil Continuous */
    case 0x100DU: /* Marker Continuous */
    case 0x100EU: /* Chisel Continuous */
    case 0x100FU: /* Brush Continuous */
    case 0x1010U: /* Eraser Continuous */
        return 0x11U;
    default:
        return 0x14U;
    }
}

int UkePenHapticsEnqueue(
    UKE_PEN_STATE *state,
    uke_u16 waveform,
    uke_u8 intensity,
    uke_u8 repeatCount,
    uke_u16 retriggerMs,
    uke_u8 fe11Texture,
    uke_u64 now)
{
    uke_u32 tail;
    UKE_PEN_HAPTIC_ITEM item;

    if (state == 0 || !state->HapticsEnabled) {
        return 0;
    }
    if (waveform == 0U || waveform == 0x1001U || waveform == 0x1002U) {
        state->HapticHead = 0U;
        state->HapticCount = 0U;
        return 0;
    }

    item.QueuedTime = now;
    item.ExpireTime = now + UKE_PEN_HAPTIC_EXPIRE;
    item.Waveform = waveform;
    item.Intensity = (intensity > 100U) ? 100U : intensity;
    item.RepeatCount = (repeatCount == 0U) ? 1U : repeatCount;
    item.RetriggerMs = retriggerMs;
    item.Fe11Texture = (fe11Texture != 0U)
        ? fe11Texture
        : UkePenMapWaveformToFe11Texture(waveform);

    /* Coalesce onto the newest queued item if queue already has pending entries
     * so rapid WinRT triggers collapse rather than stacking behind cooldown. */
    if (state->HapticCount > 0U) {
        uke_u32 lastIdx =
            ((uke_u32)state->HapticHead + (uke_u32)state->HapticCount - 1U) %
            UKE_PEN_HAPTIC_QUEUE_CAP;
        if (state->HapticQueue[lastIdx].Fe11Texture != UKE_PEN_HAPTIC_DOUBLE_TAP) {
            state->HapticQueue[lastIdx] = item;
            return 1;
        }
        if (item.Fe11Texture != UKE_PEN_HAPTIC_DOUBLE_TAP) {
            return 0; /* Keep pending gesture feedback ahead of Windows effects. */
        }
    }

    if (state->HapticCount >= UKE_PEN_HAPTIC_QUEUE_CAP) {
        state->HapticHead = (uke_u8)((state->HapticHead + 1U) % UKE_PEN_HAPTIC_QUEUE_CAP);
        state->HapticCount--;
    }
    tail = ((uke_u32)state->HapticHead + (uke_u32)state->HapticCount) %
           UKE_PEN_HAPTIC_QUEUE_CAP;
    state->HapticQueue[tail] = item;
    state->HapticCount++;
    return 1;
}

int UkePenHapticsHandleOutput(
    UKE_PEN_STATE *state,
    const uke_u8 *report,
    uke_u32 reportLen,
    uke_u64 now)
{
    uke_u16 trigger;
    uke_u16 waveform;
    uke_u8 intensity;
    uke_u8 repeatCount;
    uke_u16 retriggerMs;

    if (state == 0 || report == 0 || reportLen < UKE_PEN_HAPTICS_OUT_LEN) {
        return 0;
    }
    if (report[0] != UKE_PEN_HAPTICS_OUT_REPORT_ID || !state->HapticsEnabled) {
        return 0;
    }

    trigger = (uke_u16)((uke_u16)report[1] | ((uke_u16)report[2] << 8));
    if (trigger >= 1U && trigger <= UKE_PEN_WAVEFORM_COUNT) {
        waveform = g_UkePenWaveformList[trigger - 1U];
    } else {
        waveform = trigger;
    }

    intensity = report[3];
    repeatCount = report[4];
    retriggerMs = (uke_u16)((uke_u16)report[5] | ((uke_u16)report[6] << 8));

    return UkePenHapticsEnqueue(state, waveform, intensity, repeatCount,
                                retriggerMs, 0U, now);
}

int UkePenHapticsDequeue(
    UKE_PEN_STATE *state,
    uke_u64 now,
    UKE_PEN_HAPTIC_ITEM *out)
{
    if (state == 0 || out == 0) {
        return 0;
    }
    while (state->HapticCount > 0U) {
        const UKE_PEN_HAPTIC_ITEM *head = &state->HapticQueue[state->HapticHead];
        if (now > head->ExpireTime) {
            state->HapticHead =
                (uke_u8)((state->HapticHead + 1U) % UKE_PEN_HAPTIC_QUEUE_CAP);
            state->HapticCount--;
            continue;
        }
        if (head->Fe11Texture != UKE_PEN_HAPTIC_DOUBLE_TAP &&
            state->LastHapticTickTime != 0U &&
            now >= state->LastHapticTickTime &&
            (now - state->LastHapticTickTime) < UKE_PEN_HAPTIC_COOLDOWN) {
            return 0;
        }
        *out = *head;
        state->HapticHead =
            (uke_u8)((state->HapticHead + 1U) % UKE_PEN_HAPTIC_QUEUE_CAP);
        state->HapticCount--;
        state->LastHapticTickTime = now;
        return 1;
    }
    return 0;
}
