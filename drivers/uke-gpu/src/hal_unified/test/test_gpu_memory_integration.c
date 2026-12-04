/* SPDX-License-Identifier: MIT */
/*
 * test_gpu_memory_integration.c - Stage 7-B10 cross-module integration tests.
 *
 * Chain: unified HAL -> VA manager -> SMMU extension -> per-context parity.
 * Pure host test (fake backends); no device, no kernel.
 */
#include "../uke_gpu_memory.h"

#include <stdio.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

typedef struct _SMMU_FAKE {
    uke_u32 Writes;
    uke_u32 Clears;
    uke_u32 Invals;
    uke_u32 Syncs;
    int FailWrite;
    int FailClear;
    int FailInval;
    int FailSync;
} SMMU_FAKE;

typedef struct _PARITY_FAKE {
    uke_u32 Dummies;
    uke_u32 Reals;
} PARITY_FAKE;

/* index 0 = context id 0 (B), index 1 = context id 1 (A) */
static SMMU_FAKE g_S[2];
static PARITY_FAKE g_P[2];

/* ---------------- fake VA backend ---------------- */

static uke_status VaMap(uke_u64 Va, uke_u64 Pa, uke_u32 Pages, uke_u32 F, void *Ctx)
{ (void)Va; (void)Pa; (void)Pages; (void)F; (void)Ctx; return UKE_STATUS_SUCCESS; }
static uke_status VaUnmap(uke_u64 Va, uke_u32 Pages, void *Ctx)
{ (void)Va; (void)Pages; (void)Ctx; return UKE_STATUS_SUCCESS; }
static uke_status VaFlush(void *Ctx) { (void)Ctx; return UKE_STATUS_SUCCESS; }

static const UKE_VA_BACKEND g_VaBackend = {
    VaMap, VaUnmap, VaFlush, (uke_status (*)(uke_u64, uke_u32, void *))0, (void *)0
};

/* ---------------- fake SMMU backend (per-context via Ctx pointer) ---------------- */

static SMMU_FAKE *SF(void *Ctx) { return (SMMU_FAKE *)Ctx; }

static uke_status SmmuWrite(UKE_SMMU_DOMAIN *D, uke_u64 Iova, uke_u64 Pa,
                            uke_u64 Pte, void *Ctx)
{
    SMMU_FAKE *F = SF(Ctx);
    (void)D; (void)Iova; (void)Pa; (void)Pte;
    if (F->FailWrite) { F->FailWrite = 0; return UKE_STATUS_HARDWARE_FAULT; }
    F->Writes++;
    return UKE_STATUS_SUCCESS;
}
static uke_status SmmuClear(UKE_SMMU_DOMAIN *D, uke_u64 Iova, void *Ctx)
{
    SMMU_FAKE *F = SF(Ctx);
    (void)D; (void)Iova;
    if (F->FailClear) { F->FailClear = 0; return UKE_STATUS_HARDWARE_FAULT; }
    F->Clears++;
    return UKE_STATUS_SUCCESS;
}
static uke_status SmmuInval(UKE_SMMU_DOMAIN *D, uke_u64 Iova, uke_u64 Len, void *Ctx)
{
    SMMU_FAKE *F = SF(Ctx);
    (void)D; (void)Iova; (void)Len;
    if (F->FailInval) { F->FailInval = 0; return UKE_STATUS_HARDWARE_FAULT; }
    F->Invals++;
    return UKE_STATUS_SUCCESS;
}
static uke_status SmmuSync(UKE_SMMU_DOMAIN *D, void *Ctx)
{
    SMMU_FAKE *F = SF(Ctx);
    (void)D;
    if (F->FailSync) { F->FailSync = 0; return UKE_STATUS_HARDWARE_FAULT; }
    F->Syncs++;
    return UKE_STATUS_SUCCESS;
}

/* ---------------- fake parity backend (per-context via Ctx pointer) ---------------- */

static PARITY_FAKE *PF(void *Ctx) { return (PARITY_FAKE *)Ctx; }

static uke_status ParityDummy(void *Ctx, uke_u64 Va)
{ (void)Va; PF(Ctx)->Dummies++; return UKE_STATUS_SUCCESS; }
static uke_status ParityReal(void *Ctx, const UKE_GPU_CONTEXT_DISPATCH *D)
{ (void)D; PF(Ctx)->Reals++; return UKE_STATUS_SUCCESS; }
static uke_status ParityInsert(void *Ctx, uke_u32 *Seq)
{ (void)Ctx; *Seq = 1; return UKE_STATUS_SUCCESS; }
static uke_status ParityWait(void *Ctx, uke_u32 Seq, uke_u32 Timeout)
{ (void)Ctx; (void)Seq; (void)Timeout; return UKE_STATUS_SUCCESS; }

/* ---------------- helpers ---------------- */

#define DOM_BASE ((uke_u64)0x00400000)
#define DOM_SIZE ((uke_u64)0x00C00000)
#define DUMMY_VA ((uke_u64)0x303000)

static uke_status InitAll(void)
{
    memset(g_S, 0, sizeof(g_S));
    memset(g_P, 0, sizeof(g_P));
    return UkeMemSystemInit(&g_VaBackend);
}

static uke_status MakeCtx(uke_u32 Id, UKE_GPU_MEM_CONTEXT **Out)
{
    UKE_MEM_CONTEXT_CONFIG Cfg;
    static UKE_SMMU_BACKEND SB[2];
    static UKE_GPU_CONTEXT_BACKEND PB[2];
    UKE_SMMU_BACKEND *Sb = &SB[Id ? 1 : 0];
    UKE_GPU_CONTEXT_BACKEND *Pb = &PB[Id ? 1 : 0];

    Sb->WritePte = SmmuWrite;
    Sb->ClearPte = SmmuClear;
    Sb->TlbInvalidate = SmmuInval;
    Sb->TlbSync = SmmuSync;
    Sb->Ctx = &g_S[Id ? 1 : 0];

    Pb->SubmitDummy = ParityDummy;
    Pb->SubmitReal = ParityReal;
    Pb->FenceInsert = ParityInsert;
    Pb->FenceWait = ParityWait;
    Pb->Ctx = &g_P[Id ? 1 : 0];

    memset(&Cfg, 0, sizeof(Cfg));
    Cfg.ContextId = Id;
    Cfg.OwnerId = 100u + Id;
    Cfg.DummyVa = DUMMY_VA;
    Cfg.SmmuBase = DOM_BASE;
    Cfg.SmmuSize = DOM_SIZE;
    Cfg.SmmuBackend = Sb;
    Cfg.ParityBackend = Pb;
    return UkeMemContextCreate(&Cfg, Out);
}

static UKE_GPU_CONTEXT_DISPATCH MakeDispatch(void)
{
    UKE_GPU_CONTEXT_DISPATCH D;
    memset(&D, 0, sizeof(D));
    D.ShaderIova = 0x310000;
    D.ShaderInstrUnits = 2;
    D.GroupCountX = 1;
    D.LocalSizeX = 1;
    return D;
}

/* ---------------- tests ---------------- */

static void TestCreateAndAlloc(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Alloc = NULL, *B2 = NULL, *B3 = NULL;
    UKE_MEM_QUERY_INFO Q;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "create: system init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS && A != NULL, "create: context A");

    CHECK(UkeMemAlloc(A, 0x2000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Alloc) ==
          UKE_STATUS_SUCCESS && Alloc != NULL, "alloc: RW success");
    CHECK(Alloc->Size == 0x2000 && (Alloc->Va & 0xFFF) == 0, "alloc: aligned VA/size");
    CHECK(g_S[1].Writes == 1, "alloc: SMMU write pte called");

    CHECK(UkeMemQuery(A, Alloc->Va, &Q) == UKE_STATUS_SUCCESS &&
          Q.HasVaRange && Q.HasMapping && Q.VaOwner == A->VaOwner,
          "query: VA owner + mapping present");
    CHECK(Q.PhysAddr == 0x100000 && Q.Pte == UKE_SMMU_PTE_ATTR_DATA_RW,
          "query: PA and RW pte 0x743");
    CHECK(Q.State == UKE_SMMU_STATE_MAPPED, "query: MAPPED");

    CHECK(UkeMemAlloc(A, 0x1800, UKE_MEM_READ | UKE_MEM_WRITE, 0x200000, &B2) ==
          UKE_STATUS_SUCCESS && B2->Size == 0x2000, "alloc: size rounds to pages");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_EXEC, 0x300000, &B3) ==
          UKE_STATUS_SUCCESS, "alloc: RX success");
    CHECK(B3 != NULL && UkeMemQuery(A, B3->Va, &Q) == UKE_STATUS_SUCCESS &&
          Q.Pte == UKE_SMMU_PTE_ATTR_CODE_RX, "alloc: RX pte 0x7C3");
}

static void TestRollbackAndUnsupported(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Alloc = NULL;
    UKE_VA_STATS S0, S1;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "rollback: init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS, "rollback: context");

    UkeVaGetStats(&S0);
    g_S[1].FailWrite = 1;
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Alloc) ==
          UKE_STATUS_HARDWARE_FAULT, "rollback: SMMU map failure propagated");
    UkeVaGetStats(&S1);
    CHECK(S1.AllocBytes == S0.AllocBytes && S1.RangeCount == S0.RangeCount,
          "rollback: VA released after map failure");

    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ, 0x100000, &Alloc) ==
          UKE_STATUS_NOT_SUPPORTED, "unsupported: RO-only refused");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE | UKE_MEM_EXEC,
                      0x100000, &Alloc) == UKE_STATUS_NOT_SUPPORTED,
          "unsupported: RWX refused");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE | UKE_MEM_COHERENT,
                      0x100000, &Alloc) == UKE_STATUS_NOT_SUPPORTED,
          "unsupported: COHERENT variant refused");
}

static void TestFreeAndIsolation(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL, *B = NULL;
    UKE_GPU_MEM_ALLOC *AllocA = NULL, *AllocB = NULL;
    uke_u64 VaA = 0, VaB = 0;
    UKE_MEM_QUERY_INFO Q;
    UKE_SMMU_UNMAP_STAGE Stage = UKE_SMMU_STAGE_BEGIN;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "free: init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS, "free: ctx A");
    CHECK(MakeCtx(0, &B) == UKE_STATUS_SUCCESS, "free: ctx B");

    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &AllocA) ==
          UKE_STATUS_SUCCESS, "free: A alloc");
    CHECK(UkeMemAlloc(B, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x200000, &AllocB) ==
          UKE_STATUS_SUCCESS, "free: B alloc");
    CHECK(AllocA != NULL && AllocB != NULL && AllocA->Va != AllocB->Va,
          "isolation: distinct VA");
    VaA = AllocA->Va;
    VaB = AllocB->Va;

    CHECK(UkeMemFree(A, AllocA, &Stage) == UKE_STATUS_SUCCESS &&
          Stage == UKE_SMMU_STAGE_COMMIT, "free: A success (commit)");
    CHECK(UkeMemQuery(A, VaA, &Q) == UKE_STATUS_NOT_MAPPED, "free: A VA released");
    CHECK(UkeMemQuery(B, VaB, &Q) == UKE_STATUS_SUCCESS && Q.HasMapping,
          "isolation: B mapping unaffected by A free");
    CHECK(A->AllocCount == 0 && B->AllocCount == 1, "free: per-context alloc counts");

    CHECK(UkeMemContextDestroy(B) == UKE_STATUS_INVALID_STATE,
          "destroy: refused with outstanding allocation");
    CHECK(UkeMemFree(B, AllocB, &Stage) == UKE_STATUS_SUCCESS, "destroy: B free");
    CHECK(UkeMemContextDestroy(B) == UKE_STATUS_SUCCESS, "destroy: B after free");
    CHECK(UkeMemQuery(A, VaA, &Q) == UKE_STATUS_NOT_MAPPED,
          "destroy: A unaffected by B destroy");
}

static void TestUnmapFailures(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Alloc = NULL;
    UKE_MEM_QUERY_INFO Q;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "fail: init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS, "fail: context");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Alloc) ==
          UKE_STATUS_SUCCESS, "fail: alloc 1");

    g_S[1].FailInval = 1;
    CHECK(UkeMemFree(A, Alloc, NULL) == UKE_STATUS_HARDWARE_FAULT,
          "fail: invalidate failure propagated");
    CHECK(UkeMemQuery(A, Alloc->Va, &Q) == UKE_STATUS_SUCCESS &&
          Q.HasVaRange && Q.State == UKE_SMMU_STATE_PTE_INVALIDATED,
          "fail: VA retained, state PTE_INVALIDATED");
    CHECK(A->AllocCount == 1, "fail: allocation record retained");

    g_S[1].FailSync = 1;
    CHECK(UkeMemFree(A, Alloc, NULL) == UKE_STATUS_HARDWARE_FAULT,
          "fail: sync failure propagated");
    CHECK(A->Smmu.Faulted == 1, "fail: domain faulted");
    {
        UKE_GPU_MEM_ALLOC *A2 = NULL;
        CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x200000, &A2) ==
              UKE_STATUS_HARDWARE_FAULT, "fail: faulted context rejects alloc");
    }
}

static void TestDispatchParity(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL, *B = NULL;
    UKE_GPU_CONTEXT_DISPATCH D;
    UKE_MEM_CONTEXT_STATS St;
    int i;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "dispatch: init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS, "dispatch: ctx A");
    CHECK(MakeCtx(0, &B) == UKE_STATUS_SUCCESS, "dispatch: ctx B");

    for (i = 0; i < 4; i++) {
        D = MakeDispatch();
        CHECK(UkeMemDispatch(A, &D) == UKE_STATUS_SUCCESS, "dispatch: A step");
    }
    D = MakeDispatch();
    CHECK(UkeMemDispatch(B, &D) == UKE_STATUS_SUCCESS, "dispatch: B first");
    CHECK(g_P[1].Dummies == 2 && g_P[1].Reals == 4,
          "dispatch: A parity 2 dummy / 4 real");
    CHECK(g_P[0].Dummies == 0 && g_P[0].Reals == 1,
          "dispatch: B independent (0 dummy / 1 real)");
    CHECK(UkeMemGetStats(A, &St) == UKE_STATUS_SUCCESS &&
          St.ParitySubmits == 4 && St.ParityDummySubmits == 2 && St.AllocCount == 0,
          "dispatch: unified stats");
}

static void TestDestroyWithOutstandingAndRecreate(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Alloc = NULL;

    CHECK(InitAll() == UKE_STATUS_SUCCESS, "destroy: init");
    CHECK(MakeCtx(1, &A) == UKE_STATUS_SUCCESS, "destroy: ctx");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Alloc) ==
          UKE_STATUS_SUCCESS, "destroy: alloc");
    CHECK(UkeMemContextDestroy(A) == UKE_STATUS_INVALID_STATE,
          "destroy: refused while allocated");
    CHECK(UkeMemFree(A, Alloc, NULL) == UKE_STATUS_SUCCESS, "destroy: free alloc");
    CHECK(UkeMemContextDestroy(A) == UKE_STATUS_SUCCESS, "destroy: success after free");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== GPU memory HAL integration tests (7-B10) ===\n");
    TestCreateAndAlloc();
    TestRollbackAndUnsupported();
    TestFreeAndIsolation();
    TestUnmapFailures();
    TestDispatchParity();
    TestDestroyWithOutstandingAndRecreate();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
