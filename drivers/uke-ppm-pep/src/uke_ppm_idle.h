// SPDX-License-Identifier: MIT
#pragma once

#include "uke_epss_hw.h"

#define UKE_PPM_WFI_STATE 0U
#define UKE_PPM_UNKNOWN_CPU_STATE UKE_U32_MAX
#define UKE_PPM_PLATFORM_WFI 0U
#define UKE_PPM_NO_PLATFORM UKE_U32_MAX
#define UKE_PPM_CPU_MASK ((1U << UKE_EPSS_CPU_COUNT) - 1U)
#define UKE_PPM_INITIATOR 0U
#define UKE_PPM_VETO_TOPOLOGY 1U
#define UKE_PPM_VETO_DEVICE 2U
#define UKE_PPM_VETO_COUNT 2U

enum {
    UkePpmDeviceEmpty,
    UkePpmDeviceActive,
    UkePpmDeviceIdle
};

static inline uke_bool UkePpmValidIdle(uke_u32 cpuState, uke_u32 platformState)
{
    return cpuState == UKE_PPM_WFI_STATE &&
           (platformState == UKE_PPM_NO_PLATFORM || platformState == UKE_PPM_PLATFORM_WFI);
}

/* With a hypervisor, PRE_EXECUTE and COMPLETE report only the platform state. */
static inline uke_bool UkePpmValidPlatformNotification(uke_u32 cpuState, uke_u32 platformState)
{
    return UkePpmValidIdle(cpuState, platformState) ||
           (cpuState == UKE_PPM_UNKNOWN_CPU_STATE && platformState == UKE_PPM_PLATFORM_WFI);
}

static inline uke_u32 UkePpmWfiVeto(uke_u32 platformState, uke_u32 registered, uke_u32 deviceVetoes)
{
    if (platformState != UKE_PPM_PLATFORM_WFI) {
        return 0U;
    }
    if (registered != UKE_PPM_CPU_MASK) {
        return UKE_PPM_VETO_TOPOLOGY;
    }
    return deviceVetoes != 0U ? UKE_PPM_VETO_DEVICE : 0U;
}

static inline uke_bool UkePpmValidPlatformAttempt(uke_u32 cpu, uke_u32 platformState)
{
    return cpu < UKE_EPSS_CPU_COUNT && platformState == UKE_PPM_PLATFORM_WFI;
}

static inline uke_u32 UkePpmDeviceVetoMask(uke_bool requireD3, uke_u32 deviceState, uke_u32 bit)
{
    return requireD3 && deviceState == UkePpmDeviceActive ? bit : 0U;
}

static inline uke_u64 UkePpmElapsed100ns(uke_u64 started, uke_u64 ended)
{
    return ended >= started ? ended - started : 0U;
}


static inline uke_u32 UkePpmCsEdge(uke_bool isS0, uke_bool wasActive, uke_bool entering)
{
    return (!isS0 || wasActive == entering) ? 0U : (entering ? 1U : 2U);
}
