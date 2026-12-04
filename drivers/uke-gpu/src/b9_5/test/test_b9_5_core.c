/* SPDX-License-Identifier: MIT */
/*
 * test_b9_5_core.c - B9-5B host validation of the B9-5 core state machine.
 *
 * Fake SMMU/GPU/CPU-page backend with failure injection. Verifies:
 *   - happy path (same IOVA, PA-A then PA-B, new fence);
 *   - STOP semantics at every stage (no unsafe cleanup, no unmap before fence);
 *   - PTE attribute stability (0x743 unchanged);
 *   - required log fields/phases.
 */
#include "../b9_5_core.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int g_Pass;
static int g_Fail;

#define CHECK(Cond, Name)                                                   \
    do {                                                                    \
        if (Cond) { g_Pass++; printf("PASS  %s\n", (Name)); }               \
        else { g_Fail++; printf("FAIL  %s (%s:%d)\n", (Name), __FILE__, __LINE__); } \
    } while (0)

typedef struct _WORLD {
    b95_u64 PaA, PaB;
    b95_u64 Pte;
    b95_u64 MappedPa;
    b95_u64 LastAttrs;
    b95_u32 WordsA[1024], WordsB[1024];
    b95_u32 MagicA, MagicB;
    b95_u32 DataOff, OutOff;
    b95_u32 Fsr;
    b95_u32 Fence;
    b95_u32 MapCount, UnmapCount, DispatchCount;
    bool UnmapBeforeFence;
    bool LastDispatchDone;
    char Events[64][64];
    int EventCount;
    char Logs[64][128];
    int LogCount;
    /* failure injection */
    int FailMap, FailUnmap, FailDispatch, FailFence, ZeroFence;
    int FailReadPte, ForcePteRaw, ForcePte;
    int StaleSecond, BadOutput1, BadOutput2;
    int FailDispatchAt, ZeroFenceAt, LeavePteAfterUnmap;
    int FsrFaultAfterMap, FailTlbStatus;
} WORLD;

static void WorldEvent(WORLD *W, const char *Tag)
{
    if (W->EventCount < 64) {
        snprintf(W->Events[W->EventCount], sizeof(W->Events[0]), "%s", Tag);
        W->EventCount++;
    }
}

static b95_status OpMap(void *Ctx, b95_u64 Iova, b95_u64 Pa, b95_u64 Size, b95_u64 Attrs)
{
    WORLD *W = (WORLD *)Ctx;
    (void)Size;
    (void)Iova;
    if (W->FailMap) return -100;
    if (W->Pte != 0) return -101;
    W->Pte = (Pa & ~(b95_u64)0xFFF) | (Attrs & 0xFFF);
    W->MappedPa = Pa;
    W->LastAttrs = Attrs;
    W->MapCount++;
    if (W->FsrFaultAfterMap) W->Fsr = 0x402;
    WorldEvent(W, Pa == W->PaA ? "map:A" : "map:B");
    return 0;
}

static b95_status OpUnmap(void *Ctx, b95_u64 Iova, b95_u64 Size)
{
    WORLD *W = (WORLD *)Ctx;
    (void)Iova; (void)Size;
    if (W->FailUnmap) return -110;
    if (!W->LastDispatchDone) W->UnmapBeforeFence = true;
    if (!W->LeavePteAfterUnmap) W->Pte = 0; else W->Pte = W->Pte;
    W->MappedPa = 0;
    W->UnmapCount++;
    WorldEvent(W, "unmap");
    return 0;
}

static b95_status OpReadPte(void *Ctx, b95_u64 Iova, b95_u64 *RawPte)
{
    WORLD *W = (WORLD *)Ctx;
    (void)Iova;
    if (W->FailReadPte) return -120;
    *RawPte = (W->ForcePte && W->Pte != 0) ? W->ForcePteRaw : W->Pte;
    return 0;
}

static b95_status OpReadFsr(void *Ctx, b95_u32 *Fsr)
{
    WORLD *W = (WORLD *)Ctx;
    *Fsr = W->Fsr;
    return 0;
}

static b95_status OpReadTlb(void *Ctx, b95_u32 *Status)
{
    WORLD *W = (WORLD *)Ctx;
    if (W->FailTlbStatus) return -130;
    *Status = 0;
    return 0;
}

static b95_u32 *WordPtr(WORLD *W, b95_u64 Pa)
{
    if (Pa == W->PaA) return W->WordsA;
    if (Pa == W->PaB) return W->WordsB;
    return NULL;
}

static b95_status OpWriteWord(void *Ctx, b95_u64 Pa, b95_u32 Off, b95_u32 Val)
{
    WORLD *W = (WORLD *)Ctx;
    b95_u32 *P = WordPtr(W, Pa);
    if (!P) return -140;
    P[Off / 4u] = Val;
    return 0;
}

static b95_status OpReadWord(void *Ctx, b95_u64 Pa, b95_u32 Off, b95_u32 *Val)
{
    WORLD *W = (WORLD *)Ctx;
    b95_u32 *P = WordPtr(W, Pa);
    if (!P) return -150;
    *Val = P[Off / 4u];
    return 0;
}

static b95_status OpDispatch(void *Ctx, b95_u64 ShaderIova, b95_u64 ConstantAddr,
                             b95_u32 Timeout, b95_u32 *FenceOut)
{
    WORLD *W = (WORLD *)Ctx;
    b95_u32 val = 0;
    (void)ShaderIova; (void)ConstantAddr; (void)Timeout;
    W->DispatchCount++;
    W->Fence++;
    *FenceOut = (W->ZeroFence || (W->ZeroFenceAt && W->DispatchCount == (b95_u32)W->ZeroFenceAt)) ? 0 : W->Fence;
    if (W->FailDispatch || (W->FailDispatchAt && W->DispatchCount == (b95_u32)W->FailDispatchAt)) return -160;
    if (W->FailFence) { W->LastDispatchDone = true; return -161; }
    W->LastDispatchDone = true;
    if (W->MappedPa == 0) return -162;
    /* emulate S6-J shader: load input word from mapped page, store to out offset */
    val = WordPtr(W, W->MappedPa)[W->DataOff / 4u];
    if (W->DispatchCount == 2 && W->StaleSecond) val = W->MagicA;
    if (W->DispatchCount == 1 && W->BadOutput1) val ^= 0xFFFFFFFFu;
    if (W->DispatchCount == 2 && W->BadOutput2) val ^= 0xFFFFFFFFu;
    WordPtr(W, W->MappedPa)[W->OutOff / 4u] = val;
    WorldEvent(W, W->DispatchCount == 1 ? "dispatch1" : "dispatch2");
    return 0;
}

static void OpLog(void *Ctx, const char *Text)
{
    WORLD *W = (WORLD *)Ctx;
    if (W->LogCount < 64) {
        snprintf(W->Logs[W->LogCount], sizeof(W->Logs[0]), "%s", Text);
        W->LogCount++;
    }
}

static void InitWorld(WORLD *W, int boot)
{
    memset(W, 0, sizeof(*W));
    W->PaA = boot ? 0x100000ull : 0x100000ull;
    W->PaB = 0x200000ull;
    W->MagicA = 0x11111111u;
    W->MagicB = 0x22222222u;
    W->DataOff = 0x800u;
    W->OutOff = 0x10u;
    W->Fsr = 0x400u;
    W->LastDispatchDone = true;
}

static const B9_5_OPS g_Ops = {
    NULL,
    OpMap, OpUnmap, OpReadPte, OpReadFsr, OpReadTlb,
    OpWriteWord, OpReadWord, OpDispatch, OpLog
};

static B9_5_OPS OpsFor(WORLD *W)
{
    B9_5_OPS O = g_Ops;
    O.Ctx = W;
    return O;
}

static B9_5_CONFIG ConfigFor(WORLD *W)
{
    B9_5_CONFIG C;
    memset(&C, 0, sizeof(C));
    C.DataIova = 0x320000ull;
    C.ShaderIova = 0x310000ull;
    C.PaA = W->PaA;
    C.PaB = W->PaB;
    C.Size = 0x1000;
    C.DataOffset = W->DataOff;
    C.OutOffset = W->OutOff;
    C.MagicA = W->MagicA;
    C.MagicB = W->MagicB;
    C.PteAttrs = 0x743ull;
    C.FenceTimeoutMs = 500;
    return C;
}

#define RUN_SCENARIO(W, R) do { \
    B9_5_OPS _o = OpsFor(W); B9_5_CONFIG _c = ConfigFor(W); \
    memset(&(R), 0xCC, sizeof(R)); B9_5_Run(&_c, &_o, &(R)); \
} while (0)

static void HappyPath(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1);
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_OK, "happy: status OK");
    CHECK(W.MapCount == 2 && W.UnmapCount == 2, "happy: 2 maps / 2 unmaps");
    CHECK(W.DispatchCount == 2, "happy: 2 dispatches");
    CHECK(R.Fence1 != 0 && R.Fence2 > R.Fence1, "happy: new fence for second dispatch");
    CHECK(R.MagicARead == W.MagicA && R.MagicBRead == W.MagicB, "happy: GPU outputs A then B");
    CHECK(R.PteAfterA == (0x100000ull | 0x743) && R.PteAfterB == (0x200000ull | 0x743),
          "happy: PTE PA changes, attrs stay 0x743");
    CHECK(W.LastAttrs == 0x743, "happy: no PTE attribute modification");
    CHECK(W.EventCount >= 6 && strcmp(W.Events[0], "map:A") == 0 &&
          strcmp(W.Events[1], "dispatch1") == 0 && strcmp(W.Events[2], "unmap") == 0 &&
          strcmp(W.Events[3], "map:B") == 0, "happy: strict event order A->LDG->unmap->B->LDG");
    CHECK(!W.UnmapBeforeFence, "happy: unmap only after dispatch fence");
    CHECK(R.FinalPte == 0 && R.FsrFinal == 0x400u, "happy: clean final state");
    CHECK(W.LogCount >= 4, "happy: phase logs captured");
}

static void Dispatch1Fail(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.FailDispatch = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_DISPATCH1_FAIL, "dispatch1 fail: STOP code");
    CHECK(W.UnmapCount == 0 && W.MapCount == 1, "dispatch1 fail: no unmap/remap attempted");
}

static void ZeroFence1(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.ZeroFence = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_FENCE1_FAIL, "fence1 zero: STOP code");
    CHECK(W.UnmapCount == 0, "fence1 zero: no unmap");
}

static void Fence1Timeout(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.FailFence = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_DISPATCH1_FAIL, "fence1 timeout: reported as dispatch failure");
    CHECK(W.UnmapCount == 0, "fence1 timeout: no unmap");
}

static void Output1Mismatch(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.BadOutput1 = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_OUTPUT1_MISMATCH, "output1 mismatch: STOP code");
    CHECK(W.UnmapCount == 0, "output1 mismatch: no unmap (state preserved)");
}

static void PreMapped(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.Pte = 0xABC000ull | 0x703u;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_PRE_MAPPED, "pre-mapped: target IOVA refusal");
    CHECK(W.MapCount == 0, "pre-mapped: no map attempted");
}

static void MapFail(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.FailMap = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status != B95_OK, "map fail: STOP with error");
    CHECK(W.DispatchCount == 0, "map fail: no dispatch");
}

static void PteMismatch(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.ForcePte = 1; W.ForcePteRaw = 0xDEAD000ull | 0x743u;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_PTE_MISMATCH, "PTE mismatch: STOP code");
    CHECK(W.DispatchCount == 0, "PTE mismatch: no GPU access on unverified mapping");
}

static void UnmapFail(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.FailUnmap = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_UNMAP_FAIL, "unmap fail: STOP code");
    CHECK(W.MapCount == 1 && W.DispatchCount == 1, "unmap fail: no remap/second dispatch");
}

static void PteAfterUnmapNonZero(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.LeavePteAfterUnmap = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_PTE_AFTER_UNMAP, "PTE after unmap nonzero: STOP code");
    CHECK(W.DispatchCount == 1, "PTE after unmap nonzero: no second GPU dispatch");
    CHECK(W.MapCount == 1, "PTE after unmap nonzero: no remap");
}

static void Dispatch2Fail(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.FailDispatchAt = 2;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_DISPATCH2_FAIL, "dispatch2 fail: STOP code");
    CHECK(W.DispatchCount == 2 && W.UnmapCount == 1, "dispatch2 fail: no second unmap");
}

static void Fence2Fail(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.ZeroFenceAt = 2;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_FENCE2_FAIL, "fence2: zero/invalid fence detected");
    CHECK(W.MapCount == 2 && W.UnmapCount == 1, "fence2: first phase completed, no cleanup");
}

static void StaleSecond(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.StaleSecond = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_OUTPUT2_STALE, "stale second read: classified as STALE");
    CHECK(R.MagicBRead == W.MagicA, "stale second read: old magic observed");
}

static void BadOutput2(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.BadOutput2 = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_OUTPUT2_MISMATCH, "output2 mismatch: STOP code");
}

static void FsrFault(void)
{
    WORLD W; B9_5_RESULT R;
    InitWorld(&W, 1); W.Fsr = 0x402u;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_FSR_UNEXPECTED, "FSR fault before experiment: STOP");
    InitWorld(&W, 1); W.FsrFaultAfterMap = 1;
    RUN_SCENARIO(&W, R);
    CHECK(R.Status == B95_FSR_AFTER_MAP, "FSR fault after map: STOP before GPU dispatch");
    CHECK(W.DispatchCount == 0, "FSR fault: no GPU dispatch");
}

static void BadParams(void)
{
    B9_5_RESULT R;
    B9_5_CONFIG C; B9_5_OPS O;
    memset(&C, 0, sizeof(C)); memset(&O, 0, sizeof(O));
    CHECK(B9_5_Run(NULL, &O, &R) == B95_BAD_PARAM, "bad param: null config");
    CHECK(B9_5_Run(&C, &O, &R) == B95_BAD_PARAM, "bad param: empty ops/config");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("=== B9-5 core host validation (B9-5B) ===\n");
    HappyPath();
    Dispatch1Fail();
    ZeroFence1();
    Fence1Timeout();
    Output1Mismatch();
    PreMapped();
    MapFail();
    PteMismatch();
    UnmapFail();
    PteAfterUnmapNonZero();
    Dispatch2Fail();
    Fence2Fail();
    StaleSecond();
    BadOutput2();
    FsrFault();
    BadParams();
    printf("=== result: %d passed, %d failed ===\n", g_Pass, g_Fail);
    return g_Fail == 0 ? 0 : 1;
}
