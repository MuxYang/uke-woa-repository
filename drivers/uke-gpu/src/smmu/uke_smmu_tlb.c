/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_tlb.c - Stage 7 SMMU extension (7-B7): TLB invalidate / sync stages.
 *
 * Both stages are separate from PTE clear and from commit:
 *   - invalidate failure  -> stays PTE_INVALIDATED, commit forbidden
 *   - sync failure/timeout-> domain marked Faulted, all further ops rejected
 */
#include "uke_smmu.h"
#include "uke_smmu_internal.h"

uke_status UkeSmmuExtTlbInvalidate(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length)
{
    UKE_SMMU_ENTRY *E;
    uke_status St;

    St = UkeSmmuValidateDomain(Domain);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    E = UkeSmmuFindEntryExact(Domain, Iova, Length);
    if (E == (UKE_SMMU_ENTRY *)0) {
        return UKE_STATUS_NOT_MAPPED;
    }
    if (E->State != UKE_SMMU_STATE_PTE_INVALIDATED) {
        return UKE_STATUS_INVALID_STATE;
    }
    St = Domain->Backend.TlbInvalidate(Domain, Iova, Length, Domain->Backend.Ctx);
    Domain->TlbInvalidateCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        Domain->StageFailures++;
        UKE_SMMU_LOG("tlb-invalidate FAILED iova=0x%llx len=0x%llx st=0x%llx (state stays PTE_INVALIDATED)",
                (unsigned long long)Iova, (unsigned long long)Length,
                (unsigned long long)St);
        return St;
    }
    E->State = UKE_SMMU_STATE_TLB_INVALIDATED;
    UKE_SMMU_LOG("tlb-invalidate iova=0x%llx len=0x%llx -> TLB_INVALIDATED",
            (unsigned long long)Iova, (unsigned long long)Length);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSmmuExtTlbSync(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length)
{
    UKE_SMMU_ENTRY *E;
    uke_status St;

    St = UkeSmmuValidateDomain(Domain);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    E = UkeSmmuFindEntryExact(Domain, Iova, Length);
    if (E == (UKE_SMMU_ENTRY *)0) {
        return UKE_STATUS_NOT_MAPPED;
    }
    if (E->State != UKE_SMMU_STATE_TLB_INVALIDATED) {
        return UKE_STATUS_INVALID_STATE;
    }
    St = Domain->Backend.TlbSync(Domain, Domain->Backend.Ctx);
    Domain->TlbSyncCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        /* Old TLB entry may still be live: forbid reuse of VA/physical page. */
        Domain->Faulted = 1;
        Domain->StageFailures++;
        UKE_SMMU_LOG("tlb-sync FAILED iova=0x%llx st=0x%llx -> domain FAULTED",
                (unsigned long long)Iova, (unsigned long long)St);
        return UKE_STATUS_HARDWARE_FAULT;
    }
    E->State = UKE_SMMU_STATE_TLB_SYNC_COMPLETE;
    UKE_SMMU_LOG("tlb-sync iova=0x%llx -> TLB_SYNC_COMPLETE",
            (unsigned long long)Iova);
    return UKE_STATUS_SUCCESS;
}
