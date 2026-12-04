/* SPDX-License-Identifier: MIT */
/*
 * uke_submit_core.h - Stage 7-C3: FIFO submission queue core (host-testable).
 *
 * Scope (7-D Lab): single context, single in-flight submission, strict FIFO.
 * The queue owns submission bookkeeping only; command execution, fences and
 * resource lifetimes are delegated to the backend callbacks.
 */
#ifndef UKE_SUBMIT_CORE_H
#define UKE_SUBMIT_CORE_H

#include "uke_sched_platform.h"
#include "uke_fence_core.h"

#define UKE_SUBMIT_MAX            8u
#define UKE_SUBMIT_MAX_RESOURCES  8u
#define UKE_SUBMIT_MAGIC          0x5553424Du   /* 'USBM' */

typedef enum _UKE_SUBMIT_STATE {
    UKE_SUBMIT_QUEUED = 0,
    UKE_SUBMIT_SUBMITTED,
    UKE_SUBMIT_COMPLETED,
    UKE_SUBMIT_FAILED,
    UKE_SUBMIT_CANCELLED
} UKE_SUBMIT_STATE;

typedef struct _UKE_SUBMISSION {
    uke_u32 Magic;
    uke_u32 Id;
    uke_u32 ContextId;
    uke_u32 State;
    uke_u32 ResourceCount;
    uke_status ErrorCode;
    uke_u64 FenceSeq;
    void *Resources[UKE_SUBMIT_MAX_RESOURCES];
    uke_u8 InUse;
} UKE_SUBMISSION;

typedef struct _UKE_SUBMIT_BACKEND {
    void *Ctx;
    uke_status (*Submit)(void *Ctx, uke_u32 ContextId, void *const *Resources,
                         uke_u32 ResourceCount, uke_u64 FenceSeq);
    uke_status (*WaitFence)(void *Ctx, uke_u64 FenceSeq, uke_u32 TimeoutMs);
    void (*ResourceRetain)(void *Ctx, void *Resource);
    void (*ResourceRelease)(void *Ctx, void *Resource);
    /* Called when an in-flight submission fails (timeout/error) -> TDR layer. */
    uke_status (*TdrNotify)(void *Ctx, uke_u32 SubmissionId, uke_status Error);
} UKE_SUBMIT_BACKEND;

typedef struct _UKE_SUBMIT_STATS {
    uke_u32 Queued;
    uke_u32 Submitted;
    uke_u32 Completed;
    uke_u32 Failed;
    uke_u32 Cancelled;
    uke_u32 TotalEnqueued;
    uke_u32 TotalCompleted;
} UKE_SUBMIT_STATS;

typedef struct _UKE_SUBMIT_QUEUE {
    UKE_SUBMIT_BACKEND Backend;
    UKE_FENCE *Fence;
    UKE_SUBMISSION Subs[UKE_SUBMIT_MAX];
    uke_u32 NextId;
    uke_u32 ActiveId;
    UKE_SUBMIT_STATS Stats;
    uke_u8 Inited;
} UKE_SUBMIT_QUEUE;

uke_status UkeSubmitQueueInit(UKE_SUBMIT_QUEUE *Queue, const UKE_SUBMIT_BACKEND *Backend,
                              UKE_FENCE *Fence);
uke_status UkeSubmitEnqueue(UKE_SUBMIT_QUEUE *Queue, uke_u32 ContextId,
                            void *const *Resources, uke_u32 ResourceCount,
                            uke_u32 *SubmissionIdOut);
uke_status UkeSubmitRunNext(UKE_SUBMIT_QUEUE *Queue, uke_u32 TimeoutMs);
uke_status UkeSubmitCancel(UKE_SUBMIT_QUEUE *Queue, uke_u32 SubmissionId);
uke_status UkeSubmitQuery(UKE_SUBMIT_QUEUE *Queue, uke_u32 SubmissionId,
                          UKE_SUBMIT_STATE *State, uke_u64 *FenceSeq,
                          uke_status *ErrorCode);
uke_status UkeSubmitGetStats(UKE_SUBMIT_QUEUE *Queue, UKE_SUBMIT_STATS *Stats);
uke_status UkeSubmitOnDeviceReset(UKE_SUBMIT_QUEUE *Queue);

#endif /* UKE_SUBMIT_CORE_H */
