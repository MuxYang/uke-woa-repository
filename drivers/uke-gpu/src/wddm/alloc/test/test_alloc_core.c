/* SPDX-License-Identifier: MIT */
/*
 * test_alloc_core.c - Stage 7-C2: host unit tests for the Allocation core.
 *
 * Fake backend covers VA/PA/SMMU/cache-maintenance with failure injection and
 * an operation log used to assert transaction ordering.
 */
#include "../uke_alloc_core.h"

#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

#define MAX_EVENTS 64

typedef struct _FAKE {
    uke_u64 NextVa;
    uke_u64 NextPa;
    uke_u64 LastVa;
    uke_u64 LastVaSize;
    uke_u64 LastPa;
    uke_u64 LastAttrs;
    uke_u64 LastAlign;
    uke_u32 LastOwner;
    int MapFail, UnmapFail, CacheFail, VaFail, VaFreeFail, PaFail, PaFreeFail;
    int MapCount, UnmapCount, CacheCount, VaAllocCount, VaFreeCount, PaAllocCount, PaFreeCount;
    char Events[MAX_EVENTS][24];
    int EventCount;
} FAKE;

static void Ev(FAKE *F, const char *Name)
{
    if (F->EventCount < MAX_EVENTS) {
        snprintf(F->Events[F->EventCount], sizeof(F->Events[0]), "%s", Name);
        F->EventCount++;
    }
}

static const char *EvAt(FAKE *F, int Index)
{
    return (Index >= 0 && Index < F->EventCount) ? F->Events[Index] : "";
}

static void FakeInit(FAKE *F)
{
    memset(F, 0, sizeof(*F));
    F->NextVa = 0x00400000ull;
    F->NextPa = 0x00100000ull;
}

static uke_status FVaAlloc(void *Ctx, uke_u64 Size, uke_u64 Align, uke_u32 Owner,
                           uke_u64 *VaOut, uke_u64 *SizeOut)
{
    FAKE *F = (FAKE *)Ctx;
    if (F->VaFail) { return -100; }
    F->LastVa = F->NextVa;
    F->LastVaSize = Size;
    F->LastAlign = Align;
    F->LastOwner = Owner;
    F->VaAllocCount++;
    F->NextVa += Size;
    Ev(F, "va_alloc");
    *VaOut = F->LastVa;
    *SizeOut = Size;
    return UKE_STATUS_SUCCESS;
}

static uke_status FVaFree(void *Ctx, uke_u64 Va, uke_u64 Size, uke_u32 Owner)
{
    FAKE *F = (FAKE *)Ctx;
    (void)Va; (void)Size; (void)Owner;
    if (F->VaFreeFail) { return -101; }
    F->VaFreeCount++;
    Ev(F, "va_free");
    return UKE_STATUS_SUCCESS;
}

static uke_status FPaAlloc(void *Ctx, uke_u64 Size, uke_u64 *PaOut)
{
    FAKE *F = (FAKE *)Ctx;
    if (F->PaFail) { return -102; }
    F->LastPa = F->NextPa;
    F->NextPa += Size;
    F->PaAllocCount++;
    Ev(F, "pa_alloc");
    *PaOut = F->LastPa;
    return UKE_STATUS_SUCCESS;
}

static uke_status FPaFree(void *Ctx, uke_u64 Pa, uke_u64 Size)
{
    FAKE *F = (FAKE *)Ctx;
    (void)Pa; (void)Size;
    if (F->PaFreeFail) { return -103; }
    F->PaFreeCount++;
    Ev(F, "pa_free");
    return UKE_STATUS_SUCCESS;
}

static uke_status FMap(void *Ctx, uke_u64 Va, uke_u64 Pa, uke_u64 Size, uke_u64 Attrs)
{
    FAKE *F = (FAKE *)Ctx;
    (void)Va; (void)Pa; (void)Size;
    if (F->MapFail) { Ev(F, "map_fail"); return -104; }
    F->LastAttrs = Attrs;
    F->MapCount++;
    Ev(F, "map");
    return UKE_STATUS_SUCCESS;
}

static uke_status FUnmap(void *Ctx, uke_u64 Va, uke_u64 Size)
{
    FAKE *F = (FAKE *)Ctx;
    (void)Va; (void)Size;
    if (F->UnmapFail) { return -105; }
    F->UnmapCount++;
    Ev(F, "unmap");
    return UKE_STATUS_SUCCESS;
}

static uke_status FCache(void *Ctx, uke_u64 Va, uke_u64 Size)
{
    FAKE *F = (FAKE *)Ctx;
    (void)Va; (void)Size;
    if (F->CacheFail) { return -106; }
    F->CacheCount++;
    Ev(F, "cache");
    return UKE_STATUS_SUCCESS;
}

static UKE_ALLOC_BACKEND BackendFor(FAKE *F)
{
    UKE_ALLOC_BACKEND B;
    B.Ctx = F;
    B.VaAlloc = FVaAlloc;
    B.VaFree = FVaFree;
    B.PaAlloc = FPaAlloc;
    B.PaFree = FPaFree;
    B.Map = FMap;
    B.Unmap = FUnmap;
    B.CacheInvalidate = FCache;
    return B;
}

/* Fresh world + core init; returns fake pointer in *OutF. */
static void Setup(FAKE *F)
{
    FakeInit(F);
    {
        UKE_ALLOC_BACKEND B = BackendFor(F);
        (void)UkeAllocCoreInit(&B);
    }
}

static UKE_ALLOCATION *CreateOne(FAKE *F)
{
    UKE_ALLOCATION *A = (UKE_ALLOCATION *)0;
    uke_status St = UkeAllocCreate(7, 0x1000, 0x1000,
                                   UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_WRITE,
                                   UKE_ALLOC_SEGMENT_SYSTEM, &A);
    (void)F;
    return (St == UKE_STATUS_SUCCESS) ? A : (UKE_ALLOCATION *)0;
}

static void TestInit(void)
{
    FAKE F;
    UKE_ALLOC_STATS S;
    UKE_ALLOC_BACKEND Bad;
    FakeInit(&F);
    memset(&Bad, 0, sizeof(Bad));
    CHECK(UkeAllocCoreInit(&Bad) == UKE_STATUS_INVALID_PARAMETER, "init: null backend rejected");
    {
        UKE_ALLOC_BACKEND B = BackendFor(&F);
        CHECK(UkeAllocCoreInit(&B) == UKE_STATUS_SUCCESS, "init: valid backend");
        CHECK(UkeAllocCoreGetStats(&S) == UKE_STATUS_SUCCESS && S.AllocCount == 0,
              "init: stats zero");
    }
    CHECK(UkeAllocCoreGetStats(NULL) == UKE_STATUS_INVALID_PARAMETER, "init: null stats rejected");
}

static void TestCreate(void)
{
    FAKE F;
    UKE_ALLOCATION *A = NULL;
    UKE_ALLOCATION *B = NULL;
    UKE_ALLOC_STATE State;
    uke_u64 Va = 1, Pa = 0, Size = 0;
    uke_u32 Flags = 0;
    int i;

    Setup(&F);
    CHECK(UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_WRITE,
                         UKE_ALLOC_SEGMENT_SYSTEM, &A) == UKE_STATUS_SUCCESS &&
          A != NULL, "create: success");
    CHECK(F.PaAllocCount == 1 && A->State == UKE_ALLOC_CREATED &&
          A->RefCount == 1 && A->Pa != 0, "create: PA allocated, CREATED, ref=1");
    CHECK(UkeAllocQuery(A, &State, &Va, &Pa, &Size, &Flags) == UKE_STATUS_SUCCESS &&
          State == UKE_ALLOC_CREATED && Va == 0 && Pa != 0 && Size == 0x1000 &&
          Flags == (UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_WRITE), "create: query fields");

    CHECK(UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_READ,
                         UKE_ALLOC_SEGMENT_SYSTEM, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "create: null out rejected");
    CHECK(UkeAllocCreate(1, 0, 0x1000, UKE_ALLOC_GPU_READ,
                         UKE_ALLOC_SEGMENT_SYSTEM, &B) == UKE_STATUS_INVALID_PARAMETER,
          "create: zero size rejected");
    CHECK(UkeAllocCreate(1, 0x1000, 3, UKE_ALLOC_GPU_READ,
                         UKE_ALLOC_SEGMENT_SYSTEM, &B) == UKE_STATUS_INVALID_PARAMETER,
          "create: non-power-of-two alignment rejected");
    CHECK(UkeAllocCreate(1, 0x1000, 0x1000,
                         UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_WRITE | UKE_ALLOC_GPU_EXEC,
                         UKE_ALLOC_SEGMENT_SYSTEM, &B) == UKE_STATUS_NOT_SUPPORTED,
          "create: RWX rejected");
    CHECK(UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_WRITE,
                         UKE_ALLOC_SEGMENT_SYSTEM, &B) == UKE_STATUS_INVALID_PARAMETER,
          "create: missing GPU_READ rejected");
    CHECK(UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_READ,
                         UKE_ALLOC_SEGMENT_LOCAL, &B) == UKE_STATUS_NOT_SUPPORTED,
          "create: LOCAL segment not supported (Lab)");

    /* pool exhaustion: fill remaining slots */
    for (i = 0; i < (int)UKE_ALLOC_MAX - 1; i++) {
        UKE_ALLOCATION *T = NULL;
        if (UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_READ,
                           UKE_ALLOC_SEGMENT_SYSTEM, &T) != UKE_STATUS_SUCCESS) { break; }
    }
    CHECK(UkeAllocCreate(1, 0x1000, 0x1000, UKE_ALLOC_GPU_READ,
                         UKE_ALLOC_SEGMENT_SYSTEM, &B) == UKE_STATUS_INSUFFICIENT_RESOURCES,
          "create: pool exhaustion");
    /* reset for later tests */
    Setup(&F);
}

static void TestBind(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    UKE_ALLOCATION *Rx;
    UKE_ALLOC_STATE State;
    uke_u64 Va = 0;

    Setup(&F);
    A = CreateOne(&F);
    CHECK(A != NULL, "bind: setup");
    CHECK(UkeAllocBind(A) == UKE_STATUS_SUCCESS && A->State == UKE_ALLOC_MAPPED &&
          A->Va != 0 && A->Mapping == UKE_ALLOC_MAP_TLB_SYNCED, "bind: success");
    CHECK(F.MapCount == 1 && F.LastAttrs == 0x743, "bind: attr 0x743 data page");
    CHECK(F.LastOwner == 7 && F.LastAlign == 0x1000, "bind: owner/alignment passed to VA");
    CHECK(UkeAllocBind(A) == UKE_STATUS_INVALID_STATE, "bind: double bind rejected");

    /* RX mapping attrs */
    CHECK(UkeAllocCreate(3, 0x1000, 0x1000, UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_EXEC,
                         UKE_ALLOC_SEGMENT_SYSTEM, &Rx) == UKE_STATUS_SUCCESS &&
          UkeAllocBind(Rx) == UKE_STATUS_SUCCESS && F.LastAttrs == 0x7C3,
          "bind: attr 0x7C3 code page");

    /* map failure -> VA rollback */
    Setup(&F);
    A = CreateOne(&F);
    F.EventCount = 0;
    F.MapFail = 1;
    CHECK(UkeAllocBind(A) == (uke_status)-104 && A->State == UKE_ALLOC_CREATED &&
          A->Va == 0, "bind: map failure keeps CREATED");
    CHECK(F.VaAllocCount == 1 && F.VaFreeCount == 1, "bind: VA rolled back on map failure");
    CHECK(strcmp(EvAt(&F, 0), "va_alloc") == 0 && strcmp(EvAt(&F, 1), "map_fail") == 0 &&
          strcmp(EvAt(&F, 2), "va_free") == 0, "bind: rollback order va->map_fail->va_free");

    /* VA alloc failure */
    Setup(&F);
    A = CreateOne(&F);
    F.VaFail = 1;
    CHECK(UkeAllocBind(A) == (uke_status)-100 && A->State == UKE_ALLOC_CREATED,
          "bind: VA alloc failure keeps CREATED");
    CHECK(F.MapCount == 0, "bind: no map on VA alloc failure");

    (void)State; (void)Va;
}

static void TestResidentEvict(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    uke_u64 PaBefore;

    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    CHECK(UkeAllocMakeResident(A) == UKE_STATUS_SUCCESS &&
          A->State == UKE_ALLOC_RESIDENT, "resident: MAPPED -> RESIDENT");

    PaBefore = A->Pa;
    CHECK(UkeAllocEvict(A) == UKE_STATUS_SUCCESS && A->State == UKE_ALLOC_EVICTED &&
          A->Pa == 0 && A->Va != 0, "evict: state EVICTED, PA freed, VA retained");
    CHECK(F.UnmapCount == 1 && F.CacheCount == 1 && F.PaFreeCount == 1,
          "evict: unmap+cache+pa_free each once");
    CHECK(strcmp(EvAt(&F, F.EventCount - 3), "unmap") == 0 &&
          strcmp(EvAt(&F, F.EventCount - 2), "cache") == 0 &&
          strcmp(EvAt(&F, F.EventCount - 1), "pa_free") == 0,
          "evict: order unmap->cache->pa_free");

    /* re-resident allocates new PA and reuses retained VA */
    CHECK(UkeAllocMakeResident(A) == UKE_STATUS_SUCCESS && A->State == UKE_ALLOC_RESIDENT &&
          A->Pa != 0 && A->Pa != PaBefore, "resident: new PA on re-resident");
    CHECK(UkeAllocMakeResident(A) == UKE_STATUS_SUCCESS, "resident: idempotent grant");

    /* destroy must unmap+cache+va free+pa free */
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "destroy: success");
    CHECK(UkeAllocQuery(A, NULL, NULL, NULL, NULL, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "destroy: object cleared");

    /* evict unmapped object rejected */
    Setup(&F);
    A = CreateOne(&F);
    CHECK(UkeAllocEvict(A) == UKE_STATUS_INVALID_STATE, "evict: unmapped rejected");
    CHECK(UkeAllocMakeResident(A) == UKE_STATUS_INVALID_STATE, "resident: CREATED rejected");
}

static void TestEvictFailures(void)
{
    FAKE F;
    UKE_ALLOCATION *A;

    /* unmap failure: no cache, no pa_free, state preserved */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.UnmapFail = 1;
    CHECK(UkeAllocEvict(A) == (uke_status)-105 && A->State == UKE_ALLOC_MAPPED,
          "evict fail: unmap failure keeps MAPPED");
    CHECK(F.CacheCount == 0 && F.PaFreeCount == 0, "evict fail: no cache/PA release");

    /* cache failure: STOP, VA/PA retained, state EVICTED */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.CacheFail = 1;
    CHECK(UkeAllocEvict(A) == (uke_status)-106 && A->State == UKE_ALLOC_EVICTED &&
          A->Va != 0 && A->Pa != 0, "evict fail: cache STOP keeps VA/PA");
    CHECK(F.PaFreeCount == 0, "evict fail: PA not freed on cache failure");
    F.CacheFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "evict fail: recover via destroy (cache retry)");
}

static void TestResidentFailures(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    uke_u64 PaBefore;

    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    (void)UkeAllocMakeResident(A);
    (void)UkeAllocEvict(A);
    PaBefore = 0;

    F.PaFail = 1;
    CHECK(UkeAllocMakeResident(A) == (uke_status)-102 && A->State == UKE_ALLOC_EVICTED &&
          A->Pa == PaBefore, "resident fail: PA alloc failure keeps EVICTED");
    F.PaFail = 0;

    F.MapFail = 1;
    CHECK(UkeAllocMakeResident(A) == (uke_status)-104 && A->State == UKE_ALLOC_EVICTED,
          "resident fail: map failure keeps EVICTED");
    CHECK(F.PaFreeCount >= 1, "resident fail: new PA freed on map failure");
}

static void TestDestroyFailures(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    UKE_ALLOC_STATS S;

    /* unmap failure on destroy */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.UnmapFail = 1;
    CHECK(UkeAllocDestroy(A) == (uke_status)-105, "destroy fail: unmap error propagated");
    CHECK(UkeAllocQuery(A, NULL, NULL, NULL, NULL, NULL) == UKE_STATUS_SUCCESS,
          "destroy fail: object retained");
    F.UnmapFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "destroy fail: retry succeeds");

    /* cache failure on destroy */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.CacheFail = 1;
    CHECK(UkeAllocDestroy(A) == (uke_status)-106, "destroy fail: cache error propagated");
    CHECK(F.VaFreeCount == 0 && F.PaFreeCount == 0, "destroy fail: VA/PA not freed");
    F.CacheFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "destroy fail: cache retry succeeds");

    /* VA free failure */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.VaFreeFail = 1;
    CHECK(UkeAllocDestroy(A) == (uke_status)-101, "destroy fail: VA free error propagated");
    F.VaFreeFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "destroy fail: VA retry succeeds");

    /* PA free failure */
    Setup(&F);
    A = CreateOne(&F);
    (void)UkeAllocBind(A);
    F.PaFreeFail = 1;
    CHECK(UkeAllocDestroy(A) == (uke_status)-103, "destroy fail: PA free error propagated");
    F.PaFreeFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "destroy fail: PA retry succeeds");

    (void)S;
}

static void TestReferences(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    UKE_ALLOC_STATS S;

    Setup(&F);
    A = CreateOne(&F);
    CHECK(UkeAllocAddFenceRef(A) == UKE_STATUS_SUCCESS && A->FenceRefCount == 1,
          "refs: add fence ref");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_INVALID_STATE, "refs: destroy blocked by fence ref");
    CHECK(UkeAllocReleaseFenceRef(A) == UKE_STATUS_SUCCESS && A->FenceRefCount == 0,
          "refs: release fence ref");
    CHECK(UkeAllocReleaseFenceRef(A) == UKE_STATUS_INVALID_STATE, "refs: fence ref underflow");

    CHECK(UkeAllocRetain(A) == UKE_STATUS_SUCCESS && A->RefCount == 2, "refs: retain");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_INVALID_STATE, "refs: destroy blocked by extra ref");
    CHECK(UkeAllocRelease(A) == UKE_STATUS_SUCCESS && A->RefCount == 1, "refs: release");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "refs: destroy after release");

    CHECK(UkeAllocRelease(A) == UKE_STATUS_INVALID_PARAMETER, "refs: release destroyed rejected");
    CHECK(UkeAllocCoreGetStats(&S) == UKE_STATUS_SUCCESS && S.AllocCount == 0 &&
          S.FenceRefs == 0, "refs: stats clean");
}

static void TestOrderAndIndependence(void)
{
    FAKE F;
    UKE_ALLOCATION *A;
    UKE_ALLOCATION *B;

    Setup(&F);
    A = CreateOne(&F);
    B = CreateOne(&F);
    CHECK(A != NULL && B != NULL && A->Id != B->Id, "multi: distinct ids");
    (void)UkeAllocBind(A);
    (void)UkeAllocBind(B);
    CHECK(F.MapCount == 2 && A->Va != B->Va, "multi: independent VA/map");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS && B->InUse,
          "multi: destroy A leaves B");

    /* destroy B: order unmap -> cache -> va_free -> pa_free */
    F.EventCount = 0;
    CHECK(UkeAllocDestroy(B) == UKE_STATUS_SUCCESS, "multi: destroy B");
    CHECK(F.UnmapCount == 2 && F.CacheCount >= 1, "multi: B unmapped/cache-maintained");
    CHECK(strcmp(EvAt(&F, 0), "unmap") == 0 && strcmp(EvAt(&F, 1), "cache") == 0 &&
          strcmp(EvAt(&F, 2), "va_free") == 0 && strcmp(EvAt(&F, 3), "pa_free") == 0,
          "multi: destroy order unmap->cache->va_free->pa_free");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== Allocation core tests (7-C2) ===\n");
    TestInit();
    TestCreate();
    TestBind();
    TestResidentEvict();
    TestEvictFailures();
    TestResidentFailures();
    TestDestroyFailures();
    TestReferences();
    TestOrderAndIndependence();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
