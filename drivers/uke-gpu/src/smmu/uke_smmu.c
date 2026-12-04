/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu.c - Stage 7 SMMU extension (7-B5): domain init, query, helpers.
 */
#include "uke_smmu.h"
#include "uke_smmu_internal.h"

const char *UkeSmmuExtStateName(UKE_SMMU_MAP_STATE State)
{
    switch (State) {
    case UKE_SMMU_STATE_FREE:             return "FREE";
    case UKE_SMMU_STATE_MAPPED:           return "MAPPED";
    case UKE_SMMU_STATE_UNMAP_PENDING:    return "UNMAP_PENDING";
    case UKE_SMMU_STATE_PTE_INVALIDATED:  return "PTE_INVALIDATED";
    case UKE_SMMU_STATE_TLB_INVALIDATED:  return "TLB_INVALIDATED";
    case UKE_SMMU_STATE_TLB_SYNC_COMPLETE:return "TLB_SYNC_COMPLETE";
    case UKE_SMMU_STATE_UNMAPPED:         return "UNMAPPED";
    default:                              return "?";
    }
}

uke_status UkeSmmuValidateDomain(UKE_SMMU_DOMAIN *Domain)
{
    if (Domain == (UKE_SMMU_DOMAIN *)0 || !Domain->Valid) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Domain->Faulted) {
        return UKE_STATUS_HARDWARE_FAULT;
    }
    return UKE_STATUS_SUCCESS;
}

UKE_SMMU_ENTRY *UkeSmmuFindEntryExact(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                     uke_u64 Length)
{
    uke_u32 i;
    for (i = 0; i < UKE_SMMU_MAX_ENTRIES; i++) {
        UKE_SMMU_ENTRY *E = &Domain->Entries[i];
        if (E->InUse && E->Iova == Iova && E->Length == Length) {
            return E;
        }
    }
    return (UKE_SMMU_ENTRY *)0;
}

UKE_SMMU_ENTRY *UkeSmmuFindEntryContaining(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova)
{
    uke_u32 i;
    for (i = 0; i < UKE_SMMU_MAX_ENTRIES; i++) {
        UKE_SMMU_ENTRY *E = &Domain->Entries[i];
        if (E->InUse && E->Iova <= Iova && Iova < (E->Iova + E->Length)) {
            return E;
        }
    }
    return (UKE_SMMU_ENTRY *)0;
}

uke_u8 UkeSmmuRangeOverlapsMapping(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                   uke_u64 Length)
{
    uke_u32 i;
    for (i = 0; i < UKE_SMMU_MAX_ENTRIES; i++) {
        UKE_SMMU_ENTRY *E = &Domain->Entries[i];
        if (E->InUse &&
            (Iova < (E->Iova + E->Length)) && (E->Iova < (Iova + Length))) {
            return 1;
        }
    }
    return 0;
}

uke_status UkeSmmuExtInitDomain(UKE_SMMU_DOMAIN *Domain, uke_u32 DomainId,
                             uke_u64 Base, uke_u64 Size,
                             const UKE_SMMU_BACKEND *Backend)
{
    if (Domain == (UKE_SMMU_DOMAIN *)0 || Backend == (const UKE_SMMU_BACKEND *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Backend->WritePte == (void *)0 || Backend->ClearPte == (void *)0 ||
        Backend->TlbInvalidate == (void *)0 || Backend->TlbSync == (void *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Size == 0 || (Base & (UKE_SMMU_PAGE_SIZE - 1)) != 0 ||
        (Size & (UKE_SMMU_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_ZERO(Domain, sizeof(*Domain));
    Domain->DomainId = DomainId;
    Domain->Base = Base;
    Domain->Size = Size;
    Domain->Valid = 1;
    Domain->Faulted = 0;
    Domain->Backend = *Backend;
    UKE_SMMU_LOCK_INIT(&Domain->Lock);
    UKE_SMMU_LOG("domain init id=%u base=0x%llx size=0x%llx",
            DomainId, (unsigned long long)Base, (unsigned long long)Size);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSmmuExtQueryMapping(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                               UKE_SMMU_MAPPING_INFO *Info)
{
    UKE_SMMU_ENTRY *E;
    uke_status St;

    if (Info == (UKE_SMMU_MAPPING_INFO *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    St = UkeSmmuValidateDomain(Domain);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    E = UkeSmmuFindEntryContaining(Domain, Iova);
    if (E == (UKE_SMMU_ENTRY *)0) {
        return UKE_STATUS_NOT_MAPPED;
    }
    Info->Iova = E->Iova;
    Info->Pa = E->Pa + (Iova - E->Iova);
    Info->Length = E->Length;
    Info->Pte = E->Pte;
    Info->Flags = E->Flags;
    Info->State = E->State;
    return UKE_STATUS_SUCCESS;
}
