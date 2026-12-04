/* SPDX-License-Identifier: MIT */
/*
 * test_smmu_lifecycle.c - Stage 7 SMMU extension: lifecycle/state-machine tests.
 *
 * Covers: map/query/unmap pipeline, observable stage states, failure handling
 * (PTE clear fail / TLB invalidate fail / TLB sync fail -> domain fault),
 * VA reuse rules, partial-unmap rejection, multi-domain isolation.
 */
#include "../uke_smmu.h"
#include "../uke_smmu_internal.h"

#include <stdio.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

/* ---------------- fake backend ---------------- */

static uke_u32 g_WritePte;
static uke_u32 g_ClearPte;
static uke_u32 g_TlbInval;
static uke_u32 g_TlbSync;
static int g_FailClear;
static int g_FailInval;
static int g_FailSync;

static void FakeReset(void)
{
    g_WritePte = 0;
    g_ClearPte = 0;
    g_TlbInval = 0;
    g_TlbSync = 0;
    g_FailClear = 0;
    g_FailInval = 0;
    g_FailSync = 0;
}

static uke_status FakeWritePte(UKE_SMMU_DOMAIN *D, uke_u64 Iova, uke_u64 Pa,
                               uke_u64 Pte, void *Ctx)
{
    (void)D; (void)Iova; (void)Pa; (void)Pte; (void)Ctx;
    g_WritePte++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeClearPte(UKE_SMMU_DOMAIN *D, uke_u64 Iova, void *Ctx)
{
    (void)D; (void)Iova; (void)Ctx;
    if (g_FailClear) { g_FailClear = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_ClearPte++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeTlbInvalidate(UKE_SMMU_DOMAIN *D, uke_u64 Iova, uke_u64 Len, void *Ctx)
{
    (void)D; (void)Iova; (void)Len; (void)Ctx;
    if (g_FailInval) { g_FailInval = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_TlbInval++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeTlbSync(UKE_SMMU_DOMAIN *D, void *Ctx)
{
    (void)D; (void)Ctx;
    if (g_FailSync) { g_FailSync = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_TlbSync++;
    return UKE_STATUS_SUCCESS;
}

static UKE_SMMU_BACKEND MakeBackend(void)
{
    UKE_SMMU_BACKEND B;
    B.WritePte = FakeWritePte;
    B.ClearPte = FakeClearPte;
    B.TlbInvalidate = FakeTlbInvalidate;
    B.TlbSync = FakeTlbSync;
    B.Ctx = NULL;
    return B;
}

static uke_status InitDomain(UKE_SMMU_DOMAIN *D, uke_u32 Id, uke_u64 Base, uke_u64 Size)
{
    UKE_SMMU_BACKEND B = MakeBackend();
    FakeReset();
    return UkeSmmuExtInitDomain(D, Id, Base, Size, &B);
}

#define DOM_BASE ((uke_u64)0x00400000)
#define DOM_SIZE ((uke_u64)0x00010000)

/* ---------------- tests ---------------- */

static void TestInit(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_BACKEND B = MakeBackend();

    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "init: valid domain");
    CHECK(D.Valid == 1 && D.Faulted == 0 && D.DomainId == 1, "init: fields");
    CHECK(D.MapCalls == 0 && D.PteClearCalls == 0 && D.TlbInvalidateCalls == 0 &&
          D.TlbSyncCalls == 0, "init: counters zero");

    B.WritePte = NULL;
    CHECK(UkeSmmuExtInitDomain(&D, 1, DOM_BASE, DOM_SIZE, &B) == UKE_STATUS_INVALID_PARAMETER,
          "init: null backend callback rejected");
    CHECK(UkeSmmuExtInitDomain(&D, 1, DOM_BASE + 1, DOM_SIZE, &B) == UKE_STATUS_INVALID_PARAMETER,
          "init: unaligned base rejected");
    CHECK(UkeSmmuExtInitDomain(&D, 1, DOM_BASE, 0, &B) == UKE_STATUS_INVALID_PARAMETER,
          "init: zero size rejected");
}

static void TestMapBasics(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_MAPPING_INFO Info;

    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "map: init");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x100000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS, "map: RW page");
    CHECK(g_WritePte == 1 && D.MapCalls == 1, "map: write pte called once");

    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_MAPPED && Info.Pa == 0x100000 &&
          Info.Length == 0x1000, "map: query MAPPED");
    CHECK(Info.Pte == UKE_SMMU_PTE_ATTR_DATA_RW, "map: RW pte 0x743");

    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x101000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_CONFLICTING_ADDRESSES, "map: duplicate rejected");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x800, 0x101000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_INVALID_PARAMETER, "map: unaligned iova rejected");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x2000, 0x101001, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_INVALID_PARAMETER, "map: unaligned pa rejected");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x2000, 0x101000, 0,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_INVALID_PARAMETER, "map: zero length rejected");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + DOM_SIZE, 0x101000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_INVALID_PARAMETER, "map: outside domain rejected");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x2000, 0x101000, 0x1000,
                     UKE_SMMU_READ) == UKE_STATUS_NOT_SUPPORTED, "map: RO refused");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x2000, 0x101000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_EXEC) ==
          UKE_STATUS_NOT_SUPPORTED, "map: RWX refused");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x2000, 0x101000, 0x1000,
                     UKE_SMMU_WRITE) == UKE_STATUS_INVALID_PARAMETER,
          "map: write-only invalid");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE + 0x2000, &Info) == UKE_STATUS_NOT_MAPPED,
          "map: refused mapping not registered");
}

static void TestUnmapPipeline(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_MAPPING_INFO Info;
    UKE_SMMU_UNMAP_STAGE Stage = UKE_SMMU_STAGE_BEGIN;

    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "unmap: init");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x200000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_EXEC) == UKE_STATUS_SUCCESS, "unmap: map RX");

    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS, "unmap: begin");
    CHECK(g_ClearPte == 1 && D.PteClearCalls == 1, "unmap: clear pte called once");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_PTE_INVALIDATED, "unmap: state PTE_INVALIDATED");
    CHECK(Info.Pa == 0x200000, "unmap: physical page still retained before commit");
    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000) == UKE_STATUS_INVALID_STATE,
          "unmap: duplicate begin rejected");

    CHECK(UkeSmmuExtTlbInvalidate(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS, "unmap: tlb invalidate");
    CHECK(g_TlbInval == 1 && D.TlbInvalidateCalls == 1, "unmap: invalidate counter");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_TLB_INVALIDATED, "unmap: state TLB_INVALIDATED");
    CHECK(UkeSmmuExtTlbInvalidate(&D, DOM_BASE, 0x1000) == UKE_STATUS_INVALID_STATE,
          "unmap: duplicate invalidate rejected");

    CHECK(UkeSmmuExtTlbSync(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS, "unmap: tlb sync");
    CHECK(g_TlbSync == 1 && D.TlbSyncCalls == 1, "unmap: sync counter");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_TLB_SYNC_COMPLETE, "unmap: state TLB_SYNC_COMPLETE");

    CHECK(UkeSmmuExtUnmapCommit(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS, "unmap: commit");
    CHECK(D.UnmapCommits == 1, "unmap: commit counter");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_NOT_MAPPED,
          "unmap: not mapped after commit");
    CHECK(UkeSmmuExtUnmapCommit(&D, DOM_BASE, 0x1000) == UKE_STATUS_NOT_MAPPED,
          "unmap: duplicate commit rejected");

    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x203000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS,
          "unmap: VA reusable after commit");

    CHECK(UkeSmmuExtUnmap(&D, DOM_BASE, 0x1000, &Stage) == UKE_STATUS_SUCCESS &&
          Stage == UKE_SMMU_STAGE_COMMIT, "unmap: orchestrator happy path");
}

static void TestUnmapFailures(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_MAPPING_INFO Info;
    UKE_SMMU_UNMAP_STAGE Stage = UKE_SMMU_STAGE_BEGIN;

    /* PTE clear failure -> mapping kept MAPPED */
    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "fail: init");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x300000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS, "fail: map");
    g_FailClear = 1;
    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000) == UKE_STATUS_HARDWARE_FAULT,
          "fail: clear pte error propagated");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_MAPPED, "fail: mapping kept MAPPED");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x301000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) ==
          UKE_STATUS_CONFLICTING_ADDRESSES, "fail: mapping still occupies VA");

    /* TLB invalidate failure -> stays PTE_INVALIDATED, commit forbidden */
    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS, "fail: begin ok");
    g_FailInval = 1;
    CHECK(UkeSmmuExtTlbInvalidate(&D, DOM_BASE, 0x1000) == UKE_STATUS_HARDWARE_FAULT,
          "fail: invalidate error propagated");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, &Info) == UKE_STATUS_SUCCESS &&
          Info.State == UKE_SMMU_STATE_PTE_INVALIDATED, "fail: state stays PTE_INVALIDATED");
    CHECK(UkeSmmuExtUnmapCommit(&D, DOM_BASE, 0x1000) == UKE_STATUS_INVALID_STATE,
          "fail: commit forbidden before TLB sync");

    /* TLB sync failure -> domain faulted; reuse forbidden */
    CHECK(UkeSmmuExtTlbInvalidate(&D, DOM_BASE, 0x1000) == UKE_STATUS_SUCCESS,
          "fail: invalidate retry ok");
    g_FailSync = 1;
    CHECK(UkeSmmuExtTlbSync(&D, DOM_BASE, 0x1000) == UKE_STATUS_HARDWARE_FAULT,
          "fail: sync error -> hardware fault");
    CHECK(D.Faulted == 1, "fail: domain marked faulted");
    CHECK(UkeSmmuExtUnmapCommit(&D, DOM_BASE, 0x1000) == UKE_STATUS_HARDWARE_FAULT,
          "fail: faulted domain rejects commit");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE + 0x5000, 0x302000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_HARDWARE_FAULT,
          "fail: faulted domain rejects new map");

    /* orchestrator reports failing stage */
    CHECK(InitDomain(&D, 2, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "fail: init2");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x300000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS, "fail: map2");
    g_FailInval = 1;
    CHECK(UkeSmmuExtUnmap(&D, DOM_BASE, 0x1000, &Stage) == UKE_STATUS_HARDWARE_FAULT &&
          Stage == UKE_SMMU_STAGE_TLB_INVALIDATE, "fail: orchestrator reports stage");
}

static void TestPartialAndUnknown(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_MAPPING_INFO Info;

    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "partial: init");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x400000, 0x2000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS, "partial: map 2 pages");

    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000) == UKE_STATUS_NOT_SUPPORTED,
          "partial: partial unmap explicitly rejected");
    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE + 0x1000, 0x1000) == UKE_STATUS_NOT_SUPPORTED,
          "partial: interior unmap rejected");
    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE + 0x8000, 0x1000) == UKE_STATUS_NOT_MAPPED,
          "partial: unknown VA -> NOT_MAPPED");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE + 0x1000, &Info) == UKE_STATUS_SUCCESS &&
          Info.Pa == 0x401000, "partial: offset query inside mapping");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE + 0x9000, &Info) == UKE_STATUS_NOT_MAPPED,
          "partial: query outside mapping");

    CHECK(UkeSmmuExtUnmapBegin(&D, DOM_BASE, 0x1000 + 1) == UKE_STATUS_INVALID_PARAMETER,
          "partial: unaligned length rejected");
    CHECK(UkeSmmuExtQueryMapping(&D, DOM_BASE, (UKE_SMMU_MAPPING_INFO *)0) ==
          UKE_STATUS_INVALID_PARAMETER, "partial: null info rejected");
}

static void TestMultiDomain(void)
{
    UKE_SMMU_DOMAIN D1, D2;
    UKE_SMMU_MAPPING_INFO I1, I2;

    CHECK(InitDomain(&D1, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "multi: domain1");
    CHECK(InitDomain(&D2, 2, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "multi: domain2");

    CHECK(UkeSmmuExtMap(&D1, DOM_BASE, 0x500000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS, "multi: d1 map");
    CHECK(UkeSmmuExtMap(&D2, DOM_BASE, 0x600000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_WRITE) == UKE_STATUS_SUCCESS,
          "multi: d2 same VA independent");
    CHECK(UkeSmmuExtQueryMapping(&D1, DOM_BASE, &I1) == UKE_STATUS_SUCCESS &&
          I1.Pa == 0x500000, "multi: d1 mapping intact");
    CHECK(UkeSmmuExtQueryMapping(&D2, DOM_BASE, &I2) == UKE_STATUS_SUCCESS &&
          I2.Pa == 0x600000, "multi: d2 mapping intact");

    CHECK(UkeSmmuExtUnmap(&D1, DOM_BASE, 0x1000, NULL) == UKE_STATUS_SUCCESS,
          "multi: d1 unmap");
    CHECK(UkeSmmuExtQueryMapping(&D1, DOM_BASE, &I1) == UKE_STATUS_NOT_MAPPED,
          "multi: d1 unmapped");
    CHECK(UkeSmmuExtQueryMapping(&D2, DOM_BASE, &I2) == UKE_STATUS_SUCCESS &&
          I2.State == UKE_SMMU_STATE_MAPPED, "multi: d2 unaffected");
}

static void TestMisc(void)
{
    UKE_SMMU_DOMAIN D;
    UKE_SMMU_MAPPING_INFO Info;

    CHECK(UkeSmmuExtStateName(UKE_SMMU_STATE_MAPPED) != NULL &&
          UkeSmmuExtStateName(UKE_SMMU_STATE_TLB_SYNC_COMPLETE) != NULL,
          "misc: state names available");

    CHECK(InitDomain(&D, 1, DOM_BASE, DOM_SIZE) == UKE_STATUS_SUCCESS, "misc: init");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x700000, 0x1000,
                     UKE_SMMU_READ | UKE_SMMU_EXEC | UKE_SMMU_COHERENT) ==
          UKE_STATUS_NOT_SUPPORTED, "misc: RX-COHERENT refused");
    CHECK(UkeSmmuExtMap(&D, DOM_BASE, 0x700000, 0x1000, 0x100) ==
          UKE_STATUS_INVALID_PARAMETER, "misc: unknown flags rejected");

    /* query on a zeroed (uninitialised) domain */
    UKE_SMMU_DOMAIN Zero;
    UKE_ZERO(&Zero, sizeof(Zero));
    CHECK(UkeSmmuExtQueryMapping(&Zero, DOM_BASE, &Info) == UKE_STATUS_INVALID_PARAMETER,
          "misc: invalid domain rejected");
}

int main(void)
{
    printf("=== uke_smmu lifecycle tests (7-B7/7-B8) ===\n");
    TestInit();
    TestMapBasics();
    TestUnmapPipeline();
    TestUnmapFailures();
    TestPartialAndUnknown();
    TestMultiDomain();
    TestMisc();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
