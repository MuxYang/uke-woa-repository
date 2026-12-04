/* SPDX-License-Identifier: MIT */
/*
 * test_uke_va.c - Stage 7-B host unit tests for uke_va.c
 *
 * Built and run on the PC (MSVC x64) with UKE_VA_HOST_TEST; no device,
 * no kernel, no Stage 6 baseline changes, no BSOD risk.
 *
 * The fake backend simulates page-table writes and can inject failures to
 * verify rollback behavior.
 */
#include "../uke_va.h"

#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s  (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

/* ---------------- fake backend ---------------- */

#define FAKE_MAX_MAPS 64

typedef struct _FAKE_MAP {
    uke_u64 Va;
    uke_u64 Pa;
    uke_u32 Pages;
    uke_u32 PteFlags;
} FAKE_MAP;

static FAKE_MAP g_FakeMaps[FAKE_MAX_MAPS];
static int g_FakeMapCount;
static int g_FakeUnmapCount;
static int g_FakeFlushCount;
static int g_FakeProtectCount;
static int g_FailNextMap;
static int g_FailNextFlush;

static uke_status FakeMapRange(uke_u64 Va, uke_u64 Pa, uke_u32 Pages,
                               uke_u32 PteFlags, void *Ctx)
{
    (void)Ctx;
    if (g_FailNextMap) {
        g_FailNextMap = 0;
        return UKE_STATUS_UNSUCCESSFUL;
    }
    if (g_FakeMapCount < FAKE_MAX_MAPS) {
        g_FakeMaps[g_FakeMapCount].Va = Va;
        g_FakeMaps[g_FakeMapCount].Pa = Pa;
        g_FakeMaps[g_FakeMapCount].Pages = Pages;
        g_FakeMaps[g_FakeMapCount].PteFlags = PteFlags;
        g_FakeMapCount++;
    }
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeUnmapRange(uke_u64 Va, uke_u32 Pages, void *Ctx)
{
    (void)Ctx;
    (void)Va;
    (void)Pages;
    g_FakeUnmapCount++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeFlushTlb(void *Ctx)
{
    (void)Ctx;
    if (g_FailNextFlush) {
        g_FailNextFlush = 0;
        return UKE_STATUS_UNSUCCESSFUL;
    }
    g_FakeFlushCount++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeProtectCpuRo(uke_u64 Va, uke_u32 Pages, void *Ctx)
{
    (void)Va;
    (void)Pages;
    (void)Ctx;
    g_FakeProtectCount++;
    return UKE_STATUS_SUCCESS;
}

static void FakeReset(void)
{
    memset(g_FakeMaps, 0, sizeof(g_FakeMaps));
    g_FakeMapCount = 0;
    g_FakeUnmapCount = 0;
    g_FakeFlushCount = 0;
    g_FakeProtectCount = 0;
    g_FailNextMap = 0;
    g_FailNextFlush = 0;
}

static UKE_VA_BACKEND MakeBackend(void)
{
    UKE_VA_BACKEND B;
    memset(&B, 0, sizeof(B));
    B.MapRange = FakeMapRange;
    B.UnmapRange = FakeUnmapRange;
    B.FlushTlb = FakeFlushTlb;
    B.ProtectCpuReadOnly = FakeProtectCpuRo;
    B.Ctx = NULL;
    return B;
}

static uke_status InitVa(void)
{
    UKE_VA_BACKEND B = MakeBackend();
    FakeReset();
    return UkeVaInit(&B);
}

/* ---------------- tests ---------------- */

static void TestInitAndReservedRegion(void)
{
    UKE_VA_ALLOC Alloc;
    UKE_VA_STATS Stats;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "init");
    CHECK(UkeVaRangeQuery(UKE_VA_MEMP_BASE, &Alloc) == UKE_STATUS_SUCCESS &&
          Alloc.Owner == UKE_OWNER_KERNEL_RES, "R0 reserved range query");
    CHECK(UkeVaGetStats(&Stats) == UKE_STATUS_SUCCESS &&
          Stats.RangeCount == 0 && Stats.MapCount == 0, "init stats zero");
}

static void TestAllocBasic(void)
{
    UKE_VA_ALLOC A, B;
    UKE_VA_STATS Stats;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "alloc: init");
    CHECK(UkeVaAlloc(0x2000, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS,
          "alloc: 8K test pool");
    CHECK(A.Va >= UKE_VA_R1_BASE && A.Va < UKE_VA_R1_END, "alloc: from R1");
    CHECK(UkeVaAlloc(0x1000, 0x1000, 0, 43, &B) == UKE_STATUS_SUCCESS,
          "alloc: 4K dynamic pool");
    CHECK(B.Va >= UKE_VA_R2_BASE, "alloc: from R2");
    CHECK((B.Va != A.Va), "alloc: distinct ranges");
    CHECK(UkeVaGetStats(&Stats) == UKE_STATUS_SUCCESS &&
          Stats.RangeCount == 2 && Stats.AllocBytes == 0x3000, "alloc: stats");
}

static void TestAlignment(void)
{
    UKE_VA_ALLOC A;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "align: init");
    CHECK(UkeVaAlloc(0x1000, 0x10000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS &&
          (A.Va & 0xFFFF) == 0, "align: 64K");
    CHECK(UkeVaAlloc(0x1000, 0x200000, UKE_VA_FLAG_TEST, 43, &A) == UKE_STATUS_SUCCESS &&
          (A.Va & 0x1FFFFF) == 0, "align: 2M");
    CHECK(UkeVaAlloc(0x1000, 0x1234, UKE_VA_FLAG_TEST, 44, &A) == UKE_STATUS_INVALID_PARAMETER,
          "align: non power-of-two rejected");
}

static void TestReservedAndFree(void)
{
    UKE_VA_ALLOC A, R;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "reserve: init");
    CHECK(UkeVaReserve(UKE_VA_DUMMY_BASE, 0x1000, 99) == UKE_STATUS_CONFLICTING_ADDRESSES,
          "reserve: R0 overlap rejected");
    CHECK(UkeVaReserve(UKE_VA_R1_BASE, 0x1000, 99) == UKE_STATUS_SUCCESS,
          "reserve: R1 base allowed");
    CHECK(UkeVaAlloc(0x1000, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS &&
          A.Va >= UKE_VA_R1_BASE + 0x1000, "reserve: alloc skips reserved");

    CHECK(UkeVaFree(&A) == UKE_STATUS_SUCCESS, "free: normal");
    CHECK(UkeVaFree(&A) == UKE_STATUS_INVALID_PARAMETER, "free: double free rejected");

    R.Va = UKE_VA_R1_BASE; R.Size = 0x1000; R.Owner = 99;
    CHECK(UkeVaFree(&R) == UKE_STATUS_SUCCESS, "free: reserved range free");
}

static void TestMappings(void)
{
    UKE_VA_ALLOC A;
    uke_u64 Pa = 0;
    uke_u32 Pages = 0, Owner = 0;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "map: init");
    CHECK(UkeVaAlloc(0x2000, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS,
          "map: alloc");

    CHECK(UkeVaMap(A.Va, 0x100000, 1, UKE_PTE_READ | UKE_PTE_WRITE, 42) == UKE_STATUS_SUCCESS,
          "map: page0");
    CHECK(g_FakeMapCount == 1 && g_FakeFlushCount == 1, "map: backend called + flushed");
    CHECK(UkeVaMapQuery(A.Va, &Pa, &Pages, &Owner) == UKE_STATUS_SUCCESS &&
          Pa == 0x100000 && Pages == 1 && Owner == 42, "map: query");

    CHECK(UkeVaMap(A.Va + 0x1000, 0x101000, 1, UKE_PTE_READ, 42) == UKE_STATUS_SUCCESS,
          "map: page1 no overlap");
    CHECK(UkeVaMap(A.Va, 0x102000, 1, UKE_PTE_READ, 42) == UKE_STATUS_CONFLICTING_ADDRESSES,
          "map: exact overlap rejected");
    CHECK(UkeVaMap(A.Va + 0x1000, 0x102000, 1, UKE_PTE_READ, 42) == UKE_STATUS_CONFLICTING_ADDRESSES,
          "map: partial overlap rejected");

    CHECK(UkeVaFree(&A) == UKE_STATUS_CONFLICTING_ADDRESSES, "map: free with mapping rejected");
    CHECK(UkeVaUnmap(A.Va, 1, 42) == UKE_STATUS_SUCCESS, "map: unmap page0");
    CHECK(UkeVaUnmap(A.Va, 1, 42) == UKE_STATUS_NOT_MAPPED, "map: unmap twice rejected");
    CHECK(UkeVaUnmap(A.Va + 0x1000, 1, 42) == UKE_STATUS_SUCCESS, "map: unmap page1");
    CHECK(UkeVaFree(&A) == UKE_STATUS_SUCCESS, "map: free after unmap");
}

static void TestMapOwnership(void)
{
    CHECK(InitVa() == UKE_STATUS_SUCCESS, "own: init");
    CHECK(UkeVaMap(UKE_VA_SQE_BASE, 0x100000, 1, UKE_PTE_READ, 42) ==
          UKE_STATUS_CONFLICTING_ADDRESSES, "own: R0 wrong owner rejected");
    CHECK(UkeVaMap(UKE_VA_SQE_BASE, 0x100000, 1, UKE_PTE_READ, UKE_OWNER_ENGINE_SQE) ==
          UKE_STATUS_SUCCESS, "own: R0 whitelisted owner allowed");
    CHECK(UkeVaMap(UKE_VA_R2_BASE, 0x100000, 1, UKE_PTE_READ, 42) ==
          UKE_STATUS_CONFLICTING_ADDRESSES, "own: unmapped dynamic VA rejected");
    CHECK(UkeVaMap(0x1000, 0x100000, 1, UKE_PTE_READ, UKE_OWNER_ENGINE_SQE) ==
          UKE_STATUS_CONFLICTING_ADDRESSES, "own: outside whitelist rejected");
}

static void TestDummyPage(void)
{
    UKE_VA_STATS Stats;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "dummy: init");
    CHECK(UkeVaInitDummy(0x300000) == UKE_STATUS_SUCCESS, "dummy: map");
    CHECK(g_FakeProtectCount == 1, "dummy: CPU RO protection requested");
    CHECK(g_FakeMapCount == 1 &&
          g_FakeMaps[0].Va == UKE_VA_DUMMY_BASE &&
          g_FakeMaps[0].PteFlags == UKE_PTE_DUMMY_ATTRS, "dummy: RO/EXEC attrs");
    CHECK(UkeVaInitDummy(0x301000) == UKE_STATUS_CONFLICTING_ADDRESSES,
          "dummy: second map rejected (no overwrite)");
    CHECK(UkeVaGetStats(&Stats) == UKE_STATUS_SUCCESS && Stats.MapCount == 1,
          "dummy: stats");
}

static void TestRollback(void)
{
    UKE_VA_ALLOC A;
    uke_u64 Pa = 0;
    uke_u32 Pages = 0, Owner = 0;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "rollback: init");
    CHECK(UkeVaAlloc(0x1000, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS,
          "rollback: alloc");

    g_FailNextMap = 1;
    CHECK(UkeVaMap(A.Va, 0x100000, 1, UKE_PTE_READ, 42) == UKE_STATUS_UNSUCCESSFUL,
          "rollback: backend map failure propagated");
    CHECK(UkeVaMapQuery(A.Va, &Pa, &Pages, &Owner) == UKE_STATUS_NOT_MAPPED,
          "rollback: no registry entry after failure");

    g_FailNextFlush = 1;
    CHECK(UkeVaMap(A.Va, 0x100000, 1, UKE_PTE_READ, 42) == UKE_STATUS_UNSUCCESSFUL,
          "rollback: flush failure propagated");
    CHECK(g_FakeUnmapCount == 1, "rollback: backend unmap called on flush failure");
    CHECK(UkeVaMapQuery(A.Va, &Pa, &Pages, &Owner) == UKE_STATUS_NOT_MAPPED,
          "rollback: no registry entry after flush failure");
}

static void TestInvalidParams(void)
{
    UKE_VA_ALLOC A;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "param: init");
    CHECK(UkeVaAlloc(0, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_INVALID_PARAMETER,
          "param: size 0");
    CHECK(UkeVaAlloc(0x1000, 0x1000, UKE_VA_FLAG_KERNEL, 42, &A) ==
          UKE_STATUS_INVALID_PARAMETER, "param: kernel flag via alloc rejected");
    CHECK(UkeVaAlloc(0x1000, 0x1000, 0, UKE_OWNER_NONE, &A) == UKE_STATUS_INVALID_PARAMETER,
          "param: owner none");
    CHECK(UkeVaMap(0x1001, 0x100000, 1, UKE_PTE_READ, 42) == UKE_STATUS_INVALID_PARAMETER,
          "param: unaligned va");
    CHECK(UkeVaMap(0x200000, 0x100001, 1, UKE_PTE_READ, 42) == UKE_STATUS_INVALID_PARAMETER,
          "param: unaligned pa");
    CHECK(UkeVaMap(0x200000, 0x100000, 0, UKE_PTE_READ, 42) == UKE_STATUS_INVALID_PARAMETER,
          "param: pages 0");
    CHECK(UkeVaMap(0x200000, 0x100000, 1, 0, 42) == UKE_STATUS_INVALID_PARAMETER,
          "param: empty pte flags");
}

static void TestPoolExhaustion(void)
{
    UKE_VA_ALLOC A, B;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "pool: init");
    CHECK(UkeVaAlloc(UKE_VA_R2_END - UKE_VA_R2_BASE, 0x1000, 0, 42, &A) ==
          UKE_STATUS_SUCCESS, "pool: allocate full R2");
    CHECK(UkeVaAlloc(0x1000, 0x1000, 0, 43, &B) == UKE_STATUS_INSUFFICIENT_RESOURCES,
          "pool: exhaustion");
    CHECK(UkeVaFree(&A) == UKE_STATUS_SUCCESS, "pool: free full R2");
    CHECK(UkeVaAlloc(0x1000, 0x1000, 0, 43, &B) == UKE_STATUS_SUCCESS &&
          B.Va == UKE_VA_R2_BASE, "pool: reuse after free");
}

static void TestReuse(void)
{
    UKE_VA_ALLOC A, B, C;

    CHECK(InitVa() == UKE_STATUS_SUCCESS, "reuse: init");
    CHECK(UkeVaAlloc(0x4000, 0x1000, UKE_VA_FLAG_TEST, 42, &A) == UKE_STATUS_SUCCESS,
          "reuse: alloc A");
    CHECK(UkeVaAlloc(0x4000, 0x1000, UKE_VA_FLAG_TEST, 43, &B) == UKE_STATUS_SUCCESS,
          "reuse: alloc B");
    CHECK(UkeVaFree(&A) == UKE_STATUS_SUCCESS, "reuse: free A");
    CHECK(UkeVaAlloc(0x4000, 0x1000, UKE_VA_FLAG_TEST, 44, &C) == UKE_STATUS_SUCCESS,
          "reuse: alloc C");
    CHECK(C.Va == A.Va, "reuse: first-fit reuse of freed range");
}

int main(void)
{
    printf("=== uke_va host unit tests (7-B-Impl skeleton) ===\n");
    TestInitAndReservedRegion();
    TestAllocBasic();
    TestAlignment();
    TestReservedAndFree();
    TestMappings();
    TestMapOwnership();
    TestDummyPage();
    TestRollback();
    TestInvalidParams();
    TestPoolExhaustion();
    TestReuse();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
