/* SPDX-License-Identifier: MIT */
/*
 * test_smmu_hw_layout.c - Stage 7 SMMU hardware layout pure-function tests.
 *
 * Verifies the layout math replicated from the frozen Stage 6 baseline:
 *   window [0x200000,0x400000), 4 KiB pages, L3 index = (iova>>12)&0x1FF.
 */
#include "../uke_smmu_hw_layout.h"

#include <stdio.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

int main(void)
{
    uke_u32 idx = 0;

    printf("=== uke_smmu hardware layout tests ===\n");

    /* range validation */
    CHECK(UkeSmmuHwValidateRange(0x200000, 1) == UKE_STATUS_SUCCESS, "range: window base ok");
    CHECK(UkeSmmuHwValidateRange(0x300000, 1) == UKE_STATUS_SUCCESS, "range: typical page ok");
    CHECK(UkeSmmuHwValidateRange(0x3FF000, 1) == UKE_STATUS_SUCCESS, "range: last page ok");
    CHECK(UkeSmmuHwValidateRange(0x3FF000, 2) == UKE_STATUS_INVALID_PARAMETER, "range: past end rejected");
    CHECK(UkeSmmuHwValidateRange(0x400000, 1) == UKE_STATUS_INVALID_PARAMETER, "range: at end rejected");
    CHECK(UkeSmmuHwValidateRange(0x1FF000, 1) == UKE_STATUS_INVALID_PARAMETER, "range: before window rejected");
    CHECK(UkeSmmuHwValidateRange(0x300800, 1) == UKE_STATUS_INVALID_PARAMETER, "range: unaligned rejected");
    CHECK(UkeSmmuHwValidateRange(0x300000, 0) == UKE_STATUS_INVALID_PARAMETER, "range: zero pages rejected");
    CHECK(UkeSmmuHwValidateRange(0x3FFFFF, 1) == UKE_STATUS_INVALID_PARAMETER, "range: unaligned near end rejected");

    /* L3 index math (same formula as uke_gpu_smmu.c) */
    CHECK(UkeSmmuHwL3Index(0x200000, &idx) == UKE_STATUS_SUCCESS && idx == 0,
          "index: window base -> 0");
    CHECK(UkeSmmuHwL3Index(0x300000, &idx) == UKE_STATUS_SUCCESS && idx == 0x100,
          "index: 0x300000 -> 0x100");
    CHECK(UkeSmmuHwL3Index(0x303000, &idx) == UKE_STATUS_SUCCESS && idx == 0x103,
          "index: dummy 0x303000 -> 0x103");
    CHECK(UkeSmmuHwL3Index(0x310000, &idx) == UKE_STATUS_SUCCESS && idx == 0x110,
          "index: test shader 0x310000 -> 0x110");
    CHECK(UkeSmmuHwL3Index(0x320000, &idx) == UKE_STATUS_SUCCESS && idx == 0x120,
          "index: test data 0x320000 -> 0x120");
    CHECK(UkeSmmuHwL3Index(0x3FF000, &idx) == UKE_STATUS_SUCCESS && idx == 0x1FF,
          "index: last page -> 0x1FF");
    CHECK(UkeSmmuHwL3Index(0x300000, (uke_u32 *)0) == UKE_STATUS_INVALID_PARAMETER,
          "index: null out rejected");
    CHECK(UkeSmmuHwL3Index(0x100000, &idx) == UKE_STATUS_INVALID_PARAMETER,
          "index: out of window rejected");

    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}