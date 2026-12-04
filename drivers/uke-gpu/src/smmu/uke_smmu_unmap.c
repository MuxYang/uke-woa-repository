/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_unmap.c - Stage 7 SMMU extension (7-B7): unmap pipeline.
 *
 * MAPPED -> UNMAP_PENDING -> PTE_INVALIDATED -> TLB_INVALIDATED
 *        -> TLB_SYNC_COMPLETE -> (commit) UNMAPPED -> VA reusable
 *
 * First iteration only supports EXACT (Iova, Length) unmaps; partial unmaps
 * are explicitly rejected instead of pretending to work.
 */
#include "uke_smmu.h"
#include "uke_smmu_internal.h"

uke_status UkeSmmuExtUnmapBegin(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length)
{
    UKE_SMMU_ENTRY *E;
    uke_status St;

    St = UkeSmmuValidateDomain(Domain);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Length == 0 || (Iova & (UKE_SMMU_PAGE_SIZE - 1)) != 0 ||
        (Length & (UKE_SMMU_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    E = UkeSmmuFindEntryExact(Domain, Iova, Length);
    if (E == (UKE_SMMU_ENTRY *)0) {
        /* Distinguish "unknown" from "not exact" (partial unmap unsupported). */
        if (UkeSmmuFindEntryContaining(Domain, Iova) != (UKE_SMMU_ENTRY *)0) {
            return UKE_STATUS_NOT_SUPPORTED;
        }
        return UKE_STATUS_NOT_MAPPED;
    }
    if (E->State != UKE_SMMU_STATE_MAPPED) {
        return UKE_STATUS_INVALID_STATE;
    }

    E->State = UKE_SMMU_STATE_UNMAP_PENDING;
    St = Domain->Backend.ClearPte(Domain, Iova, Domain->Backend.Ctx);
    Domain->PteClearCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        E->State = UKE_SMMU_STATE_MAPPED;   /* keep original mapping */
        Domain->StageFailures++;
        UKE_SMMU_LOG("unmap-begin FAILED clear pte iova=0x%llx st=0x%llx (mapping kept MAPPED)",
                (unsigned long long)Iova, (unsigned long long)St);
        return St;
    }
    E->State = UKE_SMMU_STATE_PTE_INVALIDATED;
    UKE_SMMU_LOG("unmap-begin iova=0x%llx len=0x%llx -> PTE_INVALIDATED",
            (unsigned long long)Iova, (unsigned long long)Length);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSmmuExtUnmapCommit(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length)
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
    if (E->State != UKE_SMMU_STATE_TLB_SYNC_COMPLETE) {
        /* Reclaiming before TLB sync could leave stale TLB entries. */
        return UKE_STATUS_INVALID_STATE;
    }
    UKE_ZERO(E, sizeof(*E));
    Domain->UnmapCommits++;
    UKE_SMMU_LOG("unmap-commit iova=0x%llx len=0x%llx -> UNMAPPED (VA releasable)",
            (unsigned long long)Iova, (unsigned long long)Length);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSmmuExtUnmap(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length,
                           UKE_SMMU_UNMAP_STAGE *OutStage)
{
    UKE_SMMU_MAPPING_INFO Info;
    uke_status St;

    if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
        *OutStage = UKE_SMMU_STAGE_BEGIN;
    }
    St = UkeSmmuExtQueryMapping(Domain, Iova, &Info);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Info.Iova != Iova || Info.Length != Length) {
        /* Non-exact range: keep explicit rejection (first iteration policy). */
        return UKE_STATUS_NOT_SUPPORTED;
    }

    /* Always reject terminal states (already committed / free). */
    if (Info.State == UKE_SMMU_STATE_FREE || Info.State == UKE_SMMU_STATE_UNMAPPED) {
        return UKE_STATUS_NOT_MAPPED;
    }

    /* Resume from the current state (recovery after a failed stage). */
    if (Info.State == UKE_SMMU_STATE_MAPPED) {
        St = UkeSmmuExtUnmapBegin(Domain, Iova, Length);
        if (St != UKE_STATUS_SUCCESS) {
            return St;
        }
        if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
            *OutStage = UKE_SMMU_STAGE_PTE_CLEAR;
        }
    } else if (Info.State == UKE_SMMU_STATE_PTE_INVALIDATED ||
               Info.State == UKE_SMMU_STATE_UNMAP_PENDING) {
        /* PTE already cleared (or pending); continue with TLB invalidate. */
    } else if (Info.State == UKE_SMMU_STATE_TLB_INVALIDATED) {
        /* skip begin/invalidate below */
    } else if (Info.State == UKE_SMMU_STATE_TLB_SYNC_COMPLETE) {
        if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
            *OutStage = UKE_SMMU_STAGE_COMMIT;
        }
        return UkeSmmuExtUnmapCommit(Domain, Iova, Length);
    } else {
        return UKE_STATUS_INVALID_STATE;
    }

    if (Info.State == UKE_SMMU_STATE_MAPPED ||
        Info.State == UKE_SMMU_STATE_PTE_INVALIDATED ||
        Info.State == UKE_SMMU_STATE_UNMAP_PENDING) {
        if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
            *OutStage = UKE_SMMU_STAGE_TLB_INVALIDATE;
        }
        St = UkeSmmuExtTlbInvalidate(Domain, Iova, Length);
        if (St != UKE_STATUS_SUCCESS) {
            return St;
        }
    }

    if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
        *OutStage = UKE_SMMU_STAGE_TLB_SYNC;
    }
    St = UkeSmmuExtTlbSync(Domain, Iova, Length);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }

    if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
        *OutStage = UKE_SMMU_STAGE_COMMIT;
    }
    return UkeSmmuExtUnmapCommit(Domain, Iova, Length);
}