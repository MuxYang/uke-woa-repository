/* SPDX-License-Identifier: MIT */
/*
 * uke_va.h - Stage 7-B: GPU VA allocator + mapping registry (design 7b-va-design).
 *
 * Responsibilities:
 *   - enforce the reserved kernel region R0 (never allocatable);
 *   - allocate/free VA ranges in R1/R2 with alignment + conflict checks;
 *   - register mappings and reject overlap / unmapped free;
 *   - delegate actual page-table writes to a pluggable backend callback
 *     (production: SMMU L3b writer + TLB invalidate; tests: in-memory simulator).
 *
 * NOTE: This module does not modify Stage 6 frozen code; the production backend
 * adapter lives in uke_va_smmu_backend.c and is enabled later in 7-B-Impl.
 */
#ifndef UKE_VA_H
#define UKE_VA_H

#include "uke_va_platform.h"

/* ------------------------------------------------------------------ */
/* Address regions (7b-va-design/gpu-va-layout.md)                    */
/* ------------------------------------------------------------------ */

#define UKE_VA_R0_BASE       ((uke_u64)0x00000000)
#define UKE_VA_R0_SIZE       ((uke_u64)0x00400000)   /* 4 MiB kernel reserved */
#define UKE_VA_R0_END        (UKE_VA_R0_BASE + UKE_VA_R0_SIZE)

#define UKE_VA_R1_BASE       ((uke_u64)0x00400000)   /* bring-up dynamic pool */
#define UKE_VA_R1_SIZE       ((uke_u64)0x00C00000)   /* 12 MiB */
#define UKE_VA_R1_END        (UKE_VA_R1_BASE + UKE_VA_R1_SIZE)

#define UKE_VA_R2_BASE       ((uke_u64)0x01000000)   /* dynamic GPU VA pool */
#define UKE_VA_R2_SIZE       ((uke_u64)0x0F000000)   /* 240 MiB */
#define UKE_VA_R2_END        (UKE_VA_R2_BASE + UKE_VA_R2_SIZE)

#define UKE_VA_R3_BASE       ((uke_u64)0x10000000)   /* per-process windows */
#define UKE_VA_R3_END        ((uke_u64)0x40000000)

/* Fixed kernel sub-ranges inside R0 (whitelisted for mapping). */
#define UKE_VA_SQE_BASE      ((uke_u64)0x00100000)
#define UKE_VA_SQE_PAGES     19u
#define UKE_VA_RING_BASE     ((uke_u64)0x00200000)
#define UKE_VA_RING_PAGES    8u
#define UKE_VA_MEMP_BASE     ((uke_u64)0x00300000)
#define UKE_VA_PWRUP_BASE    ((uke_u64)0x00301000)
#define UKE_VA_SCRATCH_BASE  ((uke_u64)0x00302000)
#define UKE_VA_DUMMY_BASE    ((uke_u64)0x00303000)   /* dummy page (T5) */
#define UKE_VA_DUMMY_PAGES   1u
#define UKE_VA_TEST_BASE     ((uke_u64)0x00310000)   /* S6-J bring-up test pages */
#define UKE_VA_TEST_END      ((uke_u64)0x00330000)

#define UKE_VA_PAGE_SIZE     ((uke_u64)4096)

/* ------------------------------------------------------------------ */
/* Owners (audit)                                                     */
/* ------------------------------------------------------------------ */

#define UKE_OWNER_NONE          0u
#define UKE_OWNER_KERNEL_RES    1u   /* R0 reservation */
#define UKE_OWNER_ENGINE_SQE    2u
#define UKE_OWNER_ENGINE_RING   3u
#define UKE_OWNER_ENGINE_FIXED  4u   /* MEMP/PWRUP/SCRATCH */
#define UKE_OWNER_DUMMY_PAGE    5u
#define UKE_OWNER_TEST_PAGE     6u   /* S6-J test pages */
#define UKE_OWNER_VA_ALLOC      7u   /* generic allocation (caller supplies id) */

/* Allocation flags */
#define UKE_VA_FLAG_TEST    0x0002u
#define UKE_VA_FLAG_KERNEL  0x0001u

/* PTE attribute bits (logical; backend maps to hardware attrs) */
#define UKE_PTE_READ        0x0001u
#define UKE_PTE_WRITE       0x0002u
#define UKE_PTE_EXEC        0x0004u
#define UKE_PTE_RO          (UKE_PTE_READ)               /* explicit read-only */
#define UKE_PTE_COHERENT    0x0010u
#define UKE_PTE_DUMMY_ATTRS (UKE_PTE_READ | UKE_PTE_EXEC | UKE_PTE_RO | UKE_PTE_COHERENT)

/* ------------------------------------------------------------------ */
/* Mapping backend                                                    */
/* ------------------------------------------------------------------ */

typedef struct _UKE_VA_BACKEND {
    /* Write PTEs for [Va, Va+Pages*4K) mapping to Pa. Must not overlap-check
       (the VA module does it); must fail atomically. */
    uke_status (*MapRange)(uke_u64 Va, uke_u64 Pa, uke_u32 Pages,
                           uke_u32 PteFlags, void *Ctx);
    uke_status (*UnmapRange)(uke_u64 Va, uke_u32 Pages, void *Ctx);
    uke_status (*FlushTlb)(void *Ctx);
    /* Optional CPU-side read-only protection for dummy page. */
    uke_status (*ProtectCpuReadOnly)(uke_u64 Va, uke_u32 Pages, void *Ctx);
    void *Ctx;
} UKE_VA_BACKEND;

/* ------------------------------------------------------------------ */
/* Public structures                                                  */
/* ------------------------------------------------------------------ */

typedef struct _UKE_VA_ALLOC {
    uke_u64 Va;
    uke_u64 Size;
    uke_u32 Flags;
    uke_u32 Owner;
} UKE_VA_ALLOC;

typedef struct _UKE_VA_STATS {
    uke_u32 RangeCount;     /* InUse ranges (excluding R0 reservation) */
    uke_u32 MapCount;       /* active mappings */
    uke_u64 AllocBytes;
    uke_u64 MapBytes;
    uke_u32 MapCalls;
    uke_u32 UnmapCalls;
    uke_u32 FlushCalls;
} UKE_VA_STATS;

/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

uke_status UkeVaInit(const UKE_VA_BACKEND *Backend);
uke_status UkeVaAlloc(uke_u64 Size, uke_u64 Alignment, uke_u32 Flags,
                      uke_u32 Owner, UKE_VA_ALLOC *Out);
uke_status UkeVaFree(const UKE_VA_ALLOC *Alloc);
uke_status UkeVaReserve(uke_u64 Va, uke_u64 Size, uke_u32 Owner);
uke_status UkeVaMap(uke_u64 Va, uke_u64 Pa, uke_u32 Pages, uke_u32 PteFlags,
                    uke_u32 Owner);
uke_status UkeVaUnmap(uke_u64 Va, uke_u32 Pages, uke_u32 Owner);
uke_status UkeVaMapQuery(uke_u64 Va, uke_u64 *Pa, uke_u32 *Pages, uke_u32 *Owner);
uke_status UkeVaRangeQuery(uke_u64 Va, UKE_VA_ALLOC *Out);
uke_status UkeVaInitDummy(uke_u64 Pa);   /* reserve-free dummy page (R0 whitelist) */
uke_status UkeVaGetStats(UKE_VA_STATS *Out);
void      UkeVaDump(void);

#endif /* UKE_VA_H */
