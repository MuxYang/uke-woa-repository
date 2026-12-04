/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_internal.h - helpers shared by the SMMU extension .c files.
 */
#ifndef UKE_SMMU_INTERNAL_H
#define UKE_SMMU_INTERNAL_H

#include "uke_smmu.h"

UKE_SMMU_ENTRY *UkeSmmuFindEntryExact(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                     uke_u64 Length);
UKE_SMMU_ENTRY *UkeSmmuFindEntryContaining(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova);
uke_u8 UkeSmmuRangeOverlapsMapping(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                   uke_u64 Length);
uke_status UkeSmmuValidateDomain(UKE_SMMU_DOMAIN *Domain);

#endif /* UKE_SMMU_INTERNAL_H */
