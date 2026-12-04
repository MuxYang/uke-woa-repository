/* SPDX-License-Identifier: MIT */
/*
 * uke_smmu_hw_backend.c - Stage 7 SMMU hardware backend (kernel only).
 *
 * Reuses the SMMU/device state already established by the FROZEN Stage 6
 * baseline through its exported `UkeDeviceState()`; it does NOT modify the
 * frozen sources. Layout constants are replicated in uke_smmu_hw_layout.h with
 * evidence references to Stage 6 code.
 *
 * HONEST STATUS:
 *   - WritePte : validated encodings only (0x743/0x7C3) via Stage 6 map API,
 *                followed by a full TLB invalidate (map must be visible).
 *   - ClearPte : zeroes the L3b entry (layout replicated from Stage 6).
 *   - TlbInvalidate / TlbSync: CB0 0x610/0x7F0/0x7F4 sequence replicated from
 *                Stage 6 (uke_gpu_smmu.c / uke_gpu_engine.c:263-266), with
 *                polling and FSR health check.
 *   - RO/XN PTE bits: still NOT_SUPPORTED (no hardware evidence).
 */
#include "uke_smmu.h"

#ifndef UKE_SMMU_HOST_TEST

#include <ntddk.h>
#include "uke_gpu_internal.h"          /* frozen Stage 6 internal layout/state */
#include "uke_smmu_hw_layout.h"

/* CB0 register offsets used by the frozen baseline (uke_gpu_smmu.c:0x610/0x7F0/0x7F4). */
#define UKE_SMMU_CB0_TLB_INVALIDATE 0x0610u
#define UKE_SMMU_CB0_TLB_SYNC       0x07F0u
#define UKE_SMMU_CB0_TLB_STATUS     0x07F4u
#define UKE_SMMU_CB0_FSR            0x0058u
#define UKE_SMMU_TLB_POLL_ITERS     2000u


static PVOID UkeSmmuHwSmmu(VOID)
{
    UKE_DEVICE_STATE *dev = UkeDeviceState();
    return (dev != (UKE_DEVICE_STATE *)0) ? dev->Smmu : (PVOID)0;
}

static PVOID UkeSmmuHwPtVa(VOID)
{
    UKE_DEVICE_STATE *dev = UkeDeviceState();
    return (dev != (UKE_DEVICE_STATE *)0) ? dev->PtVa : (PVOID)0;
}

static uke_status UkeSmmuHwWaitTlbCompletion(PVOID Smmu, uke_u32 *OutStatus)
{
    uke_u32 i;
    uke_u32 st = 0xFFFFFFFFu;

    for (i = 0; i < UKE_SMMU_TLB_POLL_ITERS; i++) {
        st = UkeRd(Smmu, CB_PAGE(0) + UKE_SMMU_CB0_TLB_STATUS);
        if ((st & 1u) == 0u) {
            if (OutStatus != (uke_u32 *)0) {
                *OutStatus = st;
            }
            return UKE_STATUS_SUCCESS;
        }
        KeStallExecutionProcessor(10);
    }
    if (OutStatus != (uke_u32 *)0) {
        *OutStatus = st;
    }
    return UKE_STATUS_HARDWARE_FAULT;   /* timeout */
}

static uke_status UkeSmmuHwFullTlbInvalidate(PVOID Smmu)
{
    uke_u32 status = 0;
    uke_status St;

    UkeWr(Smmu, CB_PAGE(0) + UKE_SMMU_CB0_TLB_INVALIDATE, 1u);
    UkeWr(Smmu, CB_PAGE(0) + UKE_SMMU_CB0_TLB_SYNC, 0xFFFFFFFFu);
    KeMemoryBarrier();
    St = UkeSmmuHwWaitTlbCompletion(Smmu, &status);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_SMMU_LOG("hw: tlb invalidate TIMEOUT status=0x%x", status);
        return St;
    }
    UKE_SMMU_LOG("hw: tlb invalidate done status=0x%x", status);
    return UKE_STATUS_SUCCESS;
}

/* ---------------- backend callbacks ---------------- */

static uke_status HwWritePte(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, uke_u64 Pa,
                             uke_u64 Pte, void *Ctx)
{
    PVOID smmu = UkeSmmuHwSmmu();
    uke_status St;

    UNREFERENCED_PARAMETER(Domain);
    UNREFERENCED_PARAMETER(Ctx);
    if (smmu == (PVOID)0) {
        return (uke_status)STATUS_DEVICE_NOT_READY;
    }
    if (Pte != UKE_SMMU_PTE_ATTR_DATA_RW && Pte != UKE_SMMU_PTE_ATTR_CODE_RX) {
        /* Only validated encodings may reach hardware; no guessed RO/RWX. */
        return (uke_status)STATUS_NOT_SUPPORTED;
    }
    if (UkeSmmuHwValidateRange(Iova, 1u) != UKE_STATUS_SUCCESS) {
        return (uke_status)STATUS_INVALID_PARAMETER;
    }
    St = (uke_status)UkeSmmuMapIovaAttrs(Iova, Pa, 1u, Pte);
    if (St != UKE_STATUS_SUCCESS) {
        return St;
    }
    /* A fresh mapping is not visible until the TLB is invalidated. */
    return UkeSmmuHwFullTlbInvalidate(smmu);
}

static uke_status HwClearPte(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova, void *Ctx)
{
    PVOID ptVa = UkeSmmuHwPtVa();
    uke_u64 *l3b;
    uke_u32 idx = 0;
    uke_status St;

    UNREFERENCED_PARAMETER(Domain);
    UNREFERENCED_PARAMETER(Ctx);
    if (ptVa == (PVOID)0) {
        return (uke_status)STATUS_DEVICE_NOT_READY;
    }
    St = UkeSmmuHwL3Index(Iova, &idx);
    if (St != UKE_STATUS_SUCCESS) {
        return (uke_status)STATUS_INVALID_PARAMETER;
    }
    l3b = (uke_u64 *)((PUCHAR)ptVa + UKE_SMMU_HW_L3B_OFFSET);
    l3b[idx] = 0;
    KeMemoryBarrier();
    UKE_SMMU_LOG("hw: pte cleared iova=0x%llx idx=%u", (unsigned long long)Iova, idx);
    return UKE_STATUS_SUCCESS;
}

static uke_status HwTlbInvalidate(UKE_SMMU_DOMAIN *Domain, uke_u64 Iova,
                                  uke_u64 Length, void *Ctx)
{
    PVOID smmu = UkeSmmuHwSmmu();

    UNREFERENCED_PARAMETER(Domain);
    UNREFERENCED_PARAMETER(Ctx);
    if (smmu == (PVOID)0) {
        return (uke_status)STATUS_DEVICE_NOT_READY;
    }
    UKE_SMMU_LOG("hw: tlb invalidate range iova=0x%llx len=0x%llx",
            (unsigned long long)Iova, (unsigned long long)Length);
    return UkeSmmuHwFullTlbInvalidate(smmu);
}

static uke_status HwTlbSync(UKE_SMMU_DOMAIN *Domain, void *Ctx)
{
    PVOID smmu = UkeSmmuHwSmmu();
    uke_u32 status = 0;
    uke_u32 fsr;
    uke_status St;

    UNREFERENCED_PARAMETER(Domain);
    UNREFERENCED_PARAMETER(Ctx);
    if (smmu == (PVOID)0) {
        return (uke_status)STATUS_DEVICE_NOT_READY;
    }
    /* Conservative sync: ensure no pending TLB operation, then verify no fault. */
    St = UkeSmmuHwWaitTlbCompletion(smmu, &status);
    if (St != UKE_STATUS_SUCCESS) {
        UKE_SMMU_LOG("hw: tlb sync TIMEOUT status=0x%x", status);
        return St;
    }
    fsr = UkeRd(smmu, CB_PAGE(0) + UKE_SMMU_CB0_FSR);
    /* Stage 6 baseline reads FSR=0x400 as "no fault" (S6-J checks ==0x400). */
    if (fsr != 0x400u && fsr != 0u) {
        UKE_SMMU_LOG("hw: tlb sync FSR=0x%x -> hardware fault", fsr);
        return UKE_STATUS_HARDWARE_FAULT;
    }
    UKE_SMMU_LOG("hw: tlb sync ok status=0x%x fsr=0x%x", status, fsr);
    return UKE_STATUS_SUCCESS;
}

const UKE_SMMU_BACKEND UkeSmmuHwBackend = {
    HwWritePte,
    HwClearPte,
    HwTlbInvalidate,
    HwTlbSync,
    (void *)0
};

#endif /* UKE_SMMU_HOST_TEST */
