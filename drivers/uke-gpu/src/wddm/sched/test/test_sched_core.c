/* SPDX-License-Identifier: MIT */
/*
 * test_sched_core.c - Stage 7-C3: host unit tests for Fence + Submit cores.
 */
#include "../uke_fence_core.h"
#include "../uke_submit_core.h"

#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

/* ---------------- fence fake backend ---------------- */

typedef struct _FAKE_FENCE {
    UKE_FENCE *F;
    int Mode;              /* 0 = success + signal, 1 = timeout, 2 = error */
    int WaitCalls;
    uke_u64 LastSeq;
} FAKE_FENCE;

static uke_status FFenceWait(void *Ctx, uke_u64 Seq, uke_u32 TimeoutMs)
{
    FAKE_FENCE *F = (FAKE_FENCE *)Ctx;
    (void)TimeoutMs;
    F->WaitCalls++;
    F->LastSeq = Seq;
    if (F->Mode == 1) { return UKE_STATUS_TIMEOUT; }
    if (F->Mode == 2) { return (uke_status)-700; }
    if (F->F != (UKE_FENCE *)0) { (void)UkeFenceSignal(F->F, Seq); }
    return UKE_STATUS_SUCCESS;
}

static void FenceSetup(FAKE_FENCE *F, UKE_FENCE **Out)
{
    UKE_FENCE_BACKEND B;
    memset(F, 0, sizeof(*F));
    B.Ctx = F;
    B.Wait = FFenceWait;
    (void)UkeFenceCoreInit(&B);
    F->F = (UKE_FENCE *)0;
    if (Out != (UKE_FENCE **)0) {
        (void)UkeFenceCreate(1, Out);
        F->F = *Out;
    }
}

/* ---------------- submit fake backend ---------------- */

#define FAKE_RES_MAX 8

typedef struct _FAKE_SUB {
    UKE_SUBMIT_QUEUE *Queue;
    UKE_FENCE *Fence;
    int SubmitFail;
    int WaitMode;              /* 0 success, 1 timeout, 2 error */
    int SubmitCount;
    int WaitCount;
    int TdrCount;
    uke_u32 LastContext;
    uke_u32 LastResourceCount;
    uke_u64 LastFenceSeq;
    uke_u32 LastSubmissionId;
    int Refs[FAKE_RES_MAX];
    int Order[16];
    int OrderCount;
    /* reentrancy probes */
    int ProbeRunNext;
    int ProbeCancelActive;
    int ProbeRunStatus;
    int ProbeCancelStatus;
    uke_u32 ActiveIdProbe;
} FAKE_SUB;

static void SubOrder(FAKE_SUB *F, int Tag)
{
    if (F->OrderCount < 16) { F->Order[F->OrderCount++] = Tag; }
}

static uke_status FSubSubmit(void *Ctx, uke_u32 ContextId, void *const *Resources,
                             uke_u32 ResourceCount, uke_u64 FenceSeq)
{
    FAKE_SUB *F = (FAKE_SUB *)Ctx;
    (void)Resources;
    F->SubmitCount++;
    F->LastContext = ContextId;
    F->LastResourceCount = ResourceCount;
    F->LastFenceSeq = FenceSeq;
    SubOrder(F, 1);
    if (F->SubmitFail) { return (uke_status)-800; }
    return UKE_STATUS_SUCCESS;
}

static uke_status FSubWait(void *Ctx, uke_u64 FenceSeq, uke_u32 TimeoutMs)
{
    FAKE_SUB *F = (FAKE_SUB *)Ctx;
    (void)TimeoutMs;
    F->WaitCount++;
    SubOrder(F, 2);
    if (F->ProbeRunNext && F->Queue != (UKE_SUBMIT_QUEUE *)0) {
        F->ProbeRunStatus = UkeSubmitRunNext(F->Queue, 10);
        F->ProbeRunNext = 0;
    }
    if (F->ProbeCancelActive && F->Queue != (UKE_SUBMIT_QUEUE *)0) {
        F->ProbeCancelStatus = UkeSubmitCancel(F->Queue, F->ActiveIdProbe);
        F->ProbeCancelActive = 0;
    }
    if (F->WaitMode == 1) { return UKE_STATUS_TIMEOUT; }
    if (F->WaitMode == 2) { return (uke_status)-801; }
    if (F->Fence != (UKE_FENCE *)0) { (void)UkeFenceSignal(F->Fence, FenceSeq); }
    return UKE_STATUS_SUCCESS;
}

static void FSubRetain(void *Ctx, void *Resource)
{
    FAKE_SUB *F = (FAKE_SUB *)Ctx;
    int idx = (int)(size_t)Resource;
    if (idx >= 0 && idx < FAKE_RES_MAX) { F->Refs[idx]++; }
}

static void FSubRelease(void *Ctx, void *Resource)
{
    FAKE_SUB *F = (FAKE_SUB *)Ctx;
    int idx = (int)(size_t)Resource;
    if (idx >= 0 && idx < FAKE_RES_MAX && F->Refs[idx] > 0) { F->Refs[idx]--; }
}

static uke_status FTdrNotify(void *Ctx, uke_u32 SubmissionId, uke_status Error)
{
    FAKE_SUB *F = (FAKE_SUB *)Ctx;
    (void)Error;
    F->TdrCount++;
    F->LastSubmissionId = SubmissionId;
    return UKE_STATUS_SUCCESS;
}

/* ---------------- fence tests ---------------- */

static void TestFenceBasic(void)
{
    FAKE_FENCE FF;
    UKE_FENCE *A = NULL, *B = NULL;
    UKE_FENCE_BACKEND Bad;
    UKE_FENCE_STATE St;
    UKE_FENCE_STATE State = UKE_FENCE_UNSIGNALLED;
    uke_u64 v1 = 0, v2 = 0, sign = 0, next = 0;
    uke_u32 epoch = 0;
    uke_status err = 0;

    memset(&FF, 0, sizeof(FF));
    memset(&Bad, 0, sizeof(Bad));
    CHECK(UkeFenceCoreInit(&Bad) == UKE_STATUS_INVALID_PARAMETER, "fence init: null backend rejected");
    FenceSetup(&FF, &A);
    CHECK(A != NULL, "fence create: success");
    CHECK(UkeFenceQuery(A, &St, &sign, &next, &epoch, &err) == UKE_STATUS_SUCCESS &&
          St == UKE_FENCE_UNSIGNALLED && sign == next && epoch >= 1, "fence create: fields/epoch");
    CHECK(UkeFenceAllocValue(A, &v1) == UKE_STATUS_SUCCESS && v1 > sign, "fence alloc: first value");
    CHECK(UkeFenceAllocValue(A, &v2) == UKE_STATUS_SUCCESS && v2 > v1, "fence alloc: monotonic");
    CHECK(UkeFenceSignal(A, v1) == UKE_STATUS_SUCCESS &&
          UkeFenceWait(A, v1, 10) == UKE_STATUS_SUCCESS, "fence signal+wait: completed");
    CHECK(UkeFenceSignal(A, v1) == UKE_STATUS_SUCCESS, "fence signal: idempotent");
    CHECK(UkeFenceSignal(A, v2 + 10) == UKE_STATUS_INVALID_PARAMETER,
          "fence signal: unassigned value rejected");
    CHECK(UkeFenceSignal(A, 0) == UKE_STATUS_INVALID_PARAMETER,
          "fence signal: 0 rejected");
    FF.Mode = 1;
    CHECK(UkeFenceWait(A, v2, 10) == UKE_STATUS_TIMEOUT && FF.WaitCalls == 1,
          "fence wait: pending/timeout path (backend timeout)");
    CHECK(UkeFenceWait(A, v2, 10) == UKE_STATUS_TIMEOUT && FF.WaitCalls == 2,
          "fence wait: still pending");

    /* backend signals during wait */
    FF.Mode = 0;
    CHECK(UkeFenceWait(A, v2, 10) == UKE_STATUS_SUCCESS && FF.WaitCalls == 3,
          "fence wait: backend signal completes wait");

    CHECK(UkeFenceCreate(2, &B) == UKE_STATUS_SUCCESS && B != NULL && B->Id != A->Id,
          "fence create: second independent fence");
    {
        uke_u64 vb = 0;
        CHECK(UkeFenceAllocValue(B, &vb) == UKE_STATUS_SUCCESS &&
              vb > sign && UkeFenceWait(B, vb, 5) != UKE_STATUS_SUCCESS,
              "fence independence: B not satisfied by A");
        (void)UkeFenceDestroy(B);
    }
    CHECK(UkeFenceSignal(A, v2) == UKE_STATUS_SUCCESS, "fence signal: latest value");
    CHECK(UkeFenceQuery(A, &State, NULL, NULL, NULL, NULL) == UKE_STATUS_SUCCESS &&
          State == UKE_FENCE_SIGNALLED, "fence query: SIGNALLED");
    CHECK(UkeFenceRetain(A) == UKE_STATUS_SUCCESS && A->RefCount == 2, "fence retain");
    CHECK(UkeFenceDestroy(A) == UKE_STATUS_INVALID_STATE, "fence destroy: ref blocked");
    CHECK(UkeFenceRelease(A) == UKE_STATUS_SUCCESS && UkeFenceDestroy(A) == UKE_STATUS_SUCCESS,
          "fence destroy: after release");
    CHECK(UkeFenceDestroy(A) == UKE_STATUS_INVALID_PARAMETER, "fence destroy: double destroy rejected");
}

static void TestFenceErrorAndReset(void)
{
    FAKE_FENCE FF;
    UKE_FENCE *A = NULL, *B = NULL;
    uke_u64 v = 0, v2 = 0;
    uke_u64 oldBase = 0;

    FenceSetup(&FF, &A);
    (void)UkeFenceAllocValue(A, &v);
    CHECK(UkeFenceMarkError(A, UKE_STATUS_HARDWARE_FAULT) == UKE_STATUS_SUCCESS &&
          UkeFenceWait(A, v, 10) == UKE_STATUS_HARDWARE_FAULT, "fence error: wait fails");
    CHECK(UkeFenceSignal(A, v) == UKE_STATUS_HARDWARE_FAULT, "fence error: signal fails");
    (void)UkeFenceDestroy(A);   /* allow cleanup despite error state */

    /* reset epoch */
    FenceSetup(&FF, &A);
    (void)UkeFenceAllocValue(A, &oldBase);
    (void)UkeFenceCreate(1, &B);
    CHECK(UkeFenceDeviceReset() == UKE_STATUS_SUCCESS, "fence reset: success");
    CHECK(UkeFenceWait(A, oldBase, 10) == UKE_STATUS_INVALID_STATE,
          "fence reset: old value invalid");
    CHECK(UkeFenceSignal(A, oldBase) == UKE_STATUS_INVALID_STATE,
          "fence reset: old signal rejected");
    CHECK(UkeFenceAllocValue(A, &v2) == UKE_STATUS_SUCCESS && v2 > oldBase,
          "fence reset: new values from new epoch");
    CHECK(UkeFenceWait(A, v2, 10) == UKE_STATUS_SUCCESS, "fence reset: new value waitable");
}

static void TestFenceParams(void)
{
    FAKE_FENCE FF;
    UKE_FENCE *A = NULL;
    UKE_FENCE *Pool[UKE_FENCE_MAX];
    uke_u32 i;
    int created = 0;

    FenceSetup(&FF, &A);
    CHECK(UkeFenceAllocValue(NULL, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "fence params: null alloc rejected");
    CHECK(UkeFenceAllocValue(A, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "fence params: null seq rejected");
    CHECK(UkeFenceSignal(NULL, 1) == UKE_STATUS_INVALID_PARAMETER, "fence params: null signal rejected");
    CHECK(UkeFenceWait(NULL, 1, 1) == UKE_STATUS_INVALID_PARAMETER, "fence params: null wait rejected");
    CHECK(UkeFenceCreate(1, NULL) == UKE_STATUS_INVALID_PARAMETER, "fence params: null out rejected");
    CHECK(UkeFenceQuery(A, NULL, NULL, NULL, NULL, NULL) == UKE_STATUS_SUCCESS,
          "fence params: query null outputs allowed");

    (void)UkeFenceDestroy(A);
    for (i = 0; i < UKE_FENCE_MAX; i++) {
        if (UkeFenceCreate(1, &Pool[i]) == UKE_STATUS_SUCCESS) { created++; }
    }
    CHECK(created == (int)UKE_FENCE_MAX, "fence pool: all slots creatable");
    CHECK(UkeFenceCreate(1, &Pool[0]) == UKE_STATUS_INSUFFICIENT_RESOURCES,
          "fence pool: exhaustion rejected");
}

/* ---------------- submit tests ---------------- */

static void SubmitSetup(FAKE_SUB *FS, FAKE_FENCE *FF, UKE_SUBMIT_QUEUE *Q)
{
    UKE_FENCE *F = NULL;
    UKE_SUBMIT_BACKEND B;
    memset(FS, 0, sizeof(*FS));
    FenceSetup(FF, &F);
    B.Ctx = FS;
    B.Submit = FSubSubmit;
    B.WaitFence = FSubWait;
    B.ResourceRetain = FSubRetain;
    B.ResourceRelease = FSubRelease;
    B.TdrNotify = FTdrNotify;
    FS->Fence = F;
    FS->Queue = Q;
    (void)UkeSubmitQueueInit(Q, &B, F);
}

static void TestSubmitBasic(void)
{
    FAKE_SUB FS;
    FAKE_FENCE FF;
    UKE_SUBMIT_QUEUE Q;
    UKE_SUBMIT_STATS Stats;
    uke_u32 id = 0, id2 = 0;
    UKE_SUBMIT_STATE St;
    uke_u64 seq = 0;
    void *Res[2];
    UKE_SUBMIT_BACKEND Bad;

    memset(&Bad, 0, sizeof(Bad));
    memset(&Q, 0, sizeof(Q));
    SubmitSetup(&FS, &FF, &Q);
    CHECK(UkeSubmitQueueInit(&Q, &Bad, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "submit init: bad backend rejected");

    Res[0] = (void *)(size_t)1;
    Res[1] = (void *)(size_t)2;
    CHECK(UkeSubmitEnqueue(&Q, 3, Res, 2, &id) == UKE_STATUS_SUCCESS && id != 0,
          "submit enqueue: success");
    CHECK(FS.Refs[1] == 1 && FS.Refs[2] == 1, "submit enqueue: resources retained");
    CHECK(UkeSubmitQuery(&Q, id, &St, &seq, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_QUEUED && seq > 0, "submit query: QUEUED + fence");
    CHECK(UkeSubmitEnqueue(&Q, 3, Res, 2, &id2) == UKE_STATUS_SUCCESS && id2 > id,
          "submit enqueue: second id monotonic");

    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_SUCCESS, "submit run: success");
    CHECK(FS.SubmitCount == 1 && FS.WaitCount == 1 && FS.LastContext == 3 &&
          FS.LastResourceCount == 2, "submit run: backend called correctly");
    CHECK(FS.Refs[1] == 1 && FS.Refs[2] == 1, "submit run: first refs released, second retained");
    CHECK(UkeSubmitQuery(&Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_COMPLETED, "submit query: COMPLETED");

    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_SUCCESS &&
          UkeSubmitQuery(&Q, id2, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_COMPLETED, "submit run: FIFO second completed");
    CHECK(FS.Refs[1] == 0 && FS.Refs[2] == 0, "submit run: all refs released");
    CHECK(UkeSubmitGetStats(&Q, &Stats) == UKE_STATUS_SUCCESS &&
          Stats.Completed == 2 && Stats.TotalEnqueued == 2 && Stats.Queued == 0,
          "submit stats: completed counts");
}

static void TestSubmitFailures(void)
{
    FAKE_SUB FS;
    FAKE_FENCE FF;
    UKE_SUBMIT_QUEUE Q;
    UKE_SUBMIT_STATE St;
    uke_u32 id = 0;
    void *Res[1];
    UKE_SUBMIT_STATS Stats;

    /* submit failure */
    SubmitSetup(&FS, &FF, &Q);
    Res[0] = (void *)(size_t)1;
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    FS.SubmitFail = 1;
    CHECK(UkeSubmitRunNext(&Q, 50) == (uke_status)-800, "submit fail: propagated");
    CHECK(UkeSubmitQuery(&Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_FAILED, "submit fail: state FAILED");
    CHECK(FS.Refs[1] == 0, "submit fail: resources released");
    CHECK(FS.TdrCount == 0, "submit fail: no TDR on submit error");
    CHECK(UkeSubmitGetStats(&Q, &Stats) == UKE_STATUS_SUCCESS && Stats.Failed == 1,
          "submit fail: stats");

    /* wait timeout -> TDR notify */
    SubmitSetup(&FS, &FF, &Q);
    FS.WaitMode = 1;
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    FS.ActiveIdProbe = id;
    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_TIMEOUT, "submit timeout: propagated");
    CHECK(FS.TdrCount == 1 && FS.LastSubmissionId == id, "submit timeout: TDR notified");
    CHECK(FS.Refs[1] == 0, "submit timeout: resources released");
    CHECK(UkeSubmitQuery(&Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_FAILED, "submit timeout: state FAILED");

    /* cancel queued */
    SubmitSetup(&FS, &FF, &Q);
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    CHECK(UkeSubmitCancel(&Q, id) == UKE_STATUS_SUCCESS && FS.Refs[1] == 0,
          "submit cancel: queued cancelled + refs released");
    CHECK(UkeSubmitQuery(&Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_CANCELLED, "submit cancel: state CANCELLED");
    CHECK(UkeSubmitCancel(&Q, id) == UKE_STATUS_INVALID_STATE, "submit cancel: double rejected");
    CHECK(UkeSubmitCancel(&Q, 9999) == UKE_STATUS_NOT_FOUND, "submit cancel: unknown id");
}

static void TestSubmitQueueLimitsAndProbes(void)
{
    FAKE_SUB FS;
    FAKE_FENCE FF;
    UKE_SUBMIT_QUEUE Q;
    uke_u32 ids[UKE_SUBMIT_MAX];
    uke_u32 id = 0;
    void *Res[1];
    UKE_SUBMIT_STATE St;

    /* queue full */
    SubmitSetup(&FS, &FF, &Q);
    Res[0] = (void *)(size_t)0;
    for (uke_u32 i = 0; i < UKE_SUBMIT_MAX; i++) {
        CHECK(UkeSubmitEnqueue(&Q, 1, Res, 1, &ids[i]) == UKE_STATUS_SUCCESS,
              "submit depth: enqueue within limit");
    }
    CHECK(UkeSubmitEnqueue(&Q, 1, Res, 1, &id) == UKE_STATUS_INSUFFICIENT_RESOURCES,
          "submit depth: overflow rejected");
    for (uke_u32 i = 0; i < UKE_SUBMIT_MAX; i++) {
        CHECK(UkeSubmitCancel(&Q, ids[i]) == UKE_STATUS_SUCCESS, "submit depth: cancel queued");
    }

    /* reentrant probes: RunNext while active -> INVALID_STATE; Cancel active -> INVALID_STATE */
    SubmitSetup(&FS, &FF, &Q);
    Res[0] = (void *)(size_t)1;
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    FS.ProbeRunNext = 1;
    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_SUCCESS &&
          FS.ProbeRunStatus == UKE_STATUS_INVALID_STATE,
          "submit probe: second RunNext while active rejected");

    SubmitSetup(&FS, &FF, &Q);
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    FS.ProbeCancelActive = 1;
    FS.ActiveIdProbe = id;
    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_SUCCESS &&
          FS.ProbeCancelStatus == UKE_STATUS_INVALID_STATE,
          "submit probe: cancel active rejected");

    /* run-next with empty queue */
    CHECK(UkeSubmitRunNext(&Q, 50) == UKE_STATUS_NOT_FOUND, "submit: empty queue");

    /* reset with queued entries */
    SubmitSetup(&FS, &FF, &Q);
    (void)UkeSubmitEnqueue(&Q, 1, Res, 1, &id);
    CHECK(UkeSubmitOnDeviceReset(&Q) == UKE_STATUS_SUCCESS &&
          UkeSubmitQuery(&Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_CANCELLED, "submit reset: queued -> CANCELLED");
    CHECK(FS.Refs[1] == 0, "submit reset: refs released");
}

static void TestSubmitParamsAndReuse(void)
{
    FAKE_SUB FS;
    FAKE_FENCE FF;
    UKE_SUBMIT_QUEUE Q;
    uke_u32 id = 0;
    void *Res[1];
    UKE_SUBMIT_STATS Stats;

    SubmitSetup(&FS, &FF, &Q);
    Res[0] = (void *)(size_t)1;
    CHECK(UkeSubmitEnqueue(NULL, 1, Res, 1, &id) == UKE_STATUS_INVALID_PARAMETER,
          "submit params: null queue");
    CHECK(UkeSubmitEnqueue(&Q, 1, Res, 1, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "submit params: null id out");
    CHECK(UkeSubmitEnqueue(&Q, 1, Res, UKE_SUBMIT_MAX_RESOURCES + 1, &id) ==
          UKE_STATUS_INVALID_PARAMETER, "submit params: too many resources");
    CHECK(UkeSubmitEnqueue(&Q, 1, NULL, 1, &id) == UKE_STATUS_INVALID_PARAMETER,
          "submit params: null resources with count");
    CHECK(UkeSubmitEnqueue(&Q, 1, NULL, 0, &id) == UKE_STATUS_SUCCESS,
          "submit params: zero resources allowed");
    CHECK(UkeSubmitRunNext(&Q, 10) == UKE_STATUS_SUCCESS, "submit params: zero-resource run");

    /* slot reuse: run more than UKE_SUBMIT_MAX sequentially */
    for (int i = 0; i < (int)UKE_SUBMIT_MAX + 2; i++) {
        CHECK(UkeSubmitEnqueue(&Q, 1, Res, 1, &id) == UKE_STATUS_SUCCESS &&
              UkeSubmitRunNext(&Q, 10) == UKE_STATUS_SUCCESS,
              "submit reuse: enqueue+run cycle");
    }
    CHECK(FS.Refs[1] == 0, "submit reuse: refs balanced");
    CHECK(UkeSubmitGetStats(&Q, &Stats) == UKE_STATUS_SUCCESS &&
          Stats.Completed == (uke_u32)(UKE_SUBMIT_MAX + 3),
          "submit reuse: stats completed count");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== Fence/Submit core tests (7-C3) ===\n");
    TestFenceBasic();
    TestFenceErrorAndReset();
    TestFenceParams();
    TestSubmitBasic();
    TestSubmitFailures();
    TestSubmitQueueLimitsAndProbes();
    TestSubmitParamsAndReuse();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
