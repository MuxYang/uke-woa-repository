// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

#define UKE_SENSOR_TELEMETRY_MS 2000U

/* A single publisher owns the cadence. State changes may interrupt the wait. */
static inline int UkeSensorTelemetryDue(uint64_t *nextCheckMs, uint64_t nowMs, int urgent)
{
    if (!urgent && nowMs < *nextCheckMs) {
        return 0;
    }
    *nextCheckMs = nowMs + UKE_SENSOR_TELEMETRY_MS;
    return 1;
}
