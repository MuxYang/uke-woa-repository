/* SPDX-License-Identifier: MIT */
/*
 * b9_5_core.h - B9-5 GPU TLB visibility experiment (design + host-verifiable core).
 *
 * The core is hardware-agnostic: all SMMU/GPU/CPU-page operations go through the
 * B9_5_OPS callbacks. Host tests use fake ops; harness v2 (B9-5C/D) implements
 * the same ops with the frozen stage7-memory-v2 SMMU module + Stage 6 dispatch.
 *
 * Experiment (one run, two dispatches):
 *   1) map DATA_IOVA -> PA-A (magic A pre-seeded), GPU LDG, fence wait
 *   2) verify output A
 *   3) unmap (begin/invalidate/sync/commit), verify PTE == 0
 *   4) map same DATA_IOVA -> PA-B (magic B pre-seeded), GPU LDG, NEW fence
 *   5) verify output B  => same IOVA now resolves to PA-B
 *
 * This deliberately never modifies PTE attributes (0x703-vs-0x743 study is
 * separate); the data page uses the Stage 6 verified 0x743 encoding.
 */
#ifndef B9_5_CORE_H
#define B9_5_CORE_H

#ifdef B9_5_HOST_TEST
#include <stdint.h>
typedef uint64_t b95_u64;
typedef uint32_t b95_u32;
typedef int32_t  b95_status;
#else
#include <ntddk.h>
typedef ULONG64 b95_u64;
typedef ULONG   b95_u32;
typedef LONG    b95_status;
#endif

/* status codes */
#define B95_OK                      0
#define B95_BAD_PARAM              -1
#define B95_FSR_UNEXPECTED         -2
#define B95_PRE_MAPPED             -3
#define B95_PTE_MISMATCH           -4
#define B95_DISPATCH1_FAIL         -5
#define B95_FENCE1_FAIL            -6
#define B95_OUTPUT1_MISMATCH       -7
#define B95_UNMAP_FAIL             -8
#define B95_PTE_AFTER_UNMAP        -9
#define B95_DISPATCH2_FAIL        -10
#define B95_FENCE2_FAIL           -11
#define B95_OUTPUT2_STALE         -12   /* second dispatch returned PA-A's value */
#define B95_OUTPUT2_MISMATCH      -13
#define B95_CLEANUP_FAIL          -14
#define B95_FSR_AFTER_MAP         -15

typedef struct _B9_5_CONFIG {
    b95_u64 DataIova;        /* same IOVA for both dispatches (default 0x320000) */
    b95_u64 ShaderIova;      /* fixed Stage 6 S6-J shader page (0x310000) */
    b95_u64 PaA;
    b95_u64 PaB;
    b95_u64 Size;            /* page size, default 0x1000 */
    b95_u32 DataOffset;      /* magic input offset in page (S6-J: 0x800) */
    b95_u32 OutOffset;       /* shader output offset in page (S6-J: 0x10) */
    b95_u32 MagicA;
    b95_u32 MagicB;
    b95_u64 PteAttrs;        /* fixed 0x743; must not be changed */
    b95_u32 FenceTimeoutMs;
} B9_5_CONFIG;

typedef struct _B9_5_OPS {
    void *Ctx;
    /* SMMU / VA operations (implemented by harness v2 over stage7-memory-v2) */
    b95_status (*Map)(void *Ctx, b95_u64 Iova, b95_u64 Pa, b95_u64 Size, b95_u64 Attrs);
    b95_status (*Unmap)(void *Ctx, b95_u64 Iova, b95_u64 Size);
    b95_status (*ReadPte)(void *Ctx, b95_u64 Iova, b95_u64 *RawPte);
    b95_status (*ReadFsr)(void *Ctx, b95_u32 *Fsr);
    b95_status (*ReadTlbStatus)(void *Ctx, b95_u32 *Status);
    /* CPU-side page data (harness uses CpuVa of UkeGpuAlloc pages) */
    b95_status (*WriteWord)(void *Ctx, b95_u64 Pa, b95_u32 Offset, b95_u32 Value);
    b95_status (*ReadWord)(void *Ctx, b95_u64 Pa, b95_u32 Offset, b95_u32 *Value);
    /* GPU dispatch with WaitFence=TRUE; on success returns this dispatch's fence */
    b95_status (*Dispatch)(void *Ctx, b95_u64 ShaderIova, b95_u64 ConstantAddr,
                           b95_u32 FenceTimeoutMs, b95_u32 *FenceSeqOut);
    void (*Log)(void *Ctx, const char *Text);
} B9_5_OPS;

typedef struct _B9_5_RESULT {
    b95_status Status;
    b95_u64 PteBefore;
    b95_u64 PteAfterA;
    b95_u64 PteAfterUnmap;
    b95_u64 PteAfterB;
    b95_u64 FinalPte;
    b95_u32 MagicARead;
    b95_u32 MagicBRead;
    b95_u32 Fence1;
    b95_u32 Fence2;
    b95_u32 FsrFinal;
    b95_u32 TlbStatusFinal;
    b95_u32 UnmapCount;
    b95_u32 DispatchCount;
} B9_5_RESULT;

/* Run the full A/B experiment. Returns 0 on PASS, negative status otherwise. */
b95_status B9_5_Run(const B9_5_CONFIG *Config, const B9_5_OPS *Ops, B9_5_RESULT *Result);

#endif /* B9_5_CORE_H */
