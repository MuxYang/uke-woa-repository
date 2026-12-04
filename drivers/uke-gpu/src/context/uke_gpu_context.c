/* SPDX-License-Identifier: MIT */
/*
 * uke_gpu_context.c - Stage 7-C1: per-context parity implementation.
 *
 * Parity rule (same observed Stage 6 hardware behaviour, but PER CONTEXT):
 *   insert one dummy dispatch before real dispatch when
 *   DispatchIndex >= 1 and DispatchIndex is odd.
 *
 * Failure semantics:
 *   - dummy submit failure : nothing was submitted, context stays usable;
 *   - real submit failure  : sequence may be polluted -> NEEDS_RESET;
 *   - fence insert/wait failure: NEEDS_RESET (GPU state unknown);
 *   - reset               : DispatchIndex/LastFence back to 0 (fresh HW context).
 */
#include "uke_gpu_context.h"

static UKE_GPU_CONTEXT_STATE g_Contexts[UKE_CONTEXT_MAX];

static UKE_GPU_CONTEXT_STATE *UkeContextFind(uke_u32 ContextId)
{
    uke_u32 i;
    for (i = 0; i < UKE_CONTEXT_MAX; i++) {
        if (g_Contexts[i].InUse && g_Contexts[i].ContextId == ContextId) {
            return &g_Contexts[i];
        }
    }
    return (UKE_GPU_CONTEXT_STATE *)0;
}

static uke_status UkeContextValidate(const UKE_GPU_CONTEXT_STATE *Context)
{
    if (Context == (const UKE_GPU_CONTEXT_STATE *)0 || !Context->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Context->State & UKE_CONTEXT_STATE_NEEDS_RESET) {
        return UKE_STATUS_INVALID_STATE;
    }
    return UKE_STATUS_SUCCESS;
}

static void UkeContextMarkNeedsReset(UKE_GPU_CONTEXT_STATE *Context)
{
    Context->State |= UKE_CONTEXT_STATE_NEEDS_RESET;
    UKE_CTX_LOG("context %u marked NEEDS_RESET", Context->ContextId);
}

uke_status UkeContextSystemInit(void)
{
    UKE_ZERO(g_Contexts, sizeof(g_Contexts));
    UKE_CTX_LOG0("context system init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextCreate(uke_u32 ContextId, uke_u32 Flags, uke_u64 DummyVa,
                            const UKE_GPU_CONTEXT_BACKEND *Backend,
                            UKE_GPU_CONTEXT_STATE **OutContext)
{
    UKE_GPU_CONTEXT_STATE *Ctx = (UKE_GPU_CONTEXT_STATE *)0;
    uke_u32 i;

    if (OutContext == (UKE_GPU_CONTEXT_STATE **)0 ||
        Backend == (const UKE_GPU_CONTEXT_BACKEND *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Backend->SubmitDummy == (void *)0 || Backend->SubmitReal == (void *)0 ||
        Backend->FenceInsert == (void *)0 || Backend->FenceWait == (void *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (DummyVa == 0 || (DummyVa & 0xFFFu) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (UkeContextFind(ContextId) != (UKE_GPU_CONTEXT_STATE *)0) {
        return UKE_STATUS_INVALID_PARAMETER;   /* duplicate id */
    }
    for (i = 0; i < UKE_CONTEXT_MAX; i++) {
        if (!g_Contexts[i].InUse) {
            Ctx = &g_Contexts[i];
            break;
        }
    }
    if (Ctx == (UKE_GPU_CONTEXT_STATE *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    UKE_ZERO(Ctx, sizeof(*Ctx));
    Ctx->ContextId = ContextId;
    Ctx->Flags = Flags;
    Ctx->State = UKE_CONTEXT_STATE_ACTIVE;
    Ctx->DummyVa = DummyVa;
    Ctx->Backend = *Backend;
    UKE_CONTEXT_LOCK_INIT(&Ctx->Lock);
    Ctx->InUse = 1;
    UKE_CTX_LOG("context created id=%u flags=0x%x dummyVa=0x%llx",
            ContextId, Flags, (unsigned long long)DummyVa);
    *OutContext = Ctx;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextDestroy(UKE_GPU_CONTEXT_STATE *Context)
{
    if (Context == (UKE_GPU_CONTEXT_STATE *)0 || !Context->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_CTX_LOG("context destroy id=%u (needsReset=%u)",
            Context->ContextId,
            (Context->State & UKE_CONTEXT_STATE_NEEDS_RESET) ? 1u : 0u);
    UKE_ZERO(Context, sizeof(*Context));
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextReset(UKE_GPU_CONTEXT_STATE *Context)
{
    if (Context == (UKE_GPU_CONTEXT_STATE *)0 || !Context->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Context->DispatchIndex = 0;
    Context->LastFence = 0;
    Context->State = UKE_CONTEXT_STATE_ACTIVE;
    UKE_CTX_LOG("context reset id=%u", Context->ContextId);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextDispatch(UKE_GPU_CONTEXT_STATE *Context,
                              UKE_GPU_CONTEXT_DISPATCH *Dispatch)
{
    uke_status St;
    uke_u32 Seq = 0;
    uke_u8 UseDummy;

    St = UkeContextValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Dispatch == (UKE_GPU_CONTEXT_DISPATCH *)0 ||
        Dispatch->ShaderIova == 0 || Dispatch->ShaderInstrUnits == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }

    /* Per-context parity: no global counter involved. */
    UseDummy = (uke_u8)((Context->DispatchIndex >= 1u) &&
                        ((Context->DispatchIndex & 1u) != 0u));
    if (UseDummy) {
        St = Context->Backend.SubmitDummy(Context->Backend.Ctx, Context->DummyVa);
        if (St != UKE_STATUS_SUCCESS) {
            Context->Failures++;
            UKE_CTX_LOG("context %u dummy submit FAILED st=0x%llx (index kept %llu)",
                    Context->ContextId, (unsigned long long)St,
                    (unsigned long long)Context->DispatchIndex);
            return St;   /* nothing submitted; context stays usable */
        }
        Context->DummySubmits++;
    }

    St = Context->Backend.SubmitReal(Context->Backend.Ctx, Dispatch);
    if (St != UKE_STATUS_SUCCESS) {
        Context->Failures++;
        UkeContextMarkNeedsReset(Context);
        return St;
    }
    Context->Submits++;
    Context->DispatchIndex++;

    if (Dispatch->WaitFence) {
        uke_u32 Timeout = Dispatch->FenceTimeoutMs ? Dispatch->FenceTimeoutMs : 500u;
        St = Context->Backend.FenceInsert(Context->Backend.Ctx, &Seq);
        if (St != UKE_STATUS_SUCCESS) {
            Context->Failures++;
            UkeContextMarkNeedsReset(Context);
            return St;
        }
        Context->FenceInserts++;
        Context->LastFence = Seq;
        Dispatch->FenceSequenceOut = Seq;
        St = Context->Backend.FenceWait(Context->Backend.Ctx, Seq, Timeout);
        if (St != UKE_STATUS_SUCCESS) {
            Context->Failures++;
            UkeContextMarkNeedsReset(Context);
            return St;
        }
        Context->FenceWaits++;
    }
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextFenceInsert(UKE_GPU_CONTEXT_STATE *Context, uke_u32 *Sequence)
{
    uke_status St;

    St = UkeContextValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Sequence == (uke_u32 *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    St = Context->Backend.FenceInsert(Context->Backend.Ctx, Sequence);
    if (St != UKE_STATUS_SUCCESS) {
        Context->Failures++;
        UkeContextMarkNeedsReset(Context);
        return St;
    }
    Context->FenceInserts++;
    Context->LastFence = *Sequence;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextFenceWait(UKE_GPU_CONTEXT_STATE *Context, uke_u32 Sequence,
                               uke_u32 TimeoutMs)
{
    uke_status St;

    St = UkeContextValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = Context->Backend.FenceWait(Context->Backend.Ctx, Sequence, TimeoutMs);
    if (St != UKE_STATUS_SUCCESS) {
        Context->Failures++;
        UkeContextMarkNeedsReset(Context);
        return St;
    }
    Context->FenceWaits++;
    return UKE_STATUS_SUCCESS;
}

uke_status UkeContextGetState(const UKE_GPU_CONTEXT_STATE *Context,
                              UKE_GPU_CONTEXT_STATE *OutCopy)
{
    if (Context == (const UKE_GPU_CONTEXT_STATE *)0 || OutCopy == (UKE_GPU_CONTEXT_STATE *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (!Context->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    *OutCopy = *Context;
    return UKE_STATUS_SUCCESS;
}
