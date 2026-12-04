/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_map.c - Stage 7 SMMU extension: evidence-based PTE encoder + Map.
 */
#include "uke_smmu.h"
#include "uke_smmu_internal.h"

/*
 * Evidence:
 *   data  RW pages : 0x743 (stage6-final-v1/uke_gpu_engine.c:261)
 *   code  RX pages : 0x7C3 (stage6-final-v1/uke_gpu_engine.c:260)
 * Any other permission set (RO-only, WO, WX, X-only, COHERENT variants, RWX)
 * has no validated A7XX bit definition -> NOT_SUPPORTED. Never guess RWX.
 */
uke_status UkeSmmuExtPteEncode(uke_u32 Flags, uke_u64 *PteOut)
{
    if (PteOut == (uke_u64 *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Flags == 0 || (Flags & ~UKE_SMMU_FLAGS_MASK) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Flags & UKE_SMMU_READ) == 0) {
        return UKE_STATUS_INVALID_PARAMETER;   /* every mapping must be readable */
    }
    if (Flags == (UKE_SMMU_READ | UKE_SMMU_WRITE)) {
        *PteOut = UKE_SMMU_PTE_ATTR_DATA_RW;
        return UKE_STATUS_SUCCESS;
    }
    if (Flags == (UKE_SMMU_READ | UKE_SMMU_EXEC)) {
        *PteOut = UKE_SMMU_PTE_ATTR_CODE_RX;
        return UKE_STATUS_SUCCESS;
    }
    /* RO-only / RWX / with COHERENT etc.: no evidence, refuse to guess. */
    return UKE_STATUS_NOT_SUPPORTED;
}

uke_status UkeSmmuExtMap(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Pa,
                      uke_u64 Length, uke_u32 Flags)
{
    UKE_SMMU_ENTRY *Entry = (UKE_SMMU_ENTRY *)0;
    uke_u64 Pte = 0;
    uke_status St;
    uke_u32 i;

    St = UkeSmmuValidateDomain(Domain);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Length == 0 || (Iova & (UKE_SMMU_PAGE_SIZE - 1)) != 0 ||
        (Pa & (UKE_SMMU_PAGE_SIZE - 1)) != 0 ||
        (Length & (UKE_SMMU_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Iova < Domain->Base || (Iova + Length) > (Domain->Base + Domain->Size)) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    St = UkeSmmuExtPteEncode(Flags, &Pte);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (UkeSmmuRangeOverlapsMapping(Domain, Iova, Length)) {
        return UKE_STATUS_CONFLICTING_ADDRESSES;
    }
    for (i = 0; i < UKE_SMMU_MAX_ENTRIES; i++) {
        if (!Domain->Entries[i].InUse) {
            Entry = &Domain->Entries[i];
            break;
        }
    }
    if (Entry == (UKE_SMMU_ENTRY *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }

    St = Domain->Backend.WritePte(Domain, Iova, Pa, Pte, Domain->Backend.Ctx);
    if (St != UKE_STATUS_SUCCESS) {
        Domain->MapFailures++;
        UKE_SMMU_LOG("map FAILED write pte iova=0x%llx pa=0x%llx st=0x%llx",
                (unsigned long long)Iova, (unsigned long long)Pa,
                (unsigned long long)St);
        return St;
    }

    UKE_ZERO(Entry, sizeof(*Entry));
    Entry->Iova = Iova;
    Entry->Pa = Pa;
    Entry->Length = Length;
    Entry->Pte = Pte;
    Entry->Flags = Flags;
    Entry->State = UKE_SMMU_STATE_MAPPED;
    Entry->InUse = 1;
    Domain->MapCalls++;
    UKE_SMMU_LOG("map iova=0x%llx pa=0x%llx len=0x%llx flags=0x%x pte=0x%llx -> MAPPED",
            (unsigned long long)Iova, (unsigned long long)Pa,
            (unsigned long long)Length, Flags, (unsigned long long)Pte);
    return UKE_STATUS_SUCCESS;
}
