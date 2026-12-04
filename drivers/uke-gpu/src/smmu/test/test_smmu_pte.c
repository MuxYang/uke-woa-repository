/* SPDX-License-Identifier: MIT */
/*
 * test_smmu_pte.c - Stage 7 SMMU extension: PTE encoder tests (host).
 *
 * Verifies only evidence-based encodings are produced; every unproven
 * permission combination must return NOT_SUPPORTED (never silent RWX).
 */
#include "../uke_smmu.h"
#include "../uke_smmu_pte.h"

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
    uke_u64 Pte = 0;
    uke_status St;

    printf("=== uke_smmu PTE encoder tests (7-B6) ===\n");

    CHECK(UKE_SMMU_READ == 0x01u && UKE_SMMU_WRITE == 0x02u &&
          UKE_SMMU_EXEC == 0x04u && UKE_SMMU_COHERENT == 0x08u,
          "flags: stable logical values");

    St = UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE, &Pte);
    CHECK(St == UKE_STATUS_SUCCESS && Pte == UKE_SMMU_PTE_ATTR_DATA_RW,
          "pte: RW data page == 0x743");
    CHECK(Pte == 0x743u, "pte: 0x743 matches engine.c:261 evidence");

    Pte = 0;
    St = UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_EXEC, &Pte);
    CHECK(St == UKE_STATUS_SUCCESS && Pte == UKE_SMMU_PTE_ATTR_CODE_RX,
          "pte: RX code page == 0x7C3");
    CHECK(Pte == 0x7C3u, "pte: 0x7C3 matches engine.c:260 evidence");

    /* structural evidence (page descriptor/AF/SH) */
    CHECK((UKE_SMMU_PTE_ATTR_DATA_RW & UKE_SMMU_PTE_PAGE_DESC) == 0x3u,
          "pte: data page descriptor bits 0x3");
    CHECK((UKE_SMMU_PTE_ATTR_DATA_RW & UKE_SMMU_PTE_AF) != 0,
          "pte: data AF bit");
    CHECK((UKE_SMMU_PTE_ATTR_DATA_RW & UKE_SMMU_PTE_SH_IS) != 0,
          "pte: data SH_IS bits");

    Pte = 0xDEADBEEF;
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ, &Pte) == UKE_STATUS_NOT_SUPPORTED &&
          Pte == 0xDEADBEEF, "pte: RO-only refused (no guessing)");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_WRITE, &Pte) == UKE_STATUS_INVALID_PARAMETER,
          "pte: write-only rejected");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_EXEC, &Pte) == UKE_STATUS_INVALID_PARAMETER,
          "pte: exec-only rejected");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_EXEC, &Pte) ==
          UKE_STATUS_NOT_SUPPORTED, "pte: RWX refused");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_COHERENT, &Pte) ==
          UKE_STATUS_NOT_SUPPORTED, "pte: COHERENT variant refused");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_EXEC | UKE_SMMU_COHERENT, &Pte) ==
          UKE_STATUS_NOT_SUPPORTED, "pte: RX-COHERENT refused");
    CHECK(UkeSmmuExtPteEncode(0, &Pte) == UKE_STATUS_INVALID_PARAMETER,
          "pte: zero flags rejected");
    CHECK(UkeSmmuExtPteEncode(0x80000000u, &Pte) == UKE_STATUS_INVALID_PARAMETER,
          "pte: unknown flag bits rejected");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE, (uke_u64 *)0) ==
          UKE_STATUS_INVALID_PARAMETER, "pte: null out rejected");

    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
