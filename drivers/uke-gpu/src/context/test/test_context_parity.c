/* SPDX-License-Identifier: MIT */
/*
 * test_context_parity.c - Stage 7-C1 host tests for per-context parity.
 *
 * Proves:
 *  - parity (dummy insertion) is PER CONTEXT, not global;
 *  - interleaved contexts do not influence each other;
 *  - failure semantics: dummy failure keeps context usable, real/fence failure
 *    requires reset, reset restores fresh parity sequence.
 */
#include "../uke_gpu_context.h"

#include <stdio.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

/* ---------------- fake backend ---------------- */

#define EV_MAX 256

typedef struct _EVENT {
    uke_u32 ContextId;
    uke_u8  IsDummy;
    uke_u64 DummyVa;
    uke_u64 ShaderIova;
} EVENT;

static EVENT g_Events[EV_MAX];
static int g_EventCount;
static uke_u32 g_DummyCount;
static uke_u32 g_RealCount;
static uke_u32 g_FenceInserts;
static uke_u32 g_FenceWaits;
static uke_u32 g_NextSeq;
static int g_FailReal;
static int g_FailDummy;
static int g_FailFenceInsert;
static int g_FailFenceWait;

static void FakeReset(void)
{
    memset(g_Events, 0, sizeof(g_Events));
    g_EventCount = 0;
    g_DummyCount = 0;
    g_RealCount = 0;
    g_FenceInserts = 0;
    g_FenceWaits = 0;
    g_NextSeq = 100;
    g_FailReal = 0;
    g_FailDummy = 0;
    g_FailFenceInsert = 0;
    g_FailFenceWait = 0;
}

static void PushEvent(uke_u32 ContextId, uke_u8 IsDummy, uke_u64 DummyVa, uke_u64 ShaderIova)
{
    if (g_EventCount < EV_MAX) {
        g_Events[g_EventCount].ContextId = ContextId;
        g_Events[g_EventCount].IsDummy = IsDummy;
        g_Events[g_EventCount].DummyVa = DummyVa;
        g_Events[g_EventCount].ShaderIova = ShaderIova;
        g_EventCount++;
    }
}

/* Backend Ctx carries the context id for event attribution. */
static uke_u32 CtxId(void *Ctx)
{
    return (uke_u32)(uintptr_t)Ctx;
}

static uke_status FakeDummy(void *Ctx, uke_u64 DummyVa)
{
    if (g_FailDummy) { g_FailDummy = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_DummyCount++;
    PushEvent(CtxId(Ctx), 1, DummyVa, 0);
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeReal(void *Ctx, const UKE_GPU_CONTEXT_DISPATCH *D)
{
    if (g_FailReal) { g_FailReal = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_RealCount++;
    PushEvent(CtxId(Ctx), 0, 0, D->ShaderIova);
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeFenceInsert(void *Ctx, uke_u32 *Seq)
{
    (void)Ctx;
    if (g_FailFenceInsert) { g_FailFenceInsert = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_FenceInserts++;
    *Seq = g_NextSeq++;
    return UKE_STATUS_SUCCESS;
}

static uke_status FakeFenceWait(void *Ctx, uke_u32 Seq, uke_u32 TimeoutMs)
{
    (void)Ctx; (void)Seq; (void)TimeoutMs;
    if (g_FailFenceWait) { g_FailFenceWait = 0; return UKE_STATUS_HARDWARE_FAULT; }
    g_FenceWaits++;
    return UKE_STATUS_SUCCESS;
}

static UKE_GPU_CONTEXT_BACKEND BackendFor(uke_u32 Id)
{
    UKE_GPU_CONTEXT_BACKEND B;
    B.SubmitDummy = FakeDummy;
    B.SubmitReal = FakeReal;
    B.FenceInsert = FakeFenceInsert;
    B.FenceWait = FakeFenceWait;
    B.Ctx = (void *)(uintptr_t)Id;
    return B;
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

#define DUMMY_VA ((uke_u64)0x303000)

/* ---------------- tests ---------------- */

static void TestCreateDestroy(void)
{
    UKE_GPU_CONTEXT_STATE *A = NULL;
    UKE_GPU_CONTEXT_BACKEND B = BackendFor(1);

    CHECK(UkeContextSystemInit() == UKE_STATUS_SUCCESS, "init: system");
    CHECK(UkeContextCreate(1, 0, DUMMY_VA, &B, &A) == UKE_STATUS_SUCCESS && A != NULL,
          "init: create context A");
    CHECK(A->DispatchIndex == 0 && A->Submits == 0, "init: fresh counters");

    CHECK(UkeContextCreate(1, 0, DUMMY_VA, &B, &A) == UKE_STATUS_INVALID_PARAMETER,
          "init: duplicate id rejected");
    B.SubmitReal = NULL;
    CHECK(UkeContextCreate(2, 0, DUMMY_VA, &B, &A) == UKE_STATUS_INVALID_PARAMETER,
          "init: missing backend callback rejected");
    B = BackendFor(3);
    CHECK(UkeContextCreate(3, 0, DUMMY_VA + 1, &B, &A) == UKE_STATUS_INVALID_PARAMETER,
          "init: unaligned dummy VA rejected");
    CHECK(UkeContextCreate(4, 0, 0, &B, &A) == UKE_STATUS_INVALID_PARAMETER,
          "init: zero dummy VA rejected");

    CHECK(UkeContextCreate(5, 0, DUMMY_VA, &B, &A) == UKE_STATUS_SUCCESS, "init: create A2");
    CHECK(UkeContextDestroy(A) == UKE_STATUS_SUCCESS, "init: destroy A2");
    CHECK(UkeContextDestroy(A) == UKE_STATUS_INVALID_PARAMETER, "init: double destroy rejected");
}

static void TestPerContextParity(void)
{
    UKE_GPU_CONTEXT_STATE *A = NULL, *B = NULL;
    UKE_GPU_CONTEXT_BACKEND BA = BackendFor(1);
    UKE_GPU_CONTEXT_BACKEND BB = BackendFor(2);
    UKE_GPU_CONTEXT_DISPATCH D;
    int i;

    FakeReset();
    UkeContextSystemInit();
    CHECK(UkeContextCreate(1, 0, DUMMY_VA, &BA, &A) == UKE_STATUS_SUCCESS, "parity: ctx A");
    CHECK(UkeContextCreate(2, 0, DUMMY_VA, &BB, &B) == UKE_STATUS_SUCCESS, "parity: ctx B");

    /* A: 4 dispatches -> dummy before 2nd and 4th only (indices 1,3). */
    for (i = 0; i < 4; i++) {
        D = MakeDispatch();
        CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_SUCCESS, "parity: A dispatch");
    }
    CHECK(A->Submits == 4 && A->DummySubmits == 2 && A->DispatchIndex == 4,
          "parity: A dummy pattern 2/4");
    CHECK(g_DummyCount == 2 && g_RealCount == 4, "parity: backend counters A");

    /* Order check for A: real, dummy, real, real, dummy, real. */
    CHECK(g_EventCount == 6, "parity: A event count");
    CHECK(g_Events[0].IsDummy == 0 && g_Events[1].IsDummy == 1 &&
          g_Events[2].IsDummy == 0 && g_Events[3].IsDummy == 0 &&
          g_Events[4].IsDummy == 1 && g_Events[5].IsDummy == 0,
          "parity: A dummy positions correct");
    CHECK(g_Events[1].DummyVa == DUMMY_VA, "parity: dummy VA passed to backend");

    /* B starts fresh: its first dispatch must NOT get a dummy even though A is at 4. */
    FakeReset();
    B->DispatchIndex = 0;
    B->DummySubmits = 0;
    B->Submits = 0;
    D = MakeDispatch();
    CHECK(UkeContextDispatch(B, &D) == UKE_STATUS_SUCCESS, "parity: B first dispatch");
    CHECK(g_DummyCount == 0 && B->DummySubmits == 0,
          "parity: B independent of A's index");
}

static void TestInterleavedContexts(void)
{
    UKE_GPU_CONTEXT_STATE *A = NULL, *B = NULL;
    UKE_GPU_CONTEXT_BACKEND BA = BackendFor(1);
    UKE_GPU_CONTEXT_BACKEND BB = BackendFor(2);
    UKE_GPU_CONTEXT_DISPATCH D;
    int i;

    FakeReset();
    UkeContextSystemInit();
    UkeContextCreate(1, 0, DUMMY_VA, &BA, &A);
    UkeContextCreate(2, 0, DUMMY_VA, &BB, &B);

    /* Interleave: A0 B0 A1 B1 A2 B2 A3 B3 */
    for (i = 0; i < 4; i++) {
        D = MakeDispatch(); D.ShaderIova = 0x310000u + (uke_u32)i * 0x200u;
        CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_SUCCESS, "interleave: A step");
        D = MakeDispatch(); D.ShaderIova = 0x320000u + (uke_u32)i * 0x200u;
        CHECK(UkeContextDispatch(B, &D) == UKE_STATUS_SUCCESS, "interleave: B step");
    }
    CHECK(A->DispatchIndex == 4 && B->DispatchIndex == 4, "interleave: indices");
    CHECK(A->DummySubmits == 2 && B->DummySubmits == 2, "interleave: dummy counts");
    CHECK(g_DummyCount == 4 && g_RealCount == 8, "interleave: backend totals");

    /* Count events per context (dummy/real) to prove isolation. */
    {
        uke_u32 aDummy = 0, bDummy = 0, aReal = 0, bReal = 0;
        int k;
        for (k = 0; k < g_EventCount; k++) {
            if (g_Events[k].ContextId == 1) {
                if (g_Events[k].IsDummy) aDummy++; else aReal++;
            } else if (g_Events[k].ContextId == 2) {
                if (g_Events[k].IsDummy) bDummy++; else bReal++;
            }
        }
        CHECK(aDummy == 2 && aReal == 4 && bDummy == 2 && bReal == 4,
              "interleave: per-context event split independent");
    }
}

static void TestFence(void)
{
    UKE_GPU_CONTEXT_STATE *A = NULL;
    UKE_GPU_CONTEXT_BACKEND BA = BackendFor(1);
    UKE_GPU_CONTEXT_DISPATCH D;
    uke_u32 Seq = 0;

    FakeReset();
    UkeContextSystemInit();
    UkeContextCreate(1, 0, DUMMY_VA, &BA, &A);

    D = MakeDispatch();
    D.WaitFence = 1;
    D.FenceTimeoutMs = 100;
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_SUCCESS, "fence: dispatch with wait");
    CHECK(D.FenceSequenceOut != 0 && A->LastFence == D.FenceSequenceOut,
          "fence: sequence returned and recorded");
    CHECK(g_FenceInserts == 1 && g_FenceWaits == 1, "fence: backend counts");

    CHECK(UkeContextFenceInsert(A, &Seq) == UKE_STATUS_SUCCESS && Seq != 0,
          "fence: explicit insert");
    CHECK(UkeContextFenceWait(A, Seq, 50) == UKE_STATUS_SUCCESS, "fence: explicit wait");
    CHECK(A->LastFence == Seq, "fence: last fence updated");
}

static void TestFailures(void)
{
    UKE_GPU_CONTEXT_STATE *A = NULL;
    UKE_GPU_CONTEXT_BACKEND BA = BackendFor(1);
    UKE_GPU_CONTEXT_DISPATCH D;
    UKE_GPU_CONTEXT_STATE Snap;
    uke_u32 TmpSeq = 0;

    FakeReset();
    UkeContextSystemInit();
    UkeContextCreate(1, 0, DUMMY_VA, &BA, &A);

    /* real submit failure -> NEEDS_RESET, index unchanged, further dispatch refused */
    D = MakeDispatch();
    g_FailReal = 1;
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_HARDWARE_FAULT, "fail: real submit error");
    CHECK(A->DispatchIndex == 0 && (A->State & UKE_CONTEXT_STATE_NEEDS_RESET) != 0,
          "fail: index unchanged + needs reset");
    CHECK(UkeContextFenceInsert(A, &TmpSeq) == UKE_STATUS_INVALID_STATE,
          "fail: needs-reset context rejects operations");
    CHECK(UkeContextReset(A) == UKE_STATUS_SUCCESS && A->DispatchIndex == 0,
          "fail: reset restores context");
    D = MakeDispatch();
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_SUCCESS, "fail: dispatch after reset ok");

    /* dummy submit failure: no state pollution, retry works */
    CHECK(UkeContextReset(A) == UKE_STATUS_SUCCESS, "fail: reset before dummy test");
    UkeContextDispatch(A, &D);           /* index -> 1, next dispatch needs dummy */
    g_FailDummy = 1;
    D = MakeDispatch();
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_HARDWARE_FAULT, "fail: dummy submit error");
    CHECK(A->DispatchIndex == 1 && (A->State & UKE_CONTEXT_STATE_NEEDS_RESET) == 0,
          "fail: dummy failure keeps context usable");
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_SUCCESS, "fail: retry after dummy failure ok");

    /* fence insert failure after successful real submit -> NEEDS_RESET */
    CHECK(UkeContextReset(A) == UKE_STATUS_SUCCESS, "fail: reset before fence test");
    D = MakeDispatch();
    D.WaitFence = 1;
    g_FailFenceInsert = 1;
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_HARDWARE_FAULT, "fail: fence insert error");
    CHECK((A->State & UKE_CONTEXT_STATE_NEEDS_RESET) != 0, "fail: fence insert -> needs reset");

    /* fence wait failure -> NEEDS_RESET */
    CHECK(UkeContextReset(A) == UKE_STATUS_SUCCESS, "fail: reset before wait test");
    D = MakeDispatch();
    D.WaitFence = 1;
    g_FailFenceWait = 1;
    CHECK(UkeContextDispatch(A, &D) == UKE_STATUS_HARDWARE_FAULT, "fail: fence wait error");
    CHECK((A->State & UKE_CONTEXT_STATE_NEEDS_RESET) != 0, "fail: fence wait -> needs reset");

    /* state query reflects flags/failures */
    CHECK(UkeContextGetState(A, &Snap) == UKE_STATUS_SUCCESS &&
          (Snap.State & UKE_CONTEXT_STATE_NEEDS_RESET) != 0 &&
          Snap.Failures >= 4, "fail: query state copy");
}

static void TestParamsAndPool(void)
{
    UKE_GPU_CONTEXT_STATE *Ctx = NULL;
    UKE_GPU_CONTEXT_BACKEND B = BackendFor(1);
    UKE_GPU_CONTEXT_DISPATCH D;
    uke_u32 i;

    FakeReset();
    UkeContextSystemInit();
    UkeContextCreate(1, 0, DUMMY_VA, &B, &Ctx);

    D = MakeDispatch();
    D.ShaderIova = 0;
    CHECK(UkeContextDispatch(Ctx, &D) == UKE_STATUS_INVALID_PARAMETER,
          "param: zero shader rejected");
    D = MakeDispatch();
    D.ShaderInstrUnits = 0;
    CHECK(UkeContextDispatch(Ctx, &D) == UKE_STATUS_INVALID_PARAMETER,
          "param: zero instr units rejected");
    CHECK(UkeContextDispatch(Ctx, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "param: null dispatch rejected");
    CHECK(UkeContextDispatch(NULL, &D) == UKE_STATUS_INVALID_PARAMETER,
          "param: null context rejected");
    CHECK(UkeContextGetState(Ctx, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "param: null state out rejected");

    /* pool exhaustion: system has UKE_CONTEXT_MAX slots, 1 used */
    UkeContextSystemInit();
    for (i = 0; i < UKE_CONTEXT_MAX; i++) {
        UKE_GPU_CONTEXT_BACKEND BB = BackendFor(i + 1);
        UKE_GPU_CONTEXT_STATE *C = NULL;
        CHECK(UkeContextCreate(i + 1, 0, DUMMY_VA, &BB, &C) == UKE_STATUS_SUCCESS,
              "pool: create slot");
    }
    {
        UKE_GPU_CONTEXT_BACKEND BB = BackendFor(99);
        UKE_GPU_CONTEXT_STATE *C = NULL;
        CHECK(UkeContextCreate(99, 0, DUMMY_VA, &BB, &C) ==
              UKE_STATUS_INSUFFICIENT_RESOURCES, "pool: exhaustion rejected");
    }
}

int main(void)
{
    printf("=== per-context parity tests (7-C1) ===\n");
    TestCreateDestroy();
    TestPerContextParity();
    TestInterleavedContexts();
    TestFence();
    TestFailures();
    TestParamsAndPool();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
