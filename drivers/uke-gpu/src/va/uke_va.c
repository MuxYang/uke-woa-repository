/* SPDX-License-Identifier: MIT */
/*
 * uke_va.c - Stage 7-B: GPU VA allocator + mapping registry implementation.
 *
 * Design reference: stage7/7b-va-design/ (R0 reserved region, allocator,
 * mapping conflict checks, dummy page protection, per-context state is a
 * separate module in 7-B-Impl).
 *
 * This file is platform-portable: it is compiled for the ARM64 kernel and for
 * the host unit-test harness (UKE_VA_HOST_TEST) unmodified.
 */
#include "uke_va.h"

#define UKE_VA_MAX_RANGES 64
#define UKE_VA_MAX_MAPS   256

#define UKE_VA_PTE_FLAG_MASK (UKE_PTE_READ | UKE_PTE_WRITE | UKE_PTE_EXEC | UKE_PTE_COHERENT)

typedef struct _UKE_VA_RANGE {
    uke_u64 Va;
    uke_u64 Size;
    uke_u32 Flags;
    uke_u32 Owner;
    uke_u8  InUse;
} UKE_VA_RANGE;

typedef struct _UKE_VA_MAP_ENTRY {
    uke_u64 Va;
    uke_u64 Pa;
    uke_u32 Pages;
    uke_u32 Owner;
    uke_u32 PteFlags;
    uke_u8  InUse;
} UKE_VA_MAP_ENTRY;

typedef struct _UKE_VA_WHITELIST {
    uke_u64 Base;
    uke_u32 Pages;
    uke_u32 Owner;
} UKE_VA_WHITELIST;

static UKE_VA_RANGE g_Ranges[UKE_VA_MAX_RANGES];
static UKE_VA_MAP_ENTRY g_Maps[UKE_VA_MAX_MAPS];
static UKE_VA_BACKEND g_Backend;
static UKE_VA_LOCK g_Lock;
static uke_u32 g_MapCalls;
static uke_u32 g_UnmapCalls;
static uke_u32 g_FlushCalls;

/* Fixed kernel sub-ranges (R0) that are allowed to be mapped. */
static const UKE_VA_WHITELIST g_Whitelist[] = {
    { UKE_VA_SQE_BASE,     UKE_VA_SQE_PAGES,  UKE_OWNER_ENGINE_SQE   },
    { UKE_VA_RING_BASE,    UKE_VA_RING_PAGES, UKE_OWNER_ENGINE_RING  },
    { UKE_VA_MEMP_BASE,    1u,                UKE_OWNER_ENGINE_FIXED },
    { UKE_VA_PWRUP_BASE,   1u,                UKE_OWNER_ENGINE_FIXED },
    { UKE_VA_SCRATCH_BASE, 1u,                UKE_OWNER_ENGINE_FIXED },
    { UKE_VA_DUMMY_BASE,   UKE_VA_DUMMY_PAGES, UKE_OWNER_DUMMY_PAGE  },
    { UKE_VA_TEST_BASE,    (UKE_VA_TEST_END - UKE_VA_TEST_BASE) / UKE_VA_PAGE_SIZE,
                                             UKE_OWNER_TEST_PAGE    },
};

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static uke_u64 UkeVaPageRoundUp(uke_u64 V)
{
    return (V + UKE_VA_PAGE_SIZE - 1u) & ~(UKE_VA_PAGE_SIZE - 1u);
}

static uke_u8 UkeVaOverlap(uke_u64 A, uke_u64 ASize, uke_u64 B, uke_u64 BSize)
{
    return (A < (B + BSize)) && (B < (A + ASize)) ? 1u : 0u;
}

static void UkeVaFillZero(void *Ptr, uke_u32 Size)
{
    uke_u8 *p = (uke_u8 *)Ptr;
    uke_u32 i;
    for (i = 0; i < Size; i++) {
        p[i] = 0;
    }
}

static UKE_VA_RANGE *UkeVaFindRange(uke_u64 Va, uke_u64 Size, uke_u32 Owner)
{
    uke_u32 i;
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (g_Ranges[i].InUse && g_Ranges[i].Va == Va &&
            g_Ranges[i].Size == Size && g_Ranges[i].Owner == Owner) {
            return &g_Ranges[i];
        }
    }
    return (UKE_VA_RANGE *)0;
}

static UKE_VA_MAP_ENTRY *UkeVaFindMapExact(uke_u64 Va, uke_u32 Pages, uke_u32 Owner)
{
    uke_u32 i;
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse && g_Maps[i].Va == Va &&
            g_Maps[i].Pages == Pages && g_Maps[i].Owner == Owner) {
            return &g_Maps[i];
        }
    }
    return (UKE_VA_MAP_ENTRY *)0;
}

static uke_u8 UkeVaRangeCoveredByAlloc(uke_u64 Va, uke_u32 Pages, uke_u32 Owner)
{
    uke_u64 Size = (uke_u64)Pages * UKE_VA_PAGE_SIZE;
    uke_u32 i;
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (!g_Ranges[i].InUse) {
            continue;
        }
        if (g_Ranges[i].Owner == Owner &&
            g_Ranges[i].Va <= Va &&
            (Va + Size) <= (g_Ranges[i].Va + g_Ranges[i].Size)) {
            return 1u;
        }
    }
    return 0u;
}

static const UKE_VA_WHITELIST *UkeVaWhitelistFind(uke_u64 Va, uke_u32 Pages, uke_u32 Owner)
{
    uke_u64 Size = (uke_u64)Pages * UKE_VA_PAGE_SIZE;
    uke_u32 i;
    for (i = 0; i < sizeof(g_Whitelist) / sizeof(g_Whitelist[0]); i++) {
        if (g_Whitelist[i].Owner == Owner &&
            g_Whitelist[i].Base <= Va &&
            (Va + Size) <= (g_Whitelist[i].Base +
                            (uke_u64)g_Whitelist[i].Pages * UKE_VA_PAGE_SIZE)) {
            return &g_Whitelist[i];
        }
    }
    return (const UKE_VA_WHITELIST *)0;
}

/* ------------------------------------------------------------------ */
/* init / query                                                       */
/* ------------------------------------------------------------------ */

uke_status UkeVaInit(const UKE_VA_BACKEND *Backend)
{
    if (Backend == (const UKE_VA_BACKEND *)0 ||
        Backend->MapRange == (void *)0 || Backend->UnmapRange == (void *)0 ||
        Backend->FlushTlb == (void *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UkeVaFillZero(g_Ranges, sizeof(g_Ranges));
    UkeVaFillZero(g_Maps, sizeof(g_Maps));
    UkeVaFillZero(&g_Backend, sizeof(g_Backend));
    g_Backend = *Backend;
    g_MapCalls = 0;
    g_UnmapCalls = 0;
    g_FlushCalls = 0;
    g_Lock = 0;
    UKE_VA_LOCK_INIT(&g_Lock);

    /* Register R0 reservation: allocator naturally rejects any overlap. */
    g_Ranges[0].Va = UKE_VA_R0_BASE;
    g_Ranges[0].Size = UKE_VA_R0_SIZE;
    g_Ranges[0].Flags = UKE_VA_FLAG_KERNEL;
    g_Ranges[0].Owner = UKE_OWNER_KERNEL_RES;
    g_Ranges[0].InUse = 1;

    UKE_VA_LOG("UkeVaInit: R0=[0x%llx,0x%llx) reserved, R1 base=0x%llx R2 base=0x%llx",
               (unsigned long long)UKE_VA_R0_BASE,
               (unsigned long long)UKE_VA_R0_END,
               (unsigned long long)UKE_VA_R1_BASE,
               (unsigned long long)UKE_VA_R2_BASE);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeVaGetStats(UKE_VA_STATS *Out)
{
    uke_u32 i;
    if (Out == (UKE_VA_STATS *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UkeVaFillZero(Out, sizeof(*Out));
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (g_Ranges[i].InUse && g_Ranges[i].Owner != UKE_OWNER_KERNEL_RES) {
            Out->RangeCount++;
            Out->AllocBytes += g_Ranges[i].Size;
        }
    }
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse) {
            Out->MapCount++;
            Out->MapBytes += (uke_u64)g_Maps[i].Pages * UKE_VA_PAGE_SIZE;
        }
    }
    Out->MapCalls = g_MapCalls;
    Out->UnmapCalls = g_UnmapCalls;
    Out->FlushCalls = g_FlushCalls;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeVaRangeQuery(uke_u64 Va, UKE_VA_ALLOC *Out)
{
    uke_u32 i;
    if (Out == (UKE_VA_ALLOC *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (g_Ranges[i].InUse && g_Ranges[i].Va <= Va &&
            Va < (g_Ranges[i].Va + g_Ranges[i].Size)) {
            Out->Va = g_Ranges[i].Va;
            Out->Size = g_Ranges[i].Size;
            Out->Flags = g_Ranges[i].Flags;
            Out->Owner = g_Ranges[i].Owner;
            return UKE_STATUS_SUCCESS;
        }
    }
    return UKE_STATUS_NOT_MAPPED;
}

uke_status UkeVaMapQuery(uke_u64 Va, uke_u64 *Pa, uke_u32 *Pages, uke_u32 *Owner)
{
    uke_u32 i;
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse && g_Maps[i].Va <= Va &&
            Va < (g_Maps[i].Va + (uke_u64)g_Maps[i].Pages * UKE_VA_PAGE_SIZE)) {
            if (Pa != (uke_u64 *)0) {
                *Pa = g_Maps[i].Pa + (Va - g_Maps[i].Va);
            }
            if (Pages != (uke_u32 *)0) {
                *Pages = g_Maps[i].Pages;
            }
            if (Owner != (uke_u32 *)0) {
                *Owner = g_Maps[i].Owner;
            }
            return UKE_STATUS_SUCCESS;
        }
    }
    return UKE_STATUS_NOT_MAPPED;
}

/* ------------------------------------------------------------------ */
/* allocator                                                          */
/* ------------------------------------------------------------------ */

uke_status UkeVaAlloc(uke_u64 Size, uke_u64 Alignment, uke_u32 Flags,
                      uke_u32 Owner, UKE_VA_ALLOC *Out)
{
    uke_u64 Base, End, Va, SizeAligned, Align;
    uke_u32 i;

    if (Out == (UKE_VA_ALLOC *)0 || Size == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Flags & UKE_VA_FLAG_KERNEL) {
        return UKE_STATUS_INVALID_PARAMETER;   /* kernel VA must use UkeVaReserve */
    }
    if (Owner == UKE_OWNER_NONE || Owner == UKE_OWNER_KERNEL_RES) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Flags & UKE_VA_FLAG_TEST) {
        Base = UKE_VA_R1_BASE;
        End = UKE_VA_R1_END;
    } else {
        Base = UKE_VA_R2_BASE;
        End = UKE_VA_R2_END;
    }
    SizeAligned = UkeVaPageRoundUp(Size);
    Align = Alignment < UKE_VA_PAGE_SIZE ? UKE_VA_PAGE_SIZE : Alignment;
    if ((Align & (Align - 1)) != 0) {        /* power of two required */
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Va = (Base + (Align - 1)) & ~(Align - 1);
    for (; Va + SizeAligned <= End; Va += Align) {
        uke_u8 Conflict = 0;
        for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
            if (g_Ranges[i].InUse &&
                UkeVaOverlap(Va, SizeAligned, g_Ranges[i].Va, g_Ranges[i].Size)) {
                Conflict = 1;
                Va = ((g_Ranges[i].Va + g_Ranges[i].Size) + (Align - 1)) & ~(Align - 1);
                Va -= Align;    /* loop increment will re-add */
                break;
            }
        }
        if (Conflict) {
            continue;
        }
        for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
            if (!g_Ranges[i].InUse) {
                g_Ranges[i].Va = Va;
                g_Ranges[i].Size = SizeAligned;
                g_Ranges[i].Flags = Flags;
                g_Ranges[i].Owner = Owner;
                g_Ranges[i].InUse = 1;
                Out->Va = Va;
                Out->Size = SizeAligned;
                Out->Flags = Flags;
                Out->Owner = Owner;
                return UKE_STATUS_SUCCESS;
            }
        }
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    return UKE_STATUS_INSUFFICIENT_RESOURCES;
}

uke_status UkeVaFree(const UKE_VA_ALLOC *Alloc)
{
    UKE_VA_RANGE *Range;
    uke_u32 i;

    if (Alloc == (const UKE_VA_ALLOC *)0 || Alloc->Va == 0 || Alloc->Size == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Alloc->Va & (UKE_VA_PAGE_SIZE - 1)) != 0 ||
        (Alloc->Size & (UKE_VA_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Range = UkeVaFindRange(Alloc->Va, Alloc->Size, Alloc->Owner);
    if (Range == (UKE_VA_RANGE *)0) {
        return UKE_STATUS_INVALID_PARAMETER;   /* unknown / double free */
    }
    if (Range->Owner == UKE_OWNER_KERNEL_RES) {
        return UKE_STATUS_INVALID_PARAMETER;   /* R0 cannot be freed */
    }
    /* Refuse to free VA that still has active mappings. */
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse &&
            UkeVaOverlap(Range->Va, Range->Size,
                         g_Maps[i].Va, (uke_u64)g_Maps[i].Pages * UKE_VA_PAGE_SIZE)) {
            return UKE_STATUS_CONFLICTING_ADDRESSES;
        }
    }
    Range->InUse = 0;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeVaReserve(uke_u64 Va, uke_u64 Size, uke_u32 Owner)
{
    uke_u64 SizeAligned;
    uke_u32 i;

    if (Size == 0 || (Va & (UKE_VA_PAGE_SIZE - 1)) != 0 || Owner == UKE_OWNER_NONE) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    SizeAligned = UkeVaPageRoundUp(Size);
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (g_Ranges[i].InUse &&
            UkeVaOverlap(Va, SizeAligned, g_Ranges[i].Va, g_Ranges[i].Size)) {
            return UKE_STATUS_CONFLICTING_ADDRESSES;
        }
    }
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (!g_Ranges[i].InUse) {
            g_Ranges[i].Va = Va;
            g_Ranges[i].Size = SizeAligned;
            g_Ranges[i].Flags = UKE_VA_FLAG_KERNEL;
            g_Ranges[i].Owner = Owner;
            g_Ranges[i].InUse = 1;
            return UKE_STATUS_SUCCESS;
        }
    }
    return UKE_STATUS_INSUFFICIENT_RESOURCES;
}

/* ------------------------------------------------------------------ */
/* mapping                                                            */
/* ------------------------------------------------------------------ */

uke_status UkeVaMap(uke_u64 Va, uke_u64 Pa, uke_u32 Pages, uke_u32 PteFlags,
                    uke_u32 Owner)
{
    const UKE_VA_WHITELIST *Wl;
    UKE_VA_MAP_ENTRY *Entry = (UKE_VA_MAP_ENTRY *)0;
    uke_u64 Size;
    uke_status St;
    uke_u32 i;

    if (Pages == 0 || (Va & (UKE_VA_PAGE_SIZE - 1)) != 0 ||
        (Pa & (UKE_VA_PAGE_SIZE - 1)) != 0 || Owner == UKE_OWNER_NONE) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((PteFlags & UKE_VA_PTE_FLAG_MASK) == 0 ||
        (PteFlags & ~UKE_VA_PTE_FLAG_MASK) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Size = (uke_u64)Pages * UKE_VA_PAGE_SIZE;

    /* Region / ownership check: R0 whitelist or a matching VA allocation. */
    Wl = UkeVaWhitelistFind(Va, Pages, Owner);
    if (Wl == (const UKE_VA_WHITELIST *)0) {
        if (!UkeVaRangeCoveredByAlloc(Va, Pages, Owner)) {
            return UKE_STATUS_CONFLICTING_ADDRESSES;
        }
    }

    /* Mapping overlap check (no silent overwrite). */
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse &&
            UkeVaOverlap(Va, Size, g_Maps[i].Va,
                         (uke_u64)g_Maps[i].Pages * UKE_VA_PAGE_SIZE)) {
            return UKE_STATUS_CONFLICTING_ADDRESSES;
        }
    }
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (!g_Maps[i].InUse) {
            Entry = &g_Maps[i];
            break;
        }
    }
    if (i == UKE_VA_MAX_MAPS) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }

    St = g_Backend.MapRange(Va, Pa, Pages, PteFlags, g_Backend.Ctx);
    g_MapCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = g_Backend.FlushTlb(g_Backend.Ctx);
    g_FlushCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        (void)g_Backend.UnmapRange(Va, Pages, g_Backend.Ctx);
        return St;
    }
    UkeVaFillZero(Entry, sizeof(*Entry));
    Entry->Va = Va;
    Entry->Pa = Pa;
    Entry->Pages = Pages;
    Entry->Owner = Owner;
    Entry->PteFlags = PteFlags;
    Entry->InUse = 1;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeVaUnmap(uke_u64 Va, uke_u32 Pages, uke_u32 Owner)
{
    UKE_VA_MAP_ENTRY *Entry;
    uke_status St;

    if (Pages == 0 || (Va & (UKE_VA_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Entry = UkeVaFindMapExact(Va, Pages, Owner);
    if (Entry == (UKE_VA_MAP_ENTRY *)0) {
        return UKE_STATUS_NOT_MAPPED;
    }
    St = g_Backend.UnmapRange(Va, Pages, g_Backend.Ctx);
    g_UnmapCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = g_Backend.FlushTlb(g_Backend.Ctx);
    g_FlushCalls++;
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    UkeVaFillZero(Entry, sizeof(*Entry));
    return UKE_STATUS_SUCCESS;
}

/* Dummy page: fixed R0 whitelist entry, read-only + exec, optional CPU RO. */
uke_status UkeVaInitDummy(uke_u64 Pa)
{
    uke_status St;

    St = UkeVaMap(UKE_VA_DUMMY_BASE, Pa, UKE_VA_DUMMY_PAGES,
                  UKE_PTE_DUMMY_ATTRS, UKE_OWNER_DUMMY_PAGE);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (g_Backend.ProtectCpuReadOnly != (void *)0) {
        St = g_Backend.ProtectCpuReadOnly(UKE_VA_DUMMY_BASE, UKE_VA_DUMMY_PAGES,
                                          g_Backend.Ctx);
        if (St != UKE_STATUS_SUCCESS) {
            (void)UkeVaUnmap(UKE_VA_DUMMY_BASE, UKE_VA_DUMMY_PAGES,
                             UKE_OWNER_DUMMY_PAGE);
            return St;
        }
    }
    return UKE_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/* audit                                                              */
/* ------------------------------------------------------------------ */

void UkeVaDump(void)
{
    uke_u32 i;
    UKE_VA_LOGS("--- VA ranges ---");
    for (i = 0; i < UKE_VA_MAX_RANGES; i++) {
        if (g_Ranges[i].InUse) {
            UKE_VA_LOG("range va=0x%llx size=0x%llx flags=0x%x owner=%u",
                       (unsigned long long)g_Ranges[i].Va,
                       (unsigned long long)g_Ranges[i].Size,
                       g_Ranges[i].Flags, g_Ranges[i].Owner);
        }
    }
    UKE_VA_LOGS("--- VA maps ---");
    for (i = 0; i < UKE_VA_MAX_MAPS; i++) {
        if (g_Maps[i].InUse) {
            UKE_VA_LOG("map va=0x%llx pa=0x%llx pages=%u owner=%u attrs=0x%x",
                       (unsigned long long)g_Maps[i].Va,
                       (unsigned long long)g_Maps[i].Pa,
                       g_Maps[i].Pages, g_Maps[i].Owner, g_Maps[i].PteFlags);
        }
    }
}
