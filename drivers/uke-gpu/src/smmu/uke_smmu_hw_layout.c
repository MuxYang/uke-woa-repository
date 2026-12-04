/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_hw_layout.c - Stage 7 SMMU hardware layout helpers (host-testable).
 */
#include "uke_smmu_hw_layout.h"

uke_status UkeSmmuHwValidateRange(uke_u64 Iova, uke_u32 Pages)
{
    uke_u64 Length;

    if (Pages == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Iova & (UKE_SMMU_HW_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Length = (uke_u64)Pages * UKE_SMMU_HW_PAGE_SIZE;
    if (Iova < UKE_SMMU_HW_WINDOW_BASE) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Iova + Length) > UKE_SMMU_HW_WINDOW_END) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSmmuHwL3Index(uke_u64 Iova, uke_u32 *IndexOut)
{
    if (IndexOut == (uke_u32 *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (UkeSmmuHwValidateRange(Iova, 1u) != UKE_STATUS_SUCCESS) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *IndexOut = (uke_u32)((Iova >> 12) & UKE_SMMU_HW_L3_MASK);
    return UKE_STATUS_SUCCESS;
}
