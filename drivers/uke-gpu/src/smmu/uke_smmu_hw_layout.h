/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_hw_layout.h - Stage 7 SMMU hardware layout helpers (host-testable).
 *
 * These pure functions encode the layout facts established by the frozen
 * Stage 6 baseline:
 *   - dynamic window [0x200000, 0x400000)        (uke_gpu_smmu.c UkeSmmuMapIovaAttrs)
 *   - L3b table at PtVa + 0x4000                 (uke_gpu_smmu.c BuildTables)
 *   - entry index = (Iova >> 12) & 0x1FF          (same)
 *   - 4 KiB pages, 4 KiB alignment
 *
 * Hardware register access itself lives in uke_smmu_hw_backend.c (kernel only).
 */
#ifndef UKE_SMMU_HW_LAYOUT_H
#define UKE_SMMU_HW_LAYOUT_H

#include "uke_smmu_platform.h"

#define UKE_SMMU_HW_WINDOW_BASE   ((uke_u64)0x200000)
#define UKE_SMMU_HW_WINDOW_END    ((uke_u64)0x400000)
#define UKE_SMMU_HW_L3B_OFFSET    ((uke_u64)0x4000)
#define UKE_SMMU_HW_PAGE_SIZE     ((uke_u64)4096)
#define UKE_SMMU_HW_L3_MASK       ((uke_u64)0x1FF)

/* Validate a mapping range fits the dynamic window and is page aligned. */
uke_status UkeSmmuHwValidateRange(uke_u64 Iova, uke_u32 Pages);

/* Compute the L3b entry index for Iova (window-checked). */
uke_status UkeSmmuHwL3Index(uke_u64 Iova, uke_u32 *IndexOut);

#endif /* UKE_SMMU_HW_LAYOUT_H */
