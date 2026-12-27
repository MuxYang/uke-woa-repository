// SPDX-License-Identifier: MIT
#include <stdio.h>

#include "../src/uke_ddr_dcvs_logic.h"

static unsigned int g_pass;
static unsigned int g_fail;

#define CHECK(cond, msg)                                            \
    do {                                                            \
        if (cond) {                                                 \
            g_pass++;                                               \
        } else {                                                    \
            g_fail++;                                               \
            printf("FAIL %s (line %d)\n", msg, __LINE__);           \
        }                                                           \
    } while (0)

int main(void)
{
    CHECK(UkeDdrBwCountToMBps(0U) == 0U, "zero count");
    CHECK(UkeDdrBwCountToMBps(0x3C5U) == 1266U, "1266 MBps");
    CHECK(UkeDdrBwCountToMBps(0x68C0U) == 35149U, "35149 MBps");
    CHECK(UkeDdrBwCountToMBps(0x7C62U) == 41737U, "41737 MBps");
    CHECK(UkeDdrBwCountToMBps(0xFFFFU) == 85899U, "max count");

    CHECK(UkeDdrNextAvgMBps(0U, 3000U, 1) == 3000U, "first sample raw");
    CHECK(UkeDdrNextAvgMBps(1000U, 3000U, 0) == 2000U, "EMA half");
    CHECK(UkeDdrNextAvgMBps(0U, 1U, 0) == 0U, "EMA floor");

    CHECK(UkeDdrNextState(2U, 0U) == 0U, "high idle");
    CHECK(UkeDdrNextState(2U, 4000U) == 0U, "high to low at low exit");
    CHECK(UkeDdrNextState(2U, 4001U) == 1U, "high to mid above low");
    CHECK(UkeDdrNextState(2U, 31999U) == 1U, "high exit below hysteresis");
    CHECK(UkeDdrNextState(2U, 32000U) == 2U, "high hold at exit edge");
    CHECK(UkeDdrNextState(2U, 39999U) == 2U, "high hold below entry");
    CHECK(UkeDdrNextState(2U, 40000U) == 2U, "high hold at entry");

    CHECK(UkeDdrNextState(1U, 0U) == 0U, "mid idle");
    CHECK(UkeDdrNextState(1U, 4000U) == 0U, "mid to low at low exit");
    CHECK(UkeDdrNextState(1U, 4001U) == 1U, "mid hold above low");
    CHECK(UkeDdrNextState(1U, 7999U) == 1U, "mid hold below enter");
    CHECK(UkeDdrNextState(1U, 8000U) == 1U, "mid hold at mid entry");
    CHECK(UkeDdrNextState(1U, 39999U) == 1U, "mid hold below high entry");
    CHECK(UkeDdrNextState(1U, 40000U) == 2U, "mid to high at entry");

    CHECK(UkeDdrNextState(0U, 0U) == 0U, "low idle");
    CHECK(UkeDdrNextState(0U, 7999U) == 0U, "low hold below mid enter");
    CHECK(UkeDdrNextState(0U, 8000U) == 1U, "low to mid at entry");
    CHECK(UkeDdrNextState(0U, 39999U) == 1U, "low hold below high enter");
    CHECK(UkeDdrNextState(0U, 40000U) == 2U, "low to high at entry");
    CHECK(UkeDdrNextState(0U, 45000U) == 2U, "low to high above entry");

    printf("UKE_DDR_DCVS_HOST_TEST=%s (pass=%u fail=%u)\n",
           g_fail == 0U ? "PASS" : "FAIL", g_pass, g_fail);
    return g_fail == 0U ? 0 : 1;
}
