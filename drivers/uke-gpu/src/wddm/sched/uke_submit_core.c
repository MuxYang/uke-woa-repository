/* SPDX-License-Identifier: MIT */
/*
 * uke_submit_core.c - Stage 7-C3: FIFO submission queue core.
 */
#include "uke_submit_core.h"

static UKE_SUBMISSION *FindReusableSlot(UKE_SUBMIT_QUEUE *Q)
{
    UKE_SUBMISSION *Oldest = (UKE_SUBMISSION *)0;
    uke_u32 i;
    for (i = 0; i < UKE_SUBMIT_MAX; i++) {
        UKE_SUBMISSION *S = &Q->Subs[i];
        if (!S->InUse) { return S; }
        if (S->State == UKE_SUBMIT_COMPLETED || S->State == UKE_SUBMIT_CANCELLED ||
            S->State == UKE_SUBMIT_FAILED) {
            if (Oldest == (UKE_SUBMISSION *)0 || S->Id < Oldest->Id) { Oldest = S; }
        }
    }
    return Oldest;
}

static UKE_SUBMISSION *FindSub(UKE_SUBMIT_QUEUE *Q, uke_u32 Id)
{
    uke_u32 i;
    for (i = 0; i < UKE_SUBMIT_MAX; i++) {
        if (Q->Subs[i].InUse && Q->Subs[i].Magic == UKE_SUBMIT_MAGIC && Q->Subs[i].Id == Id) {
            return &Q->Subs[i];
        }
    }
    return (UKE_SUBMISSION *)0;
}

static void ReleaseResources(UKE_SUBMIT_QUEUE *Q, UKE_SUBMISSION *S)
{
    uke_u32 i;
    if (Q->Backend.ResourceRelease == 0) { return; }
    for (i = 0; i < S->ResourceCount; i++) {
        Q->Backend.ResourceRelease(Q->Backend.Ctx, S->Resources[i]);
    }
    S->ResourceCount = 0;
}

static void RetainResources(UKE_SUBMIT_QUEUE *Q, UKE_SUBMISSION *S)
{
    uke_u32 i;
    if (Q->Backend.ResourceRetain == 0) { return; }
    for (i = 0; i < S->ResourceCount; i++) {
        Q->Backend.ResourceRetain(Q->Backend.Ctx, S->Resources[i]);
    }
}

uke_status UkeSubmitQueueInit(UKE_SUBMIT_QUEUE *Queue, const UKE_SUBMIT_BACKEND *Backend,
                              UKE_FENCE *Fence)
{
    if (Queue == (UKE_SUBMIT_QUEUE *)0 || Backend == (const UKE_SUBMIT_BACKEND *)0 ||
        Fence == (UKE_FENCE *)0 || Backend->Submit == 0 || Backend->WaitFence == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_SCHED_ZERO(Queue, sizeof(*Queue));
    Queue->Backend = *Backend;
    Queue->Fence = Fence;
    Queue->NextId = 1;
    Queue->Inited = 1;
    UKE_SCHED_LOG0("submit queue init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitEnqueue(UKE_SUBMIT_QUEUE *Queue, uke_u32 ContextId,
                            void *const *Resources, uke_u32 ResourceCount,
                            uke_u32 *SubmissionIdOut)
{
    UKE_SUBMISSION *S = (UKE_SUBMISSION *)0;
    uke_u32 i;
    uke_u64 seq = 0;
    uke_status St;

    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited ||
        SubmissionIdOut == (uke_u32 *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (ResourceCount > UKE_SUBMIT_MAX_RESOURCES ||
        (ResourceCount != 0 && Resources == (void *const *)0)) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    S = FindReusableSlot(Queue);
    if (S == (UKE_SUBMISSION *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    St = UkeFenceAllocValue(Queue->Fence, &seq);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    UKE_SCHED_ZERO(S, sizeof(*S));
    S->Magic = UKE_SUBMIT_MAGIC;
    S->Id = Queue->NextId++;
    S->ContextId = ContextId;
    S->FenceSeq = seq;
    S->State = UKE_SUBMIT_QUEUED;
    S->ResourceCount = ResourceCount;
    for (i = 0; i < ResourceCount; i++) {
        S->Resources[i] = (void *)Resources[i];
    }
    S->InUse = 1;
    RetainResources(Queue, S);
    Queue->Stats.Queued++;
    Queue->Stats.TotalEnqueued++;
    *SubmissionIdOut = S->Id;
    UKE_SCHED_LOG("enqueue id=%u ctx=%u fence=0x%llX",
                  (unsigned)S->Id, (unsigned)ContextId, (unsigned long long)seq);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitRunNext(UKE_SUBMIT_QUEUE *Queue, uke_u32 TimeoutMs)
{
    UKE_SUBMISSION *S = (UKE_SUBMISSION *)0;
    uke_u32 i;
    uke_status St;

    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Queue->ActiveId != 0) {
        return UKE_STATUS_INVALID_STATE;   /* single in-flight */
    }
    for (i = 0; i < UKE_SUBMIT_MAX; i++) {
        if (Queue->Subs[i].InUse && Queue->Subs[i].State == UKE_SUBMIT_QUEUED) {
            if (S == (UKE_SUBMISSION *)0 ||
                Queue->Subs[i].Id < S->Id) {
                S = &Queue->Subs[i];
            }
        }
    }
    if (S == (UKE_SUBMISSION *)0) {
        return UKE_STATUS_NOT_FOUND;
    }
    St = Queue->Backend.Submit(Queue->Backend.Ctx, S->ContextId, S->Resources,
                               S->ResourceCount, S->FenceSeq);
    if (St != UKE_STATUS_SUCCESS) {
        S->State = UKE_SUBMIT_FAILED;
        S->ErrorCode = St;
        Queue->Stats.Queued--;
        Queue->Stats.Failed++;
        ReleaseResources(Queue, S);
        return St;
    }
    S->State = UKE_SUBMIT_SUBMITTED;
    Queue->Stats.Queued--;
    Queue->Stats.Submitted++;
    Queue->ActiveId = S->Id;

    St = Queue->Backend.WaitFence(Queue->Backend.Ctx, S->FenceSeq, TimeoutMs);
    Queue->Stats.Submitted--;
    if (St != UKE_STATUS_SUCCESS) {
        S->State = UKE_SUBMIT_FAILED;
        S->ErrorCode = St;
        Queue->Stats.Failed++;
        Queue->ActiveId = 0;
        ReleaseResources(Queue, S);
        if (Queue->Backend.TdrNotify != 0) {
            (void)Queue->Backend.TdrNotify(Queue->Backend.Ctx, S->Id, St);
        }
        return St;
    }
    S->State = UKE_SUBMIT_COMPLETED;
    Queue->Stats.Completed++;
    Queue->Stats.TotalCompleted++;
    Queue->ActiveId = 0;
    ReleaseResources(Queue, S);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitCancel(UKE_SUBMIT_QUEUE *Queue, uke_u32 SubmissionId)
{
    UKE_SUBMISSION *S;

    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    S = FindSub(Queue, SubmissionId);
    if (S == (UKE_SUBMISSION *)0) {
        return UKE_STATUS_NOT_FOUND;
    }
    if (S->State != UKE_SUBMIT_QUEUED) {
        return UKE_STATUS_INVALID_STATE;   /* submitted/completed cannot cancel */
    }
    S->State = UKE_SUBMIT_CANCELLED;
    Queue->Stats.Queued--;
    Queue->Stats.Cancelled++;
    ReleaseResources(Queue, S);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitQuery(UKE_SUBMIT_QUEUE *Queue, uke_u32 SubmissionId,
                          UKE_SUBMIT_STATE *State, uke_u64 *FenceSeq,
                          uke_status *ErrorCode)
{
    UKE_SUBMISSION *S;
    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    S = FindSub(Queue, SubmissionId);
    if (S == (UKE_SUBMISSION *)0) {
        return UKE_STATUS_NOT_FOUND;
    }
    if (State != (UKE_SUBMIT_STATE *)0) { *State = (UKE_SUBMIT_STATE)S->State; }
    if (FenceSeq != (uke_u64 *)0) { *FenceSeq = S->FenceSeq; }
    if (ErrorCode != (uke_status *)0) { *ErrorCode = S->ErrorCode; }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitGetStats(UKE_SUBMIT_QUEUE *Queue, UKE_SUBMIT_STATS *Stats)
{
    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited ||
        Stats == (UKE_SUBMIT_STATS *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *Stats = Queue->Stats;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeSubmitOnDeviceReset(UKE_SUBMIT_QUEUE *Queue)
{
    uke_u32 i;
    if (Queue == (UKE_SUBMIT_QUEUE *)0 || !Queue->Inited) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < UKE_SUBMIT_MAX; i++) {
        UKE_SUBMISSION *S = &Queue->Subs[i];
        if (!S->InUse) { continue; }
        if (S->State == UKE_SUBMIT_QUEUED) {
            S->State = UKE_SUBMIT_CANCELLED;
            Queue->Stats.Queued--;
            Queue->Stats.Cancelled++;
            ReleaseResources(Queue, S);
        } else if (S->State == UKE_SUBMIT_SUBMITTED) {
            S->State = UKE_SUBMIT_FAILED;
            S->ErrorCode = UKE_STATUS_INVALID_STATE;
            Queue->Stats.Submitted--;
            Queue->Stats.Failed++;
            ReleaseResources(Queue, S);
            if (Queue->Backend.TdrNotify != 0) {
                (void)Queue->Backend.TdrNotify(Queue->Backend.Ctx, S->Id, UKE_STATUS_INVALID_STATE);
            }
        }
    }
    Queue->ActiveId = 0;
    return UKE_STATUS_SUCCESS;
}
