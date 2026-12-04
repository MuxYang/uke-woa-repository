/* SPDX-License-Identifier: MIT */
/*
 * uke_fence_core.h - Stage 7-C3: monotonic GPU fence core (host-testable).
 *
 * Semantics:
 *   - values are monotonically increasing within a generation (epoch);
 *   - signaling is idempotent for already-completed values;
 *   - a device reset starts a new epoch: old values become invalid, waits on
 *     them fail, and new submissions receive values from the new epoch;
 *   - errors are sticky per fence instance.
 */
#ifndef UKE_FENCE_CORE_H
#define UKE_FENCE_CORE_H

#include "uke_sched_platform.h"

#define UKE_FENCE_MAX   32u
#define UKE_FENCE_MAGIC 0x55464E43u   /* 'UFNC' */

typedef enum _UKE_FENCE_STATE {
    UKE_FENCE_UNSIGNALLED = 0,
    UKE_FENCE_SIGNALLED,
    UKE_FENCE_ERROR
} UKE_FENCE_STATE;

typedef struct _UKE_FENCE_BACKEND {
    void *Ctx;
    /* Block until Seq completes or timeout; backend may also signal the fence
     * through the host signal path (tests emulate both). */
    uke_status (*Wait)(void *Ctx, uke_u64 Seq, uke_u32 TimeoutMs);
} UKE_FENCE_BACKEND;

typedef struct _UKE_FENCE {
    uke_u32 Magic;
    uke_u32 Id;
    uke_u32 OwnerId;
    uke_u32 Epoch;
    uke_u64 Signaled;      /* highest completed value in current epoch */
    uke_u64 NextSeq;       /* highest value assigned by AllocValue */
    UKE_FENCE_STATE State;
    uke_status ErrorCode;
    uke_u32 RefCount;
    uke_u8  InUse;
} UKE_FENCE;

uke_status UkeFenceCoreInit(const UKE_FENCE_BACKEND *Backend);
uke_status UkeFenceCreate(uke_u32 OwnerId, UKE_FENCE **OutFence);
uke_status UkeFenceAllocValue(UKE_FENCE *Fence, uke_u64 *SeqOut);
uke_status UkeFenceSignal(UKE_FENCE *Fence, uke_u64 Seq);
uke_status UkeFenceWait(UKE_FENCE *Fence, uke_u64 Seq, uke_u32 TimeoutMs);
uke_status UkeFenceMarkError(UKE_FENCE *Fence, uke_status Code);
uke_status UkeFenceDeviceReset(void);
uke_status UkeFenceRetain(UKE_FENCE *Fence);
uke_status UkeFenceRelease(UKE_FENCE *Fence);
uke_status UkeFenceQuery(UKE_FENCE *Fence, UKE_FENCE_STATE *State,
                         uke_u64 *Signaled, uke_u64 *NextSeq, uke_u32 *Epoch,
                         uke_status *ErrorCode);
uke_status UkeFenceDestroy(UKE_FENCE *Fence);

#endif /* UKE_FENCE_CORE_H */
