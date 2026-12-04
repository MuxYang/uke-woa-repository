/* SPDX-License-Identifier: MIT */
/*
 * uke_va_smmu_backend.c - Stage 7-B: production mapping backend adapter.
 *
 * Bridges the portable VA module to the Stage 6 SMMU layer.
 *
 * HONEST STATUS (7-B-Impl skeleton):
 *   - MapRange: can call the frozen Stage 6 UkeSmmuMapIovaAttrs for RW pages.
 *   - RO pages (dummy protection) need an A7XX PTE RO bit definition -> NOT_IMPLEMENTED.
 *   - UnmapRange / FlushTlb: Stage 6 exposes no public unmap/TLB API; a Stage 7
 *     SMMU extension module is required (frozen baseline must not be modified).
 *     Until then these return STATUS_NOT_IMPLEMENTED.
 *
 * This file is only compiled for the kernel (excluded from host unit tests).
 */
#include "uke_va.h"

#ifndef UKE_VA_HOST_TEST

#include <ntddk.h>

/* Frozen Stage 6 SMMU entry points (declared locally to avoid dragging the
 * Stage 6 internal header into Stage 7 code). */
extern NTSTATUS UkeSmmuMapIovaAttrs(ULONG64 Iova, ULONG64 Pa, ULONG Pages, ULONG64 Attrs);
extern BOOLEAN  UkeSmmuDisable(PVOID Smmu);
extern PVOID    UkeSmmuFlushTlb;   /* placeholder symbol: not present in Stage 6 today */

static uke_status SmmuMapRange(uke_u64 Va, uke_u64 Pa, uke_u32 Pages,
                               uke_u32 PteFlags, void *Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (PteFlags & UKE_PTE_RO) {
        /* TODO 7-B-Impl: translate logical RO/XN bits to A7XX PTE attributes. */
        return (uke_status)STATUS_NOT_IMPLEMENTED;
    }
    return (uke_status)UkeSmmuMapIovaAttrs(Va, Pa, Pages, 0x7C3ULL);
}

static uke_status SmmuUnmapRange(uke_u64 Va, uke_u32 Pages, void *Ctx)
{
    UNREFERENCED_PARAMETER(Va);
    UNREFERENCED_PARAMETER(Pages);
    UNREFERENCED_PARAMETER(Ctx);
    /* TODO 7-B-Impl: Stage 7 SMMU extension (write zero PTE + invalidate). */
    return (uke_status)STATUS_NOT_IMPLEMENTED;
}

static uke_status SmmuFlushTlb(void *Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    /* TODO 7-B-Impl: expose CB0 0x610/0x7F0/0x7F4 sequence via a Stage 7 module. */
    return (uke_status)STATUS_NOT_IMPLEMENTED;
}

const UKE_VA_BACKEND UkeVaSmmuBackend = {
    SmmuMapRange,
    SmmuUnmapRange,
    SmmuFlushTlb,
    (uke_status (*)(uke_u64, uke_u32, void *))0,   /* ProtectCpuReadOnly: later */
    (void *)0
};

#endif /* UKE_VA_HOST_TEST */
