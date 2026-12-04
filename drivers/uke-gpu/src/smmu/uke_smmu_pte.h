/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_pte.h - Stage 7 SMMU extension (7-B6): PTE encoding.
 *
 * EVIDENCE-BASED ONLY. The hardware PTE bits below are taken from the frozen
 * Stage 6 baseline and are the only combos we encode today:
 *
 *   - shader page attrs 0x7C3 : uke_gpu_engine.c:260
 *   - data   page attrs 0x743 : uke_gpu_engine.c:261
 *   - page descriptor 0x3, AF (1<<10), SH_IS (3<<8) : uke_gpu_smmu.c DESC_*
 *
 * RO/XN permission bits for this A7XX SMMU instance are NOT yet established
 * from hardware evidence, therefore UkeSmmuExtPteEncode() must return
 * NOT_SUPPORTED for any combination that would require guessing. It must never
 * silently degrade to RWX.
 */
#ifndef UKE_SMMU_PTE_H
#define UKE_SMMU_PTE_H

#include "uke_smmu_platform.h"

/* Structural bits (verified in Stage 6 baseline). */
#define UKE_SMMU_PTE_PAGE_DESC   ((uke_u64)0x3)
#define UKE_SMMU_PTE_AF          ((uke_u64)1 << 10)
#define UKE_SMMU_PTE_SH_IS       ((uke_u64)3 << 8)

/* Full attribute words validated by Stage 6 S6-J acceptance. */
#define UKE_SMMU_PTE_ATTR_DATA_RW   ((uke_u64)0x743)  /* engine.c:261 */
#define UKE_SMMU_PTE_ATTR_CODE_RX   ((uke_u64)0x7C3)  /* engine.c:260 */

uke_status UkeSmmuExtPteEncode(uke_u32 Flags, uke_u64 *PteOut);

#endif /* UKE_SMMU_PTE_H */
