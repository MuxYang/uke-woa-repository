/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu.h - Stage 7 SMMU extension module (7-B5): domain / map / unmap / TLB.
 *
 * Design rules:
 *  - Map, Unmap-PTE-clear, TLB-Invalidate and TLB-Sync are SEPARATE operations
 *    with separate status codes and logs (never a single opaque "unmap").
 *  - A VA/physical page may only be reused after the full pipeline reached
 *    UNMAPPED (commit). Old TLB entries must never point at reused memory.
 *  - PTE encoding is evidence-based only; unsupported permission combinations
 *    return NOT_SUPPORTED (no silent RWX fallback).
 */
#ifndef UKE_SMMU_H
#define UKE_SMMU_H

#include "uke_smmu_platform.h"
#include "uke_smmu_pte.h"

#define UKE_SMMU_PAGE_SIZE      ((uke_u64)4096)
#define UKE_SMMU_MAX_ENTRIES    64

/* Logical permission flags (translated by the verified PTE encoder). */
#define UKE_SMMU_READ       0x01u
#define UKE_SMMU_WRITE      0x02u
#define UKE_SMMU_EXEC       0x04u
#define UKE_SMMU_COHERENT   0x08u
#define UKE_SMMU_FLAGS_MASK (UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_EXEC | UKE_SMMU_COHERENT)

/* Mapping lifecycle (each transition is observable via UkeSmmuQueryMapping). */
typedef enum _UKE_SMMU_MAP_STATE {
    UKE_SMMU_STATE_FREE = 0,
    UKE_SMMU_STATE_MAPPED,
    UKE_SMMU_STATE_UNMAP_PENDING,
    UKE_SMMU_STATE_PTE_INVALIDATED,
    UKE_SMMU_STATE_TLB_INVALIDATED,
    UKE_SMMU_STATE_TLB_SYNC_COMPLETE,
    UKE_SMMU_STATE_UNMAPPED
} UKE_SMMU_MAP_STATE;

/* Failure/reporting stage of the unmap pipeline. */
typedef enum _UKE_SMMU_UNMAP_STAGE {
    UKE_SMMU_STAGE_BEGIN = 1,
    UKE_SMMU_STAGE_PTE_CLEAR,
    UKE_SMMU_STAGE_TLB_INVALIDATE,
    UKE_SMMU_STAGE_TLB_SYNC,
    UKE_SMMU_STAGE_COMMIT
} UKE_SMMU_UNMAP_STAGE;

typedef struct _UKE_SMMU_DOMAIN UKE_SMMU_DOMAIN;

typedef struct _UKE_SMMU_BACKEND {
    uke_status (*WritePte)(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Pa,
                           uke_u64 Pte, void *Ctx);
    uke_status (*ClearPte)(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, void *Ctx);
    uke_status (*TlbInvalidate)(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                uke_u64 Length, void *Ctx);
    uke_status (*TlbSync)(UKE_SMMU_DOMAIN *Domain, void *Ctx);
    void *Ctx;
} UKE_SMMU_BACKEND;

typedef struct _UKE_SMMU_ENTRY {
    uke_u64 Iova;
    uke_u64 Pa;
    uke_u64 Length;
    uke_u64 Pte;
    uke_u32 Flags;
    UKE_SMMU_MAP_STATE State;
    uke_u8  InUse;
} UKE_SMMU_ENTRY;

struct _UKE_SMMU_DOMAIN {
    uke_u32 DomainId;
    uke_u64 Base;
    uke_u64 Size;
    uke_u8  Valid;
    uke_u8  Faulted;                 /* TLB sync failure -> domain unusable */
    UKE_SMMU_BACKEND Backend;
    UKE_SMMU_ENTRY Entries[UKE_SMMU_MAX_ENTRIES];
    UKE_SMMU_LOCK Lock;
    /* observability counters (separate per stage) */
    uke_u32 MapCalls;
    uke_u32 MapFailures;
    uke_u32 PteClearCalls;
    uke_u32 TlbInvalidateCalls;
    uke_u32 TlbSyncCalls;
    uke_u32 UnmapCommits;
    uke_u32 StageFailures;
};

typedef struct _UKE_SMMU_MAPPING_INFO {
    uke_u64 Iova;
    uke_u64 Pa;
    uke_u64 Length;
    uke_u64 Pte;
    uke_u32 Flags;
    UKE_SMMU_MAP_STATE State;
} UKE_SMMU_MAPPING_INFO;

/* lifecycle */
uke_status UkeSmmuExtInitDomain(UKE_SMMU_DOMAIN *Domain, uke_u32 DomainId,
                             uke_u64 Base, uke_u64 Size,
                             const UKE_SMMU_BACKEND *Backend);

/* map / query */
uke_status UkeSmmuExtMap(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Pa,
                      uke_u64 Length, uke_u32 Flags);
uke_status UkeSmmuExtQueryMapping(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                               UKE_SMMU_MAPPING_INFO *Info);

/* unmap pipeline: three observable stages + commit */
uke_status UkeSmmuExtUnmapBegin(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length);
uke_status UkeSmmuExtTlbInvalidate(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length);
uke_status UkeSmmuExtTlbSync(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length);
uke_status UkeSmmuExtUnmapCommit(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length);

/* convenience orchestrator (still reports the failing stage; stages remain callable) */
uke_status UkeSmmuExtUnmap(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Length,
                        UKE_SMMU_UNMAP_STAGE *OutStage);

#ifndef UKE_SMMU_HOST_TEST
/* Hardware backend (kernel only; implemented in uke_smmu_hw_backend.c). */
extern const UKE_SMMU_BACKEND UkeSmmuHwBackend;
#endif

/* helpers */
const char *UkeSmmuExtStateName(UKE_SMMU_MAP_STATE State);

#endif /* UKE_SMMU_H */
