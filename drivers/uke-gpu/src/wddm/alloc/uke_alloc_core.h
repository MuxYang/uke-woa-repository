/* SPDX-License-Identifier: MIT */
/*
 * uke_alloc_core.h - Stage 7-C2: host-testable WDDM Allocation core.
 *
 * Ownership (see 7c-design/vidmm-allocation-lifecycle.md):
 *   - core owns UKE_ALLOCATION bookkeeping;
 *   - backend owns VA manager / physical allocator / SMMU mapping / cache
 *     maintenance; the core never bypasses the backend.
 *
 * Transaction rules:
 *   - Bind: VA alloc + SMMU map; map failure rolls back VA.
 *   - Evict: unmap + cache invalidate (VA may be reused) + free PA; VA retained.
 *   - Destroy: unmap (if mapped) + cache invalidate + VA free + PA free.
 *   - Any failure: keep the object diagnosable, never return resources to pools.
 */
#ifndef UKE_ALLOC_CORE_H
#define UKE_ALLOC_CORE_H

#include "uke_alloc_platform.h"

#define UKE_ALLOC_MAX            16u
#define UKE_ALLOC_MAGIC          0x55414C4Cu   /* 'UALC' */

/* Flags */
#define UKE_ALLOC_CPU_READ       0x0001u
#define UKE_ALLOC_CPU_WRITE      0x0002u
#define UKE_ALLOC_GPU_READ       0x0004u
#define UKE_ALLOC_GPU_WRITE      0x0008u
#define UKE_ALLOC_GPU_EXEC       0x0010u
#define UKE_ALLOC_FLAGS_MASK     0x001Fu

typedef enum _UKE_ALLOC_STATE {
    UKE_ALLOC_CREATED = 0,
    UKE_ALLOC_MAPPED,
    UKE_ALLOC_RESIDENT,
    UKE_ALLOC_EVICTED,
    UKE_ALLOC_DESTROYED
} UKE_ALLOC_STATE;

typedef enum _UKE_ALLOC_MAPPING {
    UKE_ALLOC_MAP_NONE = 0,
    UKE_ALLOC_MAP_PTE_VALID,
    UKE_ALLOC_MAP_TLB_SYNCED
} UKE_ALLOC_MAPPING;

typedef enum _UKE_ALLOC_CACHE {
    UKE_ALLOC_CACHE_UNKNOWN = 0,
    UKE_ALLOC_CACHE_CLEAN,
    UKE_ALLOC_CACHE_DIRTY
} UKE_ALLOC_CACHE;

typedef enum _UKE_ALLOC_SEGMENT {
    UKE_ALLOC_SEGMENT_SYSTEM = 0,
    UKE_ALLOC_SEGMENT_LOCAL = 1
} UKE_ALLOC_SEGMENT;

typedef struct _UKE_ALLOCATION {
    uke_u32 Magic;
    uke_u32 Id;
    uke_u32 OwnerId;
    uke_u32 Flags;
    uke_u32 RefCount;          /* caller references */
    uke_u32 FenceRefCount;     /* in-flight submissions referencing this alloc */
    uke_u64 Size;
    uke_u64 Alignment;
    UKE_ALLOC_SEGMENT Segment;
    UKE_ALLOC_STATE State;
    UKE_ALLOC_MAPPING Mapping;
    UKE_ALLOC_CACHE Cache;
    uke_u64 Va;
    uke_u64 VaSize;
    uke_u64 Pa;
    uke_u8  CacheMaintained;    /* per-VA cache maintenance done for current bind */
    uke_u8  InUse;
} UKE_ALLOCATION;

/* Backend: VA / PA / SMMU / cache maintenance. */
typedef struct _UKE_ALLOC_BACKEND {
    void *Ctx;
    uke_status (*VaAlloc)(void *Ctx, uke_u64 Size, uke_u64 Align, uke_u32 Owner,
                          uke_u64 *VaOut, uke_u64 *SizeOut);
    uke_status (*VaFree)(void *Ctx, uke_u64 Va, uke_u64 Size, uke_u32 Owner);
    uke_status (*PaAlloc)(void *Ctx, uke_u64 Size, uke_u64 *PaOut);
    uke_status (*PaFree)(void *Ctx, uke_u64 Pa, uke_u64 Size);
    uke_status (*Map)(void *Ctx, uke_u64 Va, uke_u64 Pa, uke_u64 Size, uke_u64 Attrs);
    uke_status (*Unmap)(void *Ctx, uke_u64 Va, uke_u64 Size);
    /* GPU cache maintenance (B9-5 C1: invalidate + WFI + fence in backend).
     * Required before a VA is reused for a different PA. */
    uke_status (*CacheInvalidate)(void *Ctx, uke_u64 Va, uke_u64 Size);
} UKE_ALLOC_BACKEND;

typedef struct _UKE_ALLOC_STATS {
    uke_u32 AllocCount;
    uke_u32 MappedCount;
    uke_u32 ResidentCount;
    uke_u32 FenceRefs;
    uke_u32 TotalCreated;
    uke_u32 TotalDestroyed;
} UKE_ALLOC_STATS;

/* System */
uke_status UkeAllocCoreInit(const UKE_ALLOC_BACKEND *Backend);
uke_status UkeAllocCoreGetStats(UKE_ALLOC_STATS *Stats);

/* Lifecycle */
uke_status UkeAllocCreate(uke_u32 OwnerId, uke_u64 Size, uke_u64 Alignment,
                          uke_u32 Flags, UKE_ALLOC_SEGMENT Segment,
                          UKE_ALLOCATION **OutAlloc);
uke_status UkeAllocBind(UKE_ALLOCATION *Alloc);
uke_status UkeAllocMakeResident(UKE_ALLOCATION *Alloc);
uke_status UkeAllocEvict(UKE_ALLOCATION *Alloc);
uke_status UkeAllocDestroy(UKE_ALLOCATION *Alloc);

/* References */
uke_status UkeAllocRetain(UKE_ALLOCATION *Alloc);
uke_status UkeAllocRelease(UKE_ALLOCATION *Alloc);
uke_status UkeAllocAddFenceRef(UKE_ALLOCATION *Alloc);
uke_status UkeAllocReleaseFenceRef(UKE_ALLOCATION *Alloc);

/* Query */
uke_status UkeAllocQuery(UKE_ALLOCATION *Alloc, UKE_ALLOC_STATE *State,
                         uke_u64 *Va, uke_u64 *Pa, uke_u64 *SizeOut,
                         uke_u32 *FlagsOut);

#endif /* UKE_ALLOC_CORE_H */
