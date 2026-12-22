// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "uke_ppm_idle.h"

static size_t ToUtf16(const char *ascii, uint16_t *buf, size_t cap)
{
    size_t i = 0U;
    while (ascii[i] != '\0' && i + 1U < cap) {
        buf[i] = (uint16_t)(uint8_t)ascii[i];
        ++i;
    }
    buf[i] = 0U;
    return i;
}

static void TestCpuDomainMapping(void)
{
    uint32_t i;
    for (i = 0U; i <= 2U; ++i) {
        assert(UkeEpssDomainForCpu(i) == 0U);
    }
    for (i = 3U; i <= 6U; ++i) {
        assert(UkeEpssDomainForCpu(i) == 1U);
    }
    assert(UkeEpssDomainForCpu(7U) == 2U);
    assert(UkeEpssDomainForCpu(8U) == UINT32_MAX);
    assert(UkeEpssDomainForCpu(99U) == UINT32_MAX);

    assert(UkeEpssPhysBaseForDomain(0U) == UKE_EPSS_BASE_DOMAIN0);
    assert(UkeEpssPhysBaseForDomain(1U) == UKE_EPSS_BASE_DOMAIN1);
    assert(UkeEpssPhysBaseForDomain(2U) == UKE_EPSS_BASE_DOMAIN2);
    assert(UkeEpssPhysBaseForDomain(3U) == 0ULL);

    assert(UkeEpssMemberCountForDomain(0U) == 3U);
    assert(UkeEpssMemberCountForDomain(1U) == 4U);
    assert(UkeEpssMemberCountForDomain(2U) == 1U);
    assert(UkeEpssMemberCountForDomain(3U) == 0U);
}

static void TestDeviceIdParsing(void)
{
    static const char *const prefixes[] = {
        "\\_SB.CPU",
        "\\_SB.CLUS.CPU",
        "ACPI\\ACPI0007\\",
        "ACPI\\QUALCOMM_-_ARMV8_(64-BIT)_FAMILY_8_MODEL_D80_REVISION___1\\"
    };
    static const char *const badUids[] = { "", "8", "9", "01", "10", "-1", "A", "0X", "1\\2" };
    static const char *const unrelated[] = {
        "\\_SB.USB0", "\\_SB.CLUS", "\\_SB.CLUS0.CPU0", "\\_SB.OTHER.CPU0",
        "ACPI\\ACPI0010\\0", "ACPI\\ACPI0007", "ACPI\\UKEU0001\\0",
        "ACPI\\QUALCOMM_-_ARMV8_MODEL\\9", "ACPI\\QUALCOMM_-_ARMV8_MODEL0",
        "ACPI\\QUALCOMM_-_ARMV8_\\0", "ACPI\\QUALCOMM_-_ARMV8_MODEL\\EXTRA\\1"
    };
    uint16_t buf[128];
    char s[128];
    size_t len;
    uint32_t cpu = UINT32_MAX;

    for (size_t form = 0U; form < sizeof(prefixes) / sizeof(prefixes[0]); ++form) {
        for (uint32_t i = 0U; i < UKE_EPSS_CPU_COUNT; ++i) {
            snprintf(s, sizeof(s), "%s%u", prefixes[form], i);
            len = ToUtf16(s, buf, 128U);
            buf[len] = 'X'; /* A counted UNICODE_STRING need not be terminated. */
            assert(UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu) && cpu == i);
            assert(!UkeEpssParseDeviceIdCpuIndex(buf, len + 1U, &cpu));
            assert(cpu == UKE_U32_MAX);
            buf[len] = 0U;
            assert(UkeEpssParseDeviceIdCpuIndex(buf, len + 1U, &cpu) && cpu == i);
        }
        for (size_t j = 0U; j < sizeof(badUids) / sizeof(badUids[0]); ++j) {
            snprintf(s, sizeof(s), "%s%s", prefixes[form], badUids[j]);
            len = ToUtf16(s, buf, 128U);
            assert(!UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu));
            assert(cpu == UKE_U32_MAX);
        }
    }
    for (size_t j = 0U; j < sizeof(unrelated) / sizeof(unrelated[0]); ++j) {
        len = ToUtf16(unrelated[j], buf, 128U);
        assert(!UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu));
    }

    len = ToUtf16("\\_sb.cpu7", buf, 128U);
    assert(UkeEpssParseDeviceIdCpuIndex(buf, len + 1U, &cpu) && cpu == 7U);
    len = ToUtf16("\\_Sb.Clus.cPu3", buf, 128U);
    assert(UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu) && cpu == 3U);
    len = ToUtf16("acpi\\acpi0007\\6", buf, 128U);
    assert(UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu) && cpu == 6U);
    buf[len - 1U] = 0xFF16U; /* Full-width digits are not ACPI UIDs. */
    assert(!UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu));
    len = ToUtf16("acpi\\Qualcomm_-_ArmV8_Model\\0", buf, 128U);
    assert(UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu) && cpu == 0U);
    buf[len - 3U] = 0U;
    assert(!UkeEpssParseDeviceIdCpuIndex(buf, len, &cpu));
    assert(!UkeEpssParseDeviceIdCpuIndex(buf, 0U, &cpu));
    assert(!UkeEpssParseDeviceIdCpuIndex(NULL, 5U, &cpu));
    assert(!UkeEpssParseDeviceIdCpuIndex(buf, len, NULL));
}

static void TestRawLutDecodingAndOrdering(void)
{
    /* Realistic Silver/Gold/Prime raw EPSS LUT entries (L-val + core_count metadata bits) */
    uint32_t rawD0[40];
    uint32_t rawD1[40];
    uint32_t rawD2[40];
    const uint32_t lD0[13] = { 19U, 26U, 32U, 39U, 46U, 52U, 59U, 65U, 72U, 78U, 85U, 91U, 99U };
    const uint32_t lD1[17] = { 25U, 32U, 39U, 46U, 53U, 60U, 67U, 74U, 81U, 88U, 94U, 101U, 108U, 115U, 122U, 129U, 136U };
    const uint32_t lD2[15] = { 25U, 34U, 42U, 51U, 60U, 68U, 77U, 86U, 94U, 103U, 112U, 120U, 129U, 138U, 146U };
    UKE_EPSS_DOMAIN_TABLE tbl;
    uint32_t i;

    memset(rawD0, 0, sizeof(rawD0));
    memset(rawD1, 0, sizeof(rawD1));
    memset(rawD2, 0, sizeof(rawD2));

    for (i = 0U; i < 13U; ++i) {
        rawD0[i] = lD0[i] | (3U << 16);
    }
    /* Duplicate terminal entry sentinel like SM8635/SM7675 EPSS */
    rawD0[13] = rawD0[12];
    rawD0[14] = rawD0[12];

    UkeEpssInitDomainFromRawLut(0U, rawD0, 40U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_HW);
    assert(tbl.StateCount == 13U);
    assert(tbl.MaxValidLutIndex == 12U);
    assert(tbl.HighestFreqMhz == 1901U);
    assert(tbl.NominalFreqMhz == 1901U);
    assert(tbl.LowestFreqMhz == 365U);
    assert(tbl.LowestNonlinearFreqMhz == 365U);
    assert(tbl.States[0].EpssIndex == 12U);
    assert(tbl.States[12].EpssIndex == 0U);
    for (i = 1U; i < tbl.StateCount; ++i) {
        assert(tbl.States[i].FreqMhz < tbl.States[i - 1U].FreqMhz);
    }
    assert(UkeEpssFreqForRawPerfReg(&tbl, 0U) == 365U);
    assert(UkeEpssFreqForRawPerfReg(&tbl, 12U) == 1901U);
    assert(UkeEpssFreqForRawPerfReg(&tbl, 0x10C0000CU) == 1901U);
    assert(UkeEpssFreqForRawPerfReg(&tbl, 50U) == 1901U);

    for (i = 0U; i < 17U; ++i) {
        rawD1[i] = lD1[i] | (4U << 16);
    }
    UkeEpssInitDomainFromRawLut(1U, rawD1, 40U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_HW);
    assert(tbl.StateCount == 17U);
    assert(tbl.HighestFreqMhz == 2611U);
    assert(tbl.LowestFreqMhz == 480U);

    for (i = 0U; i < 15U; ++i) {
        rawD2[i] = lD2[i] | (1U << 16);
    }
    UkeEpssInitDomainFromRawLut(2U, rawD2, 40U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_HW);
    assert(tbl.StateCount == 15U);
    assert(tbl.HighestFreqMhz == 2803U);
    assert(tbl.LowestFreqMhz == 480U);

    /* Deduplicated entry test (identical L-vals in adjacent slots keep real EpssIndex) */
    memset(rawD0, 0, sizeof(rawD0));
    rawD0[0] = 19U; /* 365 MHz, idx 0 */
    rawD0[1] = 26U | (1U << 16); /* 499 MHz */
    rawD0[2] = 26U | (2U << 16); /* 499 MHz, different metadata bits -> deduped to idx 2 */
    rawD0[3] = 52U | (3U << 16); /* 998 MHz, idx 3 */
    UkeEpssInitDomainFromRawLut(0U, rawD0, 40U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_HW);
    assert(tbl.StateCount == 3U);
    assert(tbl.MaxValidLutIndex == 3U);
    assert(tbl.States[0].FreqMhz == 998U && tbl.States[0].EpssIndex == 3U);
    assert(tbl.States[1].FreqMhz == 499U && tbl.States[1].EpssIndex == 2U);
    assert(tbl.States[2].FreqMhz == 365U && tbl.States[2].EpssIndex == 0U);

    /* Fallback safety test when raw LUT is empty/zeros (matches live SM7675 EPSS 14/18/16 states) */
    memset(rawD0, 0, sizeof(rawD0));
    UkeEpssInitDomainFromRawLut(0U, rawD0, 40U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_FALLBACK);
    assert(tbl.StateCount == 14U);
    assert(tbl.HighestFreqMhz == 1901U);
    assert(tbl.LowestFreqMhz == 365U);
    assert(tbl.LowestNonlinearFreqMhz == 365U);

    UkeEpssInitDomainFromRawLut(1U, NULL, 0U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_FALLBACK);
    assert(tbl.StateCount == 18U);
    assert(tbl.HighestFreqMhz == 2611U);
    assert(tbl.LowestFreqMhz == 480U);
    assert(tbl.LowestNonlinearFreqMhz == 480U);

    UkeEpssInitDomainFromRawLut(2U, NULL, 0U, &tbl);
    assert(tbl.Source == UKE_EPSS_LUT_SOURCE_FALLBACK);
    assert(tbl.StateCount == 16U);
    assert(tbl.HighestFreqMhz == 2803U);
    assert(tbl.LowestFreqMhz == 480U);
    assert(tbl.LowestNonlinearFreqMhz == 480U);
}

static void TestPerfSelectionAndClamping(void)
{
    uint32_t rawD0[40];
    const uint32_t lD0[13] = { 19U, 26U, 32U, 39U, 46U, 52U, 59U, 65U, 72U, 78U, 85U, 91U, 99U };
    UKE_EPSS_DOMAIN_TABLE tbl;
    uint32_t epssIdx = 0U;
    uint32_t freqMhz = 0U;
    uint32_t i;

    memset(rawD0, 0, sizeof(rawD0));
    for (i = 0U; i < 13U; ++i) {
        rawD0[i] = lD0[i];
    }
    UkeEpssInitDomainFromRawLut(0U, rawD0, 40U, &tbl);

    /* Discrete state selection: index 0 is highest (1901 MHz, EPSS 12), index 12 is lowest (365 MHz, EPSS 0) */
    assert(UkeEpssSelectDiscreteState(&tbl, 0U, 12U, 0U, &epssIdx, &freqMhz));
    assert(epssIdx == 12U && freqMhz == 1901U);

    assert(UkeEpssSelectDiscreteState(&tbl, 0U, 12U, 12U, &epssIdx, &freqMhz));
    assert(epssIdx == 0U && freqMhz == 365U);

    /* Clamping with thermal cap (minState=3 -> highest allowed is States[3]) */
    assert(UkeEpssSelectDiscreteState(&tbl, 3U, 10U, 0U, &epssIdx, &freqMhz));
    assert(epssIdx == tbl.States[3].EpssIndex && freqMhz == tbl.States[3].FreqMhz);

    /* Clamping lower bound (desired=12 capped to maxState=10) */
    assert(UkeEpssSelectDiscreteState(&tbl, 3U, 10U, 12U, &epssIdx, &freqMhz));
    assert(epssIdx == tbl.States[10].EpssIndex && freqMhz == tbl.States[10].FreqMhz);

    /* Autonomous 0xFF picks minState */
    assert(UkeEpssSelectDiscreteState(&tbl, 2U, 8U, 0xFFU, &epssIdx, &freqMhz));
    assert(epssIdx == tbl.States[2].EpssIndex && freqMhz == tbl.States[2].FreqMhz);

    /* Continuous PERF_SET selection */
    assert(UkeEpssSelectPerformance(&tbl, 365U, 1901U, 365U, &epssIdx, &freqMhz));
    assert(epssIdx == 0U && freqMhz == 365U);

    assert(UkeEpssSelectPerformance(&tbl, 365U, 1901U, 1000U, &epssIdx, &freqMhz));
    assert(epssIdx == 6U && freqMhz == 1133U); /* 59 * 19.2 = 1133 */

    assert(UkeEpssSelectPerformance(&tbl, 365U, 1200U, 1901U, &epssIdx, &freqMhz));
    assert(freqMhz == 1248U || freqMhz <= 1901U);
    assert(freqMhz == 1248U); /* lowest state >= 1200 MHz */

    assert(UkeEpssSelectPerformance(&tbl, 365U, 1901U, 2500U, &epssIdx, &freqMhz));
    assert(epssIdx == 12U && freqMhz == 1901U);
}

static void TestIdleAndPlatform(void)
{
    const unsigned rtcBit = 1U << 2U;
    unsigned registered = 0U;

    assert(UkePpmValidPlatformNotification(UKE_PPM_UNKNOWN_CPU_STATE, UKE_PPM_PLATFORM_WFI));
    assert(!UkePpmValidPlatformNotification(UKE_PPM_UNKNOWN_CPU_STATE, UKE_PPM_NO_PLATFORM));
    assert(!UkePpmValidIdle(UKE_PPM_UNKNOWN_CPU_STATE, UKE_PPM_PLATFORM_WFI));
    assert(UkePpmValidIdle(UKE_PPM_WFI_STATE, UKE_PPM_NO_PLATFORM));
    assert(UkePpmValidIdle(UKE_PPM_WFI_STATE, UKE_PPM_PLATFORM_WFI));
    assert(!UkePpmValidIdle(1U, UKE_PPM_NO_PLATFORM));
    assert(!UkePpmValidIdle(UKE_PPM_WFI_STATE, 1U));
    assert(UkePpmWfiVeto(UKE_PPM_NO_PLATFORM, 0U, rtcBit) == 0U);
    for (unsigned cpu = 0U; cpu < UKE_EPSS_CPU_COUNT; ++cpu) {
        assert(UkePpmWfiVeto(UKE_PPM_PLATFORM_WFI, registered, 0U) == UKE_PPM_VETO_TOPOLOGY);
        assert(UkePpmValidPlatformAttempt(cpu, UKE_PPM_PLATFORM_WFI));
        assert(!UkePpmValidPlatformAttempt(cpu, UKE_PPM_NO_PLATFORM));
        registered |= 1U << cpu;
    }

    assert(UkePpmWfiVeto(UKE_PPM_PLATFORM_WFI, registered, 0U) == 0U);
    assert(UkePpmDeviceVetoMask(false, UkePpmDeviceActive, rtcBit) == 0U);
    assert(UkePpmDeviceVetoMask(true, UkePpmDeviceEmpty, rtcBit) == 0U);
    assert(UkePpmDeviceVetoMask(true, UkePpmDeviceIdle, rtcBit) == 0U);
    assert(UkePpmDeviceVetoMask(true, UkePpmDeviceActive, rtcBit) == rtcBit);
    assert(UkePpmWfiVeto(UKE_PPM_PLATFORM_WFI, registered, rtcBit) == UKE_PPM_VETO_DEVICE);
    registered &= ~(1U << 7U);
    assert(UkePpmWfiVeto(UKE_PPM_PLATFORM_WFI, registered, rtcBit) == UKE_PPM_VETO_TOPOLOGY);

    assert(UkePpmElapsed100ns(10U, 25U) == 15U);
    assert(UkePpmElapsed100ns(17U, 17U) == 0U);
    assert(UkePpmElapsed100ns(20U, 10U) == 0U);
    assert(UkePpmCsEdge(false, false, true) == 0U);
    assert(UkePpmCsEdge(true, false, true) == 1U);
    assert(UkePpmCsEdge(true, true, true) == 0U);
    assert(UkePpmCsEdge(true, true, false) == 2U);
    assert(UkePpmCsEdge(true, false, false) == 0U);
}

static void TestWfiDependenciesAndWake(void)
{
    UKE_PPM_WAKE running = UkePpmWfiWake(false);
    UKE_PPM_WAKE armed = UkePpmWfiWake(true);
    assert(UKE_PPM_WFI_WAKES_SPURIOUSLY);
    assert(UKE_PPM_WFI_LOOSE_DEPENDENCY);
    assert(!UKE_PPM_WFI_WAKES_SPURIOUSLY || UKE_PPM_WFI_LOOSE_DEPENDENCY);
    /* Arming WFI permits an IPI, but cannot certify an irrevocable halt. */
    assert(!running.Halted && !running.NeedInterruptForCompletion);
    assert(!armed.Halted && armed.NeedInterruptForCompletion);
}

static void TestCoordinatedResidency(void)
{
    const unsigned long wfi[] = { UKE_PPM_PLATFORM_WFI, UKE_PPM_PLATFORM_WFI };
    const unsigned long unsupported[] = { 1U };
    uint32_t selected;

    /* Legacy, V2 CPU-only, array-only and redundant deepest-state forms. */
    assert(UkePpmResolvePlatform(UKE_PPM_PLATFORM_WFI, 0U, NULL, &selected));
    assert(UkePpmStartsResidency(false, UKE_PPM_WFI_STATE, selected));
    assert(UkePpmResolvePlatform(UKE_PPM_NO_PLATFORM, 0U, wfi, &selected));
    assert(selected == UKE_PPM_NO_PLATFORM);
    assert(!UkePpmStartsResidency(false, UKE_PPM_WFI_STATE, selected));
    assert(UkePpmResolvePlatform(UKE_PPM_NO_PLATFORM, 1U, wfi, &selected));
    assert(selected == UKE_PPM_PLATFORM_WFI);
    assert(!UkePpmStartsResidency(true, UKE_PPM_WFI_STATE, selected));
    assert(UkePpmStartsResidency(false, UKE_PPM_WFI_STATE, selected));
    assert(UkePpmStartsResidency(true, UKE_PPM_UNKNOWN_CPU_STATE, selected));
    assert(!UkePpmStartsResidency(false, UKE_PPM_UNKNOWN_CPU_STATE, selected));
    assert(UkePpmResolvePlatform(UKE_PPM_PLATFORM_WFI, 1U, wfi, &selected));
    assert(UkePpmValidPlatformNotification(UKE_PPM_UNKNOWN_CPU_STATE, selected));
    assert(UkePpmValidPlatformAttempt(7U, selected));
    assert(!UkePpmValidPlatformAttempt(UKE_EPSS_CPU_COUNT, selected));
    assert(!UkePpmResolvePlatform(1U, 1U, wfi, &selected));
    assert(!UkePpmResolvePlatform(0U, 1U, NULL, &selected));
    assert(!UkePpmResolvePlatform(0U, 1U, unsupported, &selected));
    assert(!UkePpmResolvePlatform(0U, 2U, wfi, &selected));
    assert(!UkePpmResolvePlatform(0U, UINT32_MAX, NULL, &selected));
    assert(UkePpmResidency100ns(100U, 292U) == 100U);
    assert(UkePpmResidency100ns(100U, 147U) == 24U);
    assert(UkePpmResidency100ns(100U, 99U) == 0U);
    assert(UkePpmResidency100ns(0U, 19200000ULL * 100000000000ULL) ==
           10000000ULL * 100000000000ULL);
}

static void TestSocAccounting(void)
{
    UKE_PPM_BLOCKING account = { 0 };
    assert(UkePpmSocSupported(UKE_PPM_PLATFORM_WFI, 0U));
    assert(!UkePpmSocSupported(UKE_PPM_NO_PLATFORM, 0U));
    assert(UkePpmSocSupported(UKE_PPM_PLATFORM_WFI, UKE_PPM_DEVICE_COUNT));
    assert(!UkePpmSocSupported(UKE_PPM_PLATFORM_WFI, UKE_PPM_DEVICE_COUNT + 1U));
    assert(!UkePpmSocSupported(0U, UKE_U32_MAX));
    assert(UkePpmD3Policy(0U, false) == 0U);
    assert(UkePpmD3Policy(0U, true) == 4U);
    assert(UkePpmD3Policy(UKE_U32_MAX, false) == 0xfffffU);
    assert(UkePpmEpochEdge(false, 1U) == 1U);
    assert(UkePpmEpochEdge(true, 1U) == 0U);
    assert(UkePpmEpochEdge(true, 0U) == 2U);
    assert(UkePpmEpochEdge(false, 0U) == 0U);
    assert(UkePpmEpochEdge(true, 2U) == 0U);
    UKE_PPM_BLOCKING device[2] = {0};
    UkePpmUpdateBlocking(&device[0], 10U, 1U << 5, false);
    UkePpmUpdateBlocking(&device[1], 15U, 1U << 19, false);
    UkePpmUpdateBlocking(&device[0], 20U, 0U, false);
    assert(UkePpmBlockingTime(&device[0], 30U) == 10U);
    assert(UkePpmBlockingTime(&device[1], 30U) == 15U);
    UkePpmUpdateBlocking(&account, 10U, 0U, true);
    assert(UkePpmBlockingTime(&account, 20U) == 0U);
    UkePpmUpdateBlocking(&account, 20U, UKE_PPM_VETO_TOPOLOGY, false);
    assert(UkePpmBlockingTime(&account, 30U) == 10U);
    assert(UkePpmBlockingTime(&account, 30U) == 10U);
    /* Switching from both constraints to RTC alone must not charge twice. */
    UkePpmUpdateBlocking(&account, 30U, UKE_PPM_VETO_DEVICE, false);
    UkePpmUpdateBlocking(&account, 38U, UKE_PPM_VETO_DEVICE, false);
    UkePpmUpdateBlocking(&account, 40U, 0U, false);
    assert(UkePpmBlockingTime(&account, 50U) == 20U);
    UkePpmUpdateBlocking(&account, 60U, UKE_PPM_VETO_DEVICE, false);
    assert(UkePpmBlockingTime(&account, 70U) == 30U);
    UkePpmUpdateBlocking(&account, 70U, UKE_PPM_VETO_DEVICE, true);
    assert(UkePpmBlockingTime(&account, 70U) == 0U);
    assert(UkePpmBlockingTime(&account, 75U) == 5U);
    UkePpmUpdateBlocking(&account, 80U, 0U, true);
    assert(UkePpmBlockingTime(&account, 100U) == 0U);
}

static void TestPsciIdleHelpers(void)
{
    assert(UkePpmValidIdleEx(UKE_PPM_WFI_STATE, 1U, UKE_PPM_NO_PLATFORM));
    assert(!UkePpmValidIdleEx(UKE_PPM_PSCI_PC_STATE, 1U, UKE_PPM_NO_PLATFORM));
    assert(UkePpmValidIdleEx(UKE_PPM_PSCI_PC_STATE, 2U, UKE_PPM_NO_PLATFORM));
    assert(UkePpmValidIdleEx(UKE_PPM_PSCI_PC_STATE, 2U, UKE_PPM_PLATFORM_WFI));
    assert(!UkePpmValidIdleEx(2U, 2U, UKE_PPM_NO_PLATFORM));
    assert(!UkePpmValidIdleEx(0U, 0U, UKE_PPM_NO_PLATFORM));
    assert(UkePpmValidPlatformNotificationEx(UKE_PPM_UNKNOWN_CPU_STATE, 2U, UKE_PPM_PLATFORM_WFI));
    assert(UkePpmStartsResidencyEx(false, UKE_PPM_PSCI_PC_STATE, 2U, UKE_PPM_PLATFORM_WFI));
    assert(!UkePpmStartsResidencyEx(false, UKE_PPM_PSCI_PC_STATE, 1U, UKE_PPM_PLATFORM_WFI));
    assert(UkePpmPsciHaltFlags(0x40000003U) == UKE_PPM_HALT_FLAG_POWERDOWN);
    assert(UkePpmPsciHaltFlags(0x00000002U) == UKE_PPM_HALT_FLAG_RETENTION);
    assert(UkePpmShouldRestoreTimer(1U, 0U));
    assert(UkePpmShouldRestoreTimer(5U, 0U));
    assert(!UkePpmShouldRestoreTimer(1U, 1U));
    assert(!UkePpmShouldRestoreTimer(0U, 0U));

    /* Full SM7675 CPU + cluster coordinated idle state resolution */
    {
        unsigned long nested[3] = { UKE_PPM_PLATFORM_WFI, UKE_PPM_PLATFORM_L3_OFF, UKE_PPM_PLATFORM_LLCC_OFF };
        uke_u32 sel = 0U;
        assert(UkePpmResolvePlatformEx(UKE_PPM_NO_PLATFORM, 3U, nested, 4U, &sel));
        assert(sel == UKE_PPM_PLATFORM_LLCC_OFF);
        assert(!UkePpmResolvePlatformEx(UKE_PPM_NO_PLATFORM, 3U, nested, 2U, &sel));
        assert(UkePpmSelectPsciStateId(UKE_PPM_WFI_STATE, UKE_PPM_PLATFORM_WFI, 0U) == 0U);
        assert(UkePpmSelectPsciStateId(UKE_PPM_PSCI_PC_STATE, UKE_PPM_PLATFORM_WFI, 0U) == UKE_PPM_PSCI_STATE_PC);
        assert(UkePpmSelectPsciStateId(UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_WFI, 0U) == UKE_PPM_PSCI_STATE_RAIL_PC);
        assert(UkePpmSelectPsciStateId(UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_L3_OFF, 0U) == UKE_PPM_PSCI_STATE_L3_OFF);
        assert(UkePpmSelectPsciStateId(UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_CX_RET, 0U) == UKE_PPM_PSCI_STATE_CX_RET);
        assert(UkePpmSelectPsciStateId(UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_LLCC_OFF, 0U) == UKE_PPM_PSCI_STATE_LLCC_OFF);
        assert(UkePpmSocSupportedEx(UKE_PPM_PLATFORM_LLCC_OFF, 4U, UKE_PPM_DEVICE_COUNT));
        assert(!UkePpmSocSupportedEx(UKE_PPM_PLATFORM_LLCC_OFF, 2U, 0U));
    }

    /* Post-boot auto-arm delay clamping */
    assert(UkePpmClampAutoArmDelayMs(0U) == 0U);
    assert(UkePpmClampAutoArmDelayMs(50U) == 1000U);
    assert(UkePpmClampAutoArmDelayMs(15000U) == 15000U);
    assert(UkePpmClampAutoArmDelayMs(999999U) == 120000U);

    /* Live runtime PSCI gate & clamping */
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_PC_STATE, UKE_PPM_NO_PLATFORM, 0U, 2U, 3U, 0U) == 0U);
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_PC_STATE, UKE_PPM_NO_PLATFORM, 0x7FU, 2U, 3U, 0U) == 0U);
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_NO_PLATFORM, 0x80U, 1U, 0U, 0U) == UKE_PPM_PSCI_STATE_PC);
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_LLCC_OFF, 0x80U, 2U, 1U, 0U) == UKE_PPM_PSCI_STATE_RAIL_PC);
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_L3_OFF, 0x80U, 2U, 1U, 0U) == UKE_PPM_PSCI_STATE_L3_OFF);
    assert(UkePpmEffectivePsciStateId(7U, UKE_PPM_PSCI_RAIL_PC_STATE, UKE_PPM_PLATFORM_LLCC_OFF, 0xFFU, 2U, 3U, 0U) == UKE_PPM_PSCI_STATE_LLCC_OFF);
}

int main(void)
{
    TestIdleAndPlatform();
    TestPsciIdleHelpers();
    TestWfiDependenciesAndWake();
    TestCoordinatedResidency();
    TestSocAccounting();
    TestCpuDomainMapping();
    TestDeviceIdParsing();
    TestRawLutDecodingAndOrdering();
    TestPerfSelectionAndClamping();
    printf("uke_ppm_pep_host_test: ALL TESTS PASSED\n");
    return 0;
}
