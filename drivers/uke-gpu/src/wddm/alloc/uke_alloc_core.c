/* SPDX-License-Identifier: MIT */
/*
 * uke_alloc_core.c - Stage 7-C2: host-testable WDDM Allocation core.
 *
 * Transaction ordering is part of the contract (see header):
 *   Evict : Unmap -> CacheInvalidate -> PaFree        (VA retained)
 *   Destroy: [Unmap] -> [CacheInvalidate] -> VaFree -> PaFree
 * Any failure returns immediately and keeps the object diagnosable; resources
 * are NOT returned to any pool on failure.
 */
#include "uke_alloc_core.h"

static UKE_ALLOC_BACKEND g_Backend;
static UKE_ALLOCATION g_Pool[UKE_ALLOC_MAX];
static uke_u32 g_NextId = 1;
static uke_u8 g_Inited = 0;
static UKE_ALLOC_STATS g_Stats;

static void CoreLog(const char *Text)
{
#ifdef UKE_ALLOC_HOST_TEST
    printf("[UKEALLOC] %s\n", Text);
#else
    DbgPrint("UKEALLOC: %s\n", Text);
#endif
}

static uke_status ValidateBackend(const UKE_ALLOC_BACKEND *B)
{
    if (B == (const UKE_ALLOC_BACKEND *)0 ||
        B->VaAlloc == 0 || B->VaFree == 0 || B->PaAlloc == 0 || B->PaFree == 0 ||
        B->Map == 0 || B->Unmap == 0 || B->CacheInvalidate == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    return UKE_STATUS_SUCCESS;
}

static UKE_ALLOCATION *FindLive(uke_u32 Id)
{
    uke_u32 i;
    for (i = 0; i < UKE_ALLOC_MAX; i++) {
        if (g_Pool[i].InUse && g_Pool[i].Magic == UKE_ALLOC_MAGIC && g_Pool[i].Id == Id) {
            return &g_Pool[i];
        }
    }
    return (UKE_ALLOCATION *)0;
}

static uke_status ValidateAlloc(const UKE_ALLOCATION *A)
{
    if (A == (const UKE_ALLOCATION *)0 || A->Magic != UKE_ALLOC_MAGIC || !A->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    return UKE_STATUS_SUCCESS;
}

/* Map attributes follow the stage6 evidence: data 0x743, code 0x7C3. */
static uke_status FlagsToAttrs(uke_u32 Flags, uke_u64 *Attrs)
{
    if ((Flags & ~UKE_ALLOC_FLAGS_MASK) != 0 || (Flags & UKE_ALLOC_GPU_READ) == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Flags & UKE_ALLOC_GPU_EXEC) && (Flags & UKE_ALLOC_GPU_WRITE)) {
        return UKE_STATUS_NOT_SUPPORTED;   /* no RWX */
    }
    if (Flags & UKE_ALLOC_GPU_EXEC) {
        *Attrs = 0x7C3u;                   /* verified code page attrs */
    } else {
        *Attrs = 0x743u;                   /* verified data page attrs */
    }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocCoreInit(const UKE_ALLOC_BACKEND *Backend)
{
    uke_status St = ValidateBackend(Backend);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    UKE_ZERO(g_Pool, sizeof(g_Pool));
    UKE_ZERO(&g_Stats, sizeof(g_Stats));
    g_Backend = *Backend;
    g_NextId = 1;
    g_Inited = 0;
    g_Inited = 1;
    CoreLog("core init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocCreate(uke_u32 OwnerId, uke_u64 Size, uke_u64 Alignment,
                          uke_u32 Flags, UKE_ALLOC_SEGMENT Segment,
                          UKE_ALLOCATION **OutAlloc)
{
    UKE_ALLOCATION *A = (UKE_ALLOCATION *)0;
    uke_u32 i;
    uke_u64 Pa = 0;
    uke_status St;

    if (!g_Inited || OutAlloc == (UKE_ALLOCATION **)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Size == 0 || Alignment == 0 || (Alignment & (Alignment - 1u)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Segment != UKE_ALLOC_SEGMENT_SYSTEM) {
        return UKE_STATUS_NOT_SUPPORTED;   /* Lab: system memory only */
    }
    St = FlagsToAttrs(Flags, &Pa /* unused */);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    for (i = 0; i < UKE_ALLOC_MAX; i++) {
        if (!g_Pool[i].InUse) { A = &g_Pool[i]; break; }
    }
    if (A == (UKE_ALLOCATION *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    St = g_Backend.PaAlloc(g_Backend.Ctx, Size, &Pa);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_ALLOC_LOG("create: PaAlloc failed st=0x%llX", (unsigned long long)St);
        return St;
    }
    UKE_ZERO(A, sizeof(*A));
    A->Magic = UKE_ALLOC_MAGIC;
    A->Id = g_NextId++;
    A->OwnerId = OwnerId;
    A->Flags = Flags;
    A->Size = Size;
    A->Alignment = Alignment;
    A->Segment = Segment;
    A->State = UKE_ALLOC_CREATED;
    A->Mapping = UKE_ALLOC_MAP_NONE;
    A->Cache = UKE_ALLOC_CACHE_CLEAN;
    A->Pa = Pa;
    A->RefCount = 1;
    A->InUse = 1;
    g_Stats.AllocCount++;
    g_Stats.TotalCreated++;
    *OutAlloc = A;
    UKE_ALLOC_LOG("create id=%u owner=%u size=0x%llX pa=0x%llX",
                  (unsigned)A->Id, (unsigned)OwnerId, (unsigned long long)Size,
                  (unsigned long long)Pa);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocBind(UKE_ALLOCATION *Alloc)
{
    uke_status St;
    uke_u64 Attrs = 0;
    uke_u64 Va = 0, VaSize = 0;

    St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Alloc->State != UKE_ALLOC_CREATED) {
        return UKE_STATUS_INVALID_STATE;
    }
    St = FlagsToAttrs(Alloc->Flags, &Attrs);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = g_Backend.VaAlloc(g_Backend.Ctx, Alloc->Size, Alloc->Alignment,
                           Alloc->OwnerId, &Va, &VaSize);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = g_Backend.Map(g_Backend.Ctx, Va, Alloc->Pa, Alloc->Size, Attrs);
    if (St != UKE_STATUS_SUCCESS) {
        /* Rollback: mapping failed -> VA must not leak. */
        (void)g_Backend.VaFree(g_Backend.Ctx, Va, VaSize, Alloc->OwnerId);
        UKE_ALLOC_LOG("bind: map failed st=0x%llX; VA rolled back", (unsigned long long)St);
        return St;
    }
    Alloc->Va = Va;
    Alloc->VaSize = VaSize;
    Alloc->Mapping = UKE_ALLOC_MAP_TLB_SYNCED;
    Alloc->State = UKE_ALLOC_MAPPED;
    Alloc->CacheMaintained = 0;
    g_Stats.MappedCount++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocMakeResident(UKE_ALLOCATION *Alloc)
{
    uke_status St;
    uke_u64 Attrs = 0;
    uke_u64 Pa = 0;

    St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Alloc->State == UKE_ALLOC_MAPPED) {
        Alloc->State = UKE_ALLOC_RESIDENT;
        g_Stats.ResidentCount++;
        return UKE_STATUS_SUCCESS;
    }
    if (Alloc->State == UKE_ALLOC_RESIDENT) {
        return UKE_STATUS_SUCCESS;   /* idempotent grant */
    }
    if (Alloc->State != UKE_ALLOC_EVICTED) {
        return UKE_STATUS_INVALID_STATE;
    }
    if (Alloc->Va == 0) {
        return UKE_STATUS_INVALID_STATE;   /* no retained VA to remap */
    }
    St = FlagsToAttrs(Alloc->Flags, &Attrs);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    St = g_Backend.PaAlloc(g_Backend.Ctx, Alloc->Size, &Pa);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = g_Backend.Map(g_Backend.Ctx, Alloc->Va, Pa, Alloc->Size, Attrs);
    if (St != UKE_STATUS_SUCCESS) {
        (void)g_Backend.PaFree(g_Backend.Ctx, Pa, Alloc->Size);
        return St;
    }
    Alloc->Pa = Pa;
    Alloc->Mapping = UKE_ALLOC_MAP_TLB_SYNCED;
    Alloc->State = UKE_ALLOC_RESIDENT;
    Alloc->Cache = UKE_ALLOC_CACHE_UNKNOWN;
    Alloc->CacheMaintained = 0;
    g_Stats.MappedCount++;
    g_Stats.ResidentCount++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocEvict(UKE_ALLOCATION *Alloc)
{
    uke_status St;

    St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Alloc->State != UKE_ALLOC_MAPPED && Alloc->State != UKE_ALLOC_RESIDENT) {
        return UKE_STATUS_INVALID_STATE;
    }
    if (Alloc->Mapping == UKE_ALLOC_MAP_NONE) {
        return UKE_STATUS_INVALID_STATE;
    }
    St = g_Backend.Unmap(g_Backend.Ctx, Alloc->Va, Alloc->VaSize);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_ALLOC_LOG("evict: unmap failed st=0x%llX (resources retained)", (unsigned long long)St);
        return St;
    }
    Alloc->Mapping = UKE_ALLOC_MAP_NONE;
    g_Stats.MappedCount--;
    g_Stats.ResidentCount = (Alloc->State == UKE_ALLOC_RESIDENT) ? g_Stats.ResidentCount - 1
                                                                : g_Stats.ResidentCount;
    /* VA may be reused for a different PA -> cache maintenance is mandatory. */
    St = g_Backend.CacheInvalidate(g_Backend.Ctx, Alloc->Va, Alloc->VaSize);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_ALLOC_LOG("evict: cache invalidate failed st=0x%llX (STOP; VA/PA retained)",
                      (unsigned long long)St);
        Alloc->State = UKE_ALLOC_EVICTED;
        Alloc->Cache = UKE_ALLOC_CACHE_UNKNOWN;
        return St;
    }
    Alloc->CacheMaintained = 1;
    Alloc->Cache = UKE_ALLOC_CACHE_CLEAN;
    St = g_Backend.PaFree(g_Backend.Ctx, Alloc->Pa, Alloc->Size);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_ALLOC_LOG("evict: PaFree failed st=0x%llX", (unsigned long long)St);
        return St;
    }
    Alloc->Pa = 0;
    Alloc->State = UKE_ALLOC_EVICTED;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocDestroy(UKE_ALLOCATION *Alloc)
{
    uke_status St;

    St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Alloc->FenceRefCount != 0 || Alloc->RefCount > 1) {
        return UKE_STATUS_INVALID_STATE;
    }
    if (Alloc->Mapping != UKE_ALLOC_MAP_NONE) {
        St = g_Backend.Unmap(g_Backend.Ctx, Alloc->Va, Alloc->VaSize);
        if (St != UKE_STATUS_SUCCESS) {
            UKE_ALLOC_LOG("destroy: unmap failed st=0x%llX (STOP)", (unsigned long long)St);
            return St;
        }
        Alloc->Mapping = UKE_ALLOC_MAP_NONE;
        g_Stats.MappedCount--;
        g_Stats.ResidentCount = (Alloc->State == UKE_ALLOC_RESIDENT && g_Stats.ResidentCount > 0)
                                ? g_Stats.ResidentCount - 1 : g_Stats.ResidentCount;
    }
    if (Alloc->Va != 0) {
        if (!Alloc->CacheMaintained) {
            St = g_Backend.CacheInvalidate(g_Backend.Ctx, Alloc->Va, Alloc->VaSize);
            if (St != UKE_STATUS_SUCCESS) {
                UKE_ALLOC_LOG("destroy: cache invalidate failed st=0x%llX (STOP; VA/PA retained)",
                              (unsigned long long)St);
                return St;
            }
        }
        St = g_Backend.VaFree(g_Backend.Ctx, Alloc->Va, Alloc->VaSize, Alloc->OwnerId);
        if (St != UKE_STATUS_SUCCESS) {
            UKE_ALLOC_LOG("destroy: VaFree failed st=0x%llX (record retained)",
                          (unsigned long long)St);
            return St;
        }
        Alloc->Va = 0;
        Alloc->VaSize = 0;
    }
    if (Alloc->Pa != 0) {
        St = g_Backend.PaFree(g_Backend.Ctx, Alloc->Pa, Alloc->Size);
        if (St != UKE_STATUS_SUCCESS) {
            UKE_ALLOC_LOG("destroy: PaFree failed st=0x%llX (record retained)",
                          (unsigned long long)St);
            return St;
        }
        Alloc->Pa = 0;
    }
    UKE_ZERO(Alloc, sizeof(*Alloc));
    g_Stats.AllocCount--;
    g_Stats.TotalDestroyed++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocRetain(UKE_ALLOCATION *Alloc)
{
    uke_status St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Alloc->RefCount == 0xFFFFFFFFu) { return UKE_STATUS_INVALID_STATE; }
    Alloc->RefCount++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocRelease(UKE_ALLOCATION *Alloc)
{
    uke_status St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Alloc->RefCount == 0) { return UKE_STATUS_INVALID_STATE; }
    Alloc->RefCount--;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocAddFenceRef(UKE_ALLOCATION *Alloc)
{
    uke_status St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    Alloc->FenceRefCount++;
    g_Stats.FenceRefs++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocReleaseFenceRef(UKE_ALLOCATION *Alloc)
{
    uke_status St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Alloc->FenceRefCount == 0) { return UKE_STATUS_INVALID_STATE; }
    Alloc->FenceRefCount--;
    g_Stats.FenceRefs--;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocQuery(UKE_ALLOCATION *Alloc, UKE_ALLOC_STATE *State,
                         uke_u64 *Va, uke_u64 *Pa, uke_u64 *SizeOut,
                         uke_u32 *FlagsOut)
{
    uke_status St = ValidateAlloc(Alloc);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (State != (UKE_ALLOC_STATE *)0) { *State = Alloc->State; }
    if (Va != (uke_u64 *)0) { *Va = Alloc->Va; }
    if (Pa != (uke_u64 *)0) { *Pa = Alloc->Pa; }
    if (SizeOut != (uke_u64 *)0) { *SizeOut = Alloc->Size; }
    if (FlagsOut != (uke_u32 *)0) { *FlagsOut = Alloc->Flags; }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeAllocCoreGetStats(UKE_ALLOC_STATS *Stats)
{
    if (!g_Inited || Stats == (UKE_ALLOC_STATS *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *Stats = g_Stats;
    return UKE_STATUS_SUCCESS;
}
