/* SPDX-License-Identifier: MIT */
/*
 * uke_gpu_memory.c - Stage 7-B10: unified GPU Memory HAL implementation.
 *
 * Ownership / transaction rules are documented in uke_gpu_memory.h.
 * This layer treats the VA manager as the single address authority and keeps
 * only per-context bookkeeping; it does not duplicate allocator state.
 */
#include "uke_gpu_memory.h"

#if defined(UKE_VA_HOST_TEST)
#include <stdint.h>
#include <stdio.h>
#define UKE_MEM_LOG(fmt, ...) do { printf("[UKEMEM] " fmt "\n", __VA_ARGS__); } while (0)
#define UKE_MEM_LOG0(fmt)     do { printf("[UKEMEM] " fmt "\n"); } while (0)
#else
#define UKE_MEM_LOG(fmt, ...) DbgPrint("UKEMEM: " fmt "\n", __VA_ARGS__)
#define UKE_MEM_LOG0(fmt)     DbgPrint("UKEMEM: " fmt "\n")
#endif

static uke_u8 g_MemInited;

static uke_status UkeMemCtxValidate(const UKE_GPU_MEM_CONTEXT *Context)
{
    if (Context == (const UKE_GPU_MEM_CONTEXT *)0 || !Context->InUse) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    return UKE_STATUS_SUCCESS;
}

static uke_u32 UkeMemToSmmuFlags(uke_u32 MemFlags)
{
    uke_u32 F = 0;
    if (MemFlags & UKE_MEM_READ)     { F |= UKE_SMMU_READ; }
    if (MemFlags & UKE_MEM_WRITE)    { F |= UKE_SMMU_WRITE; }
    if (MemFlags & UKE_MEM_EXEC)     { F |= UKE_SMMU_EXEC; }
    if (MemFlags & UKE_MEM_COHERENT) { F |= UKE_SMMU_COHERENT; }
    return F;
}

static UKE_GPU_MEM_ALLOC *UkeMemFindAlloc(UKE_GPU_MEM_CONTEXT *Context, uke_u64 Va)
{
    uke_u32 i;
    for (i = 0; i < UKE_MEM_MAX_ALLOCS; i++) {
        if (Context->Allocs[i].InUse && Context->Allocs[i].Va == Va) {
            return &Context->Allocs[i];
        }
    }
    return (UKE_GPU_MEM_ALLOC *)0;
}

uke_status UkeMemSystemInit(const UKE_VA_BACKEND *VaBackend)
{
    uke_status St;

    St = UkeVaInit(VaBackend);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    St = UkeContextSystemInit();
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    g_MemInited = 1;
    UKE_MEM_LOG0("memory HAL system init");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeMemContextCreate(const UKE_MEM_CONTEXT_CONFIG *Config,
                               UKE_GPU_MEM_CONTEXT **OutContext)
{
    UKE_GPU_MEM_CONTEXT *Ctx;
    uke_status St;
    uke_u32 i;

    if (!g_MemInited || Config == (const UKE_MEM_CONTEXT_CONFIG *)0 ||
        OutContext == (UKE_GPU_MEM_CONTEXT **)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if (Config->SmmuBackend == (const UKE_SMMU_BACKEND *)0 ||
        Config->ParityBackend == (const UKE_GPU_CONTEXT_BACKEND *)0 ||
        Config->SmmuSize == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    /* Allocate a static pool slot (same approach as context module). */
    Ctx = (UKE_GPU_MEM_CONTEXT *)0;
    {
        static UKE_GPU_MEM_CONTEXT s_Pool[UKE_CONTEXT_MAX];
        static uke_u8 s_PoolInit;
        if (!s_PoolInit) {
            UKE_ZERO(s_Pool, sizeof(s_Pool));
            s_PoolInit = 1;
        }
        for (i = 0; i < UKE_CONTEXT_MAX; i++) {
            if (!s_Pool[i].InUse) {
                Ctx = &s_Pool[i];
                break;
            }
        }
        if (Ctx == (UKE_GPU_MEM_CONTEXT *)0) {
            return UKE_STATUS_INSUFFICIENT_RESOURCES;
        }
        UKE_ZERO(Ctx, sizeof(*Ctx));
        Ctx->ContextId = Config->ContextId;
        Ctx->OwnerId = Config->OwnerId;
        Ctx->Flags = Config->Flags;
        Ctx->VaOwner = Config->OwnerId ? Config->OwnerId : Config->ContextId;

        St = UkeSmmuExtInitDomain(&Ctx->Smmu, Config->ContextId,
                                  Config->SmmuBase, Config->SmmuSize,
                                  Config->SmmuBackend);
        if (St != UKE_STATUS_SUCCESS) {
            return St;
        }
        St = UkeContextCreate(Config->ContextId, Config->Flags, Config->DummyVa,
                              Config->ParityBackend, &Ctx->Parity);
        if (St != UKE_STATUS_SUCCESS) {
            return St;
        }
        Ctx->InUse = 1;
        *OutContext = Ctx;
        UKE_MEM_LOG("memory context created ctxId=%u owner=%u vaOwner=%u",
                    Ctx->ContextId, Ctx->OwnerId, Ctx->VaOwner);
        return UKE_STATUS_SUCCESS;
    }
}

uke_status UkeMemContextDestroy(UKE_GPU_MEM_CONTEXT *Context)
{
    uke_status St;

    St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Context->AllocCount != 0) {
        /* Transactional teardown: caller must free all allocations first. */
        UKE_MEM_LOG("memory context destroy refused: %u allocations outstanding",
                    Context->AllocCount);
        return UKE_STATUS_INVALID_STATE;
    }
    UKE_ZERO(Context, sizeof(*Context));
    UKE_MEM_LOG0("memory context destroyed");
    return UKE_STATUS_SUCCESS;
}

uke_status UkeMemAlloc(UKE_GPU_MEM_CONTEXT *Context, uke_u64 Size, uke_u32 Flags,
                       uke_u64 PhysAddr, UKE_GPU_MEM_ALLOC **OutAlloc)
{
    UKE_VA_ALLOC VaAlloc;
    UKE_GPU_MEM_ALLOC *Record = (UKE_GPU_MEM_ALLOC *)0;
    uke_u64 SizeAligned;
    uke_status St;
    uke_u32 i;

    St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (OutAlloc == (UKE_GPU_MEM_ALLOC **)0 || Size == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((Flags & ~UKE_MEM_FLAGS_MASK) != 0 || (Flags & UKE_MEM_READ) == 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    if ((PhysAddr & (UKE_MEM_PAGE_SIZE - 1)) != 0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < UKE_MEM_MAX_ALLOCS; i++) {
        if (!Context->Allocs[i].InUse) {
            Record = &Context->Allocs[i];
            break;
        }
    }
    if (Record == (UKE_GPU_MEM_ALLOC *)0) {
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }
    SizeAligned = (Size + UKE_MEM_PAGE_SIZE - 1u) & ~(UKE_MEM_PAGE_SIZE - 1u);

    /* 1) Address space allocation (VA manager owns the address tree). */
    St = UkeVaAlloc(SizeAligned, UKE_MEM_PAGE_SIZE, UKE_VA_FLAG_TEST,
                    Context->VaOwner, &VaAlloc);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (VaAlloc.Size < SizeAligned) {
        (void)UkeVaFree(&VaAlloc);
        return UKE_STATUS_INSUFFICIENT_RESOURCES;
    }

    /* 2) Mapping via SMMU extension (unverified permissions fail, no downgrade). */
    St = UkeSmmuExtMap(&Context->Smmu, VaAlloc.Va, PhysAddr,
                       SizeAligned,
                       UkeMemToSmmuFlags(Flags));
    if (St != UKE_STATUS_SUCCESS) {
        /* Rollback: mapping failed -> VA must not leak. */
        (void)UkeVaFree(&VaAlloc);
        UKE_MEM_LOG("memory alloc map failed st=0x%llx; VA rolled back",
                    (unsigned long long)St);
        return St;
    }

    UKE_ZERO(Record, sizeof(*Record));
    Record->Va = VaAlloc.Va;
    Record->PhysAddr = PhysAddr;
    Record->Size = SizeAligned;
    Record->Flags = Flags;
    Record->InUse = 1;
    Context->AllocCount++;
    *OutAlloc = Record;
    UKE_MEM_LOG("memory alloc ctx=%u va=0x%llx pa=0x%llx size=0x%llx flags=0x%x",
                Context->ContextId, (unsigned long long)Record->Va,
                (unsigned long long)PhysAddr, (unsigned long long)SizeAligned, Flags);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeMemFree(UKE_GPU_MEM_CONTEXT *Context, UKE_GPU_MEM_ALLOC *Alloc,
                      UKE_SMMU_UNMAP_STAGE *OutStage)
{
    UKE_VA_ALLOC VaAlloc;
    UKE_GPU_MEM_ALLOC *Record;
    uke_status St;

    if (OutStage != (UKE_SMMU_UNMAP_STAGE *)0) {
        *OutStage = UKE_SMMU_STAGE_BEGIN;
    }
    St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Alloc == (UKE_GPU_MEM_ALLOC *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    Record = UkeMemFindAlloc(Context, Alloc->Va);
    if (Record == (UKE_GPU_MEM_ALLOC *)0) {
        return UKE_STATUS_INVALID_PARAMETER;   /* unknown / duplicate free */
    }

    /* Transactional release: unmap pipeline first; VA stays on failure. */
    St = UkeSmmuExtUnmap(&Context->Smmu, Record->Va, Record->Size, OutStage);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_MEM_LOG("memory free unmap failed ctx=%u va=0x%llx st=0x%llx (VA retained)",
                    Context->ContextId, (unsigned long long)Record->Va,
                    (unsigned long long)St);
        return St;
    }

    UKE_ZERO(&VaAlloc, sizeof(VaAlloc));
    VaAlloc.Va = Record->Va;
    VaAlloc.Size = Record->Size;
    VaAlloc.Owner = Context->VaOwner;
    St = UkeVaFree(&VaAlloc);
    if (St != UKE_STATUS_SUCCESS) {
        /* Mapping gone but VA release failed: keep record for diagnostics. */
        UKE_MEM_LOG("memory free VA release failed va=0x%llx st=0x%llx",
                    (unsigned long long)Record->Va, (unsigned long long)St);
        return St;
    }
    UKE_ZERO(Record, sizeof(*Record));
    Context->AllocCount--;
    UKE_MEM_LOG("memory free ok ctx=%u va=0x%llx", Context->ContextId,
                (unsigned long long)VaAlloc.Va);
    return UKE_STATUS_SUCCESS;
}

uke_status UkeMemDispatch(UKE_GPU_MEM_CONTEXT *Context,
                          UKE_GPU_CONTEXT_DISPATCH *Dispatch)
{
    uke_status St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    return UkeContextDispatch(Context->Parity, Dispatch);
}

uke_status UkeMemQuery(UKE_GPU_MEM_CONTEXT *Context, uke_u64 Va,
                       UKE_MEM_QUERY_INFO *Info)
{
    UKE_VA_ALLOC Range;
    UKE_SMMU_MAPPING_INFO Map;
    uke_status St;

    St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Info == (UKE_MEM_QUERY_INFO *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_ZERO(Info, sizeof(*Info));
    Info->Va = Va;

    St = UkeVaRangeQuery(Va, &Range);
    if (St == UKE_STATUS_SUCCESS) {
        Info->HasVaRange = 1;
        Info->Size = Range.Size;
        Info->Flags = Range.Flags;
        Info->VaOwner = Range.Owner;
    }
    if (UkeSmmuExtQueryMapping(&Context->Smmu, Va, &Map) == UKE_STATUS_SUCCESS) {
        Info->HasMapping = 1;
        Info->PhysAddr = Map.Pa;
        Info->Pte = Map.Pte;
        Info->State = Map.State;
    }
    return (Info->HasVaRange || Info->HasMapping) ? UKE_STATUS_SUCCESS
                                                  : UKE_STATUS_NOT_MAPPED;
}

uke_status UkeMemGetStats(UKE_GPU_MEM_CONTEXT *Context, UKE_MEM_CONTEXT_STATS *Stats)
{
    uke_u32 i;
    uke_status St = UkeMemCtxValidate(Context);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    if (Stats == (UKE_MEM_CONTEXT_STATS *)0) {
        return UKE_STATUS_INVALID_PARAMETER;
    }
    UKE_ZERO(Stats, sizeof(*Stats));
    Stats->AllocCount = Context->AllocCount;
    for (i = 0; i < UKE_MEM_MAX_ALLOCS; i++) {
        if (Context->Allocs[i].InUse) {
            Stats->MappedCount++;
        }
    }
    Stats->ParitySubmits = Context->Parity->Submits;
    Stats->ParityDummySubmits = Context->Parity->DummySubmits;
    Stats->FenceInserts = Context->Parity->FenceInserts;
    return UKE_STATUS_SUCCESS;
}
