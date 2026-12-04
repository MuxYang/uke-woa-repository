/* SPDX-License-Identifier: MIT */
/*
 * uke_gpu_context.h - Stage 7-C1: per-context dispatch/parity state.
 *
 * Replaces the frozen Stage 6 global `g_DispatchIndex` model:
 *   - DispatchIndex / parity / last fence / submission state belong to a CONTEXT;
 *   - dummy page is a shared read-only VA (reference), not global driver state;
 *   - independent contexts never influence each other's parity (unit-tested).
 *
 * No WDDM headers: this module is portable and host-testable.
 */
#ifndef UKE_GPU_CONTEXT_H
#define UKE_GPU_CONTEXT_H

#include "uke_context_platform.h"

#define UKE_CONTEXT_MAX        8

/* Context flags */
#define UKE_CONTEXT_FLAG_EMULATE_SYSVALS   0x0001u

/* Context state flags (internal, visible via query) */
#define UKE_CONTEXT_STATE_ACTIVE       0x0001u
#define UKE_CONTEXT_STATE_NEEDS_RESET  0x0002u

typedef struct _UKE_GPU_CONTEXT_DISPATCH {
    uke_u64 ShaderIova;
    uke_u64 ShaderInstrUnits;
    uke_u32 GroupCountX;
    uke_u32 GroupCountY;
    uke_u32 GroupCountZ;
    uke_u32 LocalSizeX;
    uke_u32 LocalSizeY;
    uke_u32 LocalSizeZ;
    const uke_u32 *ConstantDwords;   /* optional (NULL allowed) */
    uke_u32 ConstantDwordCount;
    uke_u8  WaitFence;
    uke_u32 FenceTimeoutMs;
    uke_u32 FenceSequenceOut;        /* out when WaitFence */
} UKE_GPU_CONTEXT_DISPATCH;

typedef struct _UKE_GPU_CONTEXT_BACKEND {
    /* Submit one END-only dummy dispatch that consumes a hardware context slot. */
    uke_status (*SubmitDummy)(void *Ctx, uke_u64 DummyVa);
    /* Submit the real dispatch work. */
    uke_status (*SubmitReal)(void *Ctx, const UKE_GPU_CONTEXT_DISPATCH *Dispatch);
    /* Fence operations (7-C; fake backend in host tests). */
    uke_status (*FenceInsert)(void *Ctx, uke_u32 *Sequence);
    uke_status (*FenceWait)(void *Ctx, uke_u32 Sequence, uke_u32 TimeoutMs);
    void *Ctx;
} UKE_GPU_CONTEXT_BACKEND;

typedef struct _UKE_GPU_CONTEXT_STATE {
    uke_u32 ContextId;
    uke_u64 DispatchIndex;      /* per-context real dispatch count (parity source) */
    uke_u32 LastFence;
    uke_u32 Flags;
    uke_u32 State;              /* ACTIVE / NEEDS_RESET */
    uke_u64 DummyVa;            /* shared read-only dummy page reference */
    UKE_GPU_CONTEXT_BACKEND Backend;
    UKE_CONTEXT_LOCK Lock;
    /* observability */
    uke_u32 Submits;
    uke_u32 DummySubmits;
    uke_u32 FenceInserts;
    uke_u32 FenceWaits;
    uke_u32 Failures;
    uke_u8  InUse;
} UKE_GPU_CONTEXT_STATE;

/* system/pool */
uke_status UkeContextSystemInit(void);
uke_status UkeContextCreate(uke_u32 ContextId, uke_u32 Flags, uke_u64 DummyVa,
                            const UKE_GPU_CONTEXT_BACKEND *Backend,
                            UKE_GPU_CONTEXT_STATE **OutContext);
uke_status UkeContextDestroy(UKE_GPU_CONTEXT_STATE *Context);

/* parity-aware dispatch */
uke_status UkeContextDispatch(UKE_GPU_CONTEXT_STATE *Context,
                              UKE_GPU_CONTEXT_DISPATCH *Dispatch);

/* explicit fence operations */
uke_status UkeContextFenceInsert(UKE_GPU_CONTEXT_STATE *Context, uke_u32 *Sequence);
uke_status UkeContextFenceWait(UKE_GPU_CONTEXT_STATE *Context, uke_u32 Sequence,
                               uke_u32 TimeoutMs);

/* recovery: after a failed sequence the context must be reset before reuse */
uke_status UkeContextReset(UKE_GPU_CONTEXT_STATE *Context);

/* query */
uke_status UkeContextGetState(const UKE_GPU_CONTEXT_STATE *Context,
                              UKE_GPU_CONTEXT_STATE *OutCopy);

#endif /* UKE_GPU_CONTEXT_H */
