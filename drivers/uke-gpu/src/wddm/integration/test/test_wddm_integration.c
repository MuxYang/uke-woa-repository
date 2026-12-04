/* SPDX-License-Identifier: MIT */
/*
 * test_wddm_integration.c - Stage 7-C5: cross-module integration tests.
 *
 * Modules: Allocation core (C2) + Fence/Submit core (C3) + Fault/TDR core (C4).
 * Pure host; all hardware semantics are fake backends.
 *
 * Integration contract under test:
 *   - submissions hold allocation fence-refs until completion/failure/cancel;
 *   - allocation destroy is blocked by fence refs;
 *   - submission completion/failure releases refs exactly once;
 *   - timeout -> TDR fault record -> engine reset -> restart -> fences re-armed;
 *   - device reset cancels queued submissions and invalidates old fences;
 *   - allocation teardown keeps cache-maintenance ordering (B9-5 C1 semantics).
 */
#include "../../alloc/uke_alloc_core.h"
#include "../../sched/uke_fence_core.h"
#include "../../sched/uke_submit_core.h"
#include "../../fault/uke_fault_core.h"

#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

/* ---------------- fake allocation backend ---------------- */

typedef struct _FAKE_ALLOC {
    uke_u64 NextVa, NextPa;
    int MapFail, UnmapFail, CacheFail, VaFreeFail, PaFreeFail;
    int MapCount, UnmapCount, CacheCount, VaFreeCount, PaFreeCount;
} FAKE_ALLOC;

static uke_status AVaAlloc(void *Ctx, uke_u64 Size, uke_u64 Align, uke_u32 Owner,
                           uke_u64 *VaOut, uke_u64 *SizeOut)
{
    FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx;
    (void)Align; (void)Owner;
    *VaOut = F->NextVa; *SizeOut = Size;
    F->NextVa += Size;
    return UKE_STATUS_SUCCESS;
}
static uke_status AVaFree(void *Ctx, uke_u64 Va, uke_u64 Size, uke_u32 Owner)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; (void)Va; (void)Size; (void)Owner; if (F->VaFreeFail) return -101; F->VaFreeCount++; return UKE_STATUS_SUCCESS; }
static uke_status APaAlloc(void *Ctx, uke_u64 Size, uke_u64 *PaOut)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; *PaOut = F->NextPa; F->NextPa += Size; return UKE_STATUS_SUCCESS; }
static uke_status APaFree(void *Ctx, uke_u64 Pa, uke_u64 Size)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; (void)Pa; (void)Size; if (F->PaFreeFail) return -103; F->PaFreeCount++; return UKE_STATUS_SUCCESS; }
static uke_status AMap(void *Ctx, uke_u64 Va, uke_u64 Pa, uke_u64 Size, uke_u64 Attrs)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; (void)Va; (void)Pa; (void)Size; (void)Attrs; if (F->MapFail) return -104; F->MapCount++; return UKE_STATUS_SUCCESS; }
static uke_status AUnmap(void *Ctx, uke_u64 Va, uke_u64 Size)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; (void)Va; (void)Size; if (F->UnmapFail) return -105; F->UnmapCount++; return UKE_STATUS_SUCCESS; }
static uke_status ACache(void *Ctx, uke_u64 Va, uke_u64 Size)
{ FAKE_ALLOC *F = (FAKE_ALLOC *)Ctx; (void)Va; (void)Size; if (F->CacheFail) return -106; F->CacheCount++; return UKE_STATUS_SUCCESS; }

/* ---------------- fake fence backend ---------------- */

typedef struct _FAKE_FENCE2 {
    UKE_FENCE *F;
    int Mode;      /* 0 success+signal, 1 timeout, 2 error */
    int WaitCalls;
} FAKE_FENCE2;

static uke_status FWait(void *Ctx, uke_u64 Seq, uke_u32 TimeoutMs)
{
    FAKE_FENCE2 *F = (FAKE_FENCE2 *)Ctx;
    (void)TimeoutMs;
    F->WaitCalls++;
    if (F->Mode == 1) { return UKE_STATUS_TIMEOUT; }
    if (F->Mode == 2) { return (uke_status)-700; }
    if (F->F != (UKE_FENCE *)0) { (void)UkeFenceSignal(F->F, Seq); }
    return UKE_STATUS_SUCCESS;
}

/* ---------------- fake submit backend ---------------- */

typedef struct _FAKE_SUB2 {
    UKE_SUBMIT_QUEUE *Queue;
    UKE_FENCE *Fence;
    int SubmitFail;
    int WaitMode;      /* 0 success, 1 timeout, 2 error */
    int SubmitCount, WaitCount, TdrCount;
    uke_u32 LastSubmissionId;
    uke_status LastTdrError;
} FAKE_SUB2;

static uke_status SSubmit(void *Ctx, uke_u32 ContextId, void *const *Resources,
                          uke_u32 ResourceCount, uke_u64 FenceSeq)
{
    FAKE_SUB2 *F = (FAKE_SUB2 *)Ctx;
    (void)ContextId; (void)Resources; (void)ResourceCount; (void)FenceSeq;
    F->SubmitCount++;
    return F->SubmitFail ? (uke_status)-800 : UKE_STATUS_SUCCESS;
}
static uke_status SWait(void *Ctx, uke_u64 Seq, uke_u32 TimeoutMs)
{
    FAKE_SUB2 *F = (FAKE_SUB2 *)Ctx;
    (void)TimeoutMs;
    F->WaitCount++;
    if (F->WaitMode == 1) { return UKE_STATUS_TIMEOUT; }
    if (F->WaitMode == 2) { return (uke_status)-801; }
    if (F->Fence != (UKE_FENCE *)0) { (void)UkeFenceSignal(F->Fence, Seq); }
    return UKE_STATUS_SUCCESS;
}
static void SRetain(void *Ctx, void *Resource)
{
    (void)Ctx;
    if (Resource != (void *)0) { (void)UkeAllocAddFenceRef((UKE_ALLOCATION *)Resource); }
}
static void SRelease(void *Ctx, void *Resource)
{
    (void)Ctx;
    if (Resource != (void *)0) { (void)UkeAllocReleaseFenceRef((UKE_ALLOCATION *)Resource); }
}
static uke_status STdr(void *Ctx, uke_u32 SubmissionId, uke_status Error)
{
    FAKE_SUB2 *F = (FAKE_SUB2 *)Ctx;
    F->TdrCount++;
    F->LastSubmissionId = SubmissionId;
    F->LastTdrError = Error;
    return UKE_STATUS_SUCCESS;
}

/* ---------------- fake fault backend ---------------- */

typedef struct _FAKE_FAULT2 {
    uke_u64 Tick;
    int QuiesceCount, ResetEngineCount, ResetDeviceCount, RestartCount;
    int QuiesceFail, ResetEngineFail, ResetDeviceFail, RestartFail;
} FAKE_FAULT2;

static uke_u64 FTick(void *Ctx) { FAKE_FAULT2 *F = (FAKE_FAULT2 *)Ctx; return ++F->Tick; }
static uke_status FQ(void *Ctx) { FAKE_FAULT2 *F = (FAKE_FAULT2 *)Ctx; F->QuiesceCount++; return F->QuiesceFail ? -900 : 0; }
static uke_status FRE(void *Ctx) { FAKE_FAULT2 *F = (FAKE_FAULT2 *)Ctx; F->ResetEngineCount++; return F->ResetEngineFail ? -901 : 0; }
static uke_status FRD(void *Ctx) { FAKE_FAULT2 *F = (FAKE_FAULT2 *)Ctx; F->ResetDeviceCount++; return F->ResetDeviceFail ? -902 : 0; }
static uke_status FRS(void *Ctx) { FAKE_FAULT2 *F = (FAKE_FAULT2 *)Ctx; F->RestartCount++; return F->RestartFail ? -903 : 0; }

/* ---------------- world ---------------- */

typedef struct _WORLD {
    FAKE_ALLOC A;
    FAKE_FENCE2 FF;
    FAKE_SUB2 S;
    FAKE_FAULT2 FT;
    UKE_SUBMIT_QUEUE Q;
    UKE_TDR_CONTEXT Tdr;
    UKE_FENCE *Fence;
} WORLD;

static void WorldSetup(WORLD *W)
{
    UKE_ALLOC_BACKEND AB;
    UKE_FENCE_BACKEND FB;
    UKE_SUBMIT_BACKEND SB;
    UKE_FAULT_BACKEND FTB;

    memset(W, 0, sizeof(*W));
    W->A.NextVa = 0x00400000ull;
    W->A.NextPa = 0x00100000ull;
    AB.Ctx = &W->A; AB.VaAlloc = AVaAlloc; AB.VaFree = AVaFree;
    AB.PaAlloc = APaAlloc; AB.PaFree = APaFree; AB.Map = AMap;
    AB.Unmap = AUnmap; AB.CacheInvalidate = ACache;
    (void)UkeAllocCoreInit(&AB);

    W->FF.Mode = 0;
    FB.Ctx = &W->FF; FB.Wait = FWait;
    (void)UkeFenceCoreInit(&FB);
    (void)UkeFenceCreate(1, &W->Fence);
    W->FF.F = W->Fence;
    W->S.Fence = W->Fence;

    SB.Ctx = &W->S; SB.Submit = SSubmit; SB.WaitFence = SWait;
    SB.ResourceRetain = SRetain; SB.ResourceRelease = SRelease; SB.TdrNotify = STdr;
    W->S.Queue = &W->Q;
    (void)UkeSubmitQueueInit(&W->Q, &SB, W->Fence);

    FTB.Ctx = &W->FT; FTB.Tick = FTick; FTB.Quiesce = FQ;
    FTB.ResetEngine = FRE; FTB.ResetDevice = FRD; FTB.Restart = FRS;
    FTB.LogRecord = 0;
    (void)UkeFaultCoreInit(&W->Tdr, &FTB);
}

static UKE_ALLOCATION *MakeAlloc(WORLD *W)
{
    UKE_ALLOCATION *A = NULL;
    (void)W;
    if (UkeAllocCreate(9, 0x1000, 0x1000, UKE_ALLOC_GPU_READ | UKE_ALLOC_GPU_WRITE,
                       UKE_ALLOC_SEGMENT_SYSTEM, &A) != UKE_STATUS_SUCCESS) { return NULL; }
    if (UkeAllocBind(A) != UKE_STATUS_SUCCESS) { return NULL; }
    return A;
}

/* Happy pipeline: submissions hold/release allocation refs. */
static void TestHappyPipeline(void)
{
    WORLD W;
    UKE_ALLOCATION *A1, *A2;
    void *Res[2];
    uke_u32 id = 0, id2 = 0;
    UKE_SUBMIT_STATE St;
    uke_u64 seq1 = 0, seq2 = 0;
    UKE_ALLOC_STATS AS;

    WorldSetup(&W);
    A1 = MakeAlloc(&W);
    A2 = MakeAlloc(&W);
    CHECK(A1 != NULL && A2 != NULL, "pipeline: two allocations bound");
    Res[0] = A1; Res[1] = A2;
    CHECK(UkeSubmitEnqueue(&W.Q, 1, Res, 2, &id) == UKE_STATUS_SUCCESS &&
          A1->FenceRefCount == 1 && A2->FenceRefCount == 1,
          "pipeline: enqueue holds fence refs on both allocations");
    CHECK(UkeAllocDestroy(A1) == UKE_STATUS_INVALID_STATE,
          "pipeline: destroy blocked while submission queued");
    CHECK(UkeSubmitRunNext(&W.Q, 50) == UKE_STATUS_SUCCESS, "pipeline: submission completed");
    CHECK(UkeSubmitQuery(&W.Q, id, &St, &seq1, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_COMPLETED && seq1 != 0, "pipeline: completed + fence seq");
    CHECK(A1->FenceRefCount == 0 && A2->FenceRefCount == 0, "pipeline: refs released");
    CHECK(UkeAllocDestroy(A1) == UKE_STATUS_SUCCESS &&
          UkeAllocDestroy(A2) == UKE_STATUS_SUCCESS, "pipeline: allocations destroyed");
    CHECK(W.A.CacheCount == 2 && W.A.VaFreeCount == 2 && W.A.PaFreeCount == 2,
          "pipeline: destroy performed cache maintenance + VA/PA free");

    /* second cycle reuses slots and keeps monotonic fences */
    A1 = MakeAlloc(&W);
    Res[0] = A1;
    CHECK(UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id2) == UKE_STATUS_SUCCESS &&
          UkeSubmitRunNext(&W.Q, 50) == UKE_STATUS_SUCCESS &&
          UkeSubmitQuery(&W.Q, id2, &St, &seq2, NULL) == UKE_STATUS_SUCCESS &&
          seq2 > seq1, "pipeline: second submission fence monotonic");
    CHECK(UkeAllocDestroy(A1) == UKE_STATUS_SUCCESS, "pipeline: second allocation destroyed");
    (void)AS;
}

/* Cancel releases refs so allocation can be destroyed. */
static void TestCancelReleasesRefs(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    void *Res[1];
    uke_u32 id = 0;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    Res[0] = A;
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    CHECK(A->FenceRefCount == 1, "cancel: ref held");
    CHECK(UkeSubmitCancel(&W.Q, id) == UKE_STATUS_SUCCESS && A->FenceRefCount == 0,
          "cancel: ref released");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "cancel: allocation destroyable");
}

/* Timeout -> TDR notify -> fault record -> engine reset -> restart. */
static void TestTimeoutTdrPipeline(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    void *Res[1];
    uke_u32 id = 0;
    UKE_FAULT_RECORD *R = NULL;
    UKE_SUBMIT_STATE St;
    UKE_TDR_STATE Ts;
    uke_u32 gen = 0, resetCount = 0;
    uke_u64 oldSeq = 0;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    Res[0] = A;
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    (void)UkeSubmitQuery(&W.Q, id, NULL, &oldSeq, NULL);

    W.S.WaitMode = 1;   /* submission wait timeout */
    CHECK(UkeSubmitRunNext(&W.Q, 10) == UKE_STATUS_TIMEOUT, "timeout: propagated");
    CHECK(W.S.TdrCount == 1 && W.S.LastSubmissionId == id,
          "timeout: TDR notified with submission id");
    CHECK(A->FenceRefCount == 0, "timeout: refs released on failure");
    CHECK(UkeSubmitQuery(&W.Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_FAILED, "timeout: submission FAILED");

    /* record fault with the submission's fence value */
    CHECK(UkeFaultRecord(&W.Tdr, UKE_FAULT_TIMEOUT, 1, 0x1000, (uke_u32)oldSeq, id,
                         0x402, 0, 0, 0, &R) == UKE_STATUS_SUCCESS && R != NULL &&
          R->Action == UKE_TDR_ACTION_RESET_ENGINE, "timeout: fault recorded/classified");
    (void)UkeTdrSetActive(&W.Tdr);
    CHECK(UkeTdrOnFault(&W.Tdr) == UKE_STATUS_SUCCESS && W.Tdr.State == UKE_TDR_HANG_DETECTED,
          "timeout: TDR hang detected");
    CHECK(UkeTdrBeginReset(&W.Tdr) == UKE_STATUS_SUCCESS &&
          W.FT.QuiesceCount == 1 && W.FT.ResetEngineCount == 1 &&
          W.FT.ResetDeviceCount == 0 && W.Tdr.State == UKE_TDR_RESET,
          "timeout: engine reset executed");
    CHECK(UkeTdrRestart(&W.Tdr) == UKE_STATUS_SUCCESS &&
          UkeTdrAcknowledge(&W.Tdr) == UKE_STATUS_SUCCESS &&
          W.Tdr.State == UKE_TDR_ACTIVE, "timeout: restart/recover/active");
    (void)UkeTdrGetState(&W.Tdr, &Ts, NULL, &resetCount, &gen, NULL);
    CHECK(Ts == UKE_TDR_ACTIVE && resetCount == 1 && gen == 2,
          "timeout: reset count/generation");

    /* allocation can be destroyed after failed submission + recovery */
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "timeout: allocation destroyable after TDR");
}

/* Device reset cancels queued work and invalidates old fence values. */
static void TestDeviceResetPath(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    void *Res[1];
    uke_u32 id = 0;
    UKE_SUBMIT_STATE St;
    uke_u64 seq = 0, newSeq = 0;
    UKE_FENCE_STATE FS;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    Res[0] = A;
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    (void)UkeSubmitQuery(&W.Q, id, NULL, &seq, NULL);
    CHECK(UkeSubmitOnDeviceReset(&W.Q) == UKE_STATUS_SUCCESS &&
          A->FenceRefCount == 0, "reset: queued submission cancelled, refs released");
    CHECK(UkeSubmitQuery(&W.Q, id, &St, NULL, NULL) == UKE_STATUS_SUCCESS &&
          St == UKE_SUBMIT_CANCELLED, "reset: queued submission CANCELLED");

    CHECK(UkeFenceDeviceReset() == UKE_STATUS_SUCCESS, "reset: fence epoch bumped");
    CHECK(UkeFenceWait(W.Fence, seq, 1) == UKE_STATUS_INVALID_STATE,
          "reset: old fence value invalid");
    CHECK(UkeFenceAllocValue(W.Fence, &newSeq) == UKE_STATUS_SUCCESS && newSeq > seq,
          "reset: new fence value from new epoch");
    CHECK(UkeFenceQuery(W.Fence, &FS, NULL, NULL, NULL, NULL) == UKE_STATUS_SUCCESS,
          "reset: fence query after reset");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "reset: allocation destroyable");
}

/* Allocation teardown failure keeps resources; retry succeeds. */
static void TestTeardownFailureRetry(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    void *Res[1];
    uke_u32 id = 0;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    Res[0] = A;
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    (void)UkeSubmitRunNext(&W.Q, 50);
    W.A.CacheFail = 1;
    CHECK(UkeAllocDestroy(A) == (uke_status)-106, "teardown: cache failure propagated");
    CHECK(W.A.VaFreeCount == 0 && W.A.PaFreeCount == 0, "teardown: VA/PA retained on failure");
    W.A.CacheFail = 0;
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "teardown: retry succeeds");
    CHECK(W.A.CacheCount == 1, "teardown: cache maintenance executed once (failed attempt not counted)");
}

/* Retryable dummy fault does not trigger resets; allocation remains usable. */
static void TestRetryableFault(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    UKE_FAULT_RECORD *R = NULL;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    (void)UkeTdrSetActive(&W.Tdr);
    CHECK(UkeFaultRecord(&W.Tdr, UKE_FAULT_DUMMY_PARITY, 1, 0, 0, 0, 0, 0, 0, 0, &R) ==
          UKE_STATUS_SUCCESS && R->Retryable == 1 &&
          R->Action == UKE_TDR_ACTION_RETRY, "retry: dummy parity classified retryable");
    CHECK(UkeTdrOnFault(&W.Tdr) == UKE_STATUS_SUCCESS && W.Tdr.State == UKE_TDR_ACTIVE &&
          W.Tdr.RetryCount == 1, "retry: stays active, retry counted");
    CHECK(W.FT.QuiesceCount == 0 && W.FT.ResetEngineCount == 0 &&
          W.FT.ResetDeviceCount == 0, "retry: no reset performed");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "retry: allocation unaffected");
}

/* TDR reset failure -> FAILED, no restart; queue rejected policy is caller's. */
static void TestTdrFailureIntegration(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    uke_status Err = 0;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    (void)UkeTdrSetActive(&W.Tdr);
    (void)UkeFaultRecord(&W.Tdr, UKE_FAULT_HANG, 1, 0, 0, 0, 0, 0, 0, 0, NULL);
    (void)UkeTdrOnFault(&W.Tdr);
    W.FT.ResetDeviceFail = 1;
    CHECK(UkeTdrBeginReset(&W.Tdr) == (uke_status)-902 && W.Tdr.State == UKE_TDR_FAILED,
          "tdr-fail: device reset failure -> FAILED");
    CHECK(W.FT.RestartCount == 0, "tdr-fail: no restart attempted");
    (void)UkeTdrGetState(&W.Tdr, NULL, NULL, NULL, NULL, &Err);
    CHECK(Err == (uke_status)-902, "tdr-fail: last error recorded");
    CHECK(UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "tdr-fail: allocation still cleaned up");
}

/* EVICT/re-resident between submissions; refs and cache counts stay balanced. */
static void TestEvictResidentCycle(void)
{
    WORLD W;
    UKE_ALLOCATION *A;
    void *Res[1];
    uke_u32 id = 0;
    uke_u64 PaBefore = 0;

    WorldSetup(&W);
    A = MakeAlloc(&W);
    PaBefore = A->Pa;
    Res[0] = A;
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    (void)UkeSubmitRunNext(&W.Q, 50);
    CHECK(A->FenceRefCount == 0 && W.A.CacheCount == 0, "cycle: no cache work on normal submit");

    CHECK(UkeAllocEvict(A) == UKE_STATUS_SUCCESS && A->Pa == 0 &&
          W.A.CacheCount == 1, "cycle: evict performs cache maintenance");
    CHECK(UkeAllocMakeResident(A) == UKE_STATUS_SUCCESS && A->Pa != PaBefore,
          "cycle: re-resident with new PA");
    (void)UkeSubmitEnqueue(&W.Q, 1, Res, 1, &id);
    CHECK(UkeSubmitRunNext(&W.Q, 50) == UKE_STATUS_SUCCESS &&
          UkeAllocDestroy(A) == UKE_STATUS_SUCCESS, "cycle: submit+destroy after re-resident");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== WDDM core integration tests (7-C5) ===\n");
    TestHappyPipeline();
    TestCancelReleasesRefs();
    TestTimeoutTdrPipeline();
    TestDeviceResetPath();
    TestTeardownFailureRetry();
    TestRetryableFault();
    TestTdrFailureIntegration();
    TestEvictResidentCycle();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
