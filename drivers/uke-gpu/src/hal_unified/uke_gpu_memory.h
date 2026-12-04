/* SPDX-License-Identifier: MIT */
/*
 * uke_gpu_memory.h - Stage 7-B10: unified GPU Memory HAL (integration layer).
 *
 * Contract (B10-A):
 *   - Context owns: parity state, SMMU domain, VA owner tag, allocation records.
 *   - VA Manager owns: address-space allocation (owner-tagged), free, query.
 *   - SMMU Extension owns: mapping lifecycle (Map, UnmapBegin, TLB stages, Commit).
 *   - This layer ONLY orchestrates: it never exposes raw PTE operations and it
 *     never claims unverified hardware semantics.
 *
 * Resource release is transactional (never "Free then Unmap"):
 *   stop submissions -> SMMU UnmapBegin -> TLB Invalidate -> TLB Sync
 *   -> Commit -> VA Free -> release physical page.
 * If any stage fails, the VA range stays allocated (no reuse).
 */
#ifndef UKE_GPU_MEMORY_H
#define UKE_GPU_MEMORY_H

#include "../va/uke_va.h"
#include "../smmu/uke_smmu.h"
#include "../context/uke_gpu_context.h"

#define UKE_MEM_MAX_ALLOCS      16
#define UKE_MEM_PAGE_SIZE       ((uke_u64)4096)

/* Logical memory flags (same semantics as SMMU extension flags). */
#define UKE_MEM_READ            0x01u
#define UKE_MEM_WRITE           0x02u
#define UKE_MEM_EXEC            0x04u
#define UKE_MEM_COHERENT        0x08u
#define UKE_MEM_FLAGS_MASK      (UKE_MEM_READ | UKE_MEM_WRITE | UKE_MEM_EXEC | UKE_MEM_COHERENT)

typedef struct _UKE_GPU_MEM_ALLOC {
    uke_u64 Va;
    uke_u64 PhysAddr;
    uke_u64 Size;             /* page rounded */
    uke_u32 Flags;            /* UKE_MEM_* */
    uke_u8  InUse;
} UKE_GPU_MEM_ALLOC;

typedef struct _UKE_GPU_MEM_CONTEXT {
    uke_u32 ContextId;
    uke_u32 OwnerId;
    uke_u32 Flags;
    uke_u32 VaOwner;                 /* owner tag used with the VA manager */
    UKE_GPU_CONTEXT_STATE *Parity;   /* per-context parity/dispatch state (owned by context module) */
    UKE_SMMU_DOMAIN Smmu;            /* per-context SMMU domain (independent) */
    UKE_GPU_MEM_ALLOC Allocs[UKE_MEM_MAX_ALLOCS];
    uke_u32 AllocCount;
    uke_u8  InUse;
} UKE_GPU_MEM_CONTEXT;

typedef struct _UKE_MEM_CONTEXT_CONFIG {
    uke_u32 ContextId;
    uke_u32 OwnerId;
    uke_u32 Flags;
    uke_u64 DummyVa;                 /* shared read-only dummy page reference */
    uke_u64 SmmuBase;                /* VA window managed by this context */
    uke_u64 SmmuSize;
    const UKE_SMMU_BACKEND *SmmuBackend;
    const UKE_GPU_CONTEXT_BACKEND *ParityBackend;
} UKE_MEM_CONTEXT_CONFIG;

typedef struct _UKE_MEM_QUERY_INFO {
    uke_u64 Va;
    uke_u64 Size;
    uke_u64 PhysAddr;
    uke_u64 Pte;
    uke_u32 Flags;
    uke_u32 VaOwner;                 /* owner from VA range query */
    UKE_SMMU_MAP_STATE State;        /* mapping state from SMMU extension */
    uke_u8  HasVaRange;
    uke_u8  HasMapping;
} UKE_MEM_QUERY_INFO;

typedef struct _UKE_MEM_CONTEXT_STATS {
    uke_u32 AllocCount;
    uke_u32 MappedCount;
    uke_u32 ParitySubmits;
    uke_u32 ParityDummySubmits;
    uke_u32 FenceInserts;
} UKE_MEM_CONTEXT_STATS;

/* B10-B/C/D: unified entry points */
uke_status UkeMemSystemInit(const UKE_VA_BACKEND *VaBackend);
uke_status UkeMemContextCreate(const UKE_MEM_CONTEXT_CONFIG *Config,
                               UKE_GPU_MEM_CONTEXT **OutContext);
uke_status UkeMemContextDestroy(UKE_GPU_MEM_CONTEXT *Context);
uke_status UkeMemAlloc(UKE_GPU_MEM_CONTEXT *Context, uke_u64 Size, uke_u32 Flags,
                       uke_u64 PhysAddr, UKE_GPU_MEM_ALLOC **OutAlloc);
uke_status UkeMemFree(UKE_GPU_MEM_CONTEXT *Context, UKE_GPU_MEM_ALLOC *Alloc,
                      UKE_SMMU_UNMAP_STAGE *OutStage);
uke_status UkeMemDispatch(UKE_GPU_MEM_CONTEXT *Context,
                          UKE_GPU_CONTEXT_DISPATCH *Dispatch);
uke_status UkeMemQuery(UKE_GPU_MEM_CONTEXT *Context, uke_u64 Va,
                       UKE_MEM_QUERY_INFO *Info);
uke_status UkeMemGetStats(UKE_GPU_MEM_CONTEXT *Context, UKE_MEM_CONTEXT_STATS *Stats);

#endif /* UKE_GPU_MEMORY_H */
