/* SPDX-License-Identifier: MIT */
/*
 * uke_bridge_host_test.c - x64 host unit tests for UkePenBridge resident mode:
 *   1. HID read error classification (BLE sleep / disconnect / EOF / pending)
 *   2. Driver IOCTL fatal error detection & reopen/resync
 *   3. Exponential backoff & zero-spin wait scheduling
 *   4. End-to-end BLE sleep/disconnect -> UKE_PEN_SUBMIT_DISCONNECT ->
 *      uke_pen_proto.c pressure unstick -> wake/reconnect lifecycle
 *   5. Win32 single-instance mutex acquisition, duplicate rejection, and release
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_bridge_core.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg)                                                 \
    do {                                                                 \
        g_checks++;                                                      \
        if (!(cond)) {                                                   \
            g_failures++;                                                \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        }                                                                \
    } while (0)

typedef struct {
    UKE_PEN_STATE proto;
    uke_u64 now100ns;
    int failNextSubmit;
    int connectCalls;
    int disconnectCalls;
    UCHAR lastModelSent;
} SIM_DRIVER;

static BOOL SimSubmitConnected(void *ctx, UCHAR connected, UCHAR penModel)
{
    SIM_DRIVER *d = (SIM_DRIVER *)ctx;
    if (d->failNextSubmit) {
        d->failNextSubmit = 0;
        return FALSE;
    }
    d->connectCalls++;
    d->lastModelSent = penModel;
    d->proto.BleModel = penModel;
    if (penModel == UKE_PEN_MODEL_P81C) {
        UkePenSetBlePressureMax(&d->proto, UKE_PEN_PRESSURE_P81C_RAW_MAX);
    } else if (penModel == UKE_PEN_MODEL_M80P) {
        UkePenSetBlePressureMax(&d->proto, UKE_PEN_PRESSURE_M80P_RAW_MAX);
    }
    UkePenSetBleConnected(&d->proto, connected, d->now100ns);
    return TRUE;
}

static BOOL SimSubmitDisconnect(void *ctx)
{
    SIM_DRIVER *d = (SIM_DRIVER *)ctx;
    UKE_PEN_REPORT rpt;
    if (d->failNextSubmit) {
        d->failNextSubmit = 0;
        return FALSE;
    }
    d->disconnectCalls++;
    (void)UkePenBleDisconnect(&d->proto, d->now100ns, &rpt);
    return TRUE;
}

static void TestErrorClassification(void)
{
    CHECK(UkeBridgeClassifyReadError(ERROR_SUCCESS) == UKE_BRIDGE_READ_OK,
          "ERROR_SUCCESS -> READ_OK");
    CHECK(UkeBridgeClassifyReadError(ERROR_IO_INCOMPLETE) == UKE_BRIDGE_READ_PENDING,
          "ERROR_IO_INCOMPLETE -> READ_PENDING");
    CHECK(UkeBridgeClassifyReadError(ERROR_IO_PENDING) == UKE_BRIDGE_READ_PENDING,
          "ERROR_IO_PENDING -> READ_PENDING");

    CHECK(UkeBridgeClassifyReadError(ERROR_DEVICE_NOT_CONNECTED) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_DEVICE_NOT_CONNECTED -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_GEN_FAILURE) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_GEN_FAILURE -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_OPERATION_ABORTED) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_OPERATION_ABORTED -> READ_DISCONNECT (no abort spin)");
    CHECK(UkeBridgeClassifyReadError(ERROR_INVALID_HANDLE) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_INVALID_HANDLE -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_NO_SUCH_DEVICE) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_NO_SUCH_DEVICE -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_BAD_COMMAND) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_BAD_COMMAND -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_SEM_TIMEOUT) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_SEM_TIMEOUT -> READ_DISCONNECT");
    CHECK(UkeBridgeClassifyReadError(ERROR_ACCESS_DENIED) == UKE_BRIDGE_READ_DISCONNECT,
          "ERROR_ACCESS_DENIED -> READ_DISCONNECT");

    CHECK(UkeBridgeIsDriverFatalError(ERROR_DEVICE_NOT_CONNECTED),
          "driver fatal: ERROR_DEVICE_NOT_CONNECTED");
    CHECK(UkeBridgeIsDriverFatalError(ERROR_GEN_FAILURE),
          "driver fatal: ERROR_GEN_FAILURE");
    CHECK(UkeBridgeIsDriverFatalError(ERROR_INVALID_HANDLE),
          "driver fatal: ERROR_INVALID_HANDLE");
    CHECK(UkeBridgeIsDriverFatalError(ERROR_FILE_NOT_FOUND),
          "driver fatal: ERROR_FILE_NOT_FOUND");
    CHECK(!UkeBridgeIsDriverFatalError(ERROR_INVALID_PARAMETER),
          "driver non-fatal: ERROR_INVALID_PARAMETER");
}

static void TestBackoffAndAntiSpin(void)
{
    UKE_BRIDGE_BACKOFF b;
    ULONGLONG t = 10000ULL;
    DWORD w;

    UkeBridgeBackoffInit(&b, t);
    CHECK(UkeBridgeBackoffCanScan(&b, t, FALSE), "initial scan allowed at t0");
    UkeBridgeBackoffScheduleNextPoll(&b, t);
    CHECK(!UkeBridgeBackoffCanScan(&b, t + 100ULL, FALSE), "idle poll waits full 2000ms");
    CHECK(UkeBridgeBackoffCanScan(&b, t + 100ULL, TRUE), "WM_DEVICECHANGE wakes immediately when healthy");
    CHECK(UkeBridgeBackoffCanScan(&b, t + 2000ULL, FALSE), "idle poll fires at 2000ms");

    /* Failure 1: 500 ms backoff blocks even immediate WM_DEVICECHANGE spin */
    UkeBridgeBackoffOnFailure(&b, t + 2000ULL);
    CHECK(b.consecutiveFailures == 1U, "failure count = 1");
    CHECK(b.earliestScanMs == t + 2500ULL, "1st backoff = 500ms");
    CHECK(!UkeBridgeBackoffCanScan(&b, t + 2100ULL, TRUE), "spin blocked during 500ms backoff");
    w = UkeBridgeComputeWaitMs(&b, t + 2100ULL, 0ULL, FALSE, TRUE);
    CHECK(w == 400U, "waitMs sleeps remaining 400ms until backoff expiry");
    CHECK(UkeBridgeBackoffCanScan(&b, t + 2500ULL, TRUE), "scan allowed at 500ms expiry");

    /* Failure 2: doubles to 1000 ms */
    UkeBridgeBackoffOnFailure(&b, t + 2500ULL);
    CHECK(b.consecutiveFailures == 2U, "failure count = 2");
    CHECK(b.earliestScanMs == t + 3500ULL, "2nd backoff = 1000ms");
    CHECK(!UkeBridgeBackoffCanScan(&b, t + 3499ULL, TRUE), "blocked before 1000ms");
    CHECK(UkeBridgeBackoffCanScan(&b, t + 3500ULL, FALSE), "allowed at 1000ms");

    /* Failure 3 & 4: caps at 2000 ms */
    UkeBridgeBackoffOnFailure(&b, t + 3500ULL);
    CHECK(b.earliestScanMs == t + 5500ULL, "3rd backoff = 2000ms");
    UkeBridgeBackoffOnFailure(&b, t + 5500ULL);
    CHECK(b.earliestScanMs == t + 7500ULL, "4th backoff capped at 2000ms");

    /* Idle wait without readers sleeps up to 2000 ms, never 0 ms spin */
    w = UkeBridgeComputeWaitMs(&b, t + 5500ULL, 0ULL, FALSE, FALSE);
    CHECK(w == 2000U, "idle wait without readers = 2000ms");

    /* Active readers cap slice at 100 ms */
    w = UkeBridgeComputeWaitMs(&b, t + 5500ULL, 0ULL, TRUE, FALSE);
    CHECK(w == UKE_BRIDGE_WAIT_SLICE_MS, "active reader wait slice = 100ms");

    /* Bounded duration respects endMs */
    w = UkeBridgeComputeWaitMs(&b, t + 5500ULL, t + 5750ULL, FALSE, FALSE);
    CHECK(w == 250U, "bounded duration wait clamped to endMs");

    /* Healthy report resets backoff back to 500 ms */
    UkeBridgeBackoffReset(&b);
    CHECK(b.consecutiveFailures == 0U, "reset clears consecutiveFailures");
    CHECK(b.backoffMs == UKE_BRIDGE_BACKOFF_INIT_MS, "reset restores 500ms initial backoff");
}

static void TestSleepDisconnectReconnectAndPressureUnstick(void)
{
    SIM_DRIVER drv;
    UKE_BRIDGE_LINK_TRACKER trk;
    UKE_PEN_REPORT rpt;
    uke_u8 bleBody[UKE_PEN_BLE_BODY_LEN_PRESSURE];
    BOOL changed = FALSE;

    ZeroMemory(&drv, sizeof(drv));
    ZeroMemory(&trk, sizeof(trk));
    UkePenReset(&drv.proto);
    drv.now100ns = 1000ULL * UKE_PEN_MS;

    /* Phase 1: Driver unavailable at startup, COL03 already present -> linkUp stays FALSE */
    trk.driverOpen = FALSE;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_M80P,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp && !changed && drv.connectCalls == 0,
          "no phantom linkUp when driver not yet open");

    /* Phase 2: Driver opens on rescan -> SubmitConnected(1, M80P) delivered */
    trk.driverOpen = TRUE;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_M80P,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(trk.linkUp && changed && drv.connectCalls == 1 && drv.lastModelSent == UKE_PEN_MODEL_M80P,
          "driver open delivers SubmitConnected(M80P)");
    CHECK(drv.proto.BleConnected == 1U, "proto BleConnected == 1");
    CHECK(drv.proto.BlePressureRawMax == UKE_PEN_PRESSURE_M80P_RAW_MAX, "M80p pressure max set");

    /* Phase 3: Active writing stroke with pressure raw=2048 */
    ZeroMemory(bleBody, sizeof(bleBody));
    bleBody[0] = (uke_u8)(2048U & 0xFFU);
    bleBody[1] = (uke_u8)(2048U >> 8);
    drv.now100ns += 10ULL * UKE_PEN_MS;
    CHECK(UkePenBleAccept(&drv.proto, UKE_PEN_BLE_ID_PRESSURE, bleBody, sizeof(bleBody), drv.now100ns) == 1,
          "BLE Report 5 accepted");
    drv.now100ns += 4ULL * UKE_PEN_MS;
    (void)UkePenHandFuse(&drv.proto, 1U, 0U, 15000U, 10000U, 0, 0, drv.now100ns, &rpt);
    CHECK(rpt.Tip == 1U && rpt.Pressure > 4000U,
          "active contact emits scaled BLE pressure (~4096)");

    /* Phase 4: Pen enters BLE idle sleep / ReadFile returns ERROR_DEVICE_NOT_CONNECTED.
     * Bridge closes COL03 and calls UkeBridgeSyncLink(..., blePresent=FALSE). */
    drv.now100ns += 5ULL * UKE_PEN_MS;
    (void)UkeBridgeSyncLink(&trk, FALSE, UKE_PEN_MODEL_DEFAULT,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp && changed && drv.disconnectCalls == 1,
          "sleep/disconnect immediately sends UKE_PEN_SUBMIT_DISCONNECT");
    CHECK(drv.proto.BleConnected == 0U, "proto BleConnected cleared to 0");
    CHECK(drv.proto.BleFifoCount == 0U && drv.proto.BleCurPressure == 0U && drv.proto.BleLastRaw == 0U,
          "BLE FIFO + retained pressure cleared on disconnect (cannot stick)");
    CHECK(drv.proto.BleDisconnects == 1U, "proto BleDisconnects incremented");

    /* Verify next contact frame without BLE cannot retain stale 4096 pressure */
    drv.now100ns += 4ULL * UKE_PEN_MS;
    (void)UkePenHandFuse(&drv.proto, 1U, 0U, 15100U, 10000U, 0, 0, drv.now100ns, &rpt);
    CHECK(rpt.Pressure == 2U, "after disconnect, stale 4096 pressure is gone (fallback min=2)");

    /* Redundant sync while still disconnected must NOT spam SubmitDisconnect */
    (void)UkeBridgeSyncLink(&trk, FALSE, UKE_PEN_MODEL_DEFAULT,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!changed && drv.disconnectCalls == 1, "no duplicate SubmitDisconnect while asleep");

    /* Phase 5: Pen wakes up (re-enumerates COL03 as Focus Pen Pro 5081 or Focus Pen 4D80) */
    drv.now100ns += 5000ULL * UKE_PEN_MS;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_P81C,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(trk.linkUp && changed && drv.connectCalls == 2 && drv.lastModelSent == UKE_PEN_MODEL_P81C,
          "wake re-enumerates and sends SubmitConnected(P81C)");
    CHECK(drv.proto.BleConnected == 1U && drv.proto.BlePressureRawMax == UKE_PEN_PRESSURE_P81C_RAW_MAX,
          "P81c pressure max set after wake");

    /* Phase 6: New pressure after wake works cleanly */
    bleBody[0] = (uke_u8)(4096U & 0xFFU);
    bleBody[1] = (uke_u8)(4096U >> 8);
    drv.now100ns += 10ULL * UKE_PEN_MS;
    CHECK(UkePenBleAccept(&drv.proto, UKE_PEN_BLE_ID_PRESSURE, bleBody, sizeof(bleBody), drv.now100ns) == 1,
          "post-wake BLE Report 5 accepted");
    drv.now100ns += 4ULL * UKE_PEN_MS;
    (void)UkePenHandFuse(&drv.proto, 1U, 0U, 16000U, 10000U, 0, 0, drv.now100ns, &rpt);
    CHECK(rpt.Tip == 1U && rpt.Pressure == 4096U,
          "post-wake pressure fuses cleanly at 4096 (P81c 1:1)");

    /* Phase 7: Driver lost/restarted mid-session -> bridge reopens and re-syncs */
    trk.driverOpen = FALSE;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_P81C,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp, "driver loss resets linkUp");
    trk.driverOpen = TRUE;
    drv.failNextSubmit = 1;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_P81C,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp && !changed, "failed SubmitConnected keeps linkUp=FALSE for retry");
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_P81C,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(trk.linkUp && changed && drv.connectCalls == 3,
          "retry after driver reopen delivers SubmitConnected");

    const uke_u8 squeeze = 0x6EU;
    CHECK(UkePenBleAccept(&drv.proto, UKE_PEN_BLE_ID_BODY, &squeeze, 1U, drv.now100ns),
          "old P81c session has a pending squeeze at disconnect");
    drv.failNextSubmit = 1;
    (void)UkeBridgeSyncLink(&trk, FALSE, UKE_PEN_MODEL_DEFAULT,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp && trk.disconnectPending && drv.disconnectCalls == 1,
          "a failed disconnect blocks samples and preserves the reset request");
    drv.failNextSubmit = 1;
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_M80P,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(!trk.linkUp && trk.disconnectPending && drv.connectCalls == 3,
          "a returning pressure reader still waits for the old session reset");
    (void)UkeBridgeSyncLink(&trk, TRUE, UKE_PEN_MODEL_M80P,
                            SimSubmitConnected, SimSubmitDisconnect, &drv, &changed);
    CHECK(trk.linkUp && !trk.disconnectPending && drv.disconnectCalls == 2 &&
          drv.connectCalls == 4 && drv.lastModelSent == UKE_PEN_MODEL_M80P,
          "an acknowledged reset allows the next session to connect");
    CHECK(drv.proto.BleFifoCount == 0 && drv.proto.BleCurPressure == 0,
          "the new session starts with no retained pressure from the old pen");
    CHECK(!drv.proto.SqueezeDown && drv.proto.AuxCount == 0U,
          "the reconnect cannot deliver a hold from the old pen");
    UKE_PEN_AUX_REPORT aux;
    CHECK(UkePenBleAccept(&drv.proto, UKE_PEN_BLE_ID_BODY, &squeeze, 1U, drv.now100ns),
          "0x6e is accepted from the newly connected M80p");
    CHECK(UkePenAuxPop(&drv.proto, &aux) && aux.Data[2] == 0x6EU && !drv.proto.SqueezeDown,
          "M80p 0x6e takes its shortcut path, independently of P81c squeeze");
}

static void TestSingleInstanceMutex(void)
{
    WCHAR name1[128];
    WCHAR name2[128];
    HANDLE h1 = NULL;
    HANDLE h2 = NULL;
    HANDLE h3 = NULL;
    DWORD err = 0;
    UKE_BRIDGE_INSTANCE_STATUS st;

    swprintf_s(name1, _countof(name1), L"Local\\UkePenBridgeTest_%lu_A",
               (unsigned long)GetCurrentProcessId());
    swprintf_s(name2, _countof(name2), L"Local\\UkePenBridgeTest_%lu_B",
               (unsigned long)GetCurrentProcessId());

    st = UkeBridgeAcquireSingleInstance(name1, &h1, &err);
    CHECK(st == UKE_BRIDGE_INSTANCE_ACQUIRED && h1 != NULL,
          "1st acquire succeeds");

    st = UkeBridgeAcquireSingleInstance(name1, &h2, &err);
    CHECK(st == UKE_BRIDGE_INSTANCE_ALREADY_RUNNING && h2 == NULL && err == ERROR_ALREADY_EXISTS,
          "2nd acquire on same mutex detects ALREADY_RUNNING");

    st = UkeBridgeAcquireSingleInstance(name2, &h3, &err);
    CHECK(st == UKE_BRIDGE_INSTANCE_ACQUIRED && h3 != NULL,
          "distinct mutex name succeeds independently");

    UkeBridgeReleaseSingleInstance(&h1);
    CHECK(h1 == NULL, "release zeroes handle");

    st = UkeBridgeAcquireSingleInstance(name1, &h2, &err);
    CHECK(st == UKE_BRIDGE_INSTANCE_ACQUIRED && h2 != NULL,
          "re-acquire succeeds after release");

    UkeBridgeReleaseSingleInstance(&h2);
    UkeBridgeReleaseSingleInstance(&h3);
}

static void TestPenCollectionProfiles(void)
{
    CHECK(UkeBridgeClassifyHid(0x0022, 0x4d80, 7, 0x57, 15) == KIND_BLE_PRESSURE, "M80p pressure TLC");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x5081, 7, 0x57, 15) == KIND_BLE_PRESSURE, "P81c pressure TLC");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x5081, 0x20, 0x20, 21) == KIND_BLE_MOTION, "P81c motion TLC");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x4d80, 0x20, 0x20, 21) == KIND_BLE_OTHER, "M80p has no motion TLC");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x5081, 7, 0x57, 21) == KIND_BLE_OTHER, "length alone cannot identify motion");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x5081, 1, 6, 15) == KIND_BLE_OTHER, "keyboard TLC never opens as pressure");
    CHECK(UkeBridgeClassifyHid(0x0022, 0x5081, 1, 0x57, 15) == KIND_BLE_OTHER, "unverified page is not a pressure TLC");
    CHECK(UkeBridgeMatchesBleReport(KIND_BLE_PRESSURE, 5, 15), "pressure report");
    CHECK(UkeBridgeMatchesBleReport(KIND_BLE_MOTION, 6, 21), "motion report");
    CHECK(!UkeBridgeMatchesBleReport(KIND_BLE_PRESSURE, 6, 21), "motion cannot enter through pressure reader");
    CHECK(!UkeBridgeMatchesBleReport(KIND_BLE_MOTION, 5, 15), "pressure cannot enter through motion reader");
    CHECK(!UkeBridgeMatchesBleReport(KIND_BLE_PRESSURE, 5, 14), "truncated pressure rejected");
}

int main(void)
{
    TestErrorClassification();
    TestBackoffAndAntiSpin();
    TestSleepDisconnectReconnectAndPressureUnstick();
    TestSingleInstanceMutex();
    TestPenCollectionProfiles();

    printf("UKE_BRIDGE_HOST_TEST checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures != 0) {
        printf("UKE_BRIDGE_HOST_TEST=FAIL\n");
        return 1;
    }
    printf("UKE_BRIDGE_HOST_TEST=PASS (%d assertions)\n", g_checks);
    return 0;
}
