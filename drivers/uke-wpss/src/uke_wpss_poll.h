/* SPDX-License-Identifier: MIT */
#pragma once

#include "../../common/include/uke/ipcc_lpass.h"

/* One shared interrupt, two consumers. Preserve the original wake for
 * non-LPASS doorbells, including AOP and unknown control messages. */
#define UKE_WPSS_IPCC_LPASS_MASK (UKE_IPCC_LPASS_GLINK | UKE_IPCC_LPASS_SMP2P)
#define UKE_WPSS_IPCC_WIFI       (1U << 2U)

static inline unsigned int UkeWpssIpccRoute(unsigned int id, int lpassArmed)
{
    unsigned int signal = UkeIpccLpassPending(id);
    if (signal != 0U) {
        return lpassArmed ? signal : 0U;
    }
    return UKE_WPSS_IPCC_WIFI;
}

/* 100 ns units. DP has no MSI; even the deepest idle tier remains timed. */
#define UKE_WPSS_POLL_IMMEDIATE    2000U
#define UKE_WPSS_POLL_ACTIVE       15000U
#define UKE_WPSS_POLL_DISPLAY_OFF  20000000U /* 2000 ms coalescable DRIPS fallback */

static inline unsigned int UkeWpssPollDelayEx(unsigned int *empty,
                                              int connected, int work,
                                              int activity, int txOutstanding,
                                              int controlPending,
                                              int disconnectedRetry,
                                              int displayOff)
{
    int activeImmediate = (connected && (activity || txOutstanding) &&
                           !controlPending) ? 1 : 0;

    if (work || activeImmediate || !connected) {
        *empty = 0U;
    }
    if (work) {
        return UKE_WPSS_POLL_IMMEDIATE;
    }
    /* A wake/IRQ or outstanding TX means completions/ACK progress are expected.
     * Do not fall through to the 1.5 ms active tier here: with ring drains that
     * are bounded to 64 descriptors per pass, that cadence caps bulk traffic. */
    if (activeImmediate) {
        return UKE_WPSS_POLL_IMMEDIATE;
    }
    if (!connected) {
        return disconnectedRetry ? 100000U : 0U;
    }
    if (!activity && !txOutstanding && *empty < 24U) {
        ++*empty;
    }
    if (*empty < 4U) {
        return UKE_WPSS_POLL_ACTIVE;
    }
    if (*empty < 12U) {
        return 40000U;
    }
    if (*empty < 24U) {
        return 100000U;
    }
    return displayOff ? UKE_WPSS_POLL_DISPLAY_OFF : 200000U;
}

static inline unsigned int UkeWpssPollDelay(unsigned int *empty,
                                          int connected, int work,
                                          int activity, int outstanding,
                                          int disconnectedRetry)
{
    return UkeWpssPollDelayEx(empty, connected, work, activity, outstanding,
                              0, disconnectedRetry, 0);
}
