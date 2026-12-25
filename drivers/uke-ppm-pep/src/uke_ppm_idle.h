// SPDX-License-Identifier: MIT
#pragma once

#include "uke_epss_hw.h"

#define UKE_PPM_WFI_STATE 0U
#define UKE_PPM_PSCI_PC_STATE 1U
#define UKE_PPM_PSCI_RAIL_PC_STATE 2U
#define UKE_PPM_MAX_CPU_STATES 3U

#define UKE_PPM_PLATFORM_WFI 0U
#define UKE_PPM_PLATFORM_L3_OFF 1U
#define UKE_PPM_PLATFORM_CX_RET 2U
#define UKE_PPM_PLATFORM_LLCC_OFF 3U
#define UKE_PPM_MAX_PLATFORM_STATES 4U

#define UKE_PPM_PSCI_STATE_PC       0x40000003U
#define UKE_PPM_PSCI_STATE_RAIL_PC  0x40000004U
#define UKE_PPM_PSCI_STATE_L3_OFF   0x41000044U
#define UKE_PPM_PSCI_STATE_CX_RET   0x41001344U
#define UKE_PPM_PSCI_STATE_LLCC_OFF 0x4100B344U
#define UKE_PPM_PSCI_STATE_POWERDOWN_BIT 0x40000000U
/* HalProcessorHalt flags matching WDK pep_x.h PROCESSOR_HALT_* bits */
#define UKE_PPM_HALT_FLAG_POWERDOWN 0x00000011U
#define UKE_PPM_HALT_FLAG_RETENTION 0x00000016U
/* WFI can return autonomously. Neither dependency ABI may require a
 * processor to stay halted until PoFx explicitly requests its wake. */
#define UKE_PPM_WFI_WAKES_SPURIOUSLY UKE_TRUE
#define UKE_PPM_WFI_LOOSE_DEPENDENCY UKE_PPM_WFI_WAKES_SPURIOUSLY
#define UKE_PPM_UNKNOWN_CPU_STATE UKE_U32_MAX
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

static inline uke_bool UkePpmValidPlatform(uke_u32 platformState, uke_u32 platformCount)
{
    return platformState == UKE_PPM_NO_PLATFORM ||
           (platformCount > 0U && platformCount <= UKE_PPM_MAX_PLATFORM_STATES &&
            platformState < platformCount);
}

static inline uke_bool UkePpmValidIdleFull(uke_u32 cpuState, uke_u32 cpuStateCount,
    uke_u32 platformState, uke_u32 platformCount)
{
    return cpuStateCount > 0U && cpuStateCount <= UKE_PPM_MAX_CPU_STATES &&
           cpuState < cpuStateCount &&
           UkePpmValidPlatform(platformState, platformCount);
}

static inline uke_bool UkePpmValidIdleEx(uke_u32 cpuState, uke_u32 cpuStateCount,
    uke_u32 platformState)
{
    return UkePpmValidIdleFull(cpuState, cpuStateCount, platformState, 1U);
}

static inline uke_bool UkePpmValidIdle(uke_u32 cpuState, uke_u32 platformState)
{
    return UkePpmValidIdleFull(cpuState, 1U, platformState, 1U);
}

/* With a hypervisor, PRE_EXECUTE and COMPLETE report only the platform state. */
static inline uke_bool UkePpmValidPlatformNotificationFull(uke_u32 cpuState,
    uke_u32 cpuStateCount, uke_u32 platformState, uke_u32 platformCount)
{
    return UkePpmValidIdleFull(cpuState, cpuStateCount, platformState, platformCount) ||
           (cpuState == UKE_PPM_UNKNOWN_CPU_STATE &&
            platformState != UKE_PPM_NO_PLATFORM &&
            UkePpmValidPlatform(platformState, platformCount));
}

static inline uke_bool UkePpmValidPlatformNotificationEx(uke_u32 cpuState,
    uke_u32 cpuStateCount, uke_u32 platformState)
{
    return UkePpmValidPlatformNotificationFull(cpuState, cpuStateCount, platformState, 1U);
}

static inline uke_bool UkePpmValidPlatformNotification(uke_u32 cpuState, uke_u32 platformState)
{
    return UkePpmValidPlatformNotificationFull(cpuState, 1U, platformState, 1U);
}

static inline uke_u32 UkePpmPsciHaltFlags(uke_u32 psciStateId)
{
    return (psciStateId & UKE_PPM_PSCI_STATE_POWERDOWN_BIT) != 0U ?
           UKE_PPM_HALT_FLAG_POWERDOWN : UKE_PPM_HALT_FLAG_RETENTION;
}

static inline uke_bool UkePpmShouldRestoreTimer(uke_u32 ctlBefore, uke_u32 ctlAfter)
{
    return (ctlBefore & 1U) != 0U && (ctlAfter & 1U) == 0U;
}

static inline uke_u32 UkePpmClampAutoArmDelayMs(uke_u32 rawMs)
{
    if (rawMs == 0U) {
        return 0U;
    }
    if (rawMs < 1000U) {
        return 1000U;
    }
    if (rawMs > 120000U) {
        return 120000U;
    }
    return rawMs;
}

static inline uke_u32 UkePpmSelectPsciStateId(uke_u32 cpuState, uke_u32 platformState,
    uke_u32 pcOverrideId)
{
    if (platformState == UKE_PPM_PLATFORM_LLCC_OFF) {
        return UKE_PPM_PSCI_STATE_LLCC_OFF;
    }
    if (platformState == UKE_PPM_PLATFORM_CX_RET) {
        return UKE_PPM_PSCI_STATE_CX_RET;
    }
    if (platformState == UKE_PPM_PLATFORM_L3_OFF) {
        return UKE_PPM_PSCI_STATE_L3_OFF;
    }
    if (cpuState == UKE_PPM_PSCI_RAIL_PC_STATE) {
        return UKE_PPM_PSCI_STATE_RAIL_PC;
    }
    if (cpuState == UKE_PPM_PSCI_PC_STATE) {
        return pcOverrideId != 0U ? pcOverrideId : UKE_PPM_PSCI_STATE_PC;
    }
    return 0U;
}

static inline uke_u32 UkePpmEffectivePsciStateId(
    uke_u32 cpuIndex,
    uke_u32 cpuState,
    uke_u32 platformState,
    uke_u32 runtimeCpuMask,
    uke_u32 maxCpuState,
    uke_u32 maxPlatformState,
    uke_u32 pcOverrideId)
{
    uke_u32 effCpu = cpuState;
    uke_u32 effPlat = platformState;

    if (cpuIndex >= UKE_EPSS_CPU_COUNT || (runtimeCpuMask & (1U << cpuIndex)) == 0U ||
        maxCpuState == 0U || cpuState == UKE_PPM_WFI_STATE) {
        return 0U;
    }
    if (effCpu > maxCpuState) {
        effCpu = maxCpuState;
    }
    if (effPlat != UKE_PPM_NO_PLATFORM && effPlat > maxPlatformState) {
        effPlat = UKE_PPM_PLATFORM_WFI;
    }
    return UkePpmSelectPsciStateId(effCpu, effPlat, pcOverrideId);
}

typedef struct _UKE_PPM_WAKE {
    uke_bool Halted;
    uke_bool NeedInterruptForCompletion;
} UKE_PPM_WAKE;

static inline UKE_PPM_WAKE UkePpmWfiWake(uke_bool armed)
{
    UKE_PPM_WAKE wake;
    /* Arming a spurious WFI cannot certify a stable halt. An IPI pending
     * before the instruction also prevents a lost wake. */
    wake.Halted = UKE_FALSE;
    wake.NeedInterruptForCompletion = armed;
    return wake;
}

/* PoFx supplies ULONG indices. A V1 notification has no list. V2 can
 * list multiple nested coordinated states; pick the deepest valid one. */
static inline uke_bool UkePpmResolvePlatformEx(uke_u32 platform, uke_u32 count,
    const unsigned long *states, uke_u32 platformCount, uke_u32 *selected)
{
    if (!UkePpmValidPlatform(platform, platformCount)) {
        return UKE_FALSE;
    }
    if (count == 0U) {
        *selected = platform;
        return UKE_TRUE;
    }
    if (count > platformCount || count > UKE_PPM_MAX_PLATFORM_STATES || states == NULL) {
        return UKE_FALSE;
    }
    uke_u32 best = UKE_PPM_NO_PLATFORM;
    for (uke_u32 i = 0U; i < count; ++i) {
        uke_u32 st = (uke_u32)states[i];
        if (st >= platformCount) {
            return UKE_FALSE;
        }
        if (best == UKE_PPM_NO_PLATFORM || st > best) {
            best = st;
        }
    }
    *selected = best;
    return best != UKE_PPM_NO_PLATFORM;
}

static inline uke_bool UkePpmResolvePlatform(uke_u32 platform, uke_u32 count,
    const unsigned long *states, uke_u32 *selected)
{
    return UkePpmResolvePlatformEx(platform, count, states, 1U, selected);
}

static inline uke_u32 UkePpmWfiVetoEx(uke_u32 platformState, uke_u32 platformCount,
    uke_u32 registered, uke_u32 deviceVetoes)
{
    if (platformState == UKE_PPM_NO_PLATFORM || platformState >= platformCount) {
        return 0U;
    }
    if (registered != UKE_PPM_CPU_MASK) {
        return UKE_PPM_VETO_TOPOLOGY;
    }
    return deviceVetoes != 0U ? UKE_PPM_VETO_DEVICE : 0U;
}

static inline uke_u32 UkePpmWfiVeto(uke_u32 platformState, uke_u32 registered, uke_u32 deviceVetoes)
{
    return UkePpmWfiVetoEx(platformState, 1U, registered, deviceVetoes);
}

static inline uke_bool UkePpmValidPlatformAttemptEx(uke_u32 cpu, uke_u32 platformState,
    uke_u32 platformCount)
{
    return cpu < UKE_EPSS_CPU_COUNT && platformState != UKE_PPM_NO_PLATFORM &&
           platformState < platformCount;
}

static inline uke_bool UkePpmValidPlatformAttempt(uke_u32 cpu, uke_u32 platformState)
{
    return UkePpmValidPlatformAttemptEx(cpu, platformState, 1U);
}

static inline uke_u32 UkePpmDeviceVetoMask(uke_bool requireD3, uke_u32 deviceState, uke_u32 bit)
{
    return requireD3 && deviceState == UkePpmDeviceActive ? bit : 0U;
}

static inline uke_u64 UkePpmElapsed100ns(uke_u64 started, uke_u64 ended)
{
    return ended >= started ? ended - started : 0U;
}

/* PRE_EXECUTE replaces EXECUTE for a hypervisor-owned platform entry. */
static inline uke_bool UkePpmStartsResidencyFull(uke_bool prepare, uke_u32 cpuState,
    uke_u32 cpuStateCount, uke_u32 platform, uke_u32 platformCount)
{
    return platform != UKE_PPM_NO_PLATFORM && platform < platformCount &&
           (prepare ? cpuState == UKE_PPM_UNKNOWN_CPU_STATE :
                      (cpuStateCount > 0U && cpuState < cpuStateCount));
}

static inline uke_bool UkePpmStartsResidencyEx(uke_bool prepare, uke_u32 cpuState,
    uke_u32 cpuStateCount, uke_u32 platform)
{
    return UkePpmStartsResidencyFull(prepare, cpuState, cpuStateCount, platform, 1U);
}

static inline uke_bool UkePpmStartsResidency(uke_bool prepare, uke_u32 cpuState,
    uke_u32 platform)
{
    return UkePpmStartsResidencyEx(prepare, cpuState, 1U, platform);
}

static inline uke_u64 UkePpmResidency100ns(uke_u64 startTicks, uke_u64 endTicks)
{
    /* SM7675 CNTVCT runs at 19.2 MHz. Divide first for long intervals. */
    uke_u64 ticks = UkePpmElapsed100ns(startTicks, endTicks);
    return (ticks / 48U) * 25U + ((ticks % 48U) * 25U) / 48U;
}

typedef struct _UKE_PPM_BLOCKING {
    uke_u64 Updated100ns;
    uke_u64 Total100ns;
    uke_u32 Veto;
} UKE_PPM_BLOCKING;

/* Track the union of topology and RTC veto intervals. A query is a
 * snapshot, so repeated queries never consume or double-count time. */
static inline uke_u64 UkePpmBlockingTime(const UKE_PPM_BLOCKING *account, uke_u64 now)
{
    return account->Total100ns + (account->Veto != 0U ?
        UkePpmElapsed100ns(account->Updated100ns, now) : 0U);
}

static inline void UkePpmUpdateBlocking(UKE_PPM_BLOCKING *account, uke_u64 now,
    uke_u32 veto, uke_bool reset)
{
    account->Total100ns = reset ? 0U : UkePpmBlockingTime(account, now);
    account->Updated100ns = now;
    account->Veto = veto;
}

#define UKE_PPM_DEVICE_COUNT 20U
#define UKE_PPM_DEVICE_BITS ((1U << UKE_PPM_DEVICE_COUNT) - 1U)
#define UKE_PPM_RTC_BIT (1U << 2)

static inline uke_u32 UkePpmD3Policy(uke_u32 mask, uke_bool rtc)
{
    return (mask & UKE_PPM_DEVICE_BITS) | (rtc ? UKE_PPM_RTC_BIT : 0U);
}

static inline uke_u32 UkePpmEpochEdge(uke_bool armed, uke_u32 value)
{
    return value > 1U || value == armed ? 0U : (value ? 1U : 2U);
}

static inline uke_bool UkePpmSocSupportedEx(uke_u32 platform, uke_u32 platformCount,
    uke_u32 subsystem)
{
    return platformCount > 0U && platformCount <= UKE_PPM_MAX_PLATFORM_STATES &&
           platform < platformCount && subsystem <= UKE_PPM_DEVICE_COUNT;
}

static inline uke_bool UkePpmSocSupported(uke_u32 platform, uke_u32 subsystem)
{
    return UkePpmSocSupportedEx(platform, 1U, subsystem);
}

static inline uke_u32 UkePpmCsEdge(uke_bool isS0, uke_bool wasActive, uke_bool entering)
{
    return (!isS0 || wasActive == entering) ? 0U : (entering ? 1U : 2U);
}
