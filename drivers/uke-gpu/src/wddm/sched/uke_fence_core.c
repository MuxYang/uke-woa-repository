/* SPDX-License-Identifier: MIT */
/*
 * uke_fence_core.c - Stage 7-C3: monotonic GPU fence core.
 */
#include "uke_fence_core.h"

static UKE_FENCE_BACKEND g_Backend;
static UKE_FENCE g_Pool[UKE_FENCE_MAX];
static uke_u32 g_NextId = 1;
static uke_u32 g_Epoch = 1;
static uke_u8 g_Inited = 0;

static uke_u64 EpochBase(uke_u32 Epoch)
{
    return ((uke_u64)Epoch) << 32;
}

static UKE_FENCE *FindFence(uke_u32 Id)
{
    uke_u32 i;
    for (i = 0; i < UKE_FENCE_MAX; i++) {
        if (g_Pool[i].InUse && g_Pool[i].Magic == UKE_FENCE_MAGIC && g_Pool[i].Id == Id) {
            return &g_Pool[i];
        }
    }
    return (UKE_FENCE *)0;
}

static uke_status ValidateFence(const UKE_FENCE *F)
{
    if (F == (const UKE_FENCE *)0 || F->Magic != UKE_FENCE_MAGIC || !F->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceCoreInit(const UKE_FENCE_BACKEND *Backend)
{
    if (Backend == (const UKE_FENCE_BACKEND *)0 || Backend->Wait == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_SCHED_ZERO(g_Pool, sizeof(g_Pool));
    g_Backend = *Backend;
    g_NextId = 1;
    g_Epoch = 1;
    g_Inited = 1;
    UKE_SCHED_LOG0("fence core init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceCreate(uke_u32 OwnerId, UKE_FENCE **OutFence)
{
    UKE_FENCE *F = (UKE_FENCE *)0;
    uke_u32 i;
    uke_u64 base;

    if (!g_Inited || OutFence == (UKE_FENCE **)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < UKE_FENCE_MAX; i++) {
        if (!g_Pool[i].InUse) { F = &g_Pool[i]; break; }
    }
    if (F == (UKE_FENCE *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    UKE_SCHED_ZERO(F, sizeof(*F));
    base = EpochBase(g_Epoch);
    F->Magic = UKE_FENCE_MAGIC;
    F->Id = g_NextId++;
    F->OwnerId = OwnerId;
    F->Epoch = g_Epoch;
    F->Signaled = base;
    F->NextSeq = base;
    F->State = UKE_FENCE_UNSIGNALLED;
    F->RefCount = 1;
    F->InUse = 1;
    *OutFence = F;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceAllocValue(UKE_FENCE *Fence, uke_u64 *SeqOut)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (SeqOut == (uke_u64 *)0) { return UKE_STATUS_INVALID_PARAMETER; }
    if (Fence->Epoch != g_Epoch) { return UKE_STATUS_INVALID_STATE; }
    Fence->NextSeq++;
    *SeqOut = Fence->NextSeq;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceSignal(UKE_FENCE *Fence, uke_u64 Seq)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Fence->State == UKE_FENCE_ERROR) { return Fence->ErrorCode ? Fence->ErrorCode : UKE_STATUS_INVALID_STATE; }
    if (Fence->Epoch != g_Epoch) { return UKE_STATUS_INVALID_STATE; }
    if (Seq == 0) {
        return UKE_STATUS_INVALID_PARAMETER;   /* 0 is never valid */
    }
    if (Seq < EpochBase(Fence->Epoch)) {
        return UKE_STATUS_INVALID_STATE;   /* value from an older epoch */
    }
    if (Seq > Fence->NextSeq) {
        return UKE_STATUS_INVALID_PARAMETER;   /* never assigned */
    }
    if (Seq <= Fence->Signaled) {
        return UKE_STATUS_SUCCESS;   /* idempotent */
    }
    Fence->Signaled = Seq;
    Fence->State = UKE_FENCE_SIGNALLED;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceWait(UKE_FENCE *Fence, uke_u64 Seq, uke_u32 TimeoutMs)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Seq < EpochBase(Fence->Epoch)) {
        return UKE_STATUS_INVALID_STATE;   /* old epoch after reset */
    }
    if (Fence->Epoch != g_Epoch) { return UKE_STATUS_INVALID_STATE; }
    if (Seq <= Fence->Signaled) { return UKE_STATUS_SUCCESS; }
    if (Fence->State == UKE_FENCE_ERROR) {
        return Fence->ErrorCode ? Fence->ErrorCode : UKE_STATUS_HARDWARE_FAULT;
    }
    St = g_Backend.Wait(g_Backend.Ctx, Seq, TimeoutMs);
    if (St != UKE_STATUS_SUCCESS) {
        if (St == UKE_STATUS_TIMEOUT) { return UKE_STATUS_TIMEOUT; }
        (void)UkeFenceMarkError(Fence, St);
        return St;
    }
    if (Seq <= Fence->Signaled) { return UKE_STATUS_SUCCESS; }
    return UKE_STATUS_INVALID_STATE;   /* backend claimed completion but no signal */
}

uke_status UkeFenceMarkError(UKE_FENCE *Fence, uke_status Code)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    Fence->State = UKE_FENCE_ERROR;
    if (Code != UKE_STATUS_SUCCESS) { Fence->ErrorCode = Code; }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceDeviceReset(void)
{
    uke_u32 i;
    if (!g_Inited) { return UKE_STATUS_INVALID_STATE; }
    g_Epoch++;
    for (i = 0; i < UKE_FENCE_MAX; i++) {
        if (!g_Pool[i].InUse) { continue; }
        g_Pool[i].Epoch = g_Epoch;
        g_Pool[i].Signaled = EpochBase(g_Epoch);
        g_Pool[i].NextSeq = EpochBase(g_Epoch);
        g_Pool[i].State = UKE_FENCE_UNSIGNALLED;
        g_Pool[i].ErrorCode = UKE_STATUS_SUCCESS;
    }
    UKE_SCHED_LOG("device reset -> epoch=%u", (unsigned)g_Epoch);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceRetain(UKE_FENCE *Fence)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Fence->RefCount == 0xFFFFFFFFu) { return UKE_STATUS_INVALID_STATE; }
    Fence->RefCount++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceRelease(UKE_FENCE *Fence)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Fence->RefCount == 0) { return UKE_STATUS_INVALID_STATE; }
    Fence->RefCount--;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceQuery(UKE_FENCE *Fence, UKE_FENCE_STATE *State,
                         uke_u64 *Signaled, uke_u64 *NextSeq, uke_u32 *Epoch,
                         uke_status *ErrorCode)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (State != (UKE_FENCE_STATE *)0) { *State = Fence->State; }
    if (Signaled != (uke_u64 *)0) { *Signaled = Fence->Signaled; }
    if (NextSeq != (uke_u64 *)0) { *NextSeq = Fence->NextSeq; }
    if (Epoch != (uke_u32 *)0) { *Epoch = Fence->Epoch; }
    if (ErrorCode != (uke_status *)0) { *ErrorCode = Fence->ErrorCode; }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeFenceDestroy(UKE_FENCE *Fence)
{
    uke_status St = ValidateFence(Fence);
    if (St != UKE_STATUS_SUCCESS) { return St; }
    if (Fence->RefCount > 1) { return UKE_STATUS_INVALID_STATE; }
    UKE_SCHED_ZERO(Fence, sizeof(*Fence));
    return UKE_STATUS_SUCCESS;
}
