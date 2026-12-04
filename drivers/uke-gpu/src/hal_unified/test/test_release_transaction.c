/* SPDX-License-Identifier: MIT */
/*
 * test_release_transaction.c - Stage 7-B11 audits:
 *   - per-stage failure injection of the release transaction (B11-C)
 *   - multi-context / domain isolation (B11-B)
 *   - capability downgrade guarantees (B11-A/D)
 *
 * Host only; fake backends; no device/kernel.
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
    uke_u32 Writes, Clears, Invals, Syncs;
    int FailClear, FailInval, FailSync;
} SMMU_FAKE;
typedef struct _PARITY_FAKE { uke_u32 Dummies, Reals; } PARITY_FAKE;

static SMMU_FAKE g_S[2];
static PARITY_FAKE g_P[2];

/* ---------- fake VA backend ---------- */
static uke_status VaMap(uke_u64 V, uke_u64 P, uke_u32 N, uke_u32 F, void *C)
{ (void)V;(void)P;(void)N;(void)F;(void)C; return UKE_STATUS_SUCCESS; }
static uke_status VaUnmap(uke_u64 V, uke_u32 N, void *C)
{ (void)V;(void)N;(void)C; return UKE_STATUS_SUCCESS; }
static uke_status VaFlush(void *C) { (void)C; return UKE_STATUS_SUCCESS; }
static const UKE_VA_BACKEND g_VaBackend = {
    (uke_status (*)(uke_u64, uke_u64, uke_u32, uke_u32, void *))VaMap,
    (uke_status (*)(uke_u64, uke_u32, void *))VaUnmap,
    VaFlush, (uke_status (*)(uke_u64, uke_u32, void *))0, (void *)0
};

/* ---------- fake SMMU backend ---------- */
static uke_status SmmuWrite(UKE_SMMU_DOMAIN *D, uke_u64 I, uke_u64 P, uke_u64 E, void *C)
{ (void)D;(void)I;(void)P;(void)E; ((SMMU_FAKE *)C)->Writes++; return UKE_STATUS_SUCCESS; }
static uke_status SmmuClear(UKE_SMMU_DOMAIN *D, uke_u64 I, void *C)
{ SMMU_FAKE *F=(SMMU_FAKE *)C;(void)D;(void)I;
  if (F->FailClear){F->FailClear=0;return UKE_STATUS_HARDWARE_FAULT;} F->Clears++; return UKE_STATUS_SUCCESS; }
static uke_status SmmuInval(UKE_SMMU_DOMAIN *D, uke_u64 I, uke_u64 L, void *C)
{ SMMU_FAKE *F=(SMMU_FAKE *)C;(void)D;(void)I;(void)L;
  if (F->FailInval){F->FailInval=0;return UKE_STATUS_HARDWARE_FAULT;} F->Invals++; return UKE_STATUS_SUCCESS; }
static uke_status SmmuSync(UKE_SMMU_DOMAIN *D, void *C)
{ SMMU_FAKE *F=(SMMU_FAKE *)C;(void)D;
  if (F->FailSync){F->FailSync=0;return UKE_STATUS_HARDWARE_FAULT;} F->Syncs++; return UKE_STATUS_SUCCESS; }

/* ---------- fake parity backend ---------- */
static uke_status PDummy(void *C, uke_u64 V){ (void)V; ((PARITY_FAKE*)C)->Dummies++; return UKE_STATUS_SUCCESS; }
static uke_status PReal(void *C, const UKE_GPU_CONTEXT_DISPATCH *D){ (void)D; ((PARITY_FAKE*)C)->Reals++; return UKE_STATUS_SUCCESS; }
static uke_status PIns(void *C, uke_u32 *S){ (void)C; *S=1; return UKE_STATUS_SUCCESS; }
static uke_status PWait(void *C, uke_u32 S, uke_u32 T){ (void)C;(void)S;(void)T; return UKE_STATUS_SUCCESS; }

/* ---------- helpers ---------- */
#define DOM_BASE ((uke_u64)0x00400000)
#define DOM_SIZE ((uke_u64)0x00C00000)
#define DUMMY_VA ((uke_u64)0x303000)

static UKE_SMMU_BACKEND g_SB[2];
static UKE_GPU_CONTEXT_BACKEND g_PB[2];

static void InitAll(void)
{
    memset(g_S, 0, sizeof(g_S));
    memset(g_P, 0, sizeof(g_P));
    memset(g_SB, 0, sizeof(g_SB));
    memset(g_PB, 0, sizeof(g_PB));
    (void)UkeMemSystemInit(&g_VaBackend);
}

static uke_status MakeCtx(uke_u32 Id, UKE_GPU_MEM_CONTEXT **Out)
{
    UKE_MEM_CONTEXT_CONFIG C;
    uke_u32 k = Id ? 1u : 0u;
    g_SB[k].WritePte = SmmuWrite; g_SB[k].ClearPte = SmmuClear;
    g_SB[k].TlbInvalidate = SmmuInval; g_SB[k].TlbSync = SmmuSync;
    g_SB[k].Ctx = &g_S[k];
    g_PB[k].SubmitDummy = PDummy; g_PB[k].SubmitReal = PReal;
    g_PB[k].FenceInsert = PIns; g_PB[k].FenceWait = PWait;
    g_PB[k].Ctx = &g_P[k];
    memset(&C, 0, sizeof(C));
    C.ContextId = Id; C.OwnerId = 100u + Id; C.DummyVa = DUMMY_VA;
    C.SmmuBase = DOM_BASE; C.SmmuSize = DOM_SIZE;
    C.SmmuBackend = &g_SB[k]; C.ParityBackend = &g_PB[k];
    return UkeMemContextCreate(&C, Out);
}

static UKE_GPU_CONTEXT_DISPATCH MakeDispatch(void)
{
    UKE_GPU_CONTEXT_DISPATCH D;
    memset(&D, 0, sizeof(D));
    D.ShaderIova = 0x310000; D.ShaderInstrUnits = 1;
    D.GroupCountX = 1; D.LocalSizeX = 1;
    return D;
}

/* ---------- A. release transaction stage-resume matrix ---------- */

static void TestClearFailureResume(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Al = NULL;
    UKE_MEM_QUERY_INFO Q;
    uke_u64 Va;

    InitAll();
    MakeCtx(1, &A);
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Al) ==
          UKE_STATUS_SUCCESS, "clear: alloc");
    Va = Al->Va;

    g_S[1].FailClear = 1;
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_HARDWARE_FAULT, "clear: failure propagated");
    CHECK(g_S[1].Clears == 0, "clear: stage not counted as done");
    CHECK(UkeMemQuery(A, Va, &Q) == UKE_STATUS_SUCCESS &&
          Q.State == UKE_SMMU_STATE_MAPPED, "clear: mapping stays MAPPED");
    CHECK(A->AllocCount == 1, "clear: allocation retained");

    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_SUCCESS, "clear: resume succeeds");
    CHECK(g_S[1].Clears == 1, "clear: clear executed exactly once (resume)");
    CHECK(UkeMemQuery(A, Va, &Q) == UKE_STATUS_NOT_MAPPED, "clear: VA released after commit");
    CHECK(A->AllocCount == 0, "clear: allocation record freed");
}

static void TestInvalidateFailureResume(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Al = NULL;
    UKE_MEM_QUERY_INFO Q;
    uke_u64 Va;

    InitAll();
    MakeCtx(1, &A);
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Al) ==
          UKE_STATUS_SUCCESS, "inval: alloc");
    Va = Al->Va;

    g_S[1].FailInval = 1;
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_HARDWARE_FAULT, "inval: failure propagated");
    CHECK(UkeMemQuery(A, Va, &Q) == UKE_STATUS_SUCCESS &&
          Q.State == UKE_SMMU_STATE_PTE_INVALIDATED, "inval: state PTE_INVALIDATED");
    CHECK(A->AllocCount == 1, "inval: allocation retained");

    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_SUCCESS, "inval: resume succeeds");
    CHECK(g_S[1].Clears == 1, "inval: begin not repeated on resume");
    CHECK(g_S[1].Invals == 1, "inval: invalidate done exactly once");
    CHECK(g_S[1].Syncs == 1, "inval: sync done once");
    CHECK(UkeMemQuery(A, Va, &Q) == UKE_STATUS_NOT_MAPPED, "inval: VA released");
}

static void TestSyncFailureFaulted(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Al = NULL, *Al2 = NULL;
    UKE_MEM_QUERY_INFO Q;
    uke_u64 Va;

    InitAll();
    MakeCtx(1, &A);
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Al) ==
          UKE_STATUS_SUCCESS, "sync: alloc");
    Va = Al->Va;
    g_S[1].FailSync = 1;
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_HARDWARE_FAULT, "sync: failure propagated");
    CHECK(A->Smmu.Faulted == 1, "sync: domain faulted");
    CHECK(UkeMemQuery(A, Va, &Q) == UKE_STATUS_SUCCESS && Q.HasVaRange,
          "sync: VA retained (not reusable)");
    CHECK(A->AllocCount == 1, "sync: allocation retained");
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_HARDWARE_FAULT,
          "sync: faulted domain rejects retry");
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x200000, &Al2) ==
          UKE_STATUS_HARDWARE_FAULT, "sync: faulted domain rejects new alloc");
    CHECK(UkeMemContextDestroy(A) == UKE_STATUS_INVALID_STATE,
          "sync: destroy blocked while transaction outstanding");
}

static void TestIdempotencyAndDuplicateOps(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL;
    UKE_GPU_MEM_ALLOC *Al = NULL;
    uke_u32 writes;

    InitAll();
    MakeCtx(1, &A);
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Al) ==
          UKE_STATUS_SUCCESS, "idem: alloc");
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_SUCCESS, "idem: free once");
    writes = g_S[1].Writes;
    CHECK(UkeMemFree(A, Al, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "idem: duplicate free rejected");
    CHECK(g_S[1].Writes == writes, "idem: duplicate free does not touch hardware");
    CHECK(UkeMemFree(A, NULL, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "idem: null alloc rejected");
}

/* ---------- B. context/domain isolation ---------- */

static void TestContextIsolation(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL, *B = NULL;
    UKE_GPU_MEM_ALLOC *AlA = NULL, *AlB = NULL;
    UKE_MEM_QUERY_INFO Q;
    uke_u64 VaB, VaA;

    InitAll();
    MakeCtx(1, &A);
    MakeCtx(0, &B);
    CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &AlA) ==
          UKE_STATUS_SUCCESS, "iso: A alloc");
    CHECK(UkeMemAlloc(B, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x200000, &AlB) ==
          UKE_STATUS_SUCCESS, "iso: B alloc");
    VaA = AlA->Va; VaB = AlB->Va;

    /* A cannot unmap B's VA through its own SMMU domain */
    CHECK(UkeSmmuExtUnmap(&A->Smmu, VaB, 0x1000, NULL) == UKE_STATUS_NOT_MAPPED,
          "iso: A domain cannot unmap B VA");
    /* Freeing B's allocation through A is rejected */
    CHECK(UkeMemFree(A, AlB, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "iso: A cannot free B allocation");
    CHECK(UkeMemQuery(B, VaB, &Q) == UKE_STATUS_SUCCESS && Q.HasMapping,
          "iso: B mapping still valid");
    /* A cannot spoof VA owner to free B's VA */
    {
        UKE_VA_ALLOC Va = {0};
        Va.Va = VaB; Va.Size = 0x1000; Va.Owner = A->VaOwner;
        CHECK(UkeVaFree(&Va) == UKE_STATUS_INVALID_PARAMETER,
              "iso: owner spoof rejected by VA manager");
        CHECK(UkeMemQuery(B, VaB, &Q) == UKE_STATUS_SUCCESS && Q.HasMapping,
              "iso: B mapping intact after owner spoof");
    }
    /* Destroy A does not disturb B */
    CHECK(UkeMemFree(A, AlA, NULL) == UKE_STATUS_SUCCESS, "iso: free A");
    CHECK(UkeMemContextDestroy(A) == UKE_STATUS_SUCCESS, "iso: destroy A");
    CHECK(UkeMemQuery(B, VaB, &Q) == UKE_STATUS_SUCCESS && Q.HasMapping,
          "iso: B unaffected by A destroy");
    CHECK(UkeMemQuery(B, VaA, &Q) == UKE_STATUS_NOT_MAPPED,
          "iso: A VA not visible in B context");
}

static void TestDummyDomainIsolation(void)
{
    UKE_SMMU_DOMAIN D1, D2;
    UKE_SMMU_MAPPING_INFO I;
    UKE_SMMU_BACKEND SB1, SB2;

    InitAll();
    memset(&SB1, 0, sizeof(SB1));
    SB1.WritePte = SmmuWrite; SB1.ClearPte = SmmuClear;
    SB1.TlbInvalidate = SmmuInval; SB1.TlbSync = SmmuSync; SB1.Ctx = &g_S[0];
    SB2 = SB1; SB2.Ctx = &g_S[1];

    CHECK(UkeSmmuExtInitDomain(&D1, 10, 0x300000, 0x100000, &SB1) == UKE_STATUS_SUCCESS,
          "dummy-iso: domain1");
    CHECK(UkeSmmuExtInitDomain(&D2, 11, 0x300000, 0x100000, &SB2) == UKE_STATUS_SUCCESS,
          "dummy-iso: domain2");
    CHECK(UkeSmmuExtMap(&D1, DUMMY_VA, 0x100000, 0x1000,
                        UKE_SMMU_READ | UKE_SMMU_EXEC) == UKE_STATUS_SUCCESS,
          "dummy-iso: map dummy in domain1");
    CHECK(UkeSmmuExtQueryMapping(&D2, DUMMY_VA, &I) == UKE_STATUS_NOT_MAPPED,
          "dummy-iso: not visible in domain2");
    CHECK(UkeSmmuExtMap(&D2, DUMMY_VA, 0x200000, 0x1000,
                        UKE_SMMU_READ | UKE_SMMU_EXEC) == UKE_STATUS_SUCCESS,
          "dummy-iso: domain2 independent mapping allowed");
    CHECK(UkeSmmuExtUnmap(&D1, DUMMY_VA, 0x1000, NULL) == UKE_STATUS_SUCCESS,
          "dummy-iso: unmap domain1");
    CHECK(UkeSmmuExtQueryMapping(&D2, DUMMY_VA, &I) == UKE_STATUS_SUCCESS,
          "dummy-iso: domain2 mapping unaffected");
}

/* ---------- C. capability downgrade guarantees ---------- */

static void TestCapabilityDowngrade(void)
{
    uke_u64 Pte = 0;
    UKE_GPU_MEM_CONTEXT *A = NULL;

    InitAll();
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ, &Pte) == UKE_STATUS_NOT_SUPPORTED,
          "cap: RO-only NOT_SUPPORTED");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_EXEC, &Pte) ==
          UKE_STATUS_NOT_SUPPORTED, "cap: RWX NOT_SUPPORTED");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE | UKE_SMMU_COHERENT, &Pte) ==
          UKE_STATUS_NOT_SUPPORTED, "cap: COHERENT NOT_SUPPORTED");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_WRITE, &Pte) == UKE_STATUS_SUCCESS &&
          Pte == UKE_SMMU_PTE_ATTR_DATA_RW, "cap: RW 0x743 allowed");
    CHECK(UkeSmmuExtPteEncode(UKE_SMMU_READ | UKE_SMMU_EXEC, &Pte) == UKE_STATUS_SUCCESS &&
          Pte == UKE_SMMU_PTE_ATTR_CODE_RX, "cap: RX 0x7C3 allowed");

    MakeCtx(1, &A);
    {
        UKE_GPU_MEM_ALLOC *Al = NULL;
        CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ, 0x100000, &Al) ==
              UKE_STATUS_NOT_SUPPORTED, "cap: unified HAL propagates NOT_SUPPORTED");
        CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE | UKE_MEM_EXEC,
                          0x100000, &Al) == UKE_STATUS_NOT_SUPPORTED,
              "cap: unified HAL refuses RWX");
    }
    /* success path never reports unverified capability as verified */
    {
        UKE_GPU_MEM_ALLOC *Al = NULL;
        CHECK(UkeMemAlloc(A, 0x1000, UKE_MEM_READ | UKE_MEM_WRITE, 0x100000, &Al) ==
              UKE_STATUS_SUCCESS, "cap: supported RW path still works");
    }
}

/* ---------- D. dispatch parity isolation under integration ---------- */

static void TestParityIsolationIntegration(void)
{
    UKE_GPU_MEM_CONTEXT *A = NULL, *B = NULL;
    UKE_GPU_CONTEXT_DISPATCH D;

    InitAll();
    MakeCtx(1, &A);
    MakeCtx(0, &B);
    D = MakeDispatch(); (void)UkeMemDispatch(A, &D);
    D = MakeDispatch(); (void)UkeMemDispatch(A, &D);
    D = MakeDispatch(); (void)UkeMemDispatch(B, &D);
    CHECK(g_P[1].Dummies == 1 && g_P[1].Reals == 2, "parity-iso: A 1/2");
    CHECK(g_P[0].Dummies == 0 && g_P[0].Reals == 1, "parity-iso: B starts fresh");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== release transaction / isolation audit (7-B11) ===\n");
    TestClearFailureResume();
    TestInvalidateFailureResume();
    TestSyncFailureFaulted();
    TestIdempotencyAndDuplicateOps();
    TestContextIsolation();
    TestDummyDomainIsolation();
    TestCapabilityDowngrade();
    TestParityIsolationIntegration();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
