// SPDX-License-Identifier: MIT
#include "uke_wpss_power.h"
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
#include "../../common/tier3_km/uke_km_arb_client.h"
#endif

static void UkePwrZeroMem(void *ptr, UINT32 size)
{
    UINT8 *p = (UINT8 *)ptr;
    UINT32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void UkePwrBarrier(void)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static UINT32 UkePwrReadU32(const volatile UINT8 *base, UINT32 offset)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return (UINT32)READ_REGISTER_ULONG((volatile ULONG *)(base + offset));
#else
    return *(const volatile UINT32 *)(base + offset);
#endif
}

static void UkePwrWriteU32(volatile UINT8 *base, UINT32 offset, UINT32 value)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + offset), (ULONG)value);
#else
    *(volatile UINT32 *)(base + offset) = value;
#endif
}

static UINT32 UkePwrClampTimeoutMs(UINT32 ms)
{
    if (ms == 0U || ms > UKE_PWR_RSC_TIMEOUT_MS) {
        return UKE_PWR_RSC_TIMEOUT_MS;
    }
    return ms;
}

static UINT64 UkePwrNowUs(const UKE_POWER_CTX *ctx, UINT64 fallbackElapsedUs)
{
    if (ctx != 0 && ctx->Ops.GetTimeUs != 0) {
        return ctx->Ops.GetTimeUs(ctx->Ops.UserCtx);
    }
    return fallbackElapsedUs;
}

static void UkePwrDelayStep(const UKE_POWER_CTX *ctx, UINT32 stepUs, UINT64 *fallbackElapsedUs)
{
    if (ctx != 0 && ctx->Ops.DelayUs != 0) {
        ctx->Ops.DelayUs(ctx->Ops.UserCtx, stepUs);
    }
    if (fallbackElapsedUs != 0) {
        *fallbackElapsedUs += (UINT64)stepUs;
    }
}

static UINT32 UkePwrKickIpcc(UKE_POWER_CTX *ctx, UINT16 clientId, UINT16 signalId)
{
    UINT32 doorbell = (((UINT32)clientId) << 16U) | (UINT32)signalId;

    UkePwrBarrier();
    if (ctx->Ops.IpccKick != 0) {
        ctx->Ops.IpccKick(ctx->Ops.UserCtx, clientId, signalId);
        return UKE_PWR_OK;
    }
    if (ctx->IpccBase == 0 || ctx->IpccSize < (UKE_IPCC_REG_SEND_ID + 4U)) {
        return UKE_PWR_ERR_IPCC_NOT_MAPPED;
    }
    UkePwrWriteU32(ctx->IpccBase, UKE_IPCC_REG_SEND_ID, doorbell);
    UkePwrBarrier();
    return UKE_PWR_OK;
}

static void UkePwrSyncDiagMasks(UKE_POWER_CTX *ctx)
{
    ctx->Diag.VrmVotedMask =
        (ctx->Smpb3Voted ? (1U << 0) : 0U) |
        (ctx->Smpb1Voted ? (1U << 1) : 0U) |
        (ctx->Smpb2Voted ? (1U << 2) : 0U);
    ctx->Diag.ProxyVotedMask = ctx->ProxyArcVoted ? 0x7U : 0U;
    ctx->Diag.QmpLoadStateOn = ctx->QmpLoadStateOn;
}

static UINT32 UkePwrFail(UKE_POWER_CTX *ctx, UINT32 step, UINT32 err)
{
    if (ctx != 0) {
        ctx->Diag.LastStep  = step;
        ctx->Diag.LastError = err;
        UkePwrSyncDiagMasks(ctx);
    }
    return err;
}

void UkePowerCtxInit(
    UKE_POWER_CTX *ctx,
    const volatile UINT8 *cmdDbBase,
    UINT32 cmdDbSize,
    volatile UINT8 *rscBase,
    UINT32 rscSize,
    volatile UINT8 *qmpBase,
    UINT32 qmpSize,
    volatile UINT8 *ipccBase,
    UINT32 ipccSize,
    const UKE_POWER_OPS *ops
)
{
    if (ctx == 0) {
        return;
    }
    UkePwrZeroMem(ctx, (UINT32)sizeof(*ctx));
    ctx->CmdDbBase       = cmdDbBase;
    ctx->CmdDbSize       = cmdDbSize;
    ctx->RscBase         = rscBase;
    ctx->RscSize         = rscSize;
    ctx->QmpBase         = qmpBase;
    ctx->QmpSize         = qmpSize;
    ctx->IpccBase        = ipccBase;
    ctx->IpccSize        = ipccSize;
    ctx->PreferredTcsIdx = UKE_RSC_ACTIVE_TCS_FIRST;
    ctx->RscTimeoutMs    = UKE_PWR_RSC_TIMEOUT_MS;
    ctx->QmpTimeoutMs    = UKE_PWR_QMP_TIMEOUT_MS;
    if (ops != 0) {
        ctx->Ops = *ops;
    }
}

UINT32 UkePowerLookupArcHlvl(
    const UKE_CMDDB_ENTRY *entry,
    UINT16 targetVlvl,
    UINT32 *outHlvl
)
{
    UINT32 maxEntries;
    UINT32 i;
    UINT32 firstGe = 0xFFFFFFFFU;

    if (entry == 0 || outHlvl == 0 || entry->Found == 0U || entry->SlvId != UKE_CMDDB_SLV_ARC) {
        return UKE_PWR_ERR_CMDDB_BAD_SLV;
    }

    maxEntries = entry->AuxLen;
    if (maxEntries > UKE_CMDDB_AUX_MAX_BYTES) {
        maxEntries = UKE_CMDDB_AUX_MAX_BYTES;
    }
    maxEntries /= 2U;
    if (maxEntries == 0U) {
        return UKE_PWR_ERR_ARC_VLVL_NOT_FOUND;
    }

    for (i = 0U; i < maxEntries; ++i) {
        UINT16 vlvl = (UINT16)((UINT16)entry->AuxData[i * 2U] |
                               ((UINT16)entry->AuxData[(i * 2U) + 1U] << 8U));
        if (i > 0U && vlvl == 0U) {
            break; /* trailing unused LUT slots are zero */
        }
        if (vlvl == targetVlvl) {
            *outHlvl = i;
            return UKE_PWR_OK;
        }
        if (vlvl > targetVlvl && firstGe == 0xFFFFFFFFU) {
            firstGe = i;
        }
    }

    if (firstGe != 0xFFFFFFFFU) {
        *outHlvl = firstGe;
        return UKE_PWR_OK;
    }
    return UKE_PWR_ERR_ARC_VLVL_NOT_FOUND;
}

UINT32 UkePowerInitFromCmdDb(UKE_POWER_CTX *ctx)
{
    UKE_CMDDB_ENTRY ent;
    UINT32 err;

    if (ctx == 0 || ctx->CmdDbBase == 0 || ctx->CmdDbSize < UKE_CMDDB_HDR_SIZE) {
        return UkePwrFail(ctx, 1U, UKE_PWR_ERR_CMDDB_INVALID);
    }

    /* 1. cx.lvl (ARC, target vlvl 0x0180 TURBO -> hlvl 7 on Pad 7) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "cx.lvl", &ent);
    if (err != UKE_CMDDB_ERR_NONE) {
        return UkePwrFail(ctx, 1U, UKE_PWR_ERR_CMDDB_INVALID);
    }
    if (ent.Found == 0U) {
        return UkePwrFail(ctx, 1U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    err = UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_TURBO, &ctx->CxTurboHlvl);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 1U, err);
    }
    ctx->CxAddr = ent.Addr;

    /* 2. mx.lvl (ARC, target vlvl 0x0180 TURBO -> hlvl 8 on Pad 7) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "mx.lvl", &ent);
    if (err != UKE_CMDDB_ERR_NONE || ent.Found == 0U) {
        return UkePwrFail(ctx, 2U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    err = UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_TURBO, &ctx->MxTurboHlvl);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 2U, err);
    }
    ctx->MxAddr = ent.Addr;

    /* 3. xo.lvl (ARC, target vlvl 0x0080 ON -> hlvl 3 on Pad 7) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "xo.lvl", &ent);
    if (err != UKE_CMDDB_ERR_NONE || ent.Found == 0U) {
        return UkePwrFail(ctx, 3U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    err = UkePowerLookupArcHlvl(&ent, UKE_ARC_VLVL_XO_ON, &ctx->XoOnHlvl);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 3U, err);
    }
    ctx->XoAddr = ent.Addr;

    /* 4. smpb1 (VRM: vdd-1.8-xo) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "smpb1", &ent);
    if (err != UKE_CMDDB_ERR_NONE || ent.Found == 0U) {
        return UkePwrFail(ctx, 4U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    if (ent.SlvId != UKE_CMDDB_SLV_VRM) {
        return UkePwrFail(ctx, 4U, UKE_PWR_ERR_CMDDB_BAD_SLV);
    }
    ctx->Smpb1Addr = ent.Addr;

    /* 5. smpb2 (VRM: vdd-1.3-rfa) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "smpb2", &ent);
    if (err != UKE_CMDDB_ERR_NONE || ent.Found == 0U) {
        return UkePwrFail(ctx, 5U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    if (ent.SlvId != UKE_CMDDB_SLV_VRM) {
        return UkePwrFail(ctx, 5U, UKE_PWR_ERR_CMDDB_BAD_SLV);
    }
    ctx->Smpb2Addr = ent.Addr;

    /* 6. smpb3 (VRM: vdd-cx-mx, need_unvote=1) */
    err = UkeCmdDbLookup(ctx->CmdDbBase, ctx->CmdDbSize, "smpb3", &ent);
    if (err != UKE_CMDDB_ERR_NONE || ent.Found == 0U) {
        return UkePwrFail(ctx, 6U, UKE_PWR_ERR_CMDDB_MISSING_KEY);
    }
    if (ent.SlvId != UKE_CMDDB_SLV_VRM) {
        return UkePwrFail(ctx, 6U, UKE_PWR_ERR_CMDDB_BAD_SLV);
    }
    ctx->Smpb3Addr = ent.Addr;

    ctx->CmdDbResolved = 1U;
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
}

UINT32 UkePowerBuildVrmBatch(
    UINT32 vrmBaseAddr,
    UINT32 mv,
    UINT32 hasMode,
    UINT32 mode,
    UINT32 enable,
    UKE_RSC_CMD outCmds[3],
    UINT32 *outCount
)
{
    UINT32 n = 0U;

    if (outCmds == 0 || outCount == 0 || vrmBaseAddr == 0U) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }

    if (enable != 0U) {
        /* Spec 01 Sec 1.3B: turning ON -> mv, optional mode, then en=1 LAST! */
        outCmds[n].Addr = vrmBaseAddr + UKE_VRM_REG_VOLTAGE_MV;
        outCmds[n].Data = mv;
        n++;
        if (hasMode != 0U) {
            outCmds[n].Addr = vrmBaseAddr + UKE_VRM_REG_MODE;
            outCmds[n].Data = mode;
            n++;
        }
        outCmds[n].Addr = vrmBaseAddr + UKE_VRM_REG_ENABLE;
        outCmds[n].Data = 1U;
        n++;
    } else {
        /* Spec 01 Sec 1.3B: turning OFF -> en=0 FIRST, then mv=0! */
        outCmds[n].Addr = vrmBaseAddr + UKE_VRM_REG_ENABLE;
        outCmds[n].Data = 0U;
        n++;
        outCmds[n].Addr = vrmBaseAddr + UKE_VRM_REG_VOLTAGE_MV;
        outCmds[n].Data = 0U;
        n++;
    }

    *outCount = n;
    return UKE_PWR_OK;
}

static UINT32 UkePwrRscPollMaskedEqual(
    UKE_POWER_CTX *ctx,
    UINT32 regOffset,
    UINT32 mask,
    UINT32 expected,
    UINT64 deadlineUs,
    UINT64 *fallbackElapsedUs
)
{
    for (;;) {
        UINT32 val = UkePwrReadU32(ctx->RscBase, regOffset);
        if ((val & mask) == expected) {
            return UKE_PWR_OK;
        }
        if (UkePwrNowUs(ctx, *fallbackElapsedUs) >= deadlineUs) {
            return UKE_PWR_ERR_RSC_TIMEOUT;
        }
        UkePwrDelayStep(ctx, UKE_PWR_POLL_STEP_US, fallbackElapsedUs);
    }
}

static UINT32 UkePowerRscSendAmcBatchLocked(
    UKE_POWER_CTX *ctx,
    const UKE_RSC_CMD *cmds,
    UINT32 cmdCount
)
{
    UINT32 rscId;
    UINT32 majorVer;
    UINT32 tcsIdx;
    UINT32 altIdx;
    UINT32 tcsBase;
    UINT32 waitOff;
    UINT32 ctrlOff;
    UINT32 statOff;
    UINT32 enOff;
    UINT32 tcsBit;
    UINT32 cmdMask;
    UINT32 ctrl;
    UINT32 c;
    UINT32 timeoutMs;
    UINT64 fallbackUs = 0ULL;
    UINT64 startUs;
    UINT64 deadlineUs;
    UINT32 err;

    if (ctx == 0 || cmds == 0 || cmdCount == 0U || cmdCount > UKE_RSC_MAX_CMDS_PER_TCS) {
        return UkePwrFail(ctx, 10U, UKE_PWR_ERR_INVALID_PARAM);
    }
    if (ctx->RscBase == 0 || ctx->RscSize < (UKE_RSC_TCS_BASE_OFFSET + (5U * UKE_RSC_TCS_STRIDE))) {
        return UkePwrFail(ctx, 10U, UKE_PWR_ERR_RSC_NOT_MAPPED);
    }

    rscId = UkePwrReadU32(ctx->RscBase, UKE_RSC_REG_DRV_ID);
    ctx->Diag.RscId = rscId;
    majorVer = (rscId >> 16U) & 0xFFU;
    if (majorVer < 3U) {
        return UkePwrFail(ctx, 11U, UKE_PWR_ERR_RSC_BAD_VERSION);
    }

    timeoutMs = UkePwrClampTimeoutMs(ctx->RscTimeoutMs);
    startUs = UkePwrNowUs(ctx, fallbackUs);
    deadlineUs = startUs + ((UINT64)timeoutMs * 1000ULL);

    /* Restrict strictly to ACTIVE TCS 3 or 4 on drv-2 (Spec 01 Sec 1.2) */
    tcsIdx = (ctx->PreferredTcsIdx == UKE_RSC_ACTIVE_TCS_SECOND)
        ? UKE_RSC_ACTIVE_TCS_SECOND
        : UKE_RSC_ACTIVE_TCS_FIRST;
    altIdx = (tcsIdx == UKE_RSC_ACTIVE_TCS_FIRST)
        ? UKE_RSC_ACTIVE_TCS_SECOND
        : UKE_RSC_ACTIVE_TCS_FIRST;

    /* Pick an idle active TCS (3 or 4), polling with bounded timeout <= 1000 ms */
    for (;;) {
        UINT32 stPref = UkePwrReadU32(
            ctx->RscBase,
            UKE_RSC_TCS_BASE_OFFSET + (tcsIdx * UKE_RSC_TCS_STRIDE) + UKE_RSC_V3_TCS_STATUS
        );
        if ((stPref & UKE_RSC_STATUS_IDLE_BIT) != 0U) {
            break;
        }
        {
            UINT32 stAlt = UkePwrReadU32(
                ctx->RscBase,
                UKE_RSC_TCS_BASE_OFFSET + (altIdx * UKE_RSC_TCS_STRIDE) + UKE_RSC_V3_TCS_STATUS
            );
            if ((stAlt & UKE_RSC_STATUS_IDLE_BIT) != 0U) {
                tcsIdx = altIdx;
                break;
            }
        }
        if (UkePwrNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UkePwrFail(ctx, 12U, UKE_PWR_ERR_RSC_BUSY);
        }
        UkePwrDelayStep(ctx, UKE_PWR_POLL_STEP_US, &fallbackUs);
    }

    tcsBase = UKE_RSC_TCS_BASE_OFFSET + (tcsIdx * UKE_RSC_TCS_STRIDE);
    waitOff = tcsBase + UKE_RSC_V3_TCS_WAIT_FOR_CMPL;
    ctrlOff = tcsBase + UKE_RSC_V3_TCS_CONTROL;
    statOff = tcsBase + UKE_RSC_V3_TCS_STATUS;
    enOff   = tcsBase + UKE_RSC_V3_TCS_CMD_ENABLE;
    tcsBit  = (1U << tcsIdx);

    ctx->Diag.RscTcsUsed  = tcsIdx;
    ctx->Diag.RscCmdCount = cmdCount;

    /* Step 1: Clear CMD_ENABLE and CMD_WAIT_FOR_CMPL and confirm readback == 0 */
    UkePwrWriteU32(ctx->RscBase, enOff, 0U);
    err = UkePwrRscPollMaskedEqual(ctx, enOff, 0xFFFFFFFFU, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 13U, err);
    }

    UkePwrWriteU32(ctx->RscBase, waitOff, 0U);
    err = UkePwrRscPollMaskedEqual(ctx, waitOff, 0xFFFFFFFFU, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 14U, err);
    }

    /* Clear any stale IRQ status bit for this TCS prior to arming */
    UkePwrWriteU32(ctx->RscBase, UKE_RSC_REG_IRQ_CLEAR, tcsBit);
    UkePwrBarrier();

    /* Step 2: Populate command slots (MSGID = 0x00010108 synchronous write+resp) */
    for (c = 0U; c < cmdCount; ++c) {
        UINT32 slotOff = tcsBase + (c * UKE_RSC_CMD_STRIDE);
        UkePwrWriteU32(ctx->RscBase, slotOff + UKE_RSC_V3_CMD_MSGID_OFF, UKE_RSC_CMD_MSGID_WRITE_RESP);
        UkePwrWriteU32(ctx->RscBase, slotOff + UKE_RSC_V3_CMD_ADDR_OFF, cmds[c].Addr);
        UkePwrWriteU32(ctx->RscBase, slotOff + UKE_RSC_V3_CMD_DATA_OFF, cmds[c].Data);
    }

    /* Step 3: Arm WAIT_FOR_CMPL and CMD_ENABLE masks */
    cmdMask = (cmdCount >= 32U) ? 0xFFFFFFFFU : ((1U << cmdCount) - 1U);
    UkePwrWriteU32(ctx->RscBase, waitOff, cmdMask);
    UkePwrWriteU32(ctx->RscBase, enOff, cmdMask);
    UkePwrBarrier();

    /* Step 4: Exact __tcs_set_trigger sequence (Spec 01 Sec 1.2) */
    ctrl = UkePwrReadU32(ctx->RscBase, ctrlOff);
    ctrl &= ~UKE_RSC_AMC_MODE_TRIGGER;
    UkePwrWriteU32(ctx->RscBase, ctrlOff, ctrl);
    err = UkePwrRscPollMaskedEqual(ctx, ctrlOff, UKE_RSC_AMC_MODE_TRIGGER, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 15U, err);
    }

    ctrl &= ~(UKE_RSC_AMC_MODE_ENABLE | UKE_RSC_AMC_MODE_TRIGGER);
    UkePwrWriteU32(ctx->RscBase, ctrlOff, ctrl);
    err = UkePwrRscPollMaskedEqual(
        ctx,
        ctrlOff,
        UKE_RSC_AMC_MODE_ENABLE | UKE_RSC_AMC_MODE_TRIGGER,
        0U,
        deadlineUs,
        &fallbackUs
    );
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 16U, err);
    }

    UkePwrWriteU32(ctx->RscBase, ctrlOff, UKE_RSC_AMC_MODE_ENABLE);
    err = UkePwrRscPollMaskedEqual(
        ctx,
        ctrlOff,
        UKE_RSC_AMC_MODE_ENABLE | UKE_RSC_AMC_MODE_TRIGGER,
        UKE_RSC_AMC_MODE_ENABLE,
        deadlineUs,
        &fallbackUs
    );
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 17U, err);
    }

    /* Fire AMC trigger */
    UkePwrWriteU32(ctx->RscBase, ctrlOff, UKE_RSC_AMC_MODE_ENABLE | UKE_RSC_AMC_MODE_TRIGGER);
    UkePwrBarrier();

    /*
     * Step 5: Bounded completion wait (<= 1000 ms).
     * Check IRQ_STATUS bit immediately; if not yet set, allow one 50 us settle
     * before accepting STATUS.IDLE == 1 so we never race hardware clearing IDLE.
     */
    {
        UINT32 settled = 0U;
        for (;;) {
            UINT32 irqStat = UkePwrReadU32(ctx->RscBase, UKE_RSC_REG_IRQ_STATUS);
            UINT32 tcsStat = UkePwrReadU32(ctx->RscBase, statOff);

            ctx->Diag.RscIrqStatusRead = irqStat;
            ctx->Diag.RscTcsStatusRead = tcsStat;

            if ((irqStat & tcsBit) != 0U) {
                break;
            }
            if (settled != 0U && (tcsStat & UKE_RSC_STATUS_IDLE_BIT) != 0U) {
                break;
            }
            if (UkePwrNowUs(ctx, fallbackUs) >= deadlineUs) {
                /* Cleanup TCS state on timeout */
                UkePwrWriteU32(ctx->RscBase, enOff, 0U);
                UkePwrWriteU32(ctx->RscBase, waitOff, 0U);
                UkePwrWriteU32(ctx->RscBase, UKE_RSC_REG_IRQ_CLEAR, tcsBit);
                return UkePwrFail(ctx, 18U, UKE_PWR_ERR_RSC_TIMEOUT);
            }
            UkePwrDelayStep(ctx, UKE_PWR_POLL_STEP_US, &fallbackUs);
            settled = 1U;
        }
    }

    /* Capture per-command status readbacks for up to 4 commands */
    for (c = 0U; c < 4U; ++c) {
        ctx->Diag.RscCmdStatus[c] = (c < cmdCount)
            ? UkePwrReadU32(ctx->RscBase, tcsBase + (c * UKE_RSC_CMD_STRIDE) + UKE_RSC_V3_CMD_STATUS_OFF)
            : 0U;
    }

    /* Step 6: Clear CMD_ENABLE, CMD_WAIT_FOR_CMPL, and IRQ_CLEAR (tcs_tx_done parity) */
    UkePwrWriteU32(ctx->RscBase, enOff, 0U);
    UkePwrWriteU32(ctx->RscBase, waitOff, 0U);
    UkePwrWriteU32(ctx->RscBase, UKE_RSC_REG_IRQ_CLEAR, tcsBit);
    UkePwrBarrier();

    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
}

UINT32 UkePowerRscSendAmcBatch(
    UKE_POWER_CTX *ctx,
    const UKE_RSC_CMD *cmds,
    UINT32 cmdCount
)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    (void)ctx;
    (void)cmds;
    (void)cmdCount;
    return UKE_PWR_ERR_RSC_NOT_MAPPED;
#else
    return UkePowerRscSendAmcBatchLocked(ctx, cmds, cmdCount);
#endif
}

UINT32 UkePowerRscVoteVrm(
    UKE_POWER_CTX *ctx,
    UINT32 vrmBaseAddr,
    UINT32 mv,
    UINT32 hasMode,
    UINT32 mode,
    UINT32 enable
)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    PUKE_ARB_CLIENT_SESSION arb;
    NTSTATUS st;
    if (ctx == 0 || ctx->ArbSession == 0 || vrmBaseAddr == 0U) {
        return UkePwrFail(ctx, 20U, UKE_PWR_ERR_RSC_NOT_MAPPED);
    }
    arb = (PUKE_ARB_CLIENT_SESSION)ctx->ArbSession;
    st = UkeArbVoteVrmByAddr(arb, vrmBaseAddr, mv, (UINT8)(hasMode ? 1U : 0U), (UINT8)mode, (UINT8)(enable ? 1U : 0U));
    if (!NT_SUCCESS(st)) {
        return UkePwrFail(ctx, 20U, UKE_PWR_ERR_RSC_TIMEOUT);
    }
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
#else
    UKE_RSC_CMD cmds[3];
    UINT32 count = 0U;
    UINT32 err;

    err = UkePowerBuildVrmBatch(vrmBaseAddr, mv, hasMode, mode, enable, cmds, &count);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 20U, err);
    }
    return UkePowerRscSendAmcBatch(ctx, cmds, count);
#endif
}

UINT32 UkePowerRscVoteArc(
    UKE_POWER_CTX *ctx,
    UINT32 arcBaseAddr,
    UINT32 hlvl
)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    PUKE_ARB_CLIENT_SESSION arb;
    NTSTATUS st;
    if (ctx == 0 || ctx->ArbSession == 0 || arcBaseAddr == 0U) {
        return UkePwrFail(ctx, 21U, UKE_PWR_ERR_RSC_NOT_MAPPED);
    }
    arb = (PUKE_ARB_CLIENT_SESSION)ctx->ArbSession;
    st = UkeArbVoteArcHlvlByAddr(arb, arcBaseAddr, hlvl);
    if (!NT_SUCCESS(st)) {
        return UkePwrFail(ctx, 21U, UKE_PWR_ERR_RSC_TIMEOUT);
    }
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
#else
    UKE_RSC_CMD cmd;

    if (arcBaseAddr == 0U) {
        return UkePwrFail(ctx, 21U, UKE_PWR_ERR_INVALID_PARAM);
    }
    cmd.Addr = arcBaseAddr;
    cmd.Data = hlvl;
    return UkePowerRscSendAmcBatch(ctx, &cmd, 1U);
#endif
}

UINT32 UkePowerVrmWcnOn(UKE_POWER_CTX *ctx)
{
    UINT32 err;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }
    if (ctx->CmdDbResolved == 0U) {
        err = UkePowerInitFromCmdDb(ctx);
        if (err != UKE_PWR_OK) {
            return err;
        }
    }

    /* Exact icnss_hw_power_on order (Spec 01 Sec 4.4 Step 2): smpb3 -> smpb1 -> smpb2 */
    err = UkePowerRscVoteVrm(ctx, ctx->Smpb3Addr, UKE_VRM_SMPB3_MV, 0U, 0U, 1U);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 30U, err);
    }
    ctx->Smpb3Voted = 1U;

    err = UkePowerRscVoteVrm(ctx, ctx->Smpb1Addr, UKE_VRM_SMPB1_MV, 0U, 0U, 1U);
    if (err != UKE_PWR_OK) {
        /* H2: never EN=0 shared smpb3 (Wi-Fi/BT) on partial error until Phase 2 Arbiter refcounting */
        ctx->Smpb3Voted = 0U;
        return UkePwrFail(ctx, 31U, err);
    }
    ctx->Smpb1Voted = 1U;

    err = UkePowerRscVoteVrm(
        ctx,
        ctx->Smpb2Addr,
        UKE_VRM_SMPB2_MV,
        1U,
        UKE_VRM_SMPB2_MODE_HPM,
        1U
    );
    if (err != UKE_PWR_OK) {
        /* H2: never EN=0 shared smpb1/smpb3 on partial error until Phase 2 Arbiter refcounting */
        ctx->Smpb1Voted = 0U;
        ctx->Smpb3Voted = 0U;
        return UkePwrFail(ctx, 32U, err);
    }
    ctx->Smpb2Voted = 1U;

    UkePwrSyncDiagMasks(ctx);
    return UKE_PWR_OK;
}

UINT32 UkePowerUnvoteSmpb3(UKE_POWER_CTX *ctx)
{
    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }
    /* H2: smpb3 is shared with Bluetooth (WCN6750); keep rail enabled until Phase 2 uke-soc-arb.sys */
    ctx->Smpb3Voted = 0U;
    UkePwrSyncDiagMasks(ctx);
    return UKE_PWR_OK;
}

UINT32 UkePowerVrmWcnOff(UKE_POWER_CTX *ctx)
{
    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }

    /*
     * H2 SAFETY FIX: smpb2 (1.256 V) powers UFS + Wi-Fi + BT + Camera; smpb1 (1.856 V)
     * and smpb3 (0.984 V) are shared with Bluetooth. Never write EN=0 on shared PMIC
     * VRM rails from an individual driver; full refcounted release moves to Phase 2
     * uke-soc-arb.sys.
     */
    ctx->Smpb2Voted = 0U;
    ctx->Smpb1Voted = 0U;
    ctx->Smpb3Voted = 0U;

    UkePwrSyncDiagMasks(ctx);
    return UKE_PWR_OK;
}

UINT32 UkePowerProxyArcOn(UKE_POWER_CTX *ctx)
{
    UINT32 err;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }
    if (ctx->CmdDbResolved == 0U) {
        err = UkePowerInitFromCmdDb(ctx);
        if (err != UKE_PWR_OK) {
            return err;
        }
    }

    /* Exact adsp_start proxy order (Spec 01 Sec 4.4 Step 4): xo.lvl -> cx.lvl -> mx.lvl */
    err = UkePowerRscVoteArc(ctx, ctx->XoAddr, ctx->XoOnHlvl);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 40U, err);
    }

    err = UkePowerRscVoteArc(ctx, ctx->CxAddr, ctx->CxTurboHlvl);
    if (err != UKE_PWR_OK) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        (void)UkePowerRscVoteArc(ctx, ctx->XoAddr, 0U);
#endif
        return UkePwrFail(ctx, 41U, err);
    }

    err = UkePowerRscVoteArc(ctx, ctx->MxAddr, ctx->MxTurboHlvl);
    if (err != UKE_PWR_OK) {
#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
        (void)UkePowerRscVoteArc(ctx, ctx->CxAddr, 0U);
        (void)UkePowerRscVoteArc(ctx, ctx->XoAddr, 0U);
#endif
        return UkePwrFail(ctx, 42U, err);
    }

    ctx->ProxyArcVoted = 1U;
    UkePwrSyncDiagMasks(ctx);
    return UKE_PWR_OK;
}

UINT32 UkePowerProxyArcOff(UKE_POWER_CTX *ctx)
{
    UINT32 firstErr = UKE_PWR_OK;
    UINT32 err;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }
    if (ctx->ProxyArcVoted == 0U) {
        return UKE_PWR_OK;
    }

#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /*
     * Windows on Pad 7 has no OS-level rpmhpd/icc aggregator on apps_rsc drv-2.
     * Voting cx.lvl=0 / mx.lvl=0 / xo.lvl=0 collapses the shared APPS rails and
     * breaks QUPv3 I2C3 (pogo keyboard) and USB RNDIS. Keep them voted ON!
     */
    UNREFERENCED_PARAMETER(err);
    ctx->ProxyArcVoted = 0U;
    UkePwrSyncDiagMasks(ctx);
    return firstErr;
#else
    /* Drop cx.lvl -> mx.lvl -> xo.lvl on handover or shutdown (host unit tests) */
    if (ctx->CxAddr != 0U) {
        err = UkePowerRscVoteArc(ctx, ctx->CxAddr, 0U);
        if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
            firstErr = err;
        }
    }
    if (ctx->MxAddr != 0U) {
        err = UkePowerRscVoteArc(ctx, ctx->MxAddr, 0U);
        if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
            firstErr = err;
        }
    }
    if (ctx->XoAddr != 0U) {
        err = UkePowerRscVoteArc(ctx, ctx->XoAddr, 0U);
        if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
            firstErr = err;
        }
    }

    if (firstErr == UKE_PWR_OK) {
        ctx->ProxyArcVoted = 0U;
    }
    UkePwrSyncDiagMasks(ctx);
    return firstErr;
#endif
}

static UINT32 UkePwrQmpPollEq(
    UKE_POWER_CTX *ctx,
    UINT32 regOff,
    UINT32 expected,
    UINT32 timeoutMs,
    UINT32 timeoutErr
)
{
    UINT64 fallbackUs = 0ULL;
    UINT64 deadlineUs = UkePwrNowUs(ctx, fallbackUs) + ((UINT64)UkePwrClampTimeoutMs(timeoutMs) * 1000ULL);

    for (;;) {
        if (UkePwrReadU32(ctx->QmpBase, regOff) == expected) {
            return UKE_PWR_OK;
        }
        if (UkePwrNowUs(ctx, fallbackUs) >= deadlineUs) {
            return timeoutErr;
        }
        UkePwrDelayStep(ctx, UKE_PWR_POLL_STEP_US, &fallbackUs);
    }
}

UINT32 UkePowerQmpOpen(UKE_POWER_CTX *ctx)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    if (ctx == 0 || ctx->ArbSession == 0 || !((PUKE_ARB_CLIENT_SESSION)ctx->ArbSession)->Connected) {
        return UkePwrFail(ctx, 50U, UKE_PWR_ERR_QMP_NOT_MAPPED);
    }
    ctx->QmpOpened = 1U;
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
#else
    UINT32 magic;
    UINT32 version;
    UINT32 mboxSize;
    UINT32 mboxOff;
    UINT32 ucoreLink;
    UINT32 err;

    if (ctx == 0 || ctx->QmpBase == 0 || ctx->QmpSize < UKE_QMP_MIN_RO_SPAN) {
        return UkePwrFail(ctx, 50U, UKE_PWR_ERR_QMP_NOT_MAPPED);
    }

    magic    = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MAGIC);
    version  = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_VERSION);
    mboxSize = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_MBOX_SIZE);
    mboxOff  = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_MBOX_OFFSET);

    ctx->Diag.QmpMboxOffset = mboxOff;
    ctx->Diag.QmpMboxSize   = mboxSize;

    if (magic != UKE_QMP_DESC_MAGIC ||
        version != UKE_QMP_DESC_VERSION ||
        mboxSize < UKE_QMP_MIN_MBOX_SIZE ||
        (mboxOff & 3U) != 0U ||
        ((UINT64)mboxOff + (UINT64)mboxSize) > (UINT64)ctx->QmpSize) {
        return UkePwrFail(ctx, 51U, UKE_PWR_ERR_QMP_BAD_DESC);
    }

    ctx->QmpMboxOffset = mboxOff;
    ctx->QmpMboxSize   = mboxSize;

    /*
     * Exact qcom_aoss.ko::qmp_open handshake (0xa28..0xd04):
     *   1) Copy UCORE_LINK_STATE -> MCORE_LINK_STATE, write MCORE_LINK_ACK=0xFFFF,
     *      kick IPCC (0,0), wait UCORE_LINK_ACK == 0xFFFF.
     *   2) Write MCORE_CH_ACK=0xFFFF, kick IPCC (0,0), wait UCORE_CH == 0xFFFF.
     *   3) Write MCORE_CH=0xFFFF, kick IPCC (0,0), wait UCORE_CH_ACK == 0xFFFF.
     * Matches live Pad 7 silicon where ucore_link/mcore_link/ucore_ch/mcore_ch are
     * 0x0000FFFF while mcore_ch_ack & ucore_ch_ack start at 0xFFFF0000!
     */
    ucoreLink = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_LINK_STATE);
    if (UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_STATE) != ucoreLink ||
        UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_ACK) != UKE_QMP_STATE_CONNECTED ||
        UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_LINK_ACK) != UKE_QMP_STATE_CONNECTED) {
        UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_STATE, ucoreLink);
        UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_ACK, UKE_QMP_STATE_CONNECTED);
        err = UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
        if (err != UKE_PWR_OK) {
            return UkePwrFail(ctx, 52U, err);
        }
        err = UkePwrQmpPollEq(
            ctx,
            UKE_QMP_REG_UCORE_LINK_ACK,
            UKE_QMP_STATE_CONNECTED,
            ctx->QmpTimeoutMs,
            UKE_PWR_ERR_QMP_LINK_TIMEOUT
        );
        if (err != UKE_PWR_OK) {
            UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_ACK, UKE_QMP_STATE_DISCONNECTED);
            (void)UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
            return UkePwrFail(ctx, 53U, err);
        }
    }

    if (UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_ACK) != UKE_QMP_STATE_CONNECTED ||
        UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_CH_STATE) != UKE_QMP_STATE_CONNECTED ||
        UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_STATE) != UKE_QMP_STATE_CONNECTED ||
        UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_CH_ACK) != UKE_QMP_STATE_CONNECTED) {
        UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_ACK, UKE_QMP_STATE_CONNECTED);
        err = UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
        if (err != UKE_PWR_OK) {
            return UkePwrFail(ctx, 54U, err);
        }
        err = UkePwrQmpPollEq(
            ctx,
            UKE_QMP_REG_UCORE_CH_STATE,
            UKE_QMP_STATE_CONNECTED,
            ctx->QmpTimeoutMs,
            UKE_PWR_ERR_QMP_CH_TIMEOUT
        );
        if (err != UKE_PWR_OK) {
            UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_ACK, UKE_QMP_STATE_DISCONNECTED);
            UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_ACK, UKE_QMP_STATE_DISCONNECTED);
            (void)UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
            return UkePwrFail(ctx, 55U, err);
        }

        UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_STATE, UKE_QMP_STATE_CONNECTED);
        err = UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
        if (err != UKE_PWR_OK) {
            return UkePwrFail(ctx, 56U, err);
        }
        err = UkePwrQmpPollEq(
            ctx,
            UKE_QMP_REG_UCORE_CH_ACK,
            UKE_QMP_STATE_CONNECTED,
            ctx->QmpTimeoutMs,
            UKE_PWR_ERR_QMP_CH_TIMEOUT
        );
        if (err != UKE_PWR_OK) {
            UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_CH_ACK, UKE_QMP_STATE_DISCONNECTED);
            UkePwrWriteU32(ctx->QmpBase, UKE_QMP_REG_MCORE_LINK_ACK, UKE_QMP_STATE_DISCONNECTED);
            (void)UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
            return UkePwrFail(ctx, 57U, err);
        }
    }

    ctx->Diag.QmpUcoreLink    = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_LINK_STATE);
    ctx->Diag.QmpUcoreLinkAck = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_LINK_ACK);
    ctx->Diag.QmpUcoreCh      = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_CH_STATE);
    ctx->Diag.QmpUcoreChAck   = UkePwrReadU32(ctx->QmpBase, UKE_QMP_REG_UCORE_CH_ACK);
    ctx->QmpOpened = 1U;
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
#endif
}

#if !defined(_KERNEL_MODE) && !defined(UKE_KERNEL_BUILD)
static UINT32 UkePowerQmpSendJsonLocked(UKE_POWER_CTX *ctx, const char *jsonStr)
{
    UINT8 wire[UKE_QMP_MSG_LEN_BYTES];
    UINT32 len = 0U;
    UINT32 w;
    UINT32 err;

    if (ctx == 0 || jsonStr == 0) {
        return UkePwrFail(ctx, 60U, UKE_PWR_ERR_INVALID_PARAM);
    }
    if (ctx->QmpOpened == 0U) {
        err = UkePowerQmpOpen(ctx);
        if (err != UKE_PWR_OK) {
            return err;
        }
    }

    UkePwrZeroMem(wire, (UINT32)sizeof(wire));
    while (jsonStr[len] != '\0') {
        if (len >= (UKE_QMP_MSG_LEN_BYTES - 1U)) {
            return UkePwrFail(ctx, 61U, UKE_PWR_ERR_QMP_BAD_JSON);
        }
        wire[len] = (UINT8)jsonStr[len];
        len++;
    }
    if (len == 0U) {
        return UkePwrFail(ctx, 61U, UKE_PWR_ERR_QMP_BAD_JSON);
    }

    /* Confirm mailbox slot is idle (length word == 0) */
    if (UkePwrReadU32(ctx->QmpBase, ctx->QmpMboxOffset) != 0U) {
        return UkePwrFail(ctx, 62U, UKE_PWR_ERR_QMP_BUSY);
    }

    /* Write 64-byte zero-padded JSON payload as 16 x 32-bit LE words at mbox_off + 4 */
    for (w = 0U; w < (UKE_QMP_MSG_LEN_BYTES / 4U); ++w) {
        UINT32 word = ((UINT32)wire[(w * 4U) + 0U]) |
                      (((UINT32)wire[(w * 4U) + 1U]) << 8U) |
                      (((UINT32)wire[(w * 4U) + 2U]) << 16U) |
                      (((UINT32)wire[(w * 4U) + 3U]) << 24U);
        UkePwrWriteU32(ctx->QmpBase, ctx->QmpMboxOffset + 4U + (w * 4U), word);
    }

    UkePwrBarrier();
    /* Publish length = 0x40 (64) at mbox_off + 0, then read back as flush barrier */
    UkePwrWriteU32(ctx->QmpBase, ctx->QmpMboxOffset, UKE_QMP_MSG_LEN_BYTES);
    (void)UkePwrReadU32(ctx->QmpBase, ctx->QmpMboxOffset);

    /* Ring AOSS QMP IPCC doorbell (client=0, sig=0 -> 0x00000000) */
    err = UkePwrKickIpcc(ctx, UKE_QMP_IPCC_CLIENT_AOP, UKE_QMP_IPCC_SIG_AOP);
    if (err != UKE_PWR_OK) {
        UkePwrWriteU32(ctx->QmpBase, ctx->QmpMboxOffset, 0U);
        return UkePwrFail(ctx, 63U, err);
    }

    /* Wait up to 1000 ms for AOP to consume message and clear length word to 0 */
    err = UkePwrQmpPollEq(
        ctx,
        ctx->QmpMboxOffset,
        0U,
        ctx->QmpTimeoutMs,
        UKE_PWR_ERR_QMP_TX_TIMEOUT
    );
    if (err != UKE_PWR_OK) {
        /* Spec 01 Sec 1.4: clear length word to 0 on timeout */
        UkePwrWriteU32(ctx->QmpBase, ctx->QmpMboxOffset, 0U);
        return UkePwrFail(ctx, 64U, err);
    }

    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
}
#endif

UINT32 UkePowerQmpSendJson(UKE_POWER_CTX *ctx, const char *jsonStr)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    PUKE_ARB_CLIENT_SESSION arb;
    UINT32 len = 0U;
    NTSTATUS st;
    if (ctx == 0 || ctx->ArbSession == 0 || jsonStr == 0) {
        return UkePwrFail(ctx, 60U, UKE_PWR_ERR_QMP_NOT_MAPPED);
    }
    arb = (PUKE_ARB_CLIENT_SESSION)ctx->ArbSession;
    while (jsonStr[len] != '\0' && len < UKE_QMP_MSG_LEN_BYTES) {
        ++len;
    }
    if (len == 0U || len >= UKE_QMP_MSG_LEN_BYTES) {
        return UkePwrFail(ctx, 61U, UKE_PWR_ERR_QMP_BAD_JSON);
    }
    st = UkeArbQmpSend(arb, jsonStr, len, (ctx->QmpTimeoutMs != 0U) ? ctx->QmpTimeoutMs : UKE_PWR_QMP_TIMEOUT_MS);
    if (!NT_SUCCESS(st)) {
        return UkePwrFail(ctx, 64U, UKE_PWR_ERR_QMP_TX_TIMEOUT);
    }
    ctx->Diag.LastError = UKE_PWR_OK;
    return UKE_PWR_OK;
#else
    return UkePowerQmpSendJsonLocked(ctx, jsonStr);
#endif
}

UINT32 UkePowerQmpLoadState(UKE_POWER_CTX *ctx, UINT32 enableOn)
{
    static const char kLoadStateOn[]  = "{class: image, res: load_state, name: wpss, val: on}";
    static const char kLoadStateOff[] = "{class: image, res: load_state, name: wpss, val: off}";
    UINT32 err;

    err = UkePowerQmpSendJson(ctx, (enableOn != 0U) ? kLoadStateOn : kLoadStateOff);
    if (err == UKE_PWR_OK && ctx != 0) {
        ctx->QmpLoadStateOn = (enableOn != 0U) ? 1U : 0U;
        UkePwrSyncDiagMasks(ctx);
    }
    return err;
}

UINT32 UkePowerFormatCprJson(
    UINT32 fwCprMv,
    char outBuf[UKE_QMP_MSG_LEN_BYTES],
    UINT32 *outEffectiveMv
)
{
    static const char kPrefix[] = "{class: wlan_pdc, res: s3b.v, upval: ";
    char digits[12];
    UINT32 numDigits = 0U;
    UINT32 effMv;
    UINT32 val;
    UINT32 pos = 0U;
    UINT32 i;

    if (outBuf == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }

    UkePwrZeroMem(outBuf, UKE_QMP_MSG_LEN_BYTES);
    effMv = (fwCprMv > UKE_CPR_S3B_MIN_MV) ? fwCprMv : UKE_CPR_S3B_MIN_MV;
    if (outEffectiveMv != 0) {
        *outEffectiveMv = effMv;
    }

    for (i = 0U; kPrefix[i] != '\0'; ++i) {
        outBuf[pos++] = kPrefix[i];
    }

    val = effMv;
    do {
        digits[numDigits++] = (char)('0' + (val % 10U));
        val /= 10U;
    } while (val != 0U && numDigits < (UINT32)sizeof(digits));

    while (numDigits > 0U && pos < (UKE_QMP_MSG_LEN_BYTES - 2U)) {
        outBuf[pos++] = digits[--numDigits];
    }
    outBuf[pos++] = '}';
    return UKE_PWR_OK;
}

UINT32 UkePowerQmpUpdateCpr(
    UKE_POWER_CTX *ctx,
    UINT32 fwCprMv,
    UINT32 *outEffectiveMv
)
{
    char jsonBuf[UKE_QMP_MSG_LEN_BYTES];
    UINT32 effMv = 0U;
    UINT32 err;

    err = UkePowerFormatCprJson(fwCprMv, jsonBuf, &effMv);
    if (err != UKE_PWR_OK) {
        return UkePwrFail(ctx, 70U, err);
    }
    if (outEffectiveMv != 0) {
        *outEffectiveMv = effMv;
    }
    err = UkePowerQmpSendJson(ctx, jsonBuf);
    if (err == UKE_PWR_OK && ctx != 0) {
        ctx->Diag.CprEffectiveMv = effMv;
    }
    return err;
}

UINT32 UkePowerApplyCprAndUnvoteSmpb3(
    UKE_POWER_CTX *ctx,
    UINT32 fwCprMv,
    UINT32 *outEffectiveMv
)
{
    UINT32 err = UKE_PWR_OK;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }
    if (fwCprMv != 0U) {
        err = UkePowerQmpUpdateCpr(ctx, fwCprMv, outEffectiveMv);
        if (err != UKE_PWR_OK) {
            return err;
        }
    } else if (outEffectiveMv != 0) {
        *outEffectiveMv = 0U;
    }
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    /* Keep smpb3 (vdd-cx-mx) voted ON matching live Android regulator.32=enabled 968mV */
    return UKE_PWR_OK;
#else
    return UkePowerUnvoteSmpb3(ctx);
#endif
}

UINT32 UkePowerWpssOn(UKE_POWER_CTX *ctx)
{
    UINT32 err;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }

    /* Step 1: Dynamic CmdDb lookup */
    err = UkePowerInitFromCmdDb(ctx);
    if (err != UKE_PWR_OK) {
        return err;
    }

    /* Step 2: Vote WCN6750 PMIC VRM rails ON (smpb3, smpb1, smpb2) */
    err = UkePowerVrmWcnOn(ctx);
    if (err != UKE_PWR_OK) {
        return err;
    }

    /* Step 3: Open AOSS QMP channel & assert load_state=on */
    err = UkePowerQmpOpen(ctx);
    if (err != UKE_PWR_OK) {
        (void)UkePowerVrmWcnOff(ctx);
        return err;
    }
    err = UkePowerQmpLoadState(ctx, 1U);
    if (err != UKE_PWR_OK) {
        (void)UkePowerVrmWcnOff(ctx);
        return err;
    }

    /* Step 4: Vote WPSS PIL proxy ARC rails ON (xo.lvl, cx.lvl, mx.lvl) */
    err = UkePowerProxyArcOn(ctx);
    if (err != UKE_PWR_OK) {
        (void)UkePowerQmpLoadState(ctx, 0U);
        (void)UkePowerVrmWcnOff(ctx);
        return err;
    }

    UkePwrSyncDiagMasks(ctx);
    return UKE_PWR_OK;
}

UINT32 UkePowerWpssOff(UKE_POWER_CTX *ctx)
{
    UINT32 firstErr = UKE_PWR_OK;
    UINT32 err;

    if (ctx == 0) {
        return UKE_PWR_ERR_INVALID_PARAM;
    }

    if (ctx->QmpLoadStateOn != 0U) {
        err = UkePowerQmpLoadState(ctx, 0U);
        if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
            firstErr = err;
        }
    }

    if (ctx->ProxyArcVoted != 0U) {
        err = UkePowerProxyArcOff(ctx);
        if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
            firstErr = err;
        }
    }

    err = UkePowerVrmWcnOff(ctx);
    if (err != UKE_PWR_OK && firstErr == UKE_PWR_OK) {
        firstErr = err;
    }

    UkePwrSyncDiagMasks(ctx);
    return firstErr;
}
