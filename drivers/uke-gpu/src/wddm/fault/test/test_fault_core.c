/* SPDX-License-Identifier: MIT */
/*
 * test_fault_core.c - Stage 7-C4: host unit tests for Fault/TDR core.
 */
#include "../uke_fault_core.h"

#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

typedef struct _FAKE {
    uke_u64 TickValue;
    int QuiesceCount, ResetEngineCount, ResetDeviceCount, RestartCount, LogCount;
    int QuiesceFail, ResetEngineFail, ResetDeviceFail, RestartFail;
} FAKE;

static uke_u64 FTick(void *Ctx) { FAKE *F = (FAKE *)Ctx; return ++F->TickValue; }
static uke_status FQuiesce(void *Ctx) { FAKE *F = (FAKE *)Ctx; F->QuiesceCount++; return F->QuiesceFail ? (uke_status)-900 : UKE_STATUS_SUCCESS; }
static uke_status FResetEngine(void *Ctx) { FAKE *F = (FAKE *)Ctx; F->ResetEngineCount++; return F->ResetEngineFail ? (uke_status)-901 : UKE_STATUS_SUCCESS; }
static uke_status FResetDevice(void *Ctx) { FAKE *F = (FAKE *)Ctx; F->ResetDeviceCount++; return F->ResetDeviceFail ? (uke_status)-902 : UKE_STATUS_SUCCESS; }
static uke_status FRestart(void *Ctx) { FAKE *F = (FAKE *)Ctx; F->RestartCount++; return F->RestartFail ? (uke_status)-903 : UKE_STATUS_SUCCESS; }
static void FLog(void *Ctx, const UKE_FAULT_RECORD *R) { FAKE *F = (FAKE *)Ctx; (void)R; F->LogCount++; }

static UKE_FAULT_BACKEND BackendFor(FAKE *F)
{
    UKE_FAULT_BACKEND B;
    B.Ctx = F;
    B.Tick = FTick;
    B.Quiesce = FQuiesce;
    B.ResetEngine = FResetEngine;
    B.ResetDevice = FResetDevice;
    B.Restart = FRestart;
    B.LogRecord = FLog;
    return B;
}

static void Setup(FAKE *F, UKE_TDR_CONTEXT *Tdr)
{
    UKE_FAULT_BACKEND B;
    memset(F, 0, sizeof(*F));
    B = BackendFor(F);
    (void)UkeFaultCoreInit(Tdr, &B);
}

static UKE_FAULT_RECORD *Record(UKE_TDR_CONTEXT *Tdr, UKE_FAULT_TYPE Type)
{
    UKE_FAULT_RECORD *R = (UKE_FAULT_RECORD *)0;
    (void)UkeFaultRecord(Tdr, Type, 3, 0xDEADBEEF000ull, 7, 11, 0x402, 0x12, 0x34, 0x56, &R);
    return R;
}

static void TestInitAndClassify(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;
    UKE_FAULT_BACKEND Bad;
    UKE_FAULT_CLASS C;

    memset(&Bad, 0, sizeof(Bad));
    memset(&T, 0, sizeof(T));
    CHECK(UkeFaultCoreInit(NULL, &Bad) == UKE_STATUS_INVALID_PARAMETER, "init: null tdr rejected");
    Setup(&F, &T);
    CHECK(T.State == UKE_TDR_IDLE && T.Generation == 1, "init: IDLE, generation 1");
    CHECK(UkeFaultClassifyType(UKE_FAULT_SMMU_TRANSLATION, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_DEVICE && C.Retryable == 0,
          "classify: SMMU translation -> device reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_SMMU_PERMISSION, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_DEVICE, "classify: SMMU permission -> device reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_CP_HW, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_DEVICE, "classify: CP -> device reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_RB, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_DEVICE, "classify: RB -> device reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_HANG, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_DEVICE, "classify: hang -> device reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_TIMEOUT, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RESET_ENGINE, "classify: timeout -> engine reset");
    CHECK(UkeFaultClassifyType(UKE_FAULT_DUMMY_PARITY, &C) == UKE_STATUS_SUCCESS &&
          C.Action == UKE_TDR_ACTION_RETRY && C.Retryable == 1,
          "classify: dummy parity -> retryable");
    CHECK(UkeFaultClassifyType((UKE_FAULT_TYPE)99, &C) == UKE_STATUS_INVALID_PARAMETER,
          "classify: unknown type rejected");
    CHECK(UkeFaultClassifyType(UKE_FAULT_TIMEOUT, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "classify: null out rejected");
}

static void TestRecordAndRing(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;
    UKE_FAULT_RECORD *R = NULL;
    UKE_FAULT_RECORD Copy;
    uke_u32 Count = 0;
    uke_u32 i;

    Setup(&F, &T);
    CHECK(UkeFaultRecord(&T, UKE_FAULT_TIMEOUT, 5, 0x1000, 9, 2, 0x402, 0x11, 0x22, 0x33,
                         &R) == UKE_STATUS_SUCCESS && R != NULL, "record: success");
    CHECK(R->Type == UKE_FAULT_TIMEOUT && R->Action == UKE_TDR_ACTION_RESET_ENGINE &&
          R->Timestamp == 1 && R->FaultAddress == 0x1000 && R->Fsr == 0x402,
          "record: fields/timestamp/classification");
    CHECK(F.LogCount == 1, "record: backend log callback invoked");
    CHECK(UkeFaultGetCount(&T, &Count) == UKE_STATUS_SUCCESS && Count == 1,
          "record: count");
    CHECK(UkeFaultGetRecord(&T, 0, &Copy) == UKE_STATUS_SUCCESS &&
          Copy.Type == UKE_FAULT_TIMEOUT, "record: get record 0");
    CHECK(UkeFaultGetRecord(&T, 1, &Copy) == UKE_STATUS_INVALID_PARAMETER,
          "record: out-of-range rejected");

    for (i = 0; i < UKE_FAULT_RECORDS_MAX + 2; i++) {
        (void)Record(&T, UKE_FAULT_HANG);
    }
    CHECK(UkeFaultGetCount(&T, &Count) == UKE_STATUS_SUCCESS &&
          Count == UKE_FAULT_RECORDS_MAX, "record: ring capped");
    CHECK(T.TotalFaults == 1 + UKE_FAULT_RECORDS_MAX + 2, "record: total faults kept");
    CHECK(F.LogCount == (int)T.TotalFaults, "record: every fault logged");
    CHECK(UkeFaultGetRecord(&T, UKE_FAULT_RECORDS_MAX - 1, &Copy) == UKE_STATUS_SUCCESS &&
          Copy.Type == UKE_FAULT_HANG, "record: newest kept in ring");
}

static void TestTdrRetryAndEngineReset(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;
    UKE_TDR_STATE St;
    UKE_TDR_ACTION Act;
    uke_u32 ResetCount = 0, Generation = 0;
    uke_status Err = 0;

    Setup(&F, &T);
    CHECK(UkeTdrOnFault(&T) == UKE_STATUS_INVALID_STATE, "tdr: fault before ACTIVE rejected");
    CHECK(UkeTdrSetActive(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_ACTIVE,
          "tdr: IDLE -> ACTIVE");

    /* retryable dummy parity: no reset */
    (void)Record(&T, UKE_FAULT_DUMMY_PARITY);
    CHECK(UkeTdrOnFault(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_ACTIVE &&
          T.RetryCount == 1, "tdr: retryable fault stays ACTIVE, retry counted");
    CHECK(F.QuiesceCount == 0 && F.ResetEngineCount == 0, "tdr: retryable does not reset");

    /* timeout -> engine reset -> restart -> recovered -> active */
    (void)Record(&T, UKE_FAULT_TIMEOUT);
    CHECK(UkeTdrOnFault(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_HANG_DETECTED &&
          T.PendingAction == UKE_TDR_ACTION_RESET_ENGINE, "tdr: timeout -> HANG_DETECTED/reset engine");
    CHECK(UkeTdrBeginReset(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_RESET &&
          F.QuiesceCount == 1 && F.ResetEngineCount == 1 && F.ResetDeviceCount == 0,
          "tdr: engine reset path executed");
    CHECK(T.ResetCount == 1 && T.Generation == 2, "tdr: reset count/generation updated");
    CHECK(UkeTdrRestart(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_RECOVERED &&
          F.RestartCount == 1, "tdr: restart -> RECOVERED");
    CHECK(UkeTdrAcknowledge(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_ACTIVE,
          "tdr: RECOVERED -> ACTIVE");

    CHECK(UkeTdrGetState(&T, &St, &Act, &ResetCount, &Generation, &Err) == UKE_STATUS_SUCCESS &&
          St == UKE_TDR_ACTIVE && ResetCount == 1 && Generation == 2 && Err == 0,
          "tdr: state query");
}

static void TestTdrDeviceResetAndIllegal(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;

    Setup(&F, &T);
    (void)UkeTdrSetActive(&T);
    (void)Record(&T, UKE_FAULT_SMMU_TRANSLATION);
    CHECK(UkeTdrOnFault(&T) == UKE_STATUS_SUCCESS &&
          T.PendingAction == UKE_TDR_ACTION_RESET_DEVICE, "tdr: SMMU fault -> device reset pending");
    CHECK(UkeTdrBeginReset(&T) == UKE_STATUS_SUCCESS &&
          F.ResetDeviceCount == 1 && F.ResetEngineCount == 0,
          "tdr: device reset path executed");

    /* illegal transitions */
    CHECK(UkeTdrBeginReset(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: BeginReset twice");
    CHECK(UkeTdrAcknowledge(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: Ack before recovered");
    CHECK(UkeTdrSetActive(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: SetActive while resetting");
    CHECK(UkeTdrRestart(&T) == UKE_STATUS_SUCCESS, "tdr: restart after device reset");
    CHECK(UkeTdrRestart(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: Restart twice");
    CHECK(UkeTdrAbort(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_FAILED,
          "tdr: abort -> FAILED");
    CHECK(UkeTdrAbort(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: abort when FAILED");
    CHECK(UkeTdrOnFault(&T) == UKE_STATUS_INVALID_STATE, "tdr illegal: fault while FAILED");
}

static void TestTdrFailurePaths(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;
    uke_status Err = 0;

    /* quiesce failure */
    Setup(&F, &T);
    (void)UkeTdrSetActive(&T);
    (void)Record(&T, UKE_FAULT_HANG);
    (void)UkeTdrOnFault(&T);
    F.QuiesceFail = 1;
    CHECK(UkeTdrBeginReset(&T) == (uke_status)-900 && T.State == UKE_TDR_FAILED &&
          T.LastError == (uke_status)-900, "tdr fail: quiesce error -> FAILED");
    CHECK(F.ResetEngineCount == 0 && F.ResetDeviceCount == 0, "tdr fail: no reset on quiesce failure");

    /* engine reset failure */
    Setup(&F, &T);
    (void)UkeTdrSetActive(&T);
    (void)Record(&T, UKE_FAULT_TIMEOUT);
    (void)UkeTdrOnFault(&T);
    F.ResetEngineFail = 1;
    CHECK(UkeTdrBeginReset(&T) == (uke_status)-901 && T.State == UKE_TDR_FAILED,
          "tdr fail: engine reset error -> FAILED");
    CHECK(F.RestartCount == 0, "tdr fail: restart not attempted");

    /* restart failure after successful reset */
    Setup(&F, &T);
    (void)UkeTdrSetActive(&T);
    (void)Record(&T, UKE_FAULT_TIMEOUT);
    (void)UkeTdrOnFault(&T);
    (void)UkeTdrBeginReset(&T);
    F.RestartFail = 1;
    CHECK(UkeTdrRestart(&T) == (uke_status)-903 && T.State == UKE_TDR_FAILED,
          "tdr fail: restart error -> FAILED");
    (void)UkeTdrGetState(&T, NULL, NULL, NULL, NULL, &Err);
    CHECK(Err == (uke_status)-903, "tdr fail: last error recorded");

    /* abort from ACTIVE */
    Setup(&F, &T);
    (void)UkeTdrSetActive(&T);
    CHECK(UkeTdrAbort(&T) == UKE_STATUS_SUCCESS && T.State == UKE_TDR_FAILED,
          "tdr: abort from ACTIVE -> FAILED");
}

static void TestParamsAndCycles(void)
{
    FAKE F;
    UKE_TDR_CONTEXT T;
    uke_u32 Count = 0;
    UKE_FAULT_RECORD Copy;

    Setup(&F, &T);
    CHECK(UkeFaultRecord(NULL, UKE_FAULT_HANG, 0, 0, 0, 0, 0, 0, 0, 0, NULL) ==
          UKE_STATUS_INVALID_PARAMETER, "params: null tdr record rejected");
    CHECK(UkeFaultGetRecord(&T, 0, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "params: null record out rejected");
    CHECK(UkeFaultGetCount(&T, NULL) == UKE_STATUS_INVALID_PARAMETER,
          "params: null count out rejected");
    CHECK(UkeTdrGetState(&T, NULL, NULL, NULL, NULL, NULL) == UKE_STATUS_SUCCESS,
          "params: tdr query null outputs allowed");

    /* two recovery cycles */
    for (int cycle = 0; cycle < 2; cycle++) {
        (void)UkeTdrSetActive(&T);
        (void)Record(&T, UKE_FAULT_TIMEOUT);
        (void)UkeTdrOnFault(&T);
        (void)UkeTdrBeginReset(&T);
        (void)UkeTdrRestart(&T);
        (void)UkeTdrAcknowledge(&T);
    }
    CHECK(T.ResetCount == 2 && T.Generation == 3 && T.State == UKE_TDR_ACTIVE,
          "cycles: two resets, generation 3");
    (void)UkeFaultGetCount(&T, &Count);
    CHECK(Count == 2, "cycles: records retained");
    (void)UkeFaultGetRecord(&T, 1, &Copy);
    CHECK(Copy.Type == UKE_FAULT_TIMEOUT, "cycles: record content intact");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== Fault/TDR core tests (7-C4) ===\n");
    TestInitAndClassify();
    TestRecordAndRing();
    TestTdrRetryAndEngineReset();
    TestTdrDeviceResetAndIllegal();
    TestTdrFailurePaths();
    TestParamsAndCycles();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
