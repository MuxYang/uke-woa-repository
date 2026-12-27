// SPDX-License-Identifier: MIT
#include "uke_rpmh_agg.h"
#include "../tier0_hdr/uke_buf.h"

/*
 * Authoritative SM7675 (xiaomi-uke) VRM / ARC / BCM tables verified against
 * uke-cliffs7-board.dts and live Xiaomi Pad 7 hardware (ADR-004).
 */
static const UKE_RPMH_VRM_SPEC kSm7675VrmSpecs[UKE_RPMH_MAX_VRM_RAILS] = {
    /* Name,     PmicClass,             MinMv, MaxMv, SupportsMode, AlwaysOnProxy, Reserved */
    { "smpb1",  UKE_PMIC_CLASS_HFSMPS, 1700U, 2040U, 0U, 1U, 0U }, /* Shared Wi-Fi/BT */
    { "smpb2",  UKE_PMIC_CLASS_FTSMPS, 1150U, 1400U, 1U, 1U, 0U }, /* CRITICAL: UFS + Wi-Fi + BT + Cam */
    { "smpb3",  UKE_PMIC_CLASS_FTSMPS,  880U, 1080U, 0U, 1U, 0U }, /* Shared Wi-Fi (968) / BT (984) */
    { "smpe3",  UKE_PMIC_CLASS_HFSMPS, 1900U, 2350U, 0U, 1U, 0U }, /* Shared BT/PMIC */
    { "bobb1",  UKE_PMIC_CLASS_BOB,    3000U, 3600U, 1U, 1U, 0U }, /* Shared Display/TDDI/Audio/Cam (G-RPMH-BOB) */
    { "ldob2",  UKE_PMIC_CLASS_LDO,     800U, 1000U, 1U, 1U, 0U }, /* Shared Display/Camera PHY */
    { "ldob4",  UKE_PMIC_CLASS_LDO,    1100U, 1300U, 1U, 1U, 0U }, /* Shared Display/Camera PHY */
    { "ldob7",  UKE_PMIC_CLASS_LDO,    1700U, 1900U, 1U, 0U, 0U }, /* Shared BT + Audio WCD939x */
    { "ldob14", UKE_PMIC_CLASS_LDO,    2600U, 3000U, 1U, 0U, 0U }, /* Rear Camera VAF */
    { "ldob20", UKE_PMIC_CLASS_LDO,    1700U, 1900U, 1U, 0U, 0U }, /* Rear + Front Camera VIO */
    { "ldoc3",  UKE_PMIC_CLASS_LDO,    1100U, 1300U, 1U, 1U, 0U }, /* Front Camera / Shared AlwaysOnProxy */
    { "ldoe6",  UKE_PMIC_CLASS_LDO,    1100U, 1300U, 1U, 0U, 0U }  /* Rear Camera VDIG */
};

static const UKE_RPMH_ARC_SPEC kSm7675ArcSpecs[UKE_RPMH_MAX_ARC_RAILS] = {
    /* Name,       AlwaysOnFloorVlvl, ActiveFloorVlvl */
    { "xo.lvl",   0x0080U, 0x0080U },
    { "cx.lvl",   0x0040U, 0x0040U },
    { "mx.lvl",   0x0040U, 0x0040U },
    { "mmcx.lvl", 0x0000U, 0x0100U }, /* NOM while any multimedia client is active */
    { "mxc.lvl",  0x0000U, 0x0100U },
    { "lcx.lvl",  0x0000U, 0x0000U }, /* LPASS ADSP proxy rail (dropped on handover) */
    { "lmx.lvl",  0x0000U, 0x0000U }  /* LPASS ADSP proxy rail (dropped on handover) */
};

static const UKE_RPMH_BCM_SPEC kSm7675BcmSpecs[UKE_RPMH_MAX_BCM_NODES] = {
    { "MM0" },
    { "MM1" },
    { "SH0" },
    { "MC0" },
    { "CN0" },
    { "ACV" },
    { "MC4" }  /* DDR frequency BCM, used by the DDR DCVS governor */
};

const UKE_RPMH_VRM_SPEC *UkeRpmhGetVrmSpec(uke_u32 idx)
{
    return (idx < UKE_RPMH_MAX_VRM_RAILS) ? &kSm7675VrmSpecs[idx] : NULL;
}

const UKE_RPMH_ARC_SPEC *UkeRpmhGetArcSpec(uke_u32 idx)
{
    return (idx < UKE_RPMH_MAX_ARC_RAILS) ? &kSm7675ArcSpecs[idx] : NULL;
}

const UKE_RPMH_BCM_SPEC *UkeRpmhGetBcmSpec(uke_u32 idx)
{
    return (idx < UKE_RPMH_MAX_BCM_NODES) ? &kSm7675BcmSpecs[idx] : NULL;
}

static uke_i32 FindVrmIndex(const char *name)
{
    uke_u32 i;
    for (i = 0U; i < UKE_RPMH_MAX_VRM_RAILS; ++i) {
        if (UkeAsciiEq(kSm7675VrmSpecs[i].Name, name)) {
            return (uke_i32)i;
        }
    }
    return -1;
}

static uke_i32 FindArcIndex(const char *name)
{
    uke_u32 i;
    for (i = 0U; i < UKE_RPMH_MAX_ARC_RAILS; ++i) {
        if (UkeAsciiEq(kSm7675ArcSpecs[i].Name, name)) {
            return (uke_i32)i;
        }
    }
    return -1;
}

static uke_i32 FindBcmIndex(const char *name)
{
    uke_u32 i;
    for (i = 0U; i < UKE_RPMH_MAX_BCM_NODES; ++i) {
        if (UkeAsciiEq(kSm7675BcmSpecs[i].Name, name)) {
            return (uke_i32)i;
        }
    }
    return -1;
}

uke_bool UkeRpmhIsValidMode(UKE_PMIC_CLASS pmicClass, uke_u8 hwMode)
{
    switch (pmicClass) {
    case UKE_PMIC_CLASS_LDO:
        return (hwMode == 3U || hwMode == 4U || hwMode == 7U) ? UKE_TRUE : UKE_FALSE;
    case UKE_PMIC_CLASS_FTSMPS:
    case UKE_PMIC_CLASS_HFSMPS:
        return (hwMode == 3U || hwMode == 4U || hwMode == 6U || hwMode == 7U) ? UKE_TRUE : UKE_FALSE;
    case UKE_PMIC_CLASS_BOB:
        return (hwMode == 2U || hwMode == 4U || hwMode == 6U || hwMode == 7U) ? UKE_TRUE : UKE_FALSE;
    default:
        return UKE_FALSE;
    }
}

static uke_u8 ModeRank(UKE_PMIC_CLASS pmicClass, uke_u8 hwMode)
{
    if (!UkeRpmhIsValidMode(pmicClass, hwMode)) {
        return 0U;
    }
    /* Monotonic rank matching actual power/performance order (2 < 3 < 4 < 6 < 7). */
    return hwMode;
}

UKE_STATUS UkeRpmhInit(UKE_RPMH_AGG *agg, const UKE_RPMH_HW_OPS *ops)
{
    if (agg == NULL || ops == NULL || ops->EmitBatch == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }
    UkeBufZero(agg, sizeof(*agg));
    agg->Ops = *ops;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhBindVrmAddr(UKE_RPMH_AGG *agg, const char *name, uke_u32 cmdDbAddr)
{
    uke_i32 idx;
    if (agg == NULL || name == NULL || cmdDbAddr == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    idx = FindVrmIndex(name);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }
    agg->Vrm[idx].CmdDbAddr = cmdDbAddr;
    agg->Vrm[idx].Resolved = 1U;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhBindArcAddr(
    UKE_RPMH_AGG *agg,
    const char *name,
    uke_u32 cmdDbAddr,
    const uke_u16 *vlvlLut,
    uke_u32 lutCount
)
{
    uke_i32 idx;
    uke_u32 i;
    if (agg == NULL || name == NULL || cmdDbAddr == 0U || vlvlLut == NULL ||
        lutCount == 0U || lutCount > 16U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    idx = FindArcIndex(name);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }
    agg->Arc[idx].CmdDbAddr = cmdDbAddr;
    agg->Arc[idx].AuxLevelCount = lutCount;
    for (i = 0U; i < lutCount; ++i) {
        agg->Arc[idx].AuxVlvlLut[i] = vlvlLut[i];
    }
    agg->Arc[idx].Resolved = 1U;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhBindBcmAddr(UKE_RPMH_AGG *agg, const char *name, uke_u32 cmdDbAddr)
{
    uke_i32 idx;
    if (agg == NULL || name == NULL || cmdDbAddr == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    idx = FindBcmIndex(name);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }
    agg->Bcm[idx].CmdDbAddr = cmdDbAddr;
    agg->Bcm[idx].Resolved = 1U;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhRegisterClient(UKE_RPMH_AGG *agg, uke_u32 *outClientId)
{
    uke_u32 i;
    if (agg == NULL || outClientId == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }
    for (i = 0U; i < UKE_RPMH_MAX_CLIENTS; ++i) {
        if (agg->ClientUsed[i] == 0U) {
            agg->ClientUsed[i] = 1U;
            *outClientId = i;
            return UKE_STATUS_OK;
        }
    }
    return UKE_STATUS_NO_RESOURCES;
}

static UKE_STATUS RecomputeAndEmitVrm(UKE_RPMH_AGG *agg, uke_u32 idx)
{
    const UKE_RPMH_VRM_SPEC *spec = &kSm7675VrmSpecs[idx];
    UKE_RPMH_VRM_STATE *st = &agg->Vrm[idx];
    uke_u32 maxMv = 0U;
    uke_u8 maxMode = 0U;
    uke_u8 anyMode = 0U;
    uke_u32 enabledCount = 0U;
    uke_u32 c;
    UKE_RPMH_CMD cmds[3];
    uke_u32 n = 0U;
    UKE_STATUS err;

    if (st->Resolved == 0U) {
        return UKE_STATUS_NOT_READY;
    }

    for (c = 0U; c < UKE_RPMH_MAX_CLIENTS; ++c) {
        if (st->Votes[c].Active != 0U && st->Votes[c].Enabled != 0U) {
            enabledCount++;
            if (st->Votes[c].VoltageMv > maxMv) {
                maxMv = st->Votes[c].VoltageMv;
            }
            if (spec->SupportsMode != 0U && st->Votes[c].HasMode != 0U) {
                if (anyMode == 0U ||
                    ModeRank(spec->PmicClass, st->Votes[c].Mode) > ModeRank(spec->PmicClass, maxMode)) {
                    maxMode = st->Votes[c].Mode;
                    anyMode = 1U;
                }
            }
        }
    }

    if (enabledCount > 0U) {
        /* Power-ON ordering: [MV, (MODE if SupportsMode & requested), EN=1 last]. */
        if (maxMv > 0U) {
            cmds[n].Addr = st->CmdDbAddr + UKE_RPMH_VRM_OFF_VOLTAGE;
            cmds[n].Data = maxMv;
            n++;
        }
        if (spec->SupportsMode != 0U && anyMode != 0U) {
            cmds[n].Addr = st->CmdDbAddr + UKE_RPMH_VRM_OFF_MODE;
            cmds[n].Data = (uke_u32)maxMode;
            n++;
        }
        cmds[n].Addr = st->CmdDbAddr + UKE_RPMH_VRM_OFF_ENABLE;
        cmds[n].Data = 1U;
        n++;

        err = agg->Ops.EmitBatch(agg->Ops.Ctx, cmds, n);
        if (err != UKE_STATUS_OK) {
            return err;
        }
        st->HwEnabled = 1U;
        st->HwVoltageMv = maxMv;
        if (anyMode != 0U) {
            st->HwMode = maxMode;
        }
    } else if (spec->AlwaysOnProxy != 0U) {
        /*
         * ADR-004 AlwaysOnProxy protection: NEVER emit EN=0 on UFS/Display/shared rails.
         * Keep existing HW enable & voltage floor intact.
         */
        return UKE_STATUS_OK;
    } else if (st->HwEnabled != 0U) {
        /* Power-OFF ordering: [EN=0 first, MV=0]. */
        cmds[0].Addr = st->CmdDbAddr + UKE_RPMH_VRM_OFF_ENABLE;
        cmds[0].Data = 0U;
        cmds[1].Addr = st->CmdDbAddr + UKE_RPMH_VRM_OFF_VOLTAGE;
        cmds[1].Data = 0U;
        err = agg->Ops.EmitBatch(agg->Ops.Ctx, cmds, 2U);
        if (err != UKE_STATUS_OK) {
            return err;
        }
        st->HwEnabled = 0U;
        st->HwVoltageMv = 0U;
        st->HwMode = 0U;
    }

    return UKE_STATUS_OK;
}

static uke_u32 ResolveArcHlvl(const UKE_RPMH_ARC_STATE *st, uke_u32 targetVlvl)
{
    uke_u32 i;
    if (targetVlvl == 0U || st->AuxLevelCount == 0U) {
        return 0U;
    }
    for (i = 0U; i < st->AuxLevelCount; ++i) {
        if ((uke_u32)st->AuxVlvlLut[i] >= targetVlvl) {
            return i;
        }
    }
    return st->AuxLevelCount - 1U;
}

static UKE_STATUS RecomputeAndEmitArc(UKE_RPMH_AGG *agg, uke_u32 idx)
{
    const UKE_RPMH_ARC_SPEC *spec = &kSm7675ArcSpecs[idx];
    UKE_RPMH_ARC_STATE *st = &agg->Arc[idx];
    uke_u32 maxVlvl = spec->AlwaysOnFloorVlvl;
    uke_u32 c;
    uke_u32 hlvl;
    UKE_RPMH_CMD cmd;
    UKE_STATUS err;

    if (st->Resolved == 0U) {
        return UKE_STATUS_NOT_READY;
    }

    for (c = 0U; c < UKE_RPMH_MAX_CLIENTS; ++c) {
        if (st->ClientVlvl[c] > maxVlvl) {
            maxVlvl = st->ClientVlvl[c];
        }
    }

    /* Apply the NOM floor only to live requests. The last release, including
     * client teardown, must reach HLVL zero on rails with no always-on floor. */
    if (maxVlvl != 0U && maxVlvl < spec->ActiveFloorVlvl) {
        maxVlvl = spec->ActiveFloorVlvl;
    }
    hlvl = ResolveArcHlvl(st, maxVlvl);
    cmd.Addr = st->CmdDbAddr;
    cmd.Data = hlvl;
    err = agg->Ops.EmitBatch(agg->Ops.Ctx, &cmd, 1U);
    if (err != UKE_STATUS_OK) {
        return err;
    }
    st->HwVlvl = maxVlvl;
    st->HwHlvl = hlvl;
    return UKE_STATUS_OK;
}

static UKE_STATUS RecomputeAndEmitBcm(UKE_RPMH_AGG *agg, uke_u32 idx)
{
    UKE_RPMH_BCM_STATE *st = &agg->Bcm[idx];
    uke_u32 maxX = 0U;
    uke_u32 maxY = 0U;
    uke_u32 c;
    uke_u32 payload;
    UKE_RPMH_CMD cmd;
    UKE_STATUS err;

    if (st->Resolved == 0U) {
        return UKE_STATUS_NOT_READY;
    }

    for (c = 0U; c < UKE_RPMH_MAX_CLIENTS; ++c) {
        if (st->Votes[c].Active != 0U) {
            if (st->Votes[c].VoteX > maxX) {
                maxX = st->Votes[c].VoteX;
            }
            if (st->Votes[c].VoteY > maxY) {
                maxY = st->Votes[c].VoteY;
            }
        }
    }

    /* BCM wire format: BIT30(COMMIT) | BIT29(VALID) | ((vote_x & 0x3FFF) << 14) | (vote_y & 0x3FFF) */
    if (maxX > 0x3FFFU) {
        maxX = 0x3FFFU;
    }
    if (maxY > 0x3FFFU) {
        maxY = 0x3FFFU;
    }
    payload = (1U << 30) | (1U << 29) | (maxX << 14) | maxY;
    cmd.Addr = st->CmdDbAddr;
    cmd.Data = payload;
    err = agg->Ops.EmitBatch(agg->Ops.Ctx, &cmd, 1U);
    if (err != UKE_STATUS_OK) {
        return err;
    }
    st->HwVoteX = maxX;
    st->HwVoteY = maxY;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhVoteVrm(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *railName,
    uke_u32 voltageMv,
    uke_u8 hasMode,
    uke_u8 hwMode,
    uke_u8 enable
)
{
    uke_i32 idx;
    const UKE_RPMH_VRM_SPEC *spec;
    UKE_RPMH_CLIENT_VRM_VOTE prev;
    UKE_STATUS err;

    if (agg == NULL || railName == NULL || clientId >= UKE_RPMH_MAX_CLIENTS ||
        agg->ClientUsed[clientId] == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }

    idx = FindVrmIndex(railName);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }
    spec = &kSm7675VrmSpecs[idx];

    if (enable != 0U) {
        if (voltageMv < spec->MinMv || voltageMv > spec->MaxMv) {
            return UKE_STATUS_OUT_OF_RANGE;
        }
        if (hasMode != 0U) {
            if (spec->SupportsMode == 0U) {
                return UKE_STATUS_INVALID_PARAM;
            }
            if (!UkeRpmhIsValidMode(spec->PmicClass, hwMode)) {
                return UKE_STATUS_INVALID_PARAM;
            }
        }
    }

    prev = agg->Vrm[idx].Votes[clientId];
    if (enable != 0U) {
        agg->Vrm[idx].Votes[clientId].VoltageMv = voltageMv;
        agg->Vrm[idx].Votes[clientId].HasMode = hasMode;
        agg->Vrm[idx].Votes[clientId].Mode = hasMode ? hwMode : 0U;
        agg->Vrm[idx].Votes[clientId].Enabled = 1U;
        agg->Vrm[idx].Votes[clientId].Active = 1U;
    } else {
        UkeBufZero(&agg->Vrm[idx].Votes[clientId], sizeof(prev));
    }

    err = RecomputeAndEmitVrm(agg, (uke_u32)idx);
    if (err != UKE_STATUS_OK) {
        /* Roll back only this client's vote on HW emit failure. */
        agg->Vrm[idx].Votes[clientId] = prev;
        return err;
    }
    agg->VrmVoteOps++;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhVoteArc(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *arcName,
    uke_u32 minVlvl
)
{
    uke_i32 idx;
    uke_u32 prevVlvl;
    UKE_STATUS err;

    if (agg == NULL || arcName == NULL || clientId >= UKE_RPMH_MAX_CLIENTS ||
        agg->ClientUsed[clientId] == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }

    idx = FindArcIndex(arcName);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }

    prevVlvl = agg->Arc[idx].ClientVlvl[clientId];

    agg->Arc[idx].ClientVlvl[clientId] = minVlvl;

    err = RecomputeAndEmitArc(agg, (uke_u32)idx);
    if (err != UKE_STATUS_OK) {
        agg->Arc[idx].ClientVlvl[clientId] = prevVlvl;
        return err;
    }
    agg->ArcVoteOps++;
    return UKE_STATUS_OK;
}

const char *UkeRpmhFindVrmNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr)
{
    uke_u32 i;
    if (agg == NULL || cmdDbAddr == 0U) {
        return NULL;
    }
    for (i = 0U; i < UKE_RPMH_MAX_VRM_RAILS; ++i) {
        if (agg->Vrm[i].Resolved != 0U && agg->Vrm[i].CmdDbAddr == cmdDbAddr) {
            return kSm7675VrmSpecs[i].Name;
        }
    }
    return NULL;
}

const char *UkeRpmhFindArcNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr)
{
    uke_u32 i;
    if (agg == NULL || cmdDbAddr == 0U) {
        return NULL;
    }
    for (i = 0U; i < UKE_RPMH_MAX_ARC_RAILS; ++i) {
        if (agg->Arc[i].Resolved != 0U && agg->Arc[i].CmdDbAddr == cmdDbAddr) {
            return kSm7675ArcSpecs[i].Name;
        }
    }
    return NULL;
}

const char *UkeRpmhFindBcmNameByAddr(const UKE_RPMH_AGG *agg, uke_u32 cmdDbAddr)
{
    uke_u32 i;
    if (agg == NULL || cmdDbAddr == 0U) {
        return NULL;
    }
    for (i = 0U; i < UKE_RPMH_MAX_BCM_NODES; ++i) {
        if (agg->Bcm[i].Resolved != 0U && agg->Bcm[i].CmdDbAddr == cmdDbAddr) {
            return kSm7675BcmSpecs[i].Name;
        }
    }
    return NULL;
}

UKE_STATUS UkeRpmhVoteArcHlvl(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *arcName,
    uke_u32 minHlvl
)
{
    uke_i32 idx;
    uke_u32 vlvl;

    if (agg == NULL || arcName == NULL || clientId >= UKE_RPMH_MAX_CLIENTS ||
        agg->ClientUsed[clientId] == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }
    idx = FindArcIndex(arcName);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }
    if (agg->Arc[idx].Resolved == 0U || agg->Arc[idx].AuxLevelCount == 0U) {
        return UKE_STATUS_NOT_READY;
    }
    if (minHlvl >= agg->Arc[idx].AuxLevelCount) {
        minHlvl = agg->Arc[idx].AuxLevelCount - 1U;
    }
    vlvl = (uke_u32)agg->Arc[idx].AuxVlvlLut[minHlvl];
    return UkeRpmhVoteArc(agg, clientId, arcName, vlvl);
}

UKE_STATUS UkeRpmhVoteBcm(
    UKE_RPMH_AGG *agg,
    uke_u32 clientId,
    const char *bcmName,
    uke_u32 voteX,
    uke_u32 voteY
)
{
    uke_i32 idx;
    UKE_RPMH_CLIENT_BCM_VOTE prev;
    UKE_STATUS err;

    if (agg == NULL || bcmName == NULL || clientId >= UKE_RPMH_MAX_CLIENTS ||
        agg->ClientUsed[clientId] == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }

    idx = FindBcmIndex(bcmName);
    if (idx < 0) {
        return UKE_STATUS_NOT_FOUND;
    }

    prev = agg->Bcm[idx].Votes[clientId];
    if (voteX == 0U && voteY == 0U) {
        UkeBufZero(&agg->Bcm[idx].Votes[clientId], sizeof(prev));
    } else {
        agg->Bcm[idx].Votes[clientId].VoteX = voteX;
        agg->Bcm[idx].Votes[clientId].VoteY = voteY;
        agg->Bcm[idx].Votes[clientId].Active = 1U;
    }

    err = RecomputeAndEmitBcm(agg, (uke_u32)idx);
    if (err != UKE_STATUS_OK) {
        agg->Bcm[idx].Votes[clientId] = prev;
        return err;
    }
    agg->BcmVoteOps++;
    return UKE_STATUS_OK;
}

UKE_STATUS UkeRpmhUnregisterClient(UKE_RPMH_AGG *agg, uke_u32 clientId)
{
    uke_u32 i;
    UKE_STATUS firstErr = UKE_STATUS_OK;
    UKE_STATUS err;

    if (agg == NULL || clientId >= UKE_RPMH_MAX_CLIENTS || agg->ClientUsed[clientId] == 0U) {
        return UKE_STATUS_INVALID_PARAM;
    }

    /* Unwind all active VRM, ARC, and BCM votes held by this client. */
    for (i = 0U; i < UKE_RPMH_MAX_VRM_RAILS; ++i) {
        if (agg->Vrm[i].Votes[clientId].Active != 0U) {
            UkeBufZero(&agg->Vrm[i].Votes[clientId], sizeof(agg->Vrm[i].Votes[clientId]));
            if (agg->Vrm[i].Resolved != 0U) {
                err = RecomputeAndEmitVrm(agg, i);
                if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                    firstErr = err;
                }
            }
        }
    }

    for (i = 0U; i < UKE_RPMH_MAX_ARC_RAILS; ++i) {
        if (agg->Arc[i].ClientVlvl[clientId] != 0U) {
            agg->Arc[i].ClientVlvl[clientId] = 0U;
            if (agg->Arc[i].Resolved != 0U) {
                err = RecomputeAndEmitArc(agg, i);
                if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                    firstErr = err;
                }
            }
        }
    }

    for (i = 0U; i < UKE_RPMH_MAX_BCM_NODES; ++i) {
        if (agg->Bcm[i].Votes[clientId].Active != 0U) {
            UkeBufZero(&agg->Bcm[i].Votes[clientId], sizeof(agg->Bcm[i].Votes[clientId]));
            if (agg->Bcm[i].Resolved != 0U) {
                err = RecomputeAndEmitBcm(agg, i);
                if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                    firstErr = err;
                }
            }
        }
    }

    agg->ClientUsed[clientId] = 0U;
    return firstErr;
}

UKE_STATUS UkeRpmhReplay(UKE_RPMH_AGG *agg)
{
    uke_u32 i;
    uke_u32 c;
    UKE_STATUS firstErr = UKE_STATUS_OK;
    UKE_STATUS err;

    if (agg == NULL || agg->Ops.EmitBatch == NULL) {
        return UKE_STATUS_INVALID_PARAM;
    }

    for (i = 0U; i < UKE_RPMH_MAX_VRM_RAILS; ++i) {
        uke_bool hasActive = UKE_FALSE;
        if (agg->Vrm[i].Resolved == 0U) {
            continue;
        }
        for (c = 0U; c < UKE_RPMH_MAX_CLIENTS; ++c) {
            if (agg->Vrm[i].Votes[c].Active != 0U && agg->Vrm[i].Votes[c].Enabled != 0U) {
                hasActive = UKE_TRUE;
                break;
            }
        }
        if (hasActive != UKE_FALSE) {
            err = RecomputeAndEmitVrm(agg, i);
            if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                firstErr = err;
            }
        }
    }

    for (i = 0U; i < UKE_RPMH_MAX_ARC_RAILS; ++i) {
        uke_bool hasActive = (agg->Arc[i].HwVlvl != 0U)
                             ? UKE_TRUE : UKE_FALSE;
        if (agg->Arc[i].Resolved == 0U) {
            continue;
        }
        for (c = 0U; c < UKE_RPMH_MAX_CLIENTS && hasActive == UKE_FALSE; ++c) {
            if (agg->Arc[i].ClientVlvl[c] != 0U) {
                hasActive = UKE_TRUE;
            }
        }
        if (hasActive != UKE_FALSE) {
            err = RecomputeAndEmitArc(agg, i);
            if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                firstErr = err;
            }
        }
    }

    for (i = 0U; i < UKE_RPMH_MAX_BCM_NODES; ++i) {
        uke_bool hasActive = (agg->Bcm[i].HwVoteX != 0U || agg->Bcm[i].HwVoteY != 0U)
                             ? UKE_TRUE : UKE_FALSE;
        if (agg->Bcm[i].Resolved == 0U) {
            continue;
        }
        for (c = 0U; c < UKE_RPMH_MAX_CLIENTS && hasActive == UKE_FALSE; ++c) {
            if (agg->Bcm[i].Votes[c].Active != 0U) {
                hasActive = UKE_TRUE;
            }
        }
        if (hasActive != UKE_FALSE) {
            err = RecomputeAndEmitBcm(agg, i);
            if (err != UKE_STATUS_OK && firstErr == UKE_STATUS_OK) {
                firstErr = err;
            }
        }
    }

    return firstErr;
}
