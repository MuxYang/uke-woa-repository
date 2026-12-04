/* SPDX-License-Identifier: MIT */
/*
 * b9_5_core.c - B9-5 GPU TLB visibility experiment core (hardware-agnostic).
 *
 * Ordering rules enforced here:
 *   - never unmap while the first dispatch may still be in flight
 *     (Dispatch op includes WaitFence=TRUE; no unmap before it succeeds);
 *   - second dispatch uses a NEW fence and must be > first fence;
 *   - PTE is read back before and after every map/unmap;
 *   - any inconsistency STOPs immediately: no further hardware operation,
 *     no automatic cleanup that could destroy evidence.
 */
#include "b9_5_core.h"

#define B95_EXPECT(cond, rc, res) do { \
    if (!(cond)) { return (rc); } \
} while (0)

/* In B9_5_Run: on STOP, publish the partial result before returning. */
#define B95_CHECK(cond, rc) do { \
    if (!(cond)) { R.Status = (rc); *Result = R; return (rc); } \
} while (0)

static void B95_Log(const B9_5_OPS *Ops, const char *Text)
{
    if (Ops->Log != (void (*)(void *, const char *))0) {
        Ops->Log(Ops->Ctx, Text);
    }
}

static b95_status B95_ExpectPte(const B9_5_OPS *Ops, b95_u64 Iova, b95_u64 ExpectRaw,
                                const char *Tag, B9_5_RESULT *Res)
{
    (void)Tag;
    (void)Res;
    b95_u64 raw = 0;
    b95_status st = Ops->ReadPte(Ops->Ctx, Iova, &raw);
    B95_EXPECT(st == B95_OK, st, Res);
    B95_EXPECT(raw == ExpectRaw, B95_PTE_MISMATCH, Res);
    return B95_OK;
}

b95_status B9_5_Run(const B9_5_CONFIG *Config, const B9_5_OPS *Ops, B9_5_RESULT *Result)
{
    B9_5_RESULT R;
    b95_u32 fsr = 0, tlb = 0, val = 0, fence = 0;
    b95_u64 expectA, expectB;
    b95_status st;

    if (Config == (const B9_5_CONFIG *)0 || Ops == (const B9_5_OPS *)0 ||
        Result == (B9_5_RESULT *)0 || Config->Size == 0 ||
        Ops->Map == 0 || Ops->Unmap == 0 || Ops->ReadPte == 0 ||
        Ops->ReadFsr == 0 || Ops->ReadTlbStatus == 0 || Ops->WriteWord == 0 ||
        Ops->ReadWord == 0 || Ops->Dispatch == 0) {
        return B95_BAD_PARAM;
    }
    for (b95_u32 i = 0; i < (b95_u32)sizeof(R); i++) {
        ((unsigned char *)&R)[i] = 0;
    }
    R.Status = B95_OK;
    expectA = (Config->PaA & ~(b95_u64)0xFFF) | (Config->PteAttrs & 0xFFF);
    expectB = (Config->PaB & ~(b95_u64)0xFFF) | (Config->PteAttrs & 0xFFF);

    /* --- phase 0: clean FSR + unmapped precondition --- */
    st = Ops->ReadFsr(Ops->Ctx, &fsr);
    B95_CHECK(st == B95_OK, st);
    B95_CHECK(fsr == 0x400u, B95_FSR_UNEXPECTED);
    st = Ops->ReadPte(Ops->Ctx, Config->DataIova, &R.PteBefore);
    B95_CHECK(st == B95_OK, st);
    B95_CHECK(R.PteBefore == 0, B95_PRE_MAPPED);
    B95_Log(Ops, "B9-5 phase0: FSR=0x400, target IOVA unmapped");

    /* --- phase 1: page A + first GPU LDG --- */
    st = Ops->WriteWord(Ops->Ctx, Config->PaA, Config->DataOffset, Config->MagicA);
    B95_CHECK(st == B95_OK, st);
    st = Ops->WriteWord(Ops->Ctx, Config->PaA, Config->OutOffset, 0);
    B95_CHECK(st == B95_OK, st);
    st = Ops->ReadWord(Ops->Ctx, Config->PaA, Config->DataOffset, &val);
    B95_CHECK(st == B95_OK && val == Config->MagicA, B95_BAD_PARAM);

    st = Ops->Map(Ops->Ctx, Config->DataIova, Config->PaA, Config->Size, Config->PteAttrs);
    B95_CHECK(st == B95_OK, st);
    st = B95_ExpectPte(Ops, Config->DataIova, expectA, "A", &R);
    B95_CHECK(st == B95_OK, st);
    R.PteAfterA = expectA;
    st = Ops->ReadFsr(Ops->Ctx, &fsr);
    B95_CHECK(st == B95_OK && fsr == 0x400u, B95_FSR_AFTER_MAP);

    st = Ops->Dispatch(Ops->Ctx, Config->ShaderIova,
                       Config->DataIova + Config->DataOffset,
                       Config->FenceTimeoutMs, &fence);
    B95_CHECK(st == B95_OK, B95_DISPATCH1_FAIL);
    B95_CHECK(fence != 0, B95_FENCE1_FAIL);
    R.Fence1 = fence;
    R.DispatchCount = 1;
    st = Ops->ReadFsr(Ops->Ctx, &fsr);
    B95_CHECK(st == B95_OK && fsr == 0x400u, B95_FSR_AFTER_MAP);
    st = Ops->ReadWord(Ops->Ctx, Config->PaA, Config->OutOffset, &val);
    B95_CHECK(st == B95_OK, st);
    R.MagicARead = val;
    B95_CHECK(val == Config->MagicA, B95_OUTPUT1_MISMATCH);
    B95_Log(Ops, "B9-5 phase1: first LDG == magic A");

    /* --- phase 2: unmap + verify PTE cleared (only after fence completed) --- */
    st = Ops->Unmap(Ops->Ctx, Config->DataIova, Config->Size);
    B95_CHECK(st == B95_OK, B95_UNMAP_FAIL);
    R.UnmapCount = 1;
    st = B95_ExpectPte(Ops, Config->DataIova, 0, "unmap", &R);
    B95_CHECK(st == B95_OK, B95_PTE_AFTER_UNMAP);
    R.PteAfterUnmap = 0;
    st = Ops->ReadTlbStatus(Ops->Ctx, &tlb);
    B95_CHECK(st == B95_OK, st);
    B95_Log(Ops, "B9-5 phase2: IOVA unmapped, PTE=0, TLB ops completed");

    /* --- phase 3: remap same IOVA to page B + second GPU LDG (new fence) --- */
    st = Ops->WriteWord(Ops->Ctx, Config->PaB, Config->DataOffset, Config->MagicB);
    B95_CHECK(st == B95_OK, st);
    st = Ops->WriteWord(Ops->Ctx, Config->PaB, Config->OutOffset, 0);
    B95_CHECK(st == B95_OK, st);
    st = Ops->ReadWord(Ops->Ctx, Config->PaB, Config->DataOffset, &val);
    B95_CHECK(st == B95_OK && val == Config->MagicB, B95_BAD_PARAM);

    st = Ops->Map(Ops->Ctx, Config->DataIova, Config->PaB, Config->Size, Config->PteAttrs);
    B95_CHECK(st == B95_OK, st);
    st = B95_ExpectPte(Ops, Config->DataIova, expectB, "B", &R);
    B95_CHECK(st == B95_OK, st);
    R.PteAfterB = expectB;

    fence = 0;
    st = Ops->Dispatch(Ops->Ctx, Config->ShaderIova,
                       Config->DataIova + Config->DataOffset,
                       Config->FenceTimeoutMs, &fence);
    B95_CHECK(st == B95_OK, B95_DISPATCH2_FAIL);
    B95_CHECK(fence > R.Fence1, B95_FENCE2_FAIL);
    R.Fence2 = fence;
    R.DispatchCount = 2;
    st = Ops->ReadFsr(Ops->Ctx, &fsr);
    B95_CHECK(st == B95_OK && fsr == 0x400u, B95_FSR_AFTER_MAP);
    st = Ops->ReadWord(Ops->Ctx, Config->PaB, Config->OutOffset, &val);
    B95_CHECK(st == B95_OK, st);
    R.MagicBRead = val;
    if (val == Config->MagicA) {
        B95_Log(Ops, "B9-5 phase3: STALE second read (magic A) -> TLB/cache/mapping investigation");
        R.Status = B95_OUTPUT2_STALE;
        *Result = R;
        return B95_OUTPUT2_STALE;
    }
    B95_CHECK(val == Config->MagicB, B95_OUTPUT2_MISMATCH);
    B95_Log(Ops, "B9-5 phase3: second LDG == magic B (new PA visible)");

    /* --- phase 4: final unmap / cleanup --- */
    st = Ops->Unmap(Ops->Ctx, Config->DataIova, Config->Size);
    B95_CHECK(st == B95_OK, B95_CLEANUP_FAIL);
    R.UnmapCount = 2;
    st = Ops->ReadPte(Ops->Ctx, Config->DataIova, &R.FinalPte);
    B95_CHECK(st == B95_OK, st);
    B95_CHECK(R.FinalPte == 0, B95_PTE_AFTER_UNMAP);
    st = Ops->ReadFsr(Ops->Ctx, &R.FsrFinal);
    B95_CHECK(st == B95_OK, st);
    st = Ops->ReadTlbStatus(Ops->Ctx, &R.TlbStatusFinal);
    B95_CHECK(st == B95_OK, st);
    B95_CHECK(R.FsrFinal == 0x400u, B95_FSR_UNEXPECTED);

    *Result = R;
    Result->Status = B95_OK;
    B95_Log(Ops, "B9-5 RESULT: PASS (same IOVA: PA-A then PA-B, GPU saw both)");
    return B95_OK;
}
