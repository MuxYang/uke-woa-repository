// SPDX-License-Identifier: MIT
#pragma once

/*
 * Pure bwmon5/governor policy helpers shared by the kernel driver and the
 * x64 host test. No OS or WDK dependencies.
 */

/* DB/s for bwmon5 zone counts with a 50 ms window (count unit 65536). */
#define UKE_DDR_BW_HIGH_MBPS       40000U
#define UKE_DDR_BW_HIGH_EXIT_MBPS  32000U
#define UKE_DDR_BW_MID_MBPS         8000U
#define UKE_DDR_BW_LOW_MBPS         4000U

static __inline unsigned int UkeDdrBwCountToMBps(unsigned int maxCount)
{
    unsigned long long bytes;

    if (maxCount == 0U) {
        return 0U;
    }
    bytes = ((unsigned long long)maxCount + 1ULL) << 16ULL;
    /* 50 ms window: bytes * 20 / 1e6 = decimal MB/s. */
    return (unsigned int)((bytes * 20ULL) / 1000000ULL);
}

static __inline unsigned int UkeDdrNextAvgMBps(
    unsigned int prevMBps,
    unsigned int rawMBps,
    int first
)
{
    if (first != 0) {
        return rawMBps;
    }
    return (prevMBps + rawMBps) / 2U;
}

static __inline unsigned int UkeDdrNextState(
    unsigned int current,
    unsigned int avgMBps
)
{
    if (current == 2U) {
        if (avgMBps <= UKE_DDR_BW_LOW_MBPS) {
            return 0U;
        }
        if (avgMBps < UKE_DDR_BW_HIGH_EXIT_MBPS) {
            return 1U;
        }
        return 2U;
    }
    if (current == 1U) {
        if (avgMBps >= UKE_DDR_BW_HIGH_MBPS) {
            return 2U;
        }
        if (avgMBps <= UKE_DDR_BW_LOW_MBPS) {
            return 0U;
        }
        return 1U;
    }
    if (avgMBps >= UKE_DDR_BW_HIGH_MBPS) {
        return 2U;
    }
    if (avgMBps >= UKE_DDR_BW_MID_MBPS) {
        return 1U;
    }
    return 0U;
}
