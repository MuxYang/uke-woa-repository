// SPDX-License-Identifier: MIT
#include "uke_smmu_alloc.h"
#include "../tier0_hdr/uke_buf.h"

static void SmmuBarrier(const UKE_SMMU_ALLOC *alloc)
{
    if (alloc->Ops.Barrier != NULL) {
        alloc->Ops.Barrier(alloc->Ops.Ctx);
    }
}

static void SmmuTlbiAndSync(UKE_SMMU_ALLOC *alloc, uke_u32 cbIdx)
{
    uke_u32 spin;
    alloc->Ops.WriteCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_TLBIALL, 0U);
    SmmuBarrier(alloc);
    alloc->Ops.WriteCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_TLBSYNC, 0U);
    SmmuBarrier(alloc);
    for (spin = 0U; spin < 1000U; ++spin) {
        if ((alloc->Ops.ReadCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_TLBSTATUS) & 1U) == 0U) {
            break;
        }
    }
}

static uke_bool RangesOverlap(uke_u64 baseA, uke_u64 sizeA, uke_u64 baseB, uke_u64 sizeB)
{
    uke_u64 endA;
    uke_u64 endB;
    if (sizeA == 0U || sizeB == 0U) {
        return UKE_FALSE;
    }
    endA = (baseA + sizeA < baseA) ? 0xFFFFFFFFFFFFFFFFULL : (baseA + sizeA);
    endB = (baseB + sizeB < baseB) ? 0xFFFFFFFFFFFFFFFFULL : (baseB + sizeB);
    return (baseA < endB && baseB < endA) ? UKE_TRUE : UKE_FALSE;
}

static uke_bool CheckSevenInvariants(
    const UKE_SMMU_ALLOC *alloc,
    uke_u32 cbIdx,
    const UKE_SMMU_ALLOC_REQ *req
)
{
    uke_u32 i;
    uke_bool sawAny = UKE_FALSE;

    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        const UKE_SMMU_HANDLE_REC *h = &alloc->Handles[i];
        if (h->Active == 0U || h->CbIdx != cbIdx) {
            continue;
        }
        sawAny = UKE_TRUE;
        /* Invariant 1: Translation mode must match */
        if (h->TransMode != req->TransMode) {
            return UKE_FALSE;
        }
        /* Invariant 2: Stage-1 IOVA windows must be strictly disjoint */
        if (req->TransMode == UKE_SMMU_ALLOC_STAGE1_LPAE &&
            RangesOverlap(h->IovaBase, h->IovaSize, req->IovaBase, req->IovaSize)) {
            return UKE_FALSE;
        }
        /* Invariant 3: Security / CBAR attributes must match */
        if (h->CbarAttr != req->CbarAttr) {
            return UKE_FALSE;
        }
        /* Invariant 4: Exact (SID, MASK) stream-match equivalence */
        if (h->Sid != req->Sid || h->SidMask != req->SidMask) {
            return UKE_FALSE;
        }
        /* Invariant 5: Cache coherency (MAIR) must match */
        if (h->MairAttr != req->MairAttr) {
            return UKE_FALSE;
        }
        /* Invariant 6: TLB invalidation domain must match */
        if (h->TlbDomain != req->TlbDomain) {
            return UKE_FALSE;
        }
        /* Invariant 7: Distinct or tracked owner handle slot checked by caller */
    }
    return sawAny;
}

UKE_STATUS UkeSmmuAllocInit(UKE_SMMU_ALLOC *alloc, const UKE_SMMU_HW_OPS *ops, uke_u32 displayCbIdx)
{
    uke_u32 idr0;
    uke_u32 idr1;

    if (alloc == NULL || ops == NULL ||
        ops->ReadGr0 == NULL || ops->WriteGr0 == NULL ||
        ops->ReadGr1 == NULL || ops->WriteGr1 == NULL ||
        ops->ReadCb == NULL || ops->WriteCb == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }

    UkeBufZero(alloc, sizeof(*alloc));
    alloc->Ops = *ops;
    alloc->DisplayHandoffCb = displayCbIdx;
    alloc->NextHandleId = 1U;

    idr0 = ops->ReadGr0(ops->Ctx, UKE_SMMU_GR0_IDR0);
    idr1 = ops->ReadGr0(ops->Ctx, UKE_SMMU_GR0_IDR1);

    alloc->NumSmrs = idr0 & 0xFFU;
    alloc->NumCbs = idr1 & 0xFFU;
    if (alloc->NumSmrs == 0U || alloc->NumSmrs > UKE_SMMU_MAX_SMRS) {
        alloc->NumSmrs = UKE_SMMU_MAX_SMRS;
    }
    if (alloc->NumCbs == 0U || alloc->NumCbs > UKE_SMMU_MAX_CBS) {
        alloc->NumCbs = UKE_SMMU_MAX_CBS;
    }

    /* Protect Display handoff CB unconditionally.
     * Other active UEFI/external/S1-OFF CBs are protected dynamically via live
     * GR0.SMR/S2CR inspection in IsCbPhysicallyBusy (without probing CB.SCTLR,
     * which faults on TZ/HYP-restricted context banks on SM7675). */
    if (displayCbIdx < alloc->NumCbs) {
        alloc->CbReservedHw[displayCbIdx] = 1U;
    }

    return UKE_STATUS_OK;
}

static uke_bool IsCbPhysicallyBusy(const UKE_SMMU_ALLOC *alloc, uke_u32 cbIdx)
{
    uke_u32 i;
    if (cbIdx >= alloc->NumCbs) {
        return UKE_TRUE;
    }
    if (alloc->CbReservedHw[cbIdx] != 0U ||
        alloc->CbQuarantined[cbIdx] != 0U ||
        alloc->CbRefCount[cbIdx] != 0U) {
        return UKE_TRUE;
    }
    /* Dynamically check live GR0 SMR/S2CR so no active UEFI/external S1-OFF CB can be stolen.
     * NEVER read CB[cb].SCTLR here: untouched TZ/HYP CBs trigger ARM64 SError (WHEA 0x124)! */
    for (i = 0U; i < alloc->NumSmrs; ++i) {
        uke_u32 smr = alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(i));
        if ((smr & UKE_SMMU_SMR_VALID) != 0U) {
            uke_u32 s2cr = alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(i));
            if ((s2cr & UKE_SMMU_S2CR_TYPE_MASK) == UKE_SMMU_S2CR_TYPE_TRANS &&
                (s2cr & UKE_SMMU_S2CR_CBNDX_MASK) == cbIdx) {
                return UKE_TRUE;
            }
        }
    }
    return UKE_FALSE;
}

static uke_u32 PickFreeCb(const UKE_SMMU_ALLOC *alloc, uke_u8 preferHint)
{
    uke_u32 cb;

    if (preferHint != 0xFFU && (uke_u32)preferHint < alloc->NumCbs) {
        if (!IsCbPhysicallyBusy(alloc, (uke_u32)preferHint)) {
            return (uke_u32)preferHint;
        }
    }

    /* Pass 1: prefer untouched CB (CBAR == 0 && !busy). */
    for (cb = 0U; cb < alloc->NumCbs; ++cb) {
        if (cb == alloc->DisplayHandoffCb) {
            continue;
        }
        if (!IsCbPhysicallyBusy(alloc, cb) &&
            alloc->Ops.ReadGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBAR(cb)) == 0U) {
            return cb;
        }
    }

    /* Pass 2 (EL2 CB reclamation): reclaim unused non-display CB even if EL2 left sticky CBAR != 0. */
    for (cb = 0U; cb < alloc->NumCbs; ++cb) {
        if (cb == alloc->DisplayHandoffCb) {
            continue;
        }
        if (!IsCbPhysicallyBusy(alloc, cb)) {
            return cb;
        }
    }

    return UKE_SMMU_INVALID_IDX;
}

static uke_u32 PickFreeSmr(const UKE_SMMU_ALLOC *alloc)
{
    uke_u32 s;
    for (s = 0U; s < alloc->NumSmrs; ++s) {
        if (alloc->SmrRefCount[s] != 0U) {
            continue;
        }
        if ((alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(s)) & UKE_SMMU_SMR_VALID) == 0U) {
            return s;
        }
    }
    return UKE_SMMU_INVALID_IDX;
}

UKE_STATUS UkeSmmuAcquire(
    UKE_SMMU_ALLOC *alloc,
    const UKE_SMMU_ALLOC_REQ *req,
    uke_u32 *outHandleId,
    uke_u32 *outSmrIdx,
    uke_u32 *outCbIdx,
    uke_u8  *outShared
)
{
    uke_u32 slot = UKE_SMMU_INVALID_IDX;
    uke_u32 i;
    uke_u32 smrIdx = UKE_SMMU_INVALID_IDX;
    uke_u32 cbIdx = UKE_SMMU_INVALID_IDX;
    uke_u8 shared = 0U;
    uke_u8 externalOwned = 0U;
    uke_u32 smrVal;

    if (alloc == NULL || req == NULL || outHandleId == NULL ||
        outSmrIdx == NULL || outCbIdx == NULL || outShared == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }

    /* Reserve a free handle slot first. */
    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        if (alloc->Handles[i].Active == 0U) {
            slot = i;
            break;
        }
    }
    if (slot == UKE_SMMU_INVALID_IDX) {
        return UKE_STATUS_NO_RESOURCES;
    }

    /* Check if an existing managed handle matches this exact (Sid, SidMask). */
    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        const UKE_SMMU_HANDLE_REC *h = &alloc->Handles[i];
        if (h->Active == 0U) {
            continue;
        }
        if (h->Sid == req->Sid && h->SidMask == req->SidMask) {
            if (req->AllowShare == 0U || alloc->CbQuarantined[h->CbIdx] != 0U) {
                return UKE_STATUS_INCOMPATIBLE;
            }
            if (!CheckSevenInvariants(alloc, h->CbIdx, req)) {
                return UKE_STATUS_INCOMPATIBLE;
            }
            smrIdx = h->SmrIdx;
            cbIdx = h->CbIdx;
            shared = 1U;
            externalOwned = (h->ExternalOwned != 0U || alloc->CbExternalOwned[cbIdx] != 0U) ? 1U : 0U;
            break;
        }
    }

    /* Optionally adopt a pre-existing UEFI SMR/CB matching exact (Sid, SidMask) without disturbing HW. */
    if (shared == 0U && req->AllowReuseExisting != 0U) {
        uke_u32 wantSmr = UKE_SMMU_SMR_VALID |
                          (((uke_u32)(req->SidMask & 0x7FFFU)) << 16) |
                          ((uke_u32)(req->Sid & 0x7FFFU));
        for (i = 0U; i < alloc->NumSmrs; ++i) {
            uke_u32 curSmr = alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(i));
            if (curSmr == wantSmr) {
                uke_u32 curS2cr = alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(i));
                uke_u32 curCb = curS2cr & UKE_SMMU_S2CR_CBNDX_MASK;
                if ((curS2cr & UKE_SMMU_S2CR_TYPE_MASK) == UKE_SMMU_S2CR_TYPE_TRANS &&
                    curCb < alloc->NumCbs &&
                    alloc->CbQuarantined[curCb] == 0U) {
                    smrIdx = i;
                    cbIdx = curCb;
                    shared = 1U;
                    externalOwned = 1U;
                    alloc->CbExternalOwned[curCb] = 1U;
                    break;
                }
            }
        }
    }

    if (shared == 0U) {
        cbIdx = PickFreeCb(alloc, req->PreferCbHint);
        if (cbIdx == UKE_SMMU_INVALID_IDX) {
            return UKE_STATUS_NO_RESOURCES;
        }
        smrIdx = PickFreeSmr(alloc);
        if (smrIdx == UKE_SMMU_INVALID_IDX) {
            return UKE_STATUS_NO_RESOURCES;
        }

        /* Program CBA2R before CBAR (claims CB for NS-EL1 under hyp.img), then clear
         * SCTLR/FSR for S1-OFF bypass, then S2CR BEFORE SMR (H3). */
        alloc->Ops.WriteGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(cbIdx), 1U); /* VA64 */
        alloc->Ops.WriteGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBAR(cbIdx), req->CbarAttr);
        SmmuBarrier(alloc);

        if (req->TransMode == UKE_SMMU_ALLOC_BYPASS_S1_OFF) {
            alloc->Ops.WriteCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_SCTLR, 0U);
            alloc->Ops.WriteCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_FSR, 0xFFFFFFFFU);
            SmmuBarrier(alloc);
        }

        alloc->Ops.WriteGr0(
            alloc->Ops.Ctx,
            UKE_SMMU_GR0_S2CR(smrIdx),
            UKE_SMMU_S2CR_TYPE_TRANS | (cbIdx & UKE_SMMU_S2CR_CBNDX_MASK)
        );
        SmmuBarrier(alloc);

        smrVal = UKE_SMMU_SMR_VALID |
                 (((uke_u32)(req->SidMask & 0x7FFFU)) << 16) |
                 ((uke_u32)(req->Sid & 0x7FFFU));
        alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(smrIdx), smrVal);
        SmmuBarrier(alloc);
    }

    alloc->CbRefCount[cbIdx]++;
    alloc->SmrRefCount[smrIdx]++;
    alloc->ActiveHandleCount++;

    alloc->Handles[slot].Active = 1U;
    alloc->Handles[slot].Shared = shared;
    alloc->Handles[slot].ExternalOwned = externalOwned;
    alloc->Handles[slot].ExtraSmrCount = 0U;
    alloc->Handles[slot].Sid = req->Sid;
    alloc->Handles[slot].SidMask = req->SidMask;
    alloc->Handles[slot].HandleId = alloc->NextHandleId++;
    if (alloc->NextHandleId == 0U) {
        alloc->NextHandleId = 1U;
    }
    alloc->Handles[slot].ClientId = req->ClientId;
    alloc->Handles[slot].SmrIdx = smrIdx;
    alloc->Handles[slot].CbIdx = cbIdx;
    alloc->Handles[slot].TransMode = req->TransMode;
    alloc->Handles[slot].IovaBase = req->IovaBase;
    alloc->Handles[slot].IovaSize = req->IovaSize;
    alloc->Handles[slot].CbarAttr = req->CbarAttr;
    alloc->Handles[slot].MairAttr = req->MairAttr;
    alloc->Handles[slot].TlbDomain = req->TlbDomain;

    *outHandleId = alloc->Handles[slot].HandleId;
    *outSmrIdx = smrIdx;
    *outCbIdx = cbIdx;
    *outShared = shared;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeSmmuBindExtraSid(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_u32 primaryHandleId,
    uke_u16 extraSid,
    uke_u16 extraSidMask,
    uke_u32 *outExtraSmrIdx
)
{
    uke_u32 i;
    UKE_SMMU_HANDLE_REC *h = NULL;
    uke_u32 smrIdx;
    uke_u32 smrVal;

    if (alloc == NULL || primaryHandleId == 0U || outExtraSmrIdx == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }
    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        if (alloc->Handles[i].Active != 0U &&
            alloc->Handles[i].HandleId == primaryHandleId &&
            alloc->Handles[i].ClientId == clientId) {
            h = &alloc->Handles[i];
            break;
        }
    }
    if (h == NULL) {
        return UKE_STATUS_NOT_FOUND;
    }
    if (h->ExtraSmrCount >= 4U || alloc->CbQuarantined[h->CbIdx] != 0U) {
        return UKE_STATUS_NO_RESOURCES;
    }

    smrVal = UKE_SMMU_SMR_VALID |
             (((uke_u32)(extraSidMask & 0x7FFFU)) << 16) |
             ((uke_u32)(extraSid & 0x7FFFU));

    /* Reuse exact matching SMR only if already targeting this CB and not HW-reserved */
    smrIdx = UKE_SMMU_INVALID_IDX;
    for (i = 0U; i < alloc->NumSmrs; ++i) {
        if (alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(i)) == smrVal) {
            uke_u32 curS2cr = alloc->Ops.ReadGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(i));
            uke_u32 curCb = curS2cr & UKE_SMMU_S2CR_CBNDX_MASK;
            if ((curS2cr & UKE_SMMU_S2CR_TYPE_MASK) == UKE_SMMU_S2CR_TYPE_TRANS &&
                (curCb != h->CbIdx || alloc->CbReservedHw[curCb] != 0U)) {
                return UKE_STATUS_BUSY;
            }
            smrIdx = i;
            break;
        }
    }
    if (smrIdx == UKE_SMMU_INVALID_IDX) {
        smrIdx = PickFreeSmr(alloc);
        if (smrIdx == UKE_SMMU_INVALID_IDX) {
            return UKE_STATUS_NO_RESOURCES;
        }
    }

    /* S2CR BEFORE SMR (mandatory H3 ordering) */
    alloc->Ops.WriteGr0(
        alloc->Ops.Ctx,
        UKE_SMMU_GR0_S2CR(smrIdx),
        UKE_SMMU_S2CR_TYPE_TRANS | (h->CbIdx & UKE_SMMU_S2CR_CBNDX_MASK)
    );
    SmmuBarrier(alloc);
    alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(smrIdx), smrVal);
    SmmuBarrier(alloc);

    alloc->SmrRefCount[smrIdx]++;
    h->ExtraSmrIdx[h->ExtraSmrCount++] = smrIdx;
    *outExtraSmrIdx = smrIdx;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeSmmuRelease(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_u32 handleId,
    uke_bool dmaConfirmedStopped,
    uke_u64 quarantinedBytesIfUnstopped
)
{
    uke_u32 i;
    UKE_SMMU_HANDLE_REC *h = NULL;
    uke_u32 smrIdx;
    uke_u32 cbIdx;

    if (alloc == NULL || handleId == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }

    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        if (alloc->Handles[i].Active != 0U &&
            alloc->Handles[i].HandleId == handleId &&
            alloc->Handles[i].ClientId == clientId) {
            h = &alloc->Handles[i];
            break;
        }
    }
    if (h == NULL) {
        return UKE_STATUS_NOT_FOUND;
    }

    smrIdx = h->SmrIdx;
    cbIdx = h->CbIdx;
    h->Active = 0U;
    if (alloc->ActiveHandleCount > 0U) {
        alloc->ActiveHandleCount--;
    }
    if (alloc->SmrRefCount[smrIdx] > 0U) {
        alloc->SmrRefCount[smrIdx]--;
    }
    if (alloc->CbRefCount[cbIdx] > 0U) {
        alloc->CbRefCount[cbIdx]--;
    }

    if (h->ExternalOwned != 0U || alloc->CbExternalOwned[cbIdx] != 0U) {
        /* Release any driver-added extra SMRs, but never tear down adopted UEFI CB/primary SMR. */
        for (i = 0U; i < h->ExtraSmrCount; ++i) {
            uke_u32 es = h->ExtraSmrIdx[i];
            if (alloc->SmrRefCount[es] > 0U) {
                alloc->SmrRefCount[es]--;
            }
            if (alloc->SmrRefCount[es] == 0U) {
                alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(es), UKE_SMMU_S2CR_TYPE_FAULT);
                SmmuBarrier(alloc);
                alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(es), 0U);
                SmmuBarrier(alloc);
            }
        }
        return UKE_STATUS_OK;
    }

    if (dmaConfirmedStopped == UKE_FALSE) {
        /*
         * ADR-005 Mandatory DMA Quarantine:
         * Force S2CR=FAULT on unreferenced primary/extra SMRs, TLBIALL+TLBSYNC, lock CB out.
         */
        if (alloc->SmrRefCount[smrIdx] == 0U) {
            alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(smrIdx), UKE_SMMU_S2CR_TYPE_FAULT);
        }
        for (i = 0U; i < h->ExtraSmrCount; ++i) {
            uke_u32 es = h->ExtraSmrIdx[i];
            if (alloc->SmrRefCount[es] > 0U) {
                alloc->SmrRefCount[es]--;
            }
            if (alloc->SmrRefCount[es] == 0U) {
                alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(es), UKE_SMMU_S2CR_TYPE_FAULT);
            }
        }
        SmmuBarrier(alloc);
        SmmuTlbiAndSync(alloc, cbIdx);
        if (alloc->CbQuarantined[cbIdx] == 0U) {
            alloc->CbQuarantined[cbIdx] = 1U;
            alloc->QuarantinedRegions++;
        }
        alloc->QuarantinedBytes += quarantinedBytesIfUnstopped;
        return UKE_STATUS_QUARANTINED;
    }

    /* Release this handle's extra SMRs even if other handles still share the CB. */
    for (i = 0U; i < h->ExtraSmrCount; ++i) {
        uke_u32 es = h->ExtraSmrIdx[i];
        if (alloc->SmrRefCount[es] > 0U) {
            alloc->SmrRefCount[es]--;
        }
        if (alloc->SmrRefCount[es] == 0U) {
            alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(es), UKE_SMMU_S2CR_TYPE_FAULT);
            SmmuBarrier(alloc);
            alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(es), 0U);
            SmmuBarrier(alloc);
        }
    }

    /* Clean EL2-safe teardown only when last handle on CB & SMR releases cleanly. */
    if (alloc->CbRefCount[cbIdx] == 0U && alloc->CbQuarantined[cbIdx] == 0U) {
        alloc->Ops.WriteCb(alloc->Ops.Ctx, cbIdx, UKE_SMMU_CB_SCTLR, 0U);
        SmmuBarrier(alloc);
        SmmuTlbiAndSync(alloc, cbIdx);
        alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_S2CR(smrIdx), UKE_SMMU_S2CR_TYPE_FAULT);
        SmmuBarrier(alloc);
        if (alloc->SmrRefCount[smrIdx] == 0U) {
            alloc->Ops.WriteGr0(alloc->Ops.Ctx, UKE_SMMU_GR0_SMR(smrIdx), 0U);
            SmmuBarrier(alloc);
        }
        alloc->Ops.WriteGr1(alloc->Ops.Ctx, UKE_SMMU_GR1_CBA2R(cbIdx), 0U);
        SmmuBarrier(alloc);
    }

    return UKE_STATUS_OK;
}

UKE_STATUS UkeSmmuTlbiSync(UKE_SMMU_ALLOC *alloc, uke_u32 clientId, uke_u32 handleId)
{
    uke_u32 i;
    if (alloc == NULL || handleId == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        if (alloc->Handles[i].Active != 0U &&
            alloc->Handles[i].HandleId == handleId &&
            alloc->Handles[i].ClientId == clientId) {
            SmmuTlbiAndSync(alloc, alloc->Handles[i].CbIdx);
            return UKE_STATUS_OK;
        }
    }
    return UKE_STATUS_NOT_FOUND;
}

UKE_STATUS UkeSmmuReleaseClient(
    UKE_SMMU_ALLOC *alloc,
    uke_u32 clientId,
    uke_bool dmaConfirmedStopped
)
{
    uke_u32 i;
    UKE_STATUS finalStatus = UKE_STATUS_OK;
    if (alloc == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }
    for (i = 0U; i < UKE_SMMU_MAX_HANDLES; ++i) {
        if (alloc->Handles[i].Active != 0U && alloc->Handles[i].ClientId == clientId) {
            UKE_STATUS st = UkeSmmuRelease(
                alloc,
                clientId,
                alloc->Handles[i].HandleId,
                dmaConfirmedStopped,
                alloc->Handles[i].IovaSize
            );
            if (st == UKE_STATUS_QUARANTINED) {
                finalStatus = UKE_STATUS_QUARANTINED;
            }
        }
    }
    return finalStatus;
}
