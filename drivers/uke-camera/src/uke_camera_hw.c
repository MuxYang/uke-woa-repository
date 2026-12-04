// SPDX-License-Identifier: MIT
#include "uke_camera_hw.h"
#include "uke_camera_stage1_tables.h"

#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
#include <intrin.h>
#endif

static void UkeCamZeroMem(void *ptr, uke_u32 size)
{
    uke_u8 *p = (uke_u8 *)ptr;
    uke_u32 i;
    for (i = 0U; i < size; ++i) {
        p[i] = 0U;
    }
}

static void UkeCamBarrier(void)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static void UkeCamDsbSy(void)
{
#if defined(_M_ARM64) && (defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD))
    __dsb(_ARM64_BARRIER_SY);
#elif defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    KeMemoryBarrier();
#elif defined(_MSC_VER)
    _ReadWriteBarrier();
#endif
}

static uke_u32 UkeCamRd32(const volatile uke_u8 *base, uke_u32 offset)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    return (uke_u32)READ_REGISTER_ULONG((volatile ULONG *)(base + offset));
#else
    return *(const volatile uke_u32 *)(base + offset);
#endif
}

static uke_u16 UkeCamRd16(const volatile uke_u8 *base, uke_u32 offset)
{
    uke_u32 lo = (uke_u32)base[offset];
    uke_u32 hi = (uke_u32)base[offset + 1U];
    return (uke_u16)(lo | (hi << 8U));
}

static void UkeCamWr32(volatile uke_u8 *base, uke_u32 offset, uke_u32 value)
{
#if defined(_KERNEL_MODE) || defined(UKE_KERNEL_BUILD)
    WRITE_REGISTER_ULONG((volatile ULONG *)(base + offset), (ULONG)value);
#else
    *(volatile uke_u32 *)(base + offset) = value;
#endif
}

static uke_u64 UkeCamNowUs(const UKE_CAM_HW_CTX *ctx, uke_u64 fallbackUs)
{
    if (ctx != 0 && ctx->Ops.GetTimeUs != 0) {
        return ctx->Ops.GetTimeUs(ctx->Ops.UserCtx);
    }
    return fallbackUs;
}

static void UkeCamDelay(const UKE_CAM_HW_CTX *ctx, uke_u32 us, uke_u64 *fallbackUs)
{
    if (ctx != 0 && ctx->Ops.DelayUs != 0 && us > 0U) {
        ctx->Ops.DelayUs(ctx->Ops.UserCtx, us);
    }
    if (fallbackUs != 0) {
        *fallbackUs += (uke_u64)us;
    }
}

void UkeCamHwInit(UKE_CAM_HW_CTX *ctx, const UKE_CAM_HW_MMIO *mmio, const UKE_CAM_HW_OPS *ops)
{
    if (ctx == 0) {
        return;
    }
    UkeCamZeroMem(ctx, (uke_u32)sizeof(*ctx));
    if (mmio != 0) {
        ctx->Mmio = *mmio;
    }
    if (ops != 0) {
        ctx->Ops = *ops;
    }
    ctx->PreferredTcsIdx = UKE_CAM_RSC_TCS_SECOND; /* TCS 4 (disjoint from uke-wpss TCS 3) */
}

/* =========================================================================
 * AOP CmdDb Parser & ARC hlvl Lookup
 * ========================================================================= */

static int UkeCamKeyMatch8(const volatile uke_u8 *rawKey, const char *key)
{
    uke_u32 i;
    int ended = 0;

    for (i = 0U; i < 8U; ++i) {
        uke_u8 want = 0U;
        if (!ended) {
            if (key[i] == '\0') {
                ended = 1;
            } else {
                want = (uke_u8)key[i];
            }
        }
        if (rawKey[i] != want) {
            return 0;
        }
    }
    return (!ended && key[8] != '\0') ? 0 : 1;
}

uke_u32 UkeCamCmdDbLookup(
    const volatile uke_u8 *cmdDbBase,
    uke_u32 cmdDbSize,
    const char *key,
    UKE_CAM_CMDDB_ENTRY *outEntry
)
{
    uke_u32 ver;
    uke_u32 magic;
    uke_u32 s;

    if (cmdDbBase == 0 || key == 0 || outEntry == 0 || cmdDbSize < UKE_CAM_CMDDB_HDR_SIZE) {
        return UKE_CAM_HW_ERR_CMDDB_INVALID;
    }
    UkeCamZeroMem(outEntry, (uke_u32)sizeof(*outEntry));

    ver   = UkeCamRd32(cmdDbBase, 0x00U);
    magic = UkeCamRd32(cmdDbBase, 0x04U);
    if (ver != UKE_CAM_CMDDB_VERSION || magic != UKE_CAM_CMDDB_MAGIC) {
        return UKE_CAM_HW_ERR_CMDDB_INVALID;
    }

    for (s = 0U; s < UKE_CAM_CMDDB_MAX_SLAVES; ++s) {
        uke_u32 shOff   = 0x08U + (s * 16U);
        uke_u16 slvId   = UkeCamRd16(cmdDbBase, shOff + 0U);
        uke_u16 hdrOff  = UkeCamRd16(cmdDbBase, shOff + 2U);
        uke_u16 dataOff = UkeCamRd16(cmdDbBase, shOff + 4U);
        uke_u16 cnt     = UkeCamRd16(cmdDbBase, shOff + 6U);
        uke_u32 i;

        if (slvId == 0U) {
            break;
        }
        if (cnt == 0U) {
            continue;
        }
        for (i = 0U; i < (uke_u32)cnt; ++i) {
            uke_u32 eOff = UKE_CAM_CMDDB_HDR_SIZE + (uke_u32)hdrOff + (i * 24U);
            if (eOff + 24U > cmdDbSize) {
                return UKE_CAM_HW_ERR_CMDDB_INVALID;
            }
            if (UkeCamKeyMatch8(cmdDbBase + eOff, key)) {
                /* Qualcomm CmdDb entry_header (24B): id[8], priority[2](+8,+12), addr(+16), len(+20), offset(+22) */
                uke_u32 addr   = UkeCamRd32(cmdDbBase, eOff + 0x10U);
                uke_u16 auxLen = UkeCamRd16(cmdDbBase, eOff + 0x14U);
                uke_u16 auxOff = UkeCamRd16(cmdDbBase, eOff + 0x16U);
                uke_u32 copyLen = auxLen;
                uke_u32 aPos = UKE_CAM_CMDDB_HDR_SIZE + (uke_u32)dataOff + (uke_u32)auxOff;
                uke_u32 k;

                if (copyLen > UKE_CAM_CMDDB_AUX_MAX_BYTES) {
                    copyLen = UKE_CAM_CMDDB_AUX_MAX_BYTES;
                }
                if (copyLen > 0U && (aPos + copyLen > cmdDbSize)) {
                    return UKE_CAM_HW_ERR_CMDDB_INVALID;
                }
                outEntry->Found  = 1U;
                outEntry->SlvId  = slvId;
                outEntry->Addr   = addr;
                outEntry->AuxLen = (uke_u16)copyLen;
                for (k = 0U; k < copyLen; ++k) {
                    outEntry->AuxData[k] = cmdDbBase[aPos + k];
                }
                return UKE_CAM_HW_OK;
            }
        }
    }

    return UKE_CAM_HW_ERR_CMDDB_MISSING_KEY;
}

uke_u32 UkeCamLookupArcHlvl(
    const UKE_CAM_CMDDB_ENTRY *entry,
    uke_u16 targetVlvl,
    uke_u32 *outHlvl
)
{
    uke_u32 maxEntries;
    uke_u32 i;
    uke_u32 firstGe = 0xFFFFFFFFU;

    if (entry == 0 || outHlvl == 0 || entry->Found == 0U || entry->SlvId != UKE_CAM_CMDDB_SLV_ARC) {
        return UKE_CAM_HW_ERR_CMDDB_BAD_SLV;
    }

    maxEntries = entry->AuxLen;
    if (maxEntries > UKE_CAM_CMDDB_AUX_MAX_BYTES) {
        maxEntries = UKE_CAM_CMDDB_AUX_MAX_BYTES;
    }
    maxEntries /= 2U;
    if (maxEntries == 0U) {
        return UKE_CAM_HW_ERR_ARC_VLVL_NOT_FOUND;
    }

    for (i = 0U; i < maxEntries; ++i) {
        uke_u16 vlvl = (uke_u16)((uke_u16)entry->AuxData[i * 2U] |
                                 ((uke_u16)entry->AuxData[(i * 2U) + 1U] << 8U));
        if (i > 0U && vlvl == 0U) {
            break;
        }
        if (vlvl == targetVlvl) {
            *outHlvl = i;
            return UKE_CAM_HW_OK;
        }
        if (vlvl > targetVlvl && firstGe == 0xFFFFFFFFU) {
            firstGe = i;
        }
    }

    if (firstGe != 0xFFFFFFFFU) {
        *outHlvl = firstGe;
        return UKE_CAM_HW_OK;
    }
    return UKE_CAM_HW_ERR_ARC_VLVL_NOT_FOUND;
}

uke_u32 UkeCamHwResolveCmdDb(UKE_CAM_HW_CTX *ctx)
{
    UKE_CAM_CMDDB_ENTRY ent;
    uke_u32 i;
    uke_u32 err;

    if (ctx == 0 || ctx->Mmio.CmdDbBase == 0 || ctx->Mmio.CmdDbSize < UKE_CAM_CMDDB_HDR_SIZE) {
        return UKE_CAM_HW_ERR_CMDDB_INVALID;
    }

    /* Resolve all 5 rear OV13B10 VRM rails dynamically */
    for (i = 0U; i < UKE_CAM_REAR_RAIL_COUNT; ++i) {
        err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize,
                                g_UkeCamRearVrmRails[i].CmdDbName, &ent);
        if (err != UKE_CAM_HW_OK) {
            return err;
        }
        if (ent.SlvId != UKE_CAM_CMDDB_SLV_VRM || ent.Addr == 0U) {
            return UKE_CAM_HW_ERR_CMDDB_BAD_SLV;
        }
        ctx->RailAddrs[i] = ent.Addr;
    }

    /* Resolve mmcx.lvl (ARC, target NOM = 0x0100) */
    err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, "mmcx.lvl", &ent);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    err = UkeCamLookupArcHlvl(&ent, UKE_ARC_VLVL_NOM, &ctx->MmCxNomHlvl);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    ctx->MmCxAddr = ent.Addr;

    /* Resolve mxc.lvl (ARC, target NOM = 0x0100) */
    err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, "mxc.lvl", &ent);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    err = UkeCamLookupArcHlvl(&ent, UKE_ARC_VLVL_NOM, &ctx->MxcNomHlvl);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    ctx->MxcAddr = ent.Addr;

    ctx->CmdDbResolved = 1U;
    return UKE_CAM_HW_OK;
}

uke_u32 UkeCamHwResolveFrontCmdDb(UKE_CAM_HW_CTX *ctx)
{
    UKE_CAM_CMDDB_ENTRY ent;
    uke_u32 i;
    uke_u32 err;

    if (ctx == 0 || ctx->Mmio.CmdDbBase == 0 || ctx->Mmio.CmdDbSize < UKE_CAM_CMDDB_HDR_SIZE) {
        return UKE_CAM_HW_ERR_CMDDB_INVALID;
    }

    /* Resolve all 4 front OV08D10 VRM rails dynamically (ldob20, ldoc3, smpb2, bobb1) */
    for (i = 0U; i < UKE_CAM_FRONT_RAIL_COUNT; ++i) {
        err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize,
                                g_UkeCamFrontVrmRails[i].CmdDbName, &ent);
        if (err != UKE_CAM_HW_OK) {
            return err;
        }
        if (ent.SlvId != UKE_CAM_CMDDB_SLV_VRM || ent.Addr == 0U ||
            (ent.Addr & 0xFFFF00FFU) != 0x00040000U) {
            return UKE_CAM_HW_ERR_CMDDB_BAD_SLV;
        }
        ctx->FrontRailAddrs[i] = ent.Addr;
    }

    /* Resolve mmcx.lvl (ARC, target NOM = 0x0100) */
    err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, "mmcx.lvl", &ent);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    err = UkeCamLookupArcHlvl(&ent, UKE_ARC_VLVL_NOM, &ctx->MmCxNomHlvl);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    ctx->MmCxAddr = ent.Addr;

    /* Resolve mxc.lvl (ARC, target NOM = 0x0100) */
    err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, "mxc.lvl", &ent);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    err = UkeCamLookupArcHlvl(&ent, UKE_ARC_VLVL_NOM, &ctx->MxcNomHlvl);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    ctx->MxcAddr = ent.Addr;

    ctx->FrontCmdDbResolved = 1U;
    return UKE_CAM_HW_OK;
}

/* =========================================================================
 * APPS RSC drv-2 (0x17A20000) Synchronous AMC Engine (TCS 4 / 3)
 * ========================================================================= */

typedef struct _UKE_CAM_RSC_CMD {
    uke_u32 Addr;
    uke_u32 Data;
} UKE_CAM_RSC_CMD;

static uke_u32 UkeCamRscPollEq(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 regOff,
    uke_u32 mask,
    uke_u32 expected,
    uke_u64 deadlineUs,
    uke_u64 *fallbackUs
)
{
    for (;;) {
        uke_u32 v = UkeCamRd32(ctx->Mmio.RscBase, regOff);
        if ((v & mask) == expected) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, *fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_RSC_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, fallbackUs);
    }
}

static uke_u32 UkeCamRscSendAmcBatch(
    UKE_CAM_HW_CTX *ctx,
    const UKE_CAM_RSC_CMD *cmds,
    uke_u32 cmdCount
)
{
    uke_u32 rscId;
    uke_u32 majorVer;
    uke_u32 tcsIdx;
    uke_u32 altIdx;
    uke_u32 tcsBase;
    uke_u32 waitOff;
    uke_u32 ctrlOff;
    uke_u32 statOff;
    uke_u32 enOff;
    uke_u32 tcsBit;
    uke_u32 cmdMask;
    uke_u32 ctrl;
    uke_u32 c;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;
    uke_u32 err;

    if (ctx == 0 || cmds == 0 || cmdCount == 0U || cmdCount > 16U) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    if (ctx->Mmio.RscBase == 0 ||
        ctx->Mmio.RscSize < (UKE_CAM_RSC_TCS_BASE + (5U * UKE_CAM_RSC_TCS_STRIDE))) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }

    rscId = UkeCamRd32(ctx->Mmio.RscBase, UKE_CAM_RSC_REG_DRV_ID);
    ctx->RscId = rscId;
    majorVer = (rscId >> 16U) & 0xFFU;
    if (majorVer < 3U) {
        return UKE_CAM_HW_ERR_RSC_BAD_VERSION;
    }

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_RSC_TIMEOUT_MS * 1000ULL);
    tcsIdx = (ctx->PreferredTcsIdx == UKE_CAM_RSC_TCS_FIRST)
        ? UKE_CAM_RSC_TCS_FIRST
        : UKE_CAM_RSC_TCS_SECOND;
    altIdx = (tcsIdx == UKE_CAM_RSC_TCS_FIRST)
        ? UKE_CAM_RSC_TCS_SECOND
        : UKE_CAM_RSC_TCS_FIRST;

    for (;;) {
        uke_u32 stPref = UkeCamRd32(
            ctx->Mmio.RscBase,
            UKE_CAM_RSC_TCS_BASE + (tcsIdx * UKE_CAM_RSC_TCS_STRIDE) + UKE_CAM_RSC_TCS_STATUS);
        if ((stPref & UKE_CAM_RSC_STATUS_IDLE) != 0U) {
            break;
        }
        {
            uke_u32 stAlt = UkeCamRd32(
                ctx->Mmio.RscBase,
                UKE_CAM_RSC_TCS_BASE + (altIdx * UKE_CAM_RSC_TCS_STRIDE) + UKE_CAM_RSC_TCS_STATUS);
            if ((stAlt & UKE_CAM_RSC_STATUS_IDLE) != 0U) {
                tcsIdx = altIdx;
                break;
            }
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_RSC_BUSY;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }

    tcsBase = UKE_CAM_RSC_TCS_BASE + (tcsIdx * UKE_CAM_RSC_TCS_STRIDE);
    waitOff = tcsBase + UKE_CAM_RSC_TCS_WAIT_CMPL;
    ctrlOff = tcsBase + UKE_CAM_RSC_TCS_CONTROL;
    statOff = tcsBase + UKE_CAM_RSC_TCS_STATUS;
    enOff   = tcsBase + UKE_CAM_RSC_TCS_CMD_ENABLE;
    tcsBit  = (1U << tcsIdx);

    UkeCamWr32(ctx->Mmio.RscBase, enOff, 0U);
    err = UkeCamRscPollEq(ctx, enOff, 0xFFFFFFFFU, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    UkeCamWr32(ctx->Mmio.RscBase, waitOff, 0U);
    err = UkeCamRscPollEq(ctx, waitOff, 0xFFFFFFFFU, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }

    UkeCamWr32(ctx->Mmio.RscBase, UKE_CAM_RSC_REG_IRQ_CLEAR, tcsBit);
    UkeCamBarrier();

    for (c = 0U; c < cmdCount; ++c) {
        uke_u32 slotOff = tcsBase + (c * UKE_CAM_RSC_CMD_STRIDE);
        UkeCamWr32(ctx->Mmio.RscBase, slotOff + UKE_CAM_RSC_CMD_MSGID, UKE_CAM_RSC_MSGID_WR_RESP);
        UkeCamWr32(ctx->Mmio.RscBase, slotOff + UKE_CAM_RSC_CMD_ADDR, cmds[c].Addr);
        UkeCamWr32(ctx->Mmio.RscBase, slotOff + UKE_CAM_RSC_CMD_DATA, cmds[c].Data);
    }

    cmdMask = (1U << cmdCount) - 1U;
    UkeCamWr32(ctx->Mmio.RscBase, waitOff, cmdMask);
    UkeCamWr32(ctx->Mmio.RscBase, enOff, cmdMask);
    UkeCamBarrier();

    /* Exact __tcs_set_trigger sequence */
    ctrl = UkeCamRd32(ctx->Mmio.RscBase, ctrlOff);
    ctrl &= ~UKE_CAM_RSC_AMC_TRIGGER;
    UkeCamWr32(ctx->Mmio.RscBase, ctrlOff, ctrl);
    err = UkeCamRscPollEq(ctx, ctrlOff, UKE_CAM_RSC_AMC_TRIGGER, 0U, deadlineUs, &fallbackUs);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }

    ctrl &= ~(UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER);
    UkeCamWr32(ctx->Mmio.RscBase, ctrlOff, ctrl);
    err = UkeCamRscPollEq(ctx, ctrlOff,
                          UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER,
                          0U, deadlineUs, &fallbackUs);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }

    UkeCamWr32(ctx->Mmio.RscBase, ctrlOff, UKE_CAM_RSC_AMC_ENABLE);
    err = UkeCamRscPollEq(ctx, ctrlOff,
                          UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER,
                          UKE_CAM_RSC_AMC_ENABLE, deadlineUs, &fallbackUs);
    if (err != UKE_CAM_HW_OK) {
        return err;
    }

    UkeCamWr32(ctx->Mmio.RscBase, ctrlOff, UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER);
    UkeCamBarrier();

    {
        uke_u32 settled = 0U;
        for (;;) {
            uke_u32 irqStat = UkeCamRd32(ctx->Mmio.RscBase, UKE_CAM_RSC_REG_IRQ_STATUS);
            uke_u32 tcsStat = UkeCamRd32(ctx->Mmio.RscBase, statOff);
            if ((irqStat & tcsBit) != 0U) {
                break;
            }
            if (settled != 0U && (tcsStat & UKE_CAM_RSC_STATUS_IDLE) != 0U) {
                break;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                UkeCamWr32(ctx->Mmio.RscBase, enOff, 0U);
                UkeCamWr32(ctx->Mmio.RscBase, waitOff, 0U);
                UkeCamWr32(ctx->Mmio.RscBase, UKE_CAM_RSC_REG_IRQ_CLEAR, tcsBit);
                return UKE_CAM_HW_ERR_RSC_TIMEOUT;
            }
            UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
            settled = 1U;
        }
    }

    UkeCamWr32(ctx->Mmio.RscBase, enOff, 0U);
    UkeCamWr32(ctx->Mmio.RscBase, waitOff, 0U);
    UkeCamWr32(ctx->Mmio.RscBase, UKE_CAM_RSC_REG_IRQ_CLEAR, tcsBit);
    UkeCamBarrier();
    return UKE_CAM_HW_OK;
}

uke_u32 UkeCamHwVoteVrmRail(UKE_CAM_HW_CTX *ctx, uke_u32 railIdx, uke_u32 enable)
{
    UKE_CAM_RSC_CMD cmds[3];
    const UKE_CAM_VRM_RAIL_SPEC *spec;
    uke_u32 addr;

    if (ctx == 0 || railIdx >= UKE_CAM_REAR_RAIL_COUNT) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    if (ctx->CmdDbResolved == 0U) {
        uke_u32 err = UkeCamHwResolveCmdDb(ctx);
        if (err != UKE_CAM_HW_OK) {
            return err;
        }
    }
    spec = &g_UkeCamRearVrmRails[railIdx];
    addr = ctx->RailAddrs[railIdx];
    if (addr == 0U) {
        return UKE_CAM_HW_ERR_CMDDB_MISSING_KEY;
    }

    if (enable == 0U) {
        /* HARD SHARED-RAIL SAFETY INVARIANT: NEVER vote EN=0 on smpb2 or bobb1! */
        if (spec->Dedicated == 0U) {
            return UKE_CAM_HW_ERR_SHARED_RAIL_OFF;
        }
        cmds[0].Addr = addr + UKE_CAM_VRM_REG_ENABLE;
        cmds[0].Data = 0U;
        return UkeCamRscSendAmcBatch(ctx, cmds, 1U);
    }

    /* Turning ON: VOLTAGE -> PMIC5 MODE -> ENABLE=1 strictly LAST */
    cmds[0].Addr = addr + UKE_CAM_VRM_REG_VOLTAGE;
    cmds[0].Data = spec->Millivolts;
    cmds[1].Addr = addr + UKE_CAM_VRM_REG_MODE;
    cmds[1].Data = spec->Pmic5Mode;
    cmds[2].Addr = addr + UKE_CAM_VRM_REG_ENABLE;
    cmds[2].Data = 1U;
    return UkeCamRscSendAmcBatch(ctx, cmds, 3U);
}

uke_u32 UkeCamHwVoteFrontVrmRail(UKE_CAM_HW_CTX *ctx, uke_u32 railIdx, uke_u32 enable)
{
    UKE_CAM_RSC_CMD cmds[3];
    const UKE_CAM_VRM_RAIL_SPEC *spec;
    uke_u32 addr;

    if (ctx == 0 || railIdx >= UKE_CAM_FRONT_RAIL_COUNT) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    if (ctx->FrontCmdDbResolved == 0U) {
        uke_u32 err = UkeCamHwResolveFrontCmdDb(ctx);
        if (err != UKE_CAM_HW_OK) {
            return err;
        }
    }
    spec = &g_UkeCamFrontVrmRails[railIdx];
    addr = ctx->FrontRailAddrs[railIdx];
    if (addr == 0U) {
        return UKE_CAM_HW_ERR_CMDDB_MISSING_KEY;
    }

    if (enable == 0U) {
        /* HARD SHARED/PROXY-RAIL SAFETY INVARIANT: NEVER vote EN=0 on ldoc3, smpb2, or bobb1! */
        if (spec->Dedicated == 0U) {
            return UKE_CAM_HW_ERR_SHARED_RAIL_OFF;
        }
        cmds[0].Addr = addr + UKE_CAM_VRM_REG_ENABLE;
        cmds[0].Data = 0U;
        return UkeCamRscSendAmcBatch(ctx, cmds, 1U);
    }

    /* Turning ON: VOLTAGE -> PMIC5 MODE -> ENABLE=1 strictly LAST */
    cmds[0].Addr = addr + UKE_CAM_VRM_REG_VOLTAGE;
    cmds[0].Data = spec->Millivolts;
    cmds[1].Addr = addr + UKE_CAM_VRM_REG_MODE;
    cmds[1].Data = spec->Pmic5Mode;
    cmds[2].Addr = addr + UKE_CAM_VRM_REG_ENABLE;
    cmds[2].Data = 1U;
    return UkeCamRscSendAmcBatch(ctx, cmds, 3U);
}

uke_u32 UkeCamHwPinMmCxFloor(UKE_CAM_HW_CTX *ctx)
{
    UKE_CAM_RSC_CMD cmds[2];
    uke_u32 err;

    if (ctx == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    if (ctx->CmdDbResolved == 0U && ctx->FrontCmdDbResolved == 0U) {
        err = UkeCamHwResolveCmdDb(ctx);
        if (err != UKE_CAM_HW_OK) {
            return err;
        }
    }
    if (ctx->MmCxAddr == 0U || ctx->MxcAddr == 0U) {
        return UKE_CAM_HW_ERR_CMDDB_MISSING_KEY;
    }

    /*
     * CRITICAL DISPLAY FLOOR: Pin mmcx.lvl and mxc.lvl to NOM (0x0100) BEFORE
     * enabling cam_cc_titan_top_gdsc, and NEVER drop them on unwind.
     */
    cmds[0].Addr = ctx->MmCxAddr;
    cmds[0].Data = ctx->MmCxNomHlvl;
    cmds[1].Addr = ctx->MxcAddr;
    cmds[1].Data = ctx->MxcNomHlvl;
    err = UkeCamRscSendAmcBatch(ctx, cmds, 2U);
    if (err == UKE_CAM_HW_OK) {
        /*
         * Also pin MMNOC & DDR interconnect BCMs (qnoc-cliffs.ko: MM0/MM1, SH0/MC0/CN0/ACV)
         * when present in CmdDb so cam_cc_titan_top_gdsc, CPAS Q-Channel & CAMNOC DMA work
         * even when the display panel is idle/blanked. Vote 0x60000200 (COMMIT|VALID|vote_y=512)
         * to satisfy camnoc-axi-min-ib-bw.
         */
        static const struct {
            const char *Name;
            uke_u32     Vote;
        } kCamBcms[6] = {
            { "MM0", 0x60000200U },
            { "MM1", 0x60000200U },
            { "SH0", 0x60000200U },
            { "MC0", 0x60000200U },
            { "CN0", 0x60000200U },
            { "ACV", 0x60000001U },
        };
        uke_u32 bi;
        for (bi = 0U; bi < 6U; ++bi) {
            UKE_CAM_CMDDB_ENTRY bcm;
            if (UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, kCamBcms[bi].Name, &bcm) == UKE_CAM_HW_OK &&
                bcm.SlvId == UKE_CAM_CMDDB_SLV_BCM && bcm.Addr != 0U) {
                UKE_CAM_RSC_CMD bcmCmd;
                bcmCmd.Addr = bcm.Addr;
                bcmCmd.Data = kCamBcms[bi].Vote;
                (void)UkeCamRscSendAmcBatch(ctx, &bcmCmd, 1U);
            }
        }
        ctx->MmCxPinned = 1U;
    }
    return err;
}

/* =========================================================================
 * TLMM Direct Pinmux & GPIO Control (EGPIO-Safe, Reserved-Pin Guarded)
 * ========================================================================= */

static int UkeCamIsReservedTlmmPin(uke_u32 pin)
{
    /* DTS qcom,gpios-reserved: GPIO 8..11, 56..60 (TZ/XPU owned) */
    if ((pin >= 8U && pin <= 11U) || (pin >= 56U && pin <= 60U)) {
        return 1;
    }
    return 0;
}

uke_u32 UkeCamHwBuildTlmmCtl(uke_u32 oldCtl, uke_u8 func, uke_u8 pull, uke_u8 drv, uke_u8 oe)
{
    uke_u32 ctl = oldCtl;
    ctl &= ~((0x3U << 0U) | (0xFU << 2U) | (0x7U << 6U) | UKE_CAM_TLMM_OE_BIT);
    ctl |= ((uke_u32)(pull & 0x3U) << 0U);
    ctl |= ((uke_u32)(func & 0xFU) << 2U);
    ctl |= ((uke_u32)(drv  & 0x7U) << 6U);
    if (oe != 0U) {
        ctl |= UKE_CAM_TLMM_OE_BIT;
    }
    if ((oldCtl & UKE_CAM_TLMM_EGPIO_PRESENT) != 0U) {
        ctl |= UKE_CAM_TLMM_EGPIO_ENABLE;
    }
    return ctl;
}

uke_u32 UkeCamHwConfigTlmmPin(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 pin,
    uke_u8 func,
    uke_u8 pull,
    uke_u8 drv,
    uke_u8 oe,
    uke_u8 setOut,
    uke_u8 outVal
)
{
    uke_u32 baseOff;
    uke_u32 oldCtl;
    uke_u32 newCtl;

    if (ctx == 0 || ctx->Mmio.TlmmBase == 0) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }
    if (pin >= 179U || UkeCamIsReservedTlmmPin(pin)) {
        return UKE_CAM_HW_ERR_TLMM_RESERVED;
    }
    baseOff = pin * UKE_CAM_TLMM_PIN_STRIDE;
    if (baseOff + 8U > ctx->Mmio.TlmmSize) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }

    oldCtl = UkeCamRd32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_CTL);
    newCtl = UkeCamHwBuildTlmmCtl(oldCtl, func, pull, drv, oe);

    /* Claim APPS EGPIO ownership first when EGPIO_PRESENT is set */
    if ((oldCtl & UKE_CAM_TLMM_EGPIO_PRESENT) != 0U &&
        (oldCtl & UKE_CAM_TLMM_EGPIO_ENABLE) == 0U) {
        UkeCamWr32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_CTL,
                   oldCtl | UKE_CAM_TLMM_EGPIO_ENABLE);
        (void)UkeCamRd32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_CTL);
    }

    if (setOut != 0U) {
        UkeCamWr32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_IO,
                   (outVal != 0U) ? UKE_CAM_TLMM_IO_OUT_BIT : 0U);
    }
    UkeCamWr32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_CTL, newCtl);
    (void)UkeCamRd32(ctx->Mmio.TlmmBase, baseOff + UKE_CAM_TLMM_REG_CTL);
    UkeCamBarrier();
    return UKE_CAM_HW_OK;
}

/* =========================================================================
 * GCC & CAMCC Direct Clock / GDSC / Lucid OLE PLL0 Helpers
 * ========================================================================= */

static int UkeCamCbcrIsOn(uke_u32 cbcrVal)
{
    /* Matches ClockDxe_rev57 0xF8A4: (val >> 28) == 0 || (val >> 28) == 2 */
    uke_u32 fsm = cbcrVal >> 28U;
    return (fsm == 0U || fsm == 2U) ? 1 : 0;
}

static uke_u32 UkeCamCbcrEnable(
    UKE_CAM_HW_CTX *ctx,
    volatile uke_u8 *base,
    uke_u32 offset,
    int haltDelayOnly,
    uke_u32 *outWasOn
)
{
    uke_u32 val;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    val = UkeCamRd32(base, offset);
    if (outWasOn != 0) {
        *outWasOn = ((val & UKE_CAMCC_CBCR_CLK_ENABLE) != 0U) ? 1U : 0U;
    }
    if ((val & UKE_CAMCC_CBCR_CLK_ENABLE) == 0U) {
        UkeCamWr32(base, offset, val | UKE_CAMCC_CBCR_CLK_ENABLE);
        UkeCamBarrier();
    }

    if (haltDelayOnly) {
        UkeCamDelay(ctx, 50U, &fallbackUs);
        return UKE_CAM_HW_OK;
    }

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        val = UkeCamRd32(base, offset);
        if (UkeCamCbcrIsOn(val)) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CLK_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
}

static void UkeCamCbcrDisable(volatile uke_u8 *base, uke_u32 offset)
{
    uke_u32 val = UkeCamRd32(base, offset);
    UkeCamWr32(base, offset, val & ~UKE_CAMCC_CBCR_CLK_ENABLE);
    (void)UkeCamRd32(base, offset);
    UkeCamBarrier();
}

static uke_u32 UkeCamRcgConfigure(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 cmdRcgrOff,
    uke_u32 cfgVal,
    int hasMnd
)
{
    uke_u32 cmd;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    if (hasMnd) {
        UkeCamWr32(ctx->Mmio.CamCcBase, cmdRcgrOff + 0x08U, 0U);
        UkeCamWr32(ctx->Mmio.CamCcBase, cmdRcgrOff + 0x0CU, 0U);
        UkeCamWr32(ctx->Mmio.CamCcBase, cmdRcgrOff + 0x10U, 0U);
    }
    UkeCamWr32(ctx->Mmio.CamCcBase, cmdRcgrOff + 0x04U, cfgVal);
    UkeCamBarrier();

    cmd = UkeCamRd32(ctx->Mmio.CamCcBase, cmdRcgrOff);
    UkeCamWr32(ctx->Mmio.CamCcBase, cmdRcgrOff, cmd | 1U);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        cmd = UkeCamRd32(ctx->Mmio.CamCcBase, cmdRcgrOff);
        if ((cmd & 1U) == 0U) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CLK_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
}

static void UkeCamEnsureGdscInfraClks(volatile uke_u8 *camCcBase)
{
    /* Exact camcc-cliffs.ko cam_cc_cliffs_probe (0x174..0x1fc) always-on CBCRs */
    static const uke_u32 kInfraCbcrs[4] = {
        UKE_CAMCC_DRV_AHB_CBCR,
        UKE_CAMCC_DRV_XO_CBCR,
        UKE_CAMCC_GDSC_CBCR,
        UKE_CAMCC_SLEEP_CBCR,
    };
    uke_u32 i;
    for (i = 0U; i < 4U; ++i) {
        uke_u32 v = UkeCamRd32(camCcBase, kInfraCbcrs[i]);
        if ((v & UKE_CAMCC_CBCR_CLK_ENABLE) == 0U) {
            UkeCamWr32(camCcBase, kInfraCbcrs[i], v | UKE_CAMCC_CBCR_CLK_ENABLE);
            (void)UkeCamRd32(camCcBase, kInfraCbcrs[i]);
        }
    }
    UkeCamBarrier();
}

static int UkeCamTitanGdscIsOn(uke_u32 gdscr, uke_u32 cfgGdscr)
{
    if (cfgGdscr != 0xFFFFFFFFU && (cfgGdscr & UKE_CAMCC_CFG_GDSC_PWR_UP) != 0U) {
        return 1;
    }
    return ((gdscr & UKE_CAMCC_GDSC_PWR_ON) != 0U) ? 1 : 0;
}

static int UkeCamTitanGdscIsOff(uke_u32 gdscr, uke_u32 cfgGdscr)
{
    if (cfgGdscr != 0xFFFFFFFFU && cfgGdscr != 0U) {
        return ((cfgGdscr & UKE_CAMCC_CFG_GDSC_PWR_DOWN) != 0U) ? 1 : 0;
    }
    return ((gdscr & UKE_CAMCC_GDSC_PWR_ON) == 0U) ? 1 : 0;
}

static int UkeCamTitanGdscDisable(UKE_CAM_HW_CTX *ctx)
{
    volatile uke_u8 *b = ctx->Mmio.CamCcBase;
    uke_u32 val;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    /* Match gdsc-regulator.ko gdsc_disable (0x1c9c..0x1ec4) + ClockDxe 0x45a0 */
    UkeCamDelay(ctx, 2U, &fallbackUs);
    val = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
    UkeCamWr32(b, UKE_CAMCC_TITAN_TOP_GDSCR, val | UKE_CAMCC_GDSC_SW_COLLAPSE);
    (void)UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
    UkeCamBarrier();
    UkeCamDelay(ctx, 2U, &fallbackUs);

    /* MUST wait for collapse completion (up to 50 ms) BEFORE gating gcc_camera_ahb_clk! */
    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 50000ULL;
    for (;;) {
        uke_u32 g = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
        uke_u32 c = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_CFG_GDSCR);
        if (UkeCamTitanGdscIsOff(g, c)) {
            return 1;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return 0;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
}

static uke_u32 UkeCamTitanGdscEnable(UKE_CAM_HW_CTX *ctx, uke_u32 *outGdscVal)
{
    volatile uke_u8 *b = ctx->Mmio.CamCcBase;
    uke_u32 val = 0U;
    uke_u32 cfg = 0U;
    uke_u32 attempt;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    /* HARD DISPLAY SAFETY GUARD: refuse GDSC enable if MMCX/MXC NOM floor is not active! */
    if (ctx->MmCxPinned == 0U) {
        return UKE_CAM_HW_ERR_MMCX_NOT_PINNED;
    }

    /* Ensure cam_cc_gdsc_clk / cam_cc_sleep_clk / drv clocks are ON before GDSC FSM toggle */
    UkeCamEnsureGdscInfraClks(b);

    for (attempt = 0U; attempt < 2U; ++attempt) {
        val = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
        /* Match gdsc_probe (0xea8) & gdsc_enable (0x1af4): clear SW_COLLAPSE, HW_CONTROL, SW_OVERRIDE */
        val &= ~(UKE_CAMCC_GDSC_SW_COLLAPSE | UKE_CAMCC_GDSC_HW_CONTROL | UKE_CAMCC_GDSC_SW_OVERRIDE);
        UkeCamWr32(b, UKE_CAMCC_TITAN_TOP_GDSCR, val);
        (void)UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
        UkeCamBarrier();
        UkeCamDelay(ctx, 2U, &fallbackUs);

        deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
        for (;;) {
            val = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
            cfg = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_CFG_GDSCR);
            if (UkeCamTitanGdscIsOn(val, cfg)) {
                /* Match gdsc_enable (0x1b80..0x1ba0): qcom,retain-regs -> ensure RETAIN_FF_ENABLE (bit 11) */
                if ((val & UKE_CAMCC_GDSC_RETAIN_FF_EN) == 0U) {
                    UkeCamWr32(b, UKE_CAMCC_TITAN_TOP_GDSCR, val | UKE_CAMCC_GDSC_RETAIN_FF_EN);
                    val = UkeCamRd32(b, UKE_CAMCC_TITAN_TOP_GDSCR);
                    UkeCamBarrier();
                }
                UkeCamDelay(ctx, 2U, &fallbackUs);
                if (outGdscVal != 0) {
                    *outGdscVal = val;
                }
                return UKE_CAM_HW_OK;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                break;
            }
            UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
        }

        /* Recovery if wedged mid-FSM (e.g. 0x6822f800 from prior unpolled collapse): clean collapse + retry once */
        if (attempt == 0U) {
            UkeCamTitanGdscDisable(ctx);
        }
    }

    if (outGdscVal != 0) {
        *outGdscVal = val;
    }
    return UKE_CAM_HW_ERR_GDSC_TIMEOUT;
}

static uke_u32 UkeCamPll0Enable(UKE_CAM_HW_CTX *ctx, uke_u32 *outWeEnabled)
{
    volatile uke_u8 *b = ctx->Mmio.CamCcBase;
    uke_u32 mode;
    uke_u32 lval;
    uke_u32 alpha;
    uke_u32 uctl;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    *outWeEnabled = 0U;
    mode  = UkeCamRd32(b, UKE_CAMCC_PLL0_MODE);
    lval  = UkeCamRd32(b, UKE_CAMCC_PLL0_L_VAL);
    alpha = UkeCamRd32(b, UKE_CAMCC_PLL0_ALPHA_VAL);
    uctl  = UkeCamRd32(b, UKE_CAMCC_PLL0_USER_CTL);

    /* Idempotent fast path if PLL0 is already locked at 1200 MHz / EVEN=600 MHz */
    if ((mode & (UKE_CAMCC_PLL0_MODE_LOCK_DET | UKE_CAMCC_PLL0_MODE_RESET_N | UKE_CAMCC_PLL0_MODE_OUTCTRL)) ==
            (UKE_CAMCC_PLL0_MODE_LOCK_DET | UKE_CAMCC_PLL0_MODE_RESET_N | UKE_CAMCC_PLL0_MODE_OUTCTRL) &&
        (lval & 0xFFU) == 0x3EU &&
        (alpha & 0xFFFFU) == 0x8000U &&
        (uctl & 0x3C02U) == 0x0402U) {
        return UKE_CAM_HW_OK;
    }

    /* Put Lucid OLE PLL0 in standby/reset before programming config words */
    mode &= ~(UKE_CAMCC_PLL0_MODE_OUTCTRL | UKE_CAMCC_PLL0_MODE_RESET_N);
    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode);
    UkeCamWr32(b, UKE_CAMCC_PLL0_OPMODE, UKE_CAMCC_PLL0_OPMODE_STANDBY);
    UkeCamBarrier();

    /* Exact ClockDxe_rev57 (0x15CB0) & camcc-cliffs.ko (cam_cc_pll0_config) values */
    UkeCamWr32(b, UKE_CAMCC_PLL0_CONFIG_CTL,    UKE_CAMCC_PLL0_CFG_CTL_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_CONFIG_CTL_U,  UKE_CAMCC_PLL0_CFG_CTL_U_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_CONFIG_CTL_U1, UKE_CAMCC_PLL0_CFG_CTL_U1_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_CONFIG_CTL_U2, UKE_CAMCC_PLL0_CFG_CTL_U2_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_TEST_CTL,      UKE_CAMCC_PLL0_TEST_CTL_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_TEST_CTL_U,    UKE_CAMCC_PLL0_TEST_CTL_U_VAL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_TEST_CTL_U1,   UKE_CAMCC_PLL0_TEST_CTL_U1_VAL);

    UkeCamWr32(b, UKE_CAMCC_PLL0_L_VAL,         UKE_CAMCC_PLL0_L_CFG);
    UkeCamWr32(b, UKE_CAMCC_PLL0_ALPHA_VAL,     UKE_CAMCC_PLL0_ALPHA_CFG);
    UkeCamWr32(b, UKE_CAMCC_PLL0_USER_CTL,      UKE_CAMCC_PLL0_USER_CTL_CFG);
    UkeCamWr32(b, UKE_CAMCC_PLL0_USER_CTL_U,    UKE_CAMCC_PLL0_USER_CTL_U_CFG);
    UkeCamBarrier();

    /* Matches ClockDxe_rev57 0x104D4: BYPASSNL -> RESET_N -> OPMODE=RUN -> poll LOCK_DET -> OUTCTRL */
    mode = UkeCamRd32(b, UKE_CAMCC_PLL0_MODE);
    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode | UKE_CAMCC_PLL0_MODE_BYPASSNL);
    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode | UKE_CAMCC_PLL0_MODE_BYPASSNL | UKE_CAMCC_PLL0_MODE_RESET_N);
    UkeCamWr32(b, UKE_CAMCC_PLL0_OPMODE, UKE_CAMCC_PLL0_OPMODE_RUN);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        mode = UkeCamRd32(b, UKE_CAMCC_PLL0_MODE);
        if ((mode & UKE_CAMCC_PLL0_MODE_LOCK_DET) != 0U) {
            break;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            UkeCamWr32(b, UKE_CAMCC_PLL0_OPMODE, UKE_CAMCC_PLL0_OPMODE_STANDBY);
            UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode & ~(UKE_CAMCC_PLL0_MODE_OUTCTRL |
                                                        UKE_CAMCC_PLL0_MODE_RESET_N |
                                                        UKE_CAMCC_PLL0_MODE_BYPASSNL));
            return UKE_CAM_HW_ERR_PLL_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }

    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode | UKE_CAMCC_PLL0_MODE_OUTCTRL);
    UkeCamBarrier();
    *outWeEnabled = 1U;
    return UKE_CAM_HW_OK;
}

static void UkeCamPll0Disable(UKE_CAM_HW_CTX *ctx)
{
    volatile uke_u8 *b = ctx->Mmio.CamCcBase;
    uke_u32 mode = UkeCamRd32(b, UKE_CAMCC_PLL0_MODE);
    uke_u64 dummy = 0ULL;

    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode & ~UKE_CAMCC_PLL0_MODE_OUTCTRL);
    UkeCamDelay(ctx, 5U, &dummy);
    UkeCamWr32(b, UKE_CAMCC_PLL0_OPMODE, UKE_CAMCC_PLL0_OPMODE_STANDBY);
    UkeCamWr32(b, UKE_CAMCC_PLL0_MODE, mode & ~(UKE_CAMCC_PLL0_MODE_OUTCTRL |
                                                UKE_CAMCC_PLL0_MODE_RESET_N |
                                                UKE_CAMCC_PLL0_MODE_BYPASSNL));
    UkeCamBarrier();
}

/* =========================================================================
 * CCI0 Master 1 Queue 1 Polled I2C Engine (100 kHz Standard Mode @ 37.5 MHz)
 * ========================================================================= */

static void UkeCamCciClearIrqs(volatile uke_u8 *cciBase)
{
    UkeCamWr32(cciBase, UKE_CCI_IRQ_CLEAR_0, 0xFFFFFFFFU);
    UkeCamWr32(cciBase, UKE_CCI_IRQ_CLEAR_1, 0xFFFFFFFFU);
    UkeCamWr32(cciBase, UKE_CCI_IRQ_GLOBAL_CLEAR, 1U);
    UkeCamBarrier();
}

static uke_u32 UkeCamCciWaitIrq0(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 waitMask,
    uke_u32 *outIrq0
)
{
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CCI_TIMEOUT_MS * 1000ULL);
    uke_u32 irq0 = 0U;

    for (;;) {
        irq0 = UkeCamRd32(ctx->Mmio.CciBase, UKE_CCI_IRQ_STATUS_0);
        if (irq0 == 0xFFFFFFFFU) {
            *outIrq0 = irq0;
            return UKE_CAM_HW_ERR_CCI_BUS_ERROR;
        }
        if ((irq0 & waitMask) != 0U) {
            *outIrq0 = irq0;
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            *outIrq0 = irq0;
            return UKE_CAM_HW_ERR_CCI_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_CCI_POLL_STEP_US, &fallbackUs);
    }
}

static uke_u32 UkeCamCciSoftReset(UKE_CAM_HW_CTX *ctx, int fullReset, uke_u32 *outIrq0)
{
    volatile uke_u8 *cci = ctx->Mmio.CciBase;
    uke_u32 err;

    /* Polled mode: keep GIC IRQ outputs masked to avoid unhandled IRQ storms */
    UkeCamWr32(cci, UKE_CCI_IRQ_MASK_0, 0U);
    UkeCamWr32(cci, UKE_CCI_IRQ_MASK_1, 0U);
    UkeCamCciClearIrqs(cci);

    if (fullReset) {
        UkeCamWr32(cci, UKE_CCI_RESET_CMD, UKE_CCI_RESET_ALL_RMSK);
        UkeCamWr32(cci, UKE_CCI_RESET_CMD, 1U);
    } else {
        UkeCamWr32(cci, UKE_CCI_RESET_CMD, UkeCamCciResetMask(g_UkeCamRear.CciMaster));
    }
    UkeCamBarrier();

    err = UkeCamCciWaitIrq0(ctx, UKE_CCI_IRQ_RST_DONE_ACK, outIrq0);
    UkeCamCciClearIrqs(cci);
    return (err == UKE_CAM_HW_OK) ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_CCI_RESET_TIMEOUT;
}

static void UkeCamCciProgramM1StdTiming(volatile uke_u8 *cciBase)
{
    uke_u8 m = g_UkeCamRear.CciMaster;
    const UKE_CCI_TIMING *t = &g_UkeCciStdTiming;

    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_SCL_CTL),
               ((uke_u32)t->Thigh << 16U) | (uke_u32)t->Tlow);
    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_SDA_CTL_0),
               ((uke_u32)t->TsuSto << 16U) | (uke_u32)t->TsuSta);
    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_SDA_CTL_1),
               ((uke_u32)t->ThdDat << 16U) | (uke_u32)t->ThdSta);
    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_SDA_CTL_2),
               (uke_u32)t->Tbuf);
    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_MISC_CTL),
               ((uke_u32)t->SclStretchEn << 8U) | ((uke_u32)t->TrdHld << 4U) | (uke_u32)t->Tsp);
    UkeCamWr32(cciBase, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_RD_THRESH),
               UKE_CCI_RD_THRESH_VAL);
    UkeCamBarrier();
}

static uke_u32 UkeCamCciRead3OnM1Q1(
    UKE_CAM_HW_CTX *ctx,
    uke_u8 sid7,
    uke_u16 reg16,
    UKE_CAM_REAR_PROBE_RESULT *res,
    int *outGotNack
)
{
    volatile uke_u8 *cci = ctx->Mmio.CciBase;
    uke_u8 m = g_UkeCamRear.CciMaster;
    uke_u8 q = UKE_CCI_READ_QUEUE_DEFAULT;
    UKE_CCI_SEQ seq;
    uke_u32 i;
    uke_u32 irq0 = 0U;
    uke_u32 err;
    uke_u32 rdDone = UkeCamCciRdDoneIrq(m);
    uke_u32 errMask = UkeCamCciErrorIrq(m);
    uke_u32 nackBit = UkeCamCciNackIrq(m, q);

    *outGotNack = 0;
    if (!UkeCamBuildRead16WithSid(sid7, reg16, g_UkeCamRear.IdLen, &seq)) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }

    UkeCamCciClearIrqs(cci);
    for (i = 0U; i < seq.Count; ++i) {
        UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_LOAD_DATA), seq.Words[i]);
    }
    UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_EXEC_WORDS), seq.Count);
    UkeCamWr32(cci, UKE_CCI_QUEUE_START, UkeCamCciQueueStartBit(m, q));
    UkeCamBarrier();

    err = UkeCamCciWaitIrq0(ctx, rdDone | errMask, &irq0);
    UkeCamCciClearIrqs(cci);
    res->CciIrqStatus = irq0;

    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    if ((irq0 & errMask) != 0U) {
        if ((irq0 & nackBit) != 0U) {
            *outGotNack = 1;
            return UKE_CAM_HW_ERR_CCI_NACK;
        }
        return UKE_CAM_HW_ERR_CCI_BUS_ERROR;
    }
    if ((irq0 & rdDone) == 0U) {
        return UKE_CAM_HW_ERR_CCI_TIMEOUT;
    }

    res->CciReadLevel = UkeCamRd32(cci, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_READ_BUF_LEVEL));
    if (res->CciReadLevel == 0U || res->CciReadLevel > 4U) {
        return UKE_CAM_HW_ERR_CCI_BAD_LEVEL;
    }

    res->RawWord0 = UkeCamRd32(cci, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_READ_DATA));
    {
        uke_u8 sidEcho = 0U;
        uke_u8 idBytes[3] = { 0U, 0U, 0U };
        UkeCamUnpackCciRead3(res->RawWord0, &sidEcho, idBytes);
        res->SidUsed = sid7;
        res->SidEcho = sidEcho;
        res->SensId  = UkeCamIdValue(idBytes, 3U);
        res->IdMatch = UkeCamCheckChipId(&g_UkeCamRear, idBytes, 3U) ? 1U : 0U;
    }
    return (res->IdMatch != 0U) ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_ID_MISMATCH;
}

uke_u32 UkeCamHwCciResetAndReadOv13b10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_REAR_PROBE_RESULT *res
)
{
    uke_u32 cciVer;
    uke_u32 rstIrq = 0U;
    uke_u32 err;
    const uke_u8 sids[2] = { g_UkeCamRear.Addr7, g_UkeCamRear.AltAddr7 };
    uke_u32 attempt;

    if (ctx == 0 || res == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    if (ctx->Mmio.CciBase == 0 || ctx->Mmio.CciSize < UKE_CAM_CCI0_SIZE) {
        res->HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
        res->LastStep = 60U;
        return res->HwError;
    }

    cciVer = UkeCamRd32(ctx->Mmio.CciBase, UKE_CCI_HW_VERSION);
    res->CciVersion = cciVer;
    if (cciVer == 0U || cciVer == 0xFFFFFFFFU) {
        res->HwError  = UKE_CAM_HW_ERR_CCI_BAD_VERSION;
        res->LastStep = 61U;
        return res->HwError;
    }

    err = UkeCamCciSoftReset(ctx, 1, &rstIrq);
    res->CciIrqStatus = rstIrq;
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 62U;
        return err;
    }

    UkeCamCciProgramM1StdTiming(ctx->Mmio.CciBase);

    for (attempt = 0U; attempt < 2U; ++attempt) {
        int gotNack = 0;
        if (sids[attempt] == 0U) {
            break;
        }
        if (attempt > 0U) {
            uke_u32 r2 = 0U;
            err = UkeCamCciSoftReset(ctx, 0, &r2);
            res->CciIrqStatus = r2;
            if (err != UKE_CAM_HW_OK) {
                res->HwError  = err;
                res->LastStep = 63U;
                return err;
            }
            UkeCamCciProgramM1StdTiming(ctx->Mmio.CciBase);
        }
        err = UkeCamCciRead3OnM1Q1(ctx, sids[attempt], g_UkeCamRear.IdReg, res, &gotNack);
        if (err == UKE_CAM_HW_OK) {
            res->HwError  = UKE_CAM_HW_OK;
            res->LastStep = 0U;
            return UKE_CAM_HW_OK;
        }
        /* Only fall back to alt SID 0x36 on I2C NACK */
        if (!gotNack) {
            break;
        }
    }

    res->HwError  = err;
    res->LastStep = 64U;
    return err;
}

/* =========================================================================
 * Complete Atomic Rear OV13B10 Bring-Up -> READ_ID -> Reverse Unwind
 * ========================================================================= */

uke_u32 UkeCamHwProbeRearOv13b10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_REAR_PROBE_RESULT *res
)
{
    uke_u32 err = UKE_CAM_HW_OK;
    uke_u32 railEnMask = 0U;      /* all rails voted ON (for telemetry) */
    uke_u32 railDedicatedMask = 0U; /* ONLY dedicated rails R1/R2/R4 to unwind */
    uke_u32 clkEnMask = 0U;
    uke_u32 pinMask = 0U;
    uke_u32 gccAhbWasOn = 0U;
    uke_u32 gdscWasOn = 0U;
    uke_u32 pll0WeEnabled = 0U;
    uke_u32 unwOk = 1U;
    uke_u32 i;
    uke_u64 dummyUs = 0ULL;

    if (ctx == 0 || res == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamZeroMem(res, (uke_u32)sizeof(*res));

    if (ctx->Mmio.CmdDbBase == 0 || ctx->Mmio.RscBase == 0 ||
        ctx->Mmio.GccCamPageBase == 0 || ctx->Mmio.CamCcBase == 0 ||
        ctx->Mmio.TlmmBase == 0 || ctx->Mmio.CciBase == 0) {
        res->HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
        res->LastStep = 1U;
        return res->HwError;
    }

    /* Stage 1: Resolve CmdDb entries if not already done */
    if (ctx->CmdDbResolved == 0U) {
        err = UkeCamHwResolveCmdDb(ctx);
        if (err != UKE_CAM_HW_OK) {
            res->HwError  = err;
            res->LastStep = 10U;
            return err;
        }
    }

    /* Stage 2: Drive GPIO14 (RESET) & GPIO79 (VANA) LOW before powering rails */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 20U;
        goto unwind;
    }
    pinMask |= UKE_CAM_PIN_BIT_RST;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_WIDE, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 21U;
        goto unwind;
    }
    pinMask |= UKE_CAM_PIN_BIT_AVDD;

    /* Stage 3: Enable 5 rear-camera VRM rails in live-proven order */
    for (i = 0U; i < UKE_CAM_REAR_RAIL_COUNT; ++i) {
        err = UkeCamHwVoteVrmRail(ctx, i, 1U);
        if (err != UKE_CAM_HW_OK) {
            res->HwError  = err;
            res->LastStep = 30U + i;
            goto unwind;
        }
        railEnMask |= (1U << i);
        if (g_UkeCamRearVrmRails[i].Dedicated != 0U) {
            railDedicatedMask |= (1U << i);
        }
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_RAILS_US, &dummyUs);

    /* Stage 4: Enable GPIO79 VANA (2.8V external LDO) + 1 ms ramp */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_WIDE, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 36U;
        goto unwind;
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_VANA_RAMP_US, &dummyUs);

    /* Stage 5: CRITICAL DISPLAY FLOOR - Pin mmcx.lvl & mxc.lvl to NOM BEFORE GDSC! */
    err = UkeCamHwPinMmCxFloor(ctx);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 38U;
        goto unwind;
    }

    /* Stage 6: Enable clocks in exact proven order */
    /* 6.1 gcc_camera_ahb_clk (0x00126004) */
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF, 0, &gccAhbWasOn);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 40U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_GCC_AHB;

    /* 6.2 cam_cc_titan_top_gdsc (0x0ADF32BC / CFG 0x0ADF32C0) */
    {
        uke_u32 preGdsc = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_GDSCR);
        uke_u32 preCfg  = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_CFG_GDSCR);
        gdscWasOn = ((preGdsc & UKE_CAMCC_GDSC_SW_COLLAPSE) == 0U &&
                     UkeCamTitanGdscIsOn(preGdsc, preCfg)) ? 1U : 0U;
    }
    err = UkeCamTitanGdscEnable(ctx, &res->GdscStatus);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 41U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_TITAN_GDSC;

    /* 6.3 cam_cc_pll0 (Lucid OLE 1200 MHz, out_even = 600 MHz) */
    err = UkeCamPll0Enable(ctx, &pll0WeEnabled);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 42U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_PLL0;

    /* 6.4 cam_cc_slow_ahb_clk_src (19.2 MHz XO) + cam_cc_cpas_ahb_clk */
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_SLOW_AHB_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 0);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_AHB_CBCR, 0, 0);
    }
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 43U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_CPAS_AHB;

    /* 6.5 cam_cc_core_ahb_clk (BRANCH_HALT_DELAY) */
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CORE_AHB_CBCR, 1, 0);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 44U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_CORE_AHB;

    /* 6.6 cam_cc_fast_ahb_clk_src (19.2 MHz XO) + cam_cc_cpas_fast_ahb_clk */
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_FAST_AHB_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 0);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_FAST_AHB_CBCR, 0, 0);
    }
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 45U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_CPAS_FAST_AHB;

    /* 6.7 cam_cc_cci_0_clk_src (37.5 MHz = PLL0_OUT_EVEN / 16) + cam_cc_cci_0_clk */
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_CCI_0_CMD_RCGR, UKE_CAMCC_RCG_CFG_CCI0_37P5, 1);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CCI_0_CBCR, 0, 0);
    }
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 46U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_CCI0;

    /* 6.8 cam_cc_mclk0_clk_src (19.2 MHz bi_tcxo) + cam_cc_mclk0_clk */
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_MCLK0_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 1);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK0_CBCR, 0, 0);
    }
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 47U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_CLK_BIT_MCLK0;

    /* Stage 7: Configure MCLK0 (GPIO64), CCI0 M1 SDA (GPIO72), SCL (GPIO73), deassert RESET (GPIO14) */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK0, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 1U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 50U;
        goto unwind;
    }
    pinMask |= UKE_CAM_PIN_BIT_MCLK0;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SDA1, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 51U;
        goto unwind;
    }
    pinMask |= UKE_CAM_PIN_BIT_SDA1;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SCL1, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 52U;
        goto unwind;
    }
    pinMask |= UKE_CAM_PIN_BIT_SCL1;

    UkeCamDelay(ctx, UKE_CAM_DELAY_MCLK_SETTLE_US, &dummyUs);

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 53U;
        goto unwind;
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_RST_SETTLE_US, &dummyUs);

    /* Stage 8: CCI0 HW_VERSION + Soft Reset + M1 Q1 OV13B10 READ_ID */
    err = UkeCamHwCciResetAndReadOv13b10(ctx, res);

unwind:
    res->RailEnMask = railEnMask;
    res->ClkEnMask  = clkEnMask;
    res->PinMask    = pinMask;

    /* Unwind Stage A: Pins in reverse (RESET LOW -> VANA LOW -> SCL1/SDA1/MCLK0 suspend) */
    if ((pinMask & UKE_CAM_PIN_BIT_RST) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_PIN_BIT_AVDD) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_WIDE, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_PIN_BIT_SCL1) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SCL1, 1U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_PIN_BIT_SDA1) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SDA1, 1U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_PIN_BIT_MCLK0) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK0, 1U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }

    /* Unwind Stage B: Clocks in strict reverse order */
    if ((clkEnMask & UKE_CAM_CLK_BIT_MCLK0) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK0_CBCR);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_CCI0) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CCI_0_CBCR);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_CPAS_FAST_AHB) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_FAST_AHB_CBCR);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_CORE_AHB) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CORE_AHB_CBCR);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_CPAS_AHB) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_AHB_CBCR);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_PLL0) != 0U && pll0WeEnabled != 0U) {
        UkeCamPll0Disable(ctx);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_TITAN_GDSC) != 0U && gdscWasOn == 0U) {
        UkeCamTitanGdscDisable(ctx);
    }
    if ((clkEnMask & UKE_CAM_CLK_BIT_GCC_AHB) != 0U && gccAhbWasOn == 0U) {
        UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF);
    }

    /*
     * Unwind Stage C: Dedicated VRM rails ONLY in reverse order (R4 ldob14 -> R2 ldoe6 -> R1 ldob20).
     * Shared rails R5 (bobb1) and R3 (smpb2) are NEVER voted EN=0.
     * MMCX/MXC NOM floor is NEVER dropped (Display safety).
     */
    for (i = UKE_CAM_REAR_RAIL_COUNT; i > 0U; --i) {
        uke_u32 idx = i - 1U;
        if ((railDedicatedMask & (1U << idx)) == 0U) {
            continue;
        }
        if (UkeCamHwVoteVrmRail(ctx, idx, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }

    res->UnwindOk = unwOk;
    return err;
}

/* =========================================================================
 * Front OV08D10: apps_smmu (0x15000000) Temporary Stage-1-Off Bypass
 * ========================================================================= */

typedef struct _UKE_CAM_SMMU_BYPASS {
    uke_u32 Configured;
    uke_u32 OwnedSlot;
    uke_u32 Slot;
    uke_u32 Bank;
    uke_u32 PageSize;
    uke_u32 GlobalSize;
} UKE_CAM_SMMU_BYPASS;

static uke_u32 UkeCamSmmuConfigureBypassEx(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 sid,
    uke_u32 sidMask,
    UKE_CAM_SMMU_BYPASS *outCtx
)
{
    volatile uke_u8 *smmu = ctx->Mmio.SmmuBase;
    volatile uke_u8 *gr1;
    volatile uke_u8 *cb;
    uke_u32 idr0;
    uke_u32 idr1;
    uke_u32 numSmrg;
    uke_u32 numCb;
    uke_u32 pageSize;
    uke_u32 numPageNdxb;
    uke_u32 globalSize;
    uke_u32 slot = UKE_CAM_SMMU_INVALID_IDX;
    uke_u32 existing = UKE_CAM_SMMU_INVALID_IDX;
    uke_u32 existingBank = UKE_CAM_SMMU_INVALID_IDX;
    uke_u32 bank = UKE_CAM_SMMU_INVALID_IDX;
    uke_u32 smrWant = UKE_CAM_SMMU_SMR_VALID |
                      ((sidMask & UKE_CAM_SMMU_SMR_ID_MASK) << 16U) |
                      (sid & UKE_CAM_SMMU_SMR_ID_MASK);
    uke_u8  usedCb[128];
    uke_u32 i;

    UkeCamZeroMem(outCtx, (uke_u32)sizeof(*outCtx));
    outCtx->Slot = UKE_CAM_SMMU_INVALID_IDX;
    outCtx->Bank = UKE_CAM_SMMU_INVALID_IDX;

    if (smmu == 0 || ctx->Mmio.SmmuSize < 0x2000U) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }

    idr0 = UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_IDR0);
    idr1 = UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_IDR1);
    if (idr0 == 0U || idr0 == 0xFFFFFFFFU || idr1 == 0U || idr1 == 0xFFFFFFFFU) {
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    numSmrg     = idr0 & 0xFFU;
    numCb       = idr1 & 0xFFU;
    pageSize    = ((idr1 >> 31U) & 1U) ? 0x10000U : 0x1000U;
    numPageNdxb = (idr1 >> 28U) & 7U;
    if (numSmrg == 0U || numSmrg > 128U || numCb == 0U || numCb > 128U || numPageNdxb > 6U) {
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    globalSize = pageSize << (numPageNdxb + 1U);
    if ((uke_u64)globalSize + ((uke_u64)numCb * (uke_u64)pageSize) > (uke_u64)ctx->Mmio.SmmuSize) {
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    UkeCamZeroMem(usedCb, (uke_u32)sizeof(usedCb));
    for (i = 0U; i < numSmrg; ++i) {
        uke_u32 smr = UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_SMR_BASE + (i * 4U));
        if ((smr & UKE_CAM_SMMU_SMR_VALID) != 0U) {
            uke_u32 s2cr = UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + (i * 4U));
            if (((s2cr >> 16U) & 0x3U) == 0U) {
                uke_u32 cbIdx = s2cr & 0xFFU;
                if (cbIdx < 128U) {
                    usedCb[cbIdx] = 1U;
                }
            }
            if ((smr & UKE_CAM_SMMU_SMR_ID_MASK) == (sid & UKE_CAM_SMMU_SMR_ID_MASK) &&
                ((smr >> 16U) & UKE_CAM_SMMU_SMR_ID_MASK) == (sidMask & UKE_CAM_SMMU_SMR_ID_MASK)) {
                existing = i;
                existingBank = s2cr & 0xFFU;
            }
        } else {
            /* Pick highest free SMR slot (leaves low Display/WPSS slots untouched) */
            slot = i;
        }
    }

    if (existing != UKE_CAM_SMMU_INVALID_IDX) {
        /* Pre-existing valid SMR for SID 0x423: reuse without mutating or tearing down */
        outCtx->Configured = 1U;
        outCtx->OwnedSlot  = 0U;
        outCtx->Slot       = existing;
        outCtx->Bank       = existingBank;
        outCtx->PageSize   = pageSize;
        outCtx->GlobalSize = globalSize;
        return UKE_CAM_HW_OK;
    }
    if (slot == UKE_CAM_SMMU_INVALID_IDX) {
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    /* Pick highest free CB bank (unused by any valid S2CR AND SCTLR.M == 0; never CB 0) */
    for (i = numCb; i > 1U; --i) {
        uke_u32 cand = i - 1U;
        uke_u32 sctlr;
        if (usedCb[cand] != 0U) {
            continue;
        }
        sctlr = UkeCamRd32(smmu + globalSize + (cand * pageSize), UKE_CAM_SMMU_CB_SCTLR);
        if ((sctlr & 1U) == 0U) {
            bank = cand;
            break;
        }
    }
    if (bank == UKE_CAM_SMMU_INVALID_IDX) {
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    gr1 = smmu + pageSize;
    cb  = smmu + globalSize + (bank * pageSize);

    /*
     * hyp.img EL2-safe programming order (matching live-proven uke_qup_spi & uke_wpss_smmu):
     *   1. CB[bank].SCTLR=0 (Stage-1 OFF identity pass-through), FSR=0xFFFFFFFF
     *   2. GR1.CBA2R[bank]=VA64, GR1.CBAR[bank]=TYPE=1 (EL2 upgrades to TYPE=3)
     *   3. GR0.S2CR[slot]=TYPE=0 TRANSLATION -> bank (NEVER TYPE=1 Bypass!)
     *   4. GR0.SMR[slot]=VALID | SID LAST
     */
    UkeCamWr32(cb, UKE_CAM_SMMU_CB_SCTLR, 0U);
    UkeCamWr32(cb, UKE_CAM_SMMU_CB_FSR, 0xFFFFFFFFU);
    UkeCamDsbSy();

    UkeCamWr32(gr1, UKE_CAM_SMMU_GR1_CBA2R_BASE + (bank * 4U), UKE_CAM_SMMU_CBA2R_VA64);
    UkeCamWr32(gr1, UKE_CAM_SMMU_GR1_CBAR_BASE  + (bank * 4U), UKE_CAM_SMMU_CBAR_S1_BYPASS);
    UkeCamDsbSy();

    UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + (slot * 4U),
               UKE_CAM_SMMU_S2CR_TYPE_TRANS | (bank & 0xFFU));
    UkeCamDsbSy();

    UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + (slot * 4U), smrWant);
    UkeCamDsbSy();

    if (UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_SMR_BASE + (slot * 4U)) != smrWant ||
        (UkeCamRd32(smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + (slot * 4U)) & 0x000300FFU) != (bank & 0xFFU) ||
        (UkeCamRd32(cb, UKE_CAM_SMMU_CB_SCTLR) & 1U) != 0U) {
        UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + (slot * 4U), UKE_CAM_SMMU_S2CR_TYPE_FAULT);
        UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + (slot * 4U), 0U);
        UkeCamWr32(gr1,  UKE_CAM_SMMU_GR1_CBA2R_BASE + (bank * 4U), 0U);
        UkeCamDsbSy();
        return UKE_CAM_HW_ERR_SMMU_CONFIG;
    }

    outCtx->Configured = 1U;
    outCtx->OwnedSlot  = 1U;
    outCtx->Slot       = slot;
    outCtx->Bank       = bank;
    outCtx->PageSize   = pageSize;
    outCtx->GlobalSize = globalSize;
    return UKE_CAM_HW_OK;
}

static uke_u32 UkeCamSmmuConfigureBypass(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 sid,
    UKE_CAM_SMMU_BYPASS *outCtx
)
{
    return UkeCamSmmuConfigureBypassEx(ctx, sid, 0U, outCtx);
}

static void UkeCamSmmuReleaseBypass(UKE_CAM_HW_CTX *ctx, UKE_CAM_SMMU_BYPASS *smmuCtx)
{
    if (smmuCtx != 0 && smmuCtx->Configured != 0U && smmuCtx->OwnedSlot != 0U &&
        ctx != 0 && ctx->Mmio.SmmuBase != 0 && smmuCtx->Slot < 128U) {
        volatile uke_u8 *smmu = ctx->Mmio.SmmuBase;
        /*
         * Clean EL2-safe teardown (matching uke_wpss_smmu):
         *   S2CR=TYPE=2 FAULT -> SMR=0 -> CBA2R=0.
         *   NEVER write CBAR=0 (EL2 rejects CBAR writes with TYPE != 1).
         */
        UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + (smmuCtx->Slot * 4U),
                   UKE_CAM_SMMU_S2CR_TYPE_FAULT);
        UkeCamWr32(smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + (smmuCtx->Slot * 4U), 0U);
        if (smmuCtx->Bank < 128U && smmuCtx->PageSize != 0U &&
            ((uke_u64)smmuCtx->PageSize + UKE_CAM_SMMU_GR1_CBA2R_BASE + ((uke_u64)smmuCtx->Bank * 4ULL) + 4ULL)
                <= (uke_u64)ctx->Mmio.SmmuSize) {
            volatile uke_u8 *gr1 = smmu + smmuCtx->PageSize;
            UkeCamWr32(gr1, UKE_CAM_SMMU_GR1_CBA2R_BASE + (smmuCtx->Bank * 4U), 0U);
        }
        UkeCamDsbSy();
    }
    if (smmuCtx != 0) {
        smmuCtx->Configured = 0U;
        smmuCtx->OwnedSlot  = 0U;
    }
}

/* =========================================================================
 * Front OV08D10: GCC QUPv3_1 Clocks (wasOn-safe APCS Vote2 + RCG2)
 * ========================================================================= */

typedef struct _UKE_CAM_QUP1_CLK_STATE {
    uke_u32 VoteBefore;
    uke_u32 WeVotedBits;
    uke_u32 Voted;
} UKE_CAM_QUP1_CLK_STATE;

static int UkeCamGccBranchReady(uke_u32 cbcrVal, int allowHwCtl)
{
    if ((cbcrVal & UKE_GCC_CBCR_CLK_OFF) == 0U) {
        return 1;
    }
    if (allowHwCtl != 0 && (cbcrVal & UKE_GCC_CBCR_HW_CTL) != 0U) {
        return 1;
    }
    return 0;
}

static uke_u32 UkeCamQup1ClocksEnable(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_QUP1_CLK_STATE *st,
    uke_u32 *ioClkEnMask
)
{
    volatile uke_u8 *gccS0   = ctx->Mmio.GccQup1S0PageBase;
    volatile uke_u8 *gccWrap = ctx->Mmio.GccQup1WrapPageBase;
    volatile uke_u8 *gccVote = ctx->Mmio.GccVotePageBase;
    uke_u32 voteBefore;
    uke_u32 dfsCtrl;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    UkeCamZeroMem(st, (uke_u32)sizeof(*st));
    if (gccS0 == 0 || gccWrap == 0 || gccVote == 0 ||
        ctx->Mmio.GccQup1S0PageSize < UKE_CAM_GCC_QUP1_S0_PAGE_SIZE ||
        ctx->Mmio.GccQup1WrapPageSize < UKE_CAM_GCC_QUP1_WR_PAGE_SIZE ||
        ctx->Mmio.GccVotePageSize < UKE_CAM_GCC_VOTE_PAGE_SIZE) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }

    voteBefore = UkeCamRd32(gccVote, UKE_GCC_APCS_VOTE2_OFF);
    st->VoteBefore  = voteBefore;
    st->WeVotedBits = UKE_GCC_QUP1_SE0_VOTE_MASK & ~voteBefore;

    /* Configure gcc_qupv3_wrap1_s0_clk_src to 19.2 MHz bi_tcxo when DFS is disabled */
    dfsCtrl = UkeCamRd32(gccS0, UKE_GCC_QUP1_S0_DFS_CTRL_OFF);
    if ((dfsCtrl & 1U) == 0U) {
        uke_u32 cfg;
        uke_u32 cmd;
        UkeCamWr32(gccS0, UKE_GCC_QUP1_S0_M_OFF, 0U);
        UkeCamWr32(gccS0, UKE_GCC_QUP1_S0_N_OFF, 0U);
        UkeCamWr32(gccS0, UKE_GCC_QUP1_S0_D_OFF, 0U);
        cfg = UkeCamRd32(gccS0, UKE_GCC_QUP1_S0_CFG_RCGR_OFF);
        cfg = (cfg & ~UKE_GCC_CFG_RCGR_RATE_MASK) | 1U; /* src=0 (bi_tcxo), hid_div=1 (19.2 MHz) */
        UkeCamWr32(gccS0, UKE_GCC_QUP1_S0_CFG_RCGR_OFF, cfg);
        UkeCamBarrier();

        cmd = UkeCamRd32(gccS0, UKE_GCC_QUP1_S0_CMD_RCGR_OFF);
        UkeCamWr32(gccS0, UKE_GCC_QUP1_S0_CMD_RCGR_OFF, cmd | 1U);
        UkeCamBarrier();

        deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
        for (;;) {
            cmd = UkeCamRd32(gccS0, UKE_GCC_QUP1_S0_CMD_RCGR_OFF);
            if ((cmd & 1U) == 0U) {
                break;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                return UKE_CAM_HW_ERR_CLK_TIMEOUT;
            }
            UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
        }
    }

    /* Vote wrap1 + S0 bits in GCC_APCS_CLOCK_BRANCH_ENA_VOTE_2 (0x00152010) */
    if (st->WeVotedBits != 0U) {
        UkeCamWr32(gccVote, UKE_GCC_APCS_VOTE2_OFF, voteBefore | UKE_GCC_QUP1_SE0_VOTE_MASK);
        UkeCamBarrier();
    }
    st->Voted = 1U;

    /* Poll all 5 QUPv3_1 CBCRs until ready */
    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        uke_u32 mAhb   = UkeCamRd32(gccWrap, UKE_GCC_QUP1_M_AHB_CBCR_OFF);
        uke_u32 sAhb   = UkeCamRd32(gccWrap, UKE_GCC_QUP1_S_AHB_CBCR_OFF);
        uke_u32 core2x = UkeCamRd32(gccWrap, UKE_GCC_QUP1_CORE_2X_CBCR_OFF);
        uke_u32 core   = UkeCamRd32(gccWrap, UKE_GCC_QUP1_CORE_CBCR_OFF);
        uke_u32 s0     = UkeCamRd32(gccS0,   UKE_GCC_QUP1_S0_CBCR_OFF);

        int mOk  = UkeCamGccBranchReady(mAhb,   1);
        int sOk  = UkeCamGccBranchReady(sAhb,   1);
        int c2Ok = UkeCamGccBranchReady(core2x, 0);
        int cOk  = UkeCamGccBranchReady(core,   0);
        int s0Ok = UkeCamGccBranchReady(s0,     0);

        if (mOk)  *ioClkEnMask |= UKE_CAM_FCLK_BIT_QUP1_M_AHB;
        if (sOk)  *ioClkEnMask |= UKE_CAM_FCLK_BIT_QUP1_S_AHB;
        if (c2Ok) *ioClkEnMask |= UKE_CAM_FCLK_BIT_QUP1_CORE_2X;
        if (cOk)  *ioClkEnMask |= UKE_CAM_FCLK_BIT_QUP1_CORE;
        if (s0Ok) *ioClkEnMask |= UKE_CAM_FCLK_BIT_QUP1_S0;

        if (mOk && sOk && c2Ok && cOk && s0Ok) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CLK_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
}

static void UkeCamQup1ClocksUnwind(
    UKE_CAM_HW_CTX *ctx,
    const UKE_CAM_QUP1_CLK_STATE *st,
    uke_u32 *outVoteAfter
)
{
    volatile uke_u8 *gccVote = ctx->Mmio.GccVotePageBase;
    uke_u32 voteCur;
    uke_u32 clearMask;

    if (gccVote == 0 || ctx->Mmio.GccVotePageSize < UKE_CAM_GCC_VOTE_PAGE_SIZE) {
        return;
    }

    voteCur = UkeCamRd32(gccVote, UKE_GCC_APCS_VOTE2_OFF);
    if (st->Voted != 0U && st->WeVotedBits != 0U) {
        clearMask = st->WeVotedBits;
        /*
         * HARD QUP1 CONCURRENCY GUARD:
         *   1. Never clear any bit that was already set in VoteBefore (wasOn preservation).
         *   2. If ANY other QUP1 SE (S1..S7, e.g., I2C9/I2CA/UART) is currently voted ON,
         *      NEVER clear shared wrapper bits 0..3 (core/s_ahb/m_ahb/core_2x)!
         */
        if ((voteCur & UKE_GCC_QUP1_OTHER_SE_MASK) != 0U) {
            clearMask &= ~UKE_GCC_QUP1_WRAP_VOTE_MASK;
        }
        if (clearMask != 0U) {
            UkeCamWr32(gccVote, UKE_GCC_APCS_VOTE2_OFF, voteCur & ~clearMask);
            voteCur = UkeCamRd32(gccVote, UKE_GCC_APCS_VOTE2_OFF);
            UkeCamBarrier();
        }
    }
    if (outVoteAfter != 0) {
        *outVoteAfter = voteCur;
    }
}

/* =========================================================================
 * Front OV08D10: QUPv3_1 SE0 GENI I2C (FIFO + SE_DMA @ 100 kHz Standard Mode)
 * ========================================================================= */

static void UkeCamGeniSeInit(volatile uke_u8 *seBase, uke_u32 useDma)
{
    UkeCamWr32(seBase, UKE_GENI_GSI_EVENT_EN, 0U);
    UkeCamWr32(seBase, UKE_GENI_SE_IRQ_EN, 0U);
    UkeCamWr32(seBase, UKE_GENI_M_IRQ_EN, 0U);
    UkeCamWr32(seBase, UKE_GENI_S_IRQ_EN, 0U);
    UkeCamWr32(seBase, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);

    UkeCamWr32(seBase, UKE_GENI_CGC_CTRL, UkeCamRd32(seBase, UKE_GENI_CGC_CTRL) | 0x7FU);
    UkeCamWr32(seBase, UKE_SE_DMA_GENERAL_CFG, UkeCamRd32(seBase, UKE_SE_DMA_GENERAL_CFG) | 0xFU);
    UkeCamWr32(seBase, UKE_GENI_OUTPUT_CTRL, 0x7FU);
    UkeCamWr32(seBase, UKE_GENI_FORCE_DEFAULT_REG, 1U);

    UkeCamWr32(seBase, UKE_GENI_TX_PACKING_CFG0, UKE_GENI_PACKING_8BIT_CFG0);
    UkeCamWr32(seBase, UKE_GENI_TX_PACKING_CFG1, UKE_GENI_PACKING_8BIT_CFG1);
    UkeCamWr32(seBase, UKE_GENI_RX_PACKING_CFG0, UKE_GENI_PACKING_8BIT_CFG0);
    UkeCamWr32(seBase, UKE_GENI_RX_PACKING_CFG1, UKE_GENI_PACKING_8BIT_CFG1);

    UkeCamWr32(seBase, UKE_GENI_CLK_SEL, 0U);
    UkeCamWr32(seBase, UKE_GENI_SER_M_CLK_CFG, UKE_GENI_I2C_100K_SER_CLK_CFG);
    UkeCamWr32(seBase, UKE_I2C_SCL_COUNTERS, UKE_GENI_I2C_100K_SCL_CNTRS);
    UkeCamWr32(seBase, UKE_GENI_DMA_MODE_EN, (useDma != 0U) ? 1U : 0U);
    UkeCamDsbSy();
}

static void UkeCamGeniCancelAndReset(UKE_CAM_HW_CTX *ctx, volatile uke_u8 *seBase, uke_u32 useDma)
{
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;
    int idle = 0;

    UkeCamWr32(seBase, UKE_GENI_TX_WATERMARK, 0U);
    UkeCamWr32(seBase, UKE_GENI_M_IRQ_CLEAR, UKE_GENI_M_IRQ_CMD_CANCEL | UKE_GENI_M_IRQ_CMD_ABORT);
    if ((UkeCamRd32(seBase, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) != 0U) {
        UkeCamWr32(seBase, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_CANCEL);
        UkeCamBarrier();
        deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 5000ULL;
        for (;;) {
            uke_u32 ms = UkeCamRd32(seBase, UKE_GENI_M_IRQ_STATUS);
            if ((ms & UKE_GENI_M_IRQ_CMD_CANCEL) != 0U ||
                (UkeCamRd32(seBase, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                idle = 1;
                break;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                break;
            }
            UkeCamDelay(ctx, 25U, &fallbackUs);
        }
        if (!idle) {
            UkeCamWr32(seBase, UKE_GENI_M_CMD_CTRL_REG, UKE_GENI_M_CMD_ABORT);
            UkeCamBarrier();
            deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 5000ULL;
            for (;;) {
                uke_u32 ms = UkeCamRd32(seBase, UKE_GENI_M_IRQ_STATUS);
                if ((ms & UKE_GENI_M_IRQ_CMD_ABORT) != 0U ||
                    (UkeCamRd32(seBase, UKE_GENI_STATUS) & UKE_GENI_STATUS_M_ACTIVE) == 0U) {
                    break;
                }
                if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                    break;
                }
                UkeCamDelay(ctx, 25U, &fallbackUs);
            }
        }
    }

    if (useDma != 0U) {
        UkeCamWr32(seBase, UKE_SE_DMA_TX_FSM_RST, 1U);
        UkeCamWr32(seBase, UKE_SE_DMA_RX_FSM_RST, 1U);
        UkeCamBarrier();
        deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 5000ULL;
        for (;;) {
            uke_u32 ts = UkeCamRd32(seBase, UKE_SE_DMA_TX_IRQ_STAT);
            uke_u32 rs = UkeCamRd32(seBase, UKE_SE_DMA_RX_IRQ_STAT);
            if ((ts & UKE_SE_DMA_IRQ_RESET_DONE) != 0U &&
                (rs & UKE_SE_DMA_IRQ_RESET_DONE) != 0U) {
                break;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                break;
            }
            UkeCamDelay(ctx, 25U, &fallbackUs);
        }
    }

    UkeCamWr32(seBase, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);
    UkeCamBarrier();
}

static uke_u32 UkeCamGeniI2cSegment(
    UKE_CAM_HW_CTX *ctx,
    volatile uke_u8 *seBase,
    uke_u32 useDma,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u8 sid7,
    int isRead,
    int stretch,
    uke_u8 *buf,
    uke_u32 len,
    uke_u32 *outMStat,
    uke_u32 *outDmaStat,
    int *outGotNack
)
{
    uke_u32 mCmd0;
    uke_u32 mStat = 0U;
    uke_u32 dStat = 0U;
    int mDone = 0;
    int dDone = (useDma == 0U) ? 1 : 0;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;
    uke_u32 i;

    *outMStat   = 0U;
    *outDmaStat = 0U;
    *outGotNack = 0;

    if (len == 0U || len > 4U || (useDma != 0U && (dmaVa == 0 || dmaPa == 0ULL))) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }

    UkeCamWr32(seBase, UKE_GENI_M_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_GENI_S_IRQ_CLEAR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_TX_IRQ_CLR, 0xFFFFFFFFU);
    UkeCamWr32(seBase, UKE_SE_DMA_RX_IRQ_CLR, 0xFFFFFFFFU);

    if (isRead) {
        UkeCamWr32(seBase, UKE_I2C_TX_TRANS_LEN, 0U);
        UkeCamWr32(seBase, UKE_I2C_RX_TRANS_LEN, len);
        if (useDma == 0U) {
            UkeCamWr32(seBase, UKE_GENI_RX_WATERMARK, 0U);
            UkeCamWr32(seBase, UKE_GENI_TX_WATERMARK, 0U);
        } else {
            for (i = 0U; i < len; ++i) {
                dmaVa[i] = 0xA5U;
            }
            UkeCamDsbSy();
        }
    } else {
        UkeCamWr32(seBase, UKE_I2C_TX_TRANS_LEN, len);
        UkeCamWr32(seBase, UKE_I2C_RX_TRANS_LEN, 0U);
        if (useDma != 0U) {
            for (i = 0U; i < len; ++i) {
                dmaVa[i] = buf[i];
            }
            UkeCamDsbSy();
        }
    }

    mCmd0 = (((uke_u32)(isRead ? UKE_I2C_M_CMD_READ : UKE_I2C_M_CMD_WRITE)) << 27U) |
            (((uke_u32)sid7 & 0x7FU) << 9U) |
            (stretch ? UKE_I2C_M_PARAM_STRETCH : 0U);
    UkeCamWr32(seBase, UKE_GENI_M_CMD0, mCmd0);
    UkeCamDsbSy();

    if (useDma == 0U) {
        if (!isRead) {
            uke_u32 word = 0U;
            for (i = 0U; i < len; ++i) {
                word |= ((uke_u32)buf[i]) << (i * 8U);
            }
            UkeCamWr32(seBase, UKE_GENI_TX_FIFO0, word);
            UkeCamWr32(seBase, UKE_GENI_TX_WATERMARK, 0U);
            UkeCamBarrier();
        }
    } else {
        if (isRead) {
            UkeCamWr32(seBase, UKE_SE_DMA_RX_IRQ_EN_SET, UKE_SE_DMA_IRQ_EN_MASK);
            UkeCamWr32(seBase, UKE_SE_DMA_RX_PTR_L, (uke_u32)(dmaPa & 0xFFFFFFFFULL));
            UkeCamWr32(seBase, UKE_SE_DMA_RX_PTR_H, (uke_u32)(dmaPa >> 32U));
            UkeCamWr32(seBase, UKE_SE_DMA_RX_ATTR, 0U);
            UkeCamWr32(seBase, UKE_SE_DMA_RX_LEN, len);
        } else {
            UkeCamWr32(seBase, UKE_SE_DMA_TX_IRQ_EN_SET, UKE_SE_DMA_IRQ_EN_MASK);
            UkeCamWr32(seBase, UKE_SE_DMA_TX_PTR_L, (uke_u32)(dmaPa & 0xFFFFFFFFULL));
            UkeCamWr32(seBase, UKE_SE_DMA_TX_PTR_H, (uke_u32)(dmaPa >> 32U));
            UkeCamWr32(seBase, UKE_SE_DMA_TX_ATTR, UKE_SE_DMA_TX_ATTR_EOT_BUF);
            UkeCamWr32(seBase, UKE_SE_DMA_TX_LEN, len);
        }
        UkeCamDsbSy();
    }

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CCI_TIMEOUT_MS * 1000ULL);
    for (;;) {
        uke_u32 ms = UkeCamRd32(seBase, UKE_GENI_M_IRQ_STATUS);
        if (ms == 0xFFFFFFFFU) {
            mStat = ms;
            break;
        }
        if (ms != 0U) {
            mStat |= ms;
            UkeCamWr32(seBase, UKE_GENI_M_IRQ_CLEAR, ms);
        }
        if (useDma != 0U) {
            uke_u32 ds = UkeCamRd32(seBase, isRead ? UKE_SE_DMA_RX_IRQ_STAT : UKE_SE_DMA_TX_IRQ_STAT);
            if (ds == 0xFFFFFFFFU) {
                dStat = ds;
                break;
            }
            if (ds != 0U) {
                dStat |= ds;
                UkeCamWr32(seBase, isRead ? UKE_SE_DMA_RX_IRQ_CLR : UKE_SE_DMA_TX_IRQ_CLR, ds);
            }
            if ((dStat & (isRead ? UKE_SE_DMA_RX_ERR_MASK : UKE_SE_DMA_IRQ_SBE)) != 0U) {
                break;
            }
            if ((dStat & UKE_SE_DMA_IRQ_DONE) != 0U) {
                dDone = 1;
            }
        }
        if ((mStat & UKE_GENI_I2C_M_IRQ_ERR_MASK) != 0U) {
            break;
        }
        if ((mStat & UKE_GENI_M_IRQ_CMD_DONE) != 0U) {
            mDone = 1;
        }
        if (mDone && dDone) {
            break;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            break;
        }
        UkeCamDelay(ctx, UKE_CAM_CCI_POLL_STEP_US, &fallbackUs);
    }

    *outMStat   = mStat;
    *outDmaStat = dStat;
    *outGotNack = ((mStat & UKE_GENI_M_IRQ_GP_IRQ_1_NACK) != 0U) ? 1 : 0;

    if (mStat == 0xFFFFFFFFU || dStat == 0xFFFFFFFFU) {
        UkeCamGeniCancelAndReset(ctx, seBase, useDma);
        return UKE_CAM_HW_ERR_GENI_BUS_ERROR;
    }
    if ((mStat & UKE_GENI_M_IRQ_GP_IRQ_1_NACK) != 0U) {
        UkeCamGeniCancelAndReset(ctx, seBase, useDma);
        return UKE_CAM_HW_ERR_GENI_NACK;
    }
    if ((mStat & UKE_GENI_I2C_M_IRQ_ERR_MASK) != 0U) {
        UkeCamGeniCancelAndReset(ctx, seBase, useDma);
        return UKE_CAM_HW_ERR_GENI_BUS_ERROR;
    }
    if (useDma != 0U && (dStat & (isRead ? UKE_SE_DMA_RX_ERR_MASK : UKE_SE_DMA_IRQ_SBE)) != 0U) {
        UkeCamGeniCancelAndReset(ctx, seBase, useDma);
        return UKE_CAM_HW_ERR_GENI_DMA_ERROR;
    }
    if (!mDone || !dDone) {
        UkeCamGeniCancelAndReset(ctx, seBase, useDma);
        return UKE_CAM_HW_ERR_GENI_TIMEOUT;
    }

    if (isRead) {
        if (useDma == 0U) {
            uke_u32 rxSt = UkeCamRd32(seBase, UKE_GENI_RX_FIFO_STATUS);
            uke_u32 wc = rxSt & 0x01FFFFFFU;
            uke_u32 word;
            if (wc == 0U) {
                return UKE_CAM_HW_ERR_GENI_BUS_ERROR;
            }
            word = UkeCamRd32(seBase, UKE_GENI_RX_FIFO0);
            for (i = 0U; i < len; ++i) {
                buf[i] = (uke_u8)((word >> (i * 8U)) & 0xFFU);
            }
        } else {
            UkeCamDsbSy();
            for (i = 0U; i < len; ++i) {
                buf[i] = dmaVa[i];
            }
        }
    }

    return UKE_CAM_HW_OK;
}

uke_u32 UkeCamHwQup1ReadOv08d10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_FRONT_PROBE_RESULT *res
)
{
    volatile uke_u8 *seBase;
    UKE_CAM_SMMU_BYPASS smmuCtx;
    volatile uke_u8 *dmaVa = 0;
    uke_u64 dmaPa = 0ULL;
    uke_u32 fwRev;
    uke_u32 dmaIf;
    uke_u32 ios;
    uke_u32 proto;
    uke_u32 useDma;
    uke_u32 err = UKE_CAM_HW_OK;
    const uke_u8 sids[3] = {
        UKE_CAM_OV08D10_SID_PRIMARY,
        UKE_CAM_OV08D10_SID_ALT1,
        UKE_CAM_OV08D10_SID_ALT2
    };
    uke_u32 attempt;

    if (ctx == 0 || res == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamZeroMem(&smmuCtx, (uke_u32)sizeof(smmuCtx));
    res->SmmuSlot = UKE_CAM_SMMU_INVALID_IDX;
    res->SmmuBank = UKE_CAM_SMMU_INVALID_IDX;

    if (ctx->Mmio.Qup1Se0Base == 0 || ctx->Mmio.Qup1Se0Size < UKE_CAM_QUP1_SE0_SIZE) {
        res->HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
        res->LastStep = 60U;
        return res->HwError;
    }

    seBase = ctx->Mmio.Qup1Se0Base;
    fwRev  = UkeCamRd32(seBase, UKE_GENI_FW_REVISION_RO);
    dmaIf  = UkeCamRd32(seBase, UKE_GENI_DMA_IF_EN_RO);
    ios    = UkeCamRd32(seBase, UKE_GENI_IOS);
    proto  = (fwRev >> 8U) & 0xFFU;
    useDma = ((dmaIf & 1U) != 0U) ? 1U : 0U;

    res->GeniFwRev = fwRev;
    res->GeniDmaIf = dmaIf;
    res->GeniIos   = ios;

    if (fwRev == 0U || fwRev == 0xFFFFFFFFU || proto != UKE_GENI_PROTO_I2C) {
        res->HwError  = UKE_CAM_HW_ERR_GENI_BAD_PROTO;
        res->LastStep = 61U;
        return res->HwError;
    }

    if (useDma != 0U) {
        err = UkeCamSmmuConfigureBypass(ctx, UKE_CAM_QUP1_SMMU_SID, &smmuCtx);
        res->SmmuSlot  = smmuCtx.Slot;
        res->SmmuBank  = smmuCtx.Bank;
        res->SmmuOwned = smmuCtx.OwnedSlot;
        if (err != UKE_CAM_HW_OK) {
            res->HwError  = err;
            res->LastStep = 62U;
            return err;
        }
        if (ctx->Ops.AllocDmaPage == 0 ||
            !ctx->Ops.AllocDmaPage(ctx->Ops.UserCtx, UKE_CAM_GENI_DMA_PAGE_BYTES, &dmaVa, &dmaPa) ||
            dmaVa == 0 || dmaPa == 0ULL || dmaPa > 0xFFFFFFFFULL) {
            err = UKE_CAM_HW_ERR_DMA_ALLOC;
            res->HwError  = err;
            res->LastStep = 63U;
            goto cleanup;
        }
    }

    UkeCamGeniSeInit(seBase, useDma);

    for (attempt = 0U; attempt < 3U; ++attempt) {
        uke_u8 sid7 = sids[attempt];
        uke_u8 pageCmd[2] = { 0xFDU, 0x00U };
        uke_u8 regCmd[1]  = { 0x00U };
        uke_u8 rx[4]      = { 0U, 0U, 0U, 0U };
        uke_u32 mStat = 0U;
        uke_u32 dStat = 0U;
        int gotNack = 0;

        /* Stage 1: OV08D10 Page 0 select (0xFD = 0x00) */
        res->ProbeStage = 1U;
        err = UkeCamGeniI2cSegment(ctx, seBase, useDma, dmaVa, dmaPa, sid7,
                                   0, 0, pageCmd, 2U, &mStat, &dStat, &gotNack);
        res->GeniMStat   = mStat;
        res->GeniDmaStat = dStat;
        if (err == UKE_CAM_HW_OK) {
            /* Stage 2: Set register pointer 0x00 with repeated-START stretch */
            res->ProbeStage = 2U;
            err = UkeCamGeniI2cSegment(ctx, seBase, useDma, dmaVa, dmaPa, sid7,
                                       0, 1, regCmd, 1U, &mStat, &dStat, &gotNack);
            res->GeniMStat   = mStat;
            res->GeniDmaStat = dStat;
        }
        if (err == UKE_CAM_HW_OK) {
            /* Stage 3: Read 4 bytes from regs 0x00..0x03 (releases bus with STOP) */
            res->ProbeStage = 3U;
            err = UkeCamGeniI2cSegment(ctx, seBase, useDma, dmaVa, dmaPa, sid7,
                                       1, 0, rx, 4U, &mStat, &dStat, &gotNack);
            res->GeniMStat   = mStat;
            res->GeniDmaStat = dStat;
        }

        if (err == UKE_CAM_HW_OK) {
            res->SidUsed = sid7;
            res->SensId  = ((uke_u32)rx[0] << 16U) | ((uke_u32)rx[1] << 8U) | (uke_u32)rx[2];
            res->Id4     = ((uke_u32)rx[0] << 24U) | ((uke_u32)rx[1] << 16U) |
                           ((uke_u32)rx[2] << 8U)  | (uke_u32)rx[3];
            res->IdMatch = UkeCamCheckChipId(&g_UkeCamFront, rx, 3U) ? 1U : 0U;
            err = (res->IdMatch != 0U) ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_ID_MISMATCH;
            res->HwError  = err;
            res->LastStep = (err == UKE_CAM_HW_OK) ? 0U : 64U;
            goto cleanup;
        }

        /* Only fall back to alt SIDs (0x36, 0x20) on I2C NACK */
        if (!gotNack) {
            break;
        }
    }

    res->HwError  = err;
    res->LastStep = 64U;

cleanup:
    if (smmuCtx.Configured != 0U) {
        UkeCamSmmuReleaseBypass(ctx, &smmuCtx);
    }
    if (dmaVa != 0 && ctx->Ops.FreeDmaPage != 0) {
        ctx->Ops.FreeDmaPage(ctx->Ops.UserCtx, dmaVa, UKE_CAM_GENI_DMA_PAGE_BYTES);
    }
    return err;
}

/* =========================================================================
 * Complete Atomic Front OV08D10 Bring-Up -> READ_ID -> Reverse Unwind
 * ========================================================================= */

uke_u32 UkeCamHwProbeFrontOv08d10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_FRONT_PROBE_RESULT *res
)
{
    uke_u32 err = UKE_CAM_HW_OK;
    uke_u32 railEnMask = 0U;
    uke_u32 railDedicatedMask = 0U; /* ONLY R1 ldob20 (NEVER ldoc3 / smpb2 / bobb1!) */
    uke_u32 clkEnMask = 0U;
    uke_u32 pinMask = 0U;
    uke_u32 gccAhbWasOn = 0U;
    uke_u32 gdscWasOn = 0U;
    uke_u32 mclk4WasOn = 0U;
    uke_u32 unwOk = 1U;
    uke_u32 i;
    uke_u64 dummyUs = 0ULL;
    UKE_CAM_QUP1_CLK_STATE qupClkState;

    if (ctx == 0 || res == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamZeroMem(res, (uke_u32)sizeof(*res));
    UkeCamZeroMem(&qupClkState, (uke_u32)sizeof(qupClkState));
    res->SmmuSlot = UKE_CAM_SMMU_INVALID_IDX;
    res->SmmuBank = UKE_CAM_SMMU_INVALID_IDX;

    if (ctx->Mmio.CmdDbBase == 0 || ctx->Mmio.RscBase == 0 ||
        ctx->Mmio.GccCamPageBase == 0 || ctx->Mmio.CamCcBase == 0 ||
        ctx->Mmio.TlmmBase == 0 || ctx->Mmio.GccQup1S0PageBase == 0 ||
        ctx->Mmio.GccQup1WrapPageBase == 0 || ctx->Mmio.GccVotePageBase == 0 ||
        ctx->Mmio.Qup1Se0Base == 0) {
        res->HwError  = UKE_CAM_HW_ERR_NOT_MAPPED;
        res->LastStep = 1U;
        return res->HwError;
    }

    /* Stage 1: Resolve Front CmdDb entries (4 rails + mmcx.lvl + mxc.lvl) */
    if (ctx->FrontCmdDbResolved == 0U) {
        err = UkeCamHwResolveFrontCmdDb(ctx);
        if (err != UKE_CAM_HW_OK) {
            res->HwError  = err;
            res->LastStep = 10U;
            return err;
        }
    }

    /* Stage 2: Drive GPIO3 (RESET) & GPIO160 (AVDD) LOW before powering rails */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 20U;
        goto unwind;
    }
    pinMask |= UKE_CAM_FPIN_BIT_RST;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_FRONT, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 21U;
        goto unwind;
    }
    pinMask |= UKE_CAM_FPIN_BIT_AVDD;

    /* Stage 3: Enable 4 front-camera VRM rails (ldob20, ldoc3, smpb2, bobb1) */
    for (i = 0U; i < UKE_CAM_FRONT_RAIL_COUNT; ++i) {
        err = UkeCamHwVoteFrontVrmRail(ctx, i, 1U);
        if (err != UKE_CAM_HW_OK) {
            res->HwError  = err;
            res->LastStep = 30U + i;
            goto unwind;
        }
        railEnMask |= (1U << i);
        if (g_UkeCamFrontVrmRails[i].Dedicated != 0U) {
            railDedicatedMask |= (1U << i);
        }
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_RAILS_US, &dummyUs);

    /* Stage 4: Enable GPIO160 VANA (2.8V external LDO) + 1 ms ramp (>= 100 us DTS) */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_FRONT, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 36U;
        goto unwind;
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_VANA_RAMP_US, &dummyUs);

    /* Stage 5: CRITICAL DISPLAY FLOOR - Pin mmcx.lvl & mxc.lvl to NOM BEFORE GDSC! */
    err = UkeCamHwPinMmCxFloor(ctx);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 38U;
        goto unwind;
    }

    /* Stage 6: Enable CAMCC (AHB -> GDSC -> MCLK4 19.2 MHz) + GCC QUPv3_1 SE0 clocks */
    /* 6.1 gcc_camera_ahb_clk (0x00126004) */
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF, 0, &gccAhbWasOn);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 40U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_FCLK_BIT_GCC_AHB;

    /* 6.2 cam_cc_titan_top_gdsc (0x0ADF32BC) */
    {
        uke_u32 preGdsc = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_GDSCR);
        gdscWasOn = ((preGdsc & UKE_CAMCC_GDSC_SW_COLLAPSE) == 0U &&
                     (preGdsc & UKE_CAMCC_GDSC_PWR_ON) != 0U) ? 1U : 0U;
    }
    err = UkeCamTitanGdscEnable(ctx, &res->GdscStatus);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 41U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_FCLK_BIT_TITAN_GDSC;

    /* 6.3 cam_cc_mclk4_clk_src (0x15070, 19.2 MHz bi_tcxo) + cam_cc_mclk4_clk (0x15088) */
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_MCLK4_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 1);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK4_CBCR, 0, &mclk4WasOn);
    }
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 42U;
        goto unwind;
    }
    clkEnMask |= UKE_CAM_FCLK_BIT_MCLK4;

    /* 6.4 QUPv3_1 wrap + SE0 clocks (GCC 0x00152010 vote2 + 0x0011E010 RCG2) */
    err = UkeCamQup1ClocksEnable(ctx, &qupClkState, &clkEnMask);
    res->QupVoteBefore = qupClkState.VoteBefore;
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 43U;
        goto unwind;
    }

    /* Stage 7: Configure MCLK4 (GPIO68), QUP1_SE0 SDA (GPIO0), SCL (GPIO1), deassert RESET (GPIO3) */
    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK4, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 50U;
        goto unwind;
    }
    pinMask |= UKE_CAM_FPIN_BIT_MCLK4;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SDA, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 51U;
        goto unwind;
    }
    pinMask |= UKE_CAM_FPIN_BIT_SDA;

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SCL, 1U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 52U;
        goto unwind;
    }
    pinMask |= UKE_CAM_FPIN_BIT_SCL;

    UkeCamDelay(ctx, UKE_CAM_DELAY_MCLK_SETTLE_US, &dummyUs);

    err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U,
                                UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
    if (err != UKE_CAM_HW_OK) {
        res->HwError  = err;
        res->LastStep = 53U;
        goto unwind;
    }
    UkeCamDelay(ctx, UKE_CAM_DELAY_RST_SETTLE_US, &dummyUs);

    /* Stage 8: QUP1_SE0 GENI I2C (FIFO or SE_DMA + SMMU bypass) OV08D10 READ_ID */
    err = UkeCamHwQup1ReadOv08d10(ctx, res);

unwind:
    res->RailEnMask = railEnMask;
    res->ClkEnMask  = clkEnMask;
    res->PinMask    = pinMask;

    /* Unwind Stage A: Pins in reverse (RESET LOW -> AVDD LOW -> SCL/SDA func0 PD -> MCLK4 IN PD) */
    if ((pinMask & UKE_CAM_FPIN_BIT_RST) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_FPIN_BIT_AVDD) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_FRONT, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_FPIN_BIT_SCL) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SCL, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_FPIN_BIT_SDA) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SDA, 0U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }
    if ((pinMask & UKE_CAM_FPIN_BIT_MCLK4) != 0U) {
        if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK4, 1U,
                                  UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }

    /* Unwind Stage B: Clocks in strict reverse (wasOn-safe; NEVER disable shared QUP1 clocks!) */
    UkeCamQup1ClocksUnwind(ctx, &qupClkState, &res->QupVoteAfterUnw);
    if ((clkEnMask & UKE_CAM_FCLK_BIT_MCLK4) != 0U && mclk4WasOn == 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK4_CBCR);
    }
    if ((clkEnMask & UKE_CAM_FCLK_BIT_TITAN_GDSC) != 0U && gdscWasOn == 0U) {
        UkeCamTitanGdscDisable(ctx);
    }
    if ((clkEnMask & UKE_CAM_FCLK_BIT_GCC_AHB) != 0U && gccAhbWasOn == 0U) {
        UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF);
    }

    /*
     * Unwind Stage C: Dedicated VRM rails ONLY (R1 ldob20 ONLY!).
     * Proxy/shared rails R2 (ldoc3), R3 (smpb2), R4 (bobb1) are NEVER voted EN=0.
     * MMCX/MXC NOM floor is NEVER dropped (Display safety).
     */
    for (i = UKE_CAM_FRONT_RAIL_COUNT; i > 0U; --i) {
        uke_u32 idx = i - 1U;
        if ((railDedicatedMask & (1U << idx)) == 0U) {
            continue;
        }
        if (UkeCamHwVoteFrontVrmRail(ctx, idx, 0U) != UKE_CAM_HW_OK) {
            unwOk = 0U;
        }
    }

    res->UnwindOk = unwOk;
    return err;
}

/* =========================================================================
 * Stage 1: Rear OV13B10 Mode 2 (2104x1184 RAW10) -> CSIPHY1 -> CSID-Lite0
 *          -> IFE-Lite0 Bus-WR WM0 -> DDR Single-Frame Capture
 * ========================================================================= */

static uke_u32 UkeCamCciWrite16OnM1Q1(
    UKE_CAM_HW_CTX *ctx,
    uke_u8 sid7,
    uke_u16 reg16,
    uke_u8 val8,
    uke_u32 *outIrq0
)
{
    volatile uke_u8 *cci = ctx->Mmio.CciBase;
    uke_u8 m = g_UkeCamRear.CciMaster;
    uke_u8 q = UKE_CCI_READ_QUEUE_DEFAULT;
    uke_u32 words[5];
    uke_u32 i;
    uke_u32 irq0 = 0U;
    uke_u32 err;
    uke_u32 repIrq = UkeCamCciReportIrq(m, q);
    uke_u32 errMask = UkeCamCciErrorIrq(m);

    /* Qualcomm cam_cci_core.c:1203: byte0 = ((len - 1) << 4) | CCI_I2C_WRITE_CMD (len=4 -> 0x30) */
    words[0] = UKE_CCI_CMD_LOCK;
    words[1] = UkeCamCciSetParam(sid7, 1U);
    words[2] = ((3U << 4U) | (uke_u32)UKE_CCI_CMD_WRITE) |
               (((uke_u32)(reg16 >> 8U) & 0xFFU) << 8U) |
               (((uke_u32)(reg16 & 0xFFU)) << 16U) |
               (((uke_u32)val8) << 24U);
    words[3] = (uke_u32)UKE_CCI_CMD_REPORT_VAL | (1U << 8U) | (1U << 9U);
    words[4] = UKE_CCI_CMD_UNLOCK;

    UkeCamCciClearIrqs(cci);
    for (i = 0U; i < 5U; ++i) {
        UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_LOAD_DATA), words[i]);
    }
    UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_EXEC_WORDS), 5U);
    UkeCamWr32(cci, UKE_CCI_QUEUE_START, UkeCamCciQueueStartBit(m, q));
    UkeCamBarrier();

    err = UkeCamCciWaitIrq0(ctx, repIrq | errMask, &irq0);
    UkeCamCciClearIrqs(cci);
    if (outIrq0 != 0) {
        *outIrq0 = irq0;
    }
    if (err != UKE_CAM_HW_OK) {
        return err;
    }
    if ((irq0 & errMask) != 0U) {
        return UKE_CAM_HW_ERR_SENSOR_WR;
    }
    if ((irq0 & repIrq) == 0U) {
        return UKE_CAM_HW_ERR_CCI_TIMEOUT;
    }
    return UKE_CAM_HW_OK;
}

static uke_u32 UkeCamCciRead1OnM1Q1(
    UKE_CAM_HW_CTX *ctx,
    uke_u8 sid7,
    uke_u16 reg16,
    uke_u8 *outVal
)
{
    volatile uke_u8 *cci = ctx->Mmio.CciBase;
    uke_u8 m = g_UkeCamRear.CciMaster;
    uke_u8 q = UKE_CCI_READ_QUEUE_DEFAULT;
    UKE_CCI_SEQ seq;
    uke_u32 i;
    uke_u32 irq0 = 0U;
    uke_u32 err;
    uke_u32 rdDone = UkeCamCciRdDoneIrq(m);
    uke_u32 errMask = UkeCamCciErrorIrq(m);
    uke_u32 raw;

    if (!UkeCamBuildRead16WithSid(sid7, reg16, 1U, &seq)) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamCciClearIrqs(cci);
    for (i = 0U; i < seq.Count; ++i) {
        UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_LOAD_DATA), seq.Words[i]);
    }
    UkeCamWr32(cci, UkeCamCciRegOffset(m, q, UKE_CCI_REG_QUEUE_EXEC_WORDS), seq.Count);
    UkeCamWr32(cci, UKE_CCI_QUEUE_START, UkeCamCciQueueStartBit(m, q));
    UkeCamBarrier();

    err = UkeCamCciWaitIrq0(ctx, rdDone | errMask, &irq0);
    UkeCamCciClearIrqs(cci);
    if (err != UKE_CAM_HW_OK || (irq0 & errMask) != 0U || (irq0 & rdDone) == 0U) {
        return UKE_CAM_HW_ERR_CCI_BUS_ERROR;
    }
    raw = UkeCamRd32(cci, UkeCamCciRegOffset(m, 0U, UKE_CCI_REG_READ_DATA));
    /* Byte 0 is SID echo (0x21), byte 1 is first read data byte */
    if (outVal != 0) {
        *outVal = (uke_u8)((raw >> 8U) & 0xFFU);
    }
    return UKE_CAM_HW_OK;
}

static uke_u32 UkeCamVoteSharedRailOn(UKE_CAM_HW_CTX *ctx, const char *cmdDbName, uke_u32 mv, uke_u32 mode)
{
    UKE_CAM_CMDDB_ENTRY ent;
    UKE_CAM_RSC_CMD cmds[3];
    uke_u32 err;

    err = UkeCamCmdDbLookup(ctx->Mmio.CmdDbBase, ctx->Mmio.CmdDbSize, cmdDbName, &ent);
    if (err != UKE_CAM_HW_OK || ent.SlvId != UKE_CAM_CMDDB_SLV_VRM || ent.Addr == 0U) {
        return (err != UKE_CAM_HW_OK) ? err : UKE_CAM_HW_ERR_CMDDB_BAD_SLV;
    }
    /* Shared rail (ldob2 / ldob4): vote ON only; NEVER vote EN=0 on unwind! */
    cmds[0].Addr = ent.Addr + UKE_CAM_VRM_REG_VOLTAGE;
    cmds[0].Data = mv;
    cmds[1].Addr = ent.Addr + UKE_CAM_VRM_REG_MODE;
    cmds[1].Data = mode;
    cmds[2].Addr = ent.Addr + UKE_CAM_VRM_REG_ENABLE;
    cmds[2].Data = 1U;
    return UkeCamRscSendAmcBatch(ctx, cmds, 3U);
}

static void UkeCamCsiphyProgram2Ph(
    UKE_CAM_HW_CTX *ctx,
    volatile uke_u8 *phy,
    uke_u32 laneEnable,
    uke_u32 settleCnt
)
{
    uke_u64 dummyUs = 0ULL;
    uke_u32 i;
    static const struct { uke_u16 Off; uke_u8 Val; uke_u8 DelayUs; } kCommon[4] = {
        { 0x1084U, 0x00U, 0U },
        { 0x108CU, 0x00U, 1U },
        { 0x101CU, 0x7AU, 0U },
        { 0x1018U, 0x01U, 0U },
    };
    static const struct { uke_u16 Off; uke_u8 Val; uke_u8 DelayUs; } kIrq[11] = {
        { 0x102CU, 0xFFU, 0U },
        { 0x1030U, 0xFFU, 0U },
        { 0x1034U, 0xFBU, 0U },
        { 0x1038U, 0xFFU, 0U },
        { 0x103CU, 0x7FU, 0U },
        { 0x1040U, 0xFFU, 0U },
        { 0x1044U, 0xFFU, 0U },
        { 0x1048U, 0xEFU, 0U },
        { 0x104CU, 0xFFU, 0U },
        { 0x1050U, 0xFFU, 0U },
        { 0x1054U, 0xFFU, 0x64U },
    };

    /* 1. Enter reset (cam_csiphy_reset) */
    UkeCamWr32(phy, 0x1000U, 0x01U);
    UkeCamBarrier();
    UkeCamDelay(ctx, 10U, &dummyUs);

    /* 2. Lane enable: 4-lane D-PHY (0xD5) or 2-lane D-PHY (0x85) */
    UkeCamWr32(phy, 0x1014U, laneEnable);
    UkeCamBarrier();

    /* 3. Common registers */
    for (i = 0U; i < 4U; ++i) {
        UkeCamWr32(phy, kCommon[i].Off, kCommon[i].Val);
        UkeCamBarrier();
        if (kCommon[i].DelayUs > 0U) {
            UkeCamDelay(ctx, kCommon[i].DelayUs, &dummyUs);
        }
    }

    /* 4. 2-phase D-PHY v2.2.1 register table (103 entries) */
    for (i = 0U; i < UKE_CSIPHY_2PH_V221_COUNT; ++i) {
        const UKE_CSIPHY_REG_ENTRY *e = &g_UkeCsiphy2phV221Regs[i];
        uke_u32 v = e->Val;
        if (e->ParamType == UKE_CSIPHY_PARAM_LANE_ENABLE) {
            v = laneEnable;
        } else if (e->ParamType == UKE_CSIPHY_PARAM_SETTLE_LO) {
            v = settleCnt & 0xFFU;
        } else if (e->ParamType == UKE_CSIPHY_PARAM_SETTLE_HI) {
            v = (settleCnt >> 8U) & 0xFFU;
        } else if (e->ParamType == UKE_CSIPHY_PARAM_SKEW_CAL) {
            v = 0x00U; /* < 1.5 Gbps/lane: no deskew calibration */
        }
        UkeCamWr32(phy, e->Off, v);
        UkeCamBarrier();
        if (e->DelayUs > 0U) {
            UkeCamDelay(ctx, e->DelayUs, &dummyUs);
        }
    }

    /* 5. IRQ masks */
    for (i = 0U; i < 11U; ++i) {
        UkeCamWr32(phy, kIrq[i].Off, kIrq[i].Val);
        UkeCamBarrier();
        if (kIrq[i].DelayUs > 0U) {
            UkeCamDelay(ctx, kIrq[i].DelayUs, &dummyUs);
        }
    }

    /* 6. Release reset into 2-phase D-PHY mission mode (0x1000 = 0x02, NOT 0x00!) */
    UkeCamWr32(phy, 0x1000U, 0x02U);
    UkeCamBarrier();
    UkeCamDelay(ctx, 10U, &dummyUs);
}

/*
 * CAM_CESTA (0x0ADD7000) SW DRV 0 helpers for CRM-managed clocks:
 *   - CRMC VCD 7: cam_cc_cphy_rx_clk_src -> cam_cc_csiphy1_clk + cam_cc_ife_lite_cphy_rx_clk
 *   - CRMB ND 0 (VCD 8): cam_cc_camnoc_axi_rt_clk_src -> cam_cc_camnoc_axi_rt/nrt_clk
 */
static uke_u32 UkeCamCestaVoteVcd7(UKE_CAM_HW_CTX *ctx, uke_u32 enable)
{
    volatile uke_u8 *cesta = ctx->Mmio.CamCestaBase;
    uke_u32 ol = 0U;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    if (cesta == 0 || ctx->Mmio.CamCestaSize < UKE_CAM_CESTA_SIZE) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }
    if (enable != 0U) {
        /* Scan AOP LUT for 400 MHz entry (0x0105 / 0x0205 / 0x0301); fallback to ol=3 (400 MHz) */
        uke_u32 k;
        ol = 3U;
        for (k = 1U; k <= 7U; ++k) {
            uke_u32 lutCfg = UkeCamRd32(cesta, UKE_CESTA_VCD7_LUT_BASE + (k * 4U)) & 0x071FU;
            if (lutCfg == 0x0105U || lutCfg == 0x0205U || lutCfg == 0x0301U) {
                ol = k;
                break;
            }
        }
    }

    UkeCamWr32(cesta, UKE_CESTA_VCD7_IRQ_EN, 1U);
    UkeCamWr32(cesta, UKE_CESTA_VCD7_IRQ_CLR, 1U);
    UkeCamBarrier();
    UkeCamWr32(cesta, UKE_CESTA_VCD7_ACTIVE, ol);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        if ((UkeCamRd32(cesta, UKE_CESTA_VCD7_IRQ_STS) & 1U) != 0U) {
            break;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CESTA_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
    UkeCamWr32(cesta, UKE_CESTA_VCD7_IRQ_CLR, 1U);
    UkeCamWr32(cesta, UKE_CESTA_VCD7_SLEEP, ol);
    UkeCamWr32(cesta, UKE_CESTA_VCD7_WAKE, ol);
    UkeCamBarrier();
    return UKE_CAM_HW_OK;
}

static uke_u32 UkeCamCestaVoteNd0(UKE_CAM_HW_CTX *ctx, uke_u32 cmdVal)
{
    volatile uke_u8 *cesta = ctx->Mmio.CamCestaBase;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    if (cesta == 0 || ctx->Mmio.CamCestaSize < UKE_CAM_CESTA_SIZE) {
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }

    UkeCamWr32(cesta, UKE_CESTA_ND0_IRQ_EN, 1U);
    UkeCamWr32(cesta, UKE_CESTA_ND0_IRQ_CLR, 1U);
    UkeCamBarrier();
    UkeCamWr32(cesta, UKE_CESTA_ND0_ACTIVE, cmdVal);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + ((uke_u64)UKE_CAM_CLK_TIMEOUT_MS * 1000ULL);
    for (;;) {
        if ((UkeCamRd32(cesta, UKE_CESTA_ND0_IRQ_STS) & 1U) != 0U) {
            break;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CESTA_TIMEOUT;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
    UkeCamWr32(cesta, UKE_CESTA_ND0_IRQ_CLR, 1U);
    UkeCamWr32(cesta, UKE_CESTA_ND0_SLEEP, cmdVal);
    UkeCamWr32(cesta, UKE_CESTA_ND0_WAKE, cmdVal);
    UkeCamBarrier();
    return UKE_CAM_HW_OK;
}

static uke_u32 UkeCamCpasQChannelOpen(UKE_CAM_HW_CTX *ctx)
{
    volatile uke_u8 *cpas = ctx->Mmio.CpasTopBase;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;

    if (cpas == 0 || ctx->Mmio.CpasTopSize < UKE_CAM_CPAS_TOP_SIZE) {
        return UKE_CAM_HW_OK; /* optional in unit mocks */
    }
    /* Match cam_cpastop_qchannel_handshake: poll 0x60&1 first without writing 0x5C, then force_on=1 */
    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 12500ULL;
    for (;;) {
        if ((UkeCamRd32(cpas, UKE_CPAS_TOP_QCHANNEL_STATUS) & 1U) != 0U) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            break;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
    UkeCamWr32(cpas, UKE_CPAS_TOP_QCHANNEL_CTRL, 1U);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 12500ULL;
    for (;;) {
        if ((UkeCamRd32(cpas, UKE_CPAS_TOP_QCHANNEL_STATUS) & 1U) != 0U) {
            return UKE_CAM_HW_OK;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            return UKE_CAM_HW_ERR_CPAS_QCH_TO;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
}

static int UkeCamCpasQChannelClose(UKE_CAM_HW_CTX *ctx)
{
    volatile uke_u8 *cpas = ctx->Mmio.CpasTopBase;
    uke_u64 fallbackUs = 0ULL;
    uke_u64 deadlineUs;
    uke_u32 st = 0U;
    int closedOk = 0;

    if (cpas == 0 || ctx->Mmio.CpasTopSize < UKE_CAM_CPAS_TOP_SIZE) {
        return 1;
    }
    /* Quiesce CAMNOC (QREQn=0) BEFORE disabling Stage 1 clocks & collapsing titan_top_gdsc! */
    (void)UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_CBCR, 0, 0);
    UkeCamWr32(cpas, UKE_CPAS_TOP_QCHANNEL_CTRL, 0U);
    UkeCamBarrier();

    deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 12500ULL;
    for (;;) {
        st = UkeCamRd32(cpas, UKE_CPAS_TOP_QCHANNEL_STATUS);
        if ((st & 0x3U) == 0U) {
            closedOk = 1;
            break;
        }
        if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
            break;
        }
        UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
    }
    if (!closedOk && (st & 0x2U) != 0U) {
        UkeCamDelay(ctx, 1000U, &fallbackUs);
        deadlineUs = UkeCamNowUs(ctx, fallbackUs) + 12500ULL;
        for (;;) {
            if ((UkeCamRd32(cpas, UKE_CPAS_TOP_QCHANNEL_STATUS) & 0x3U) == 0U) {
                closedOk = 1;
                break;
            }
            if (UkeCamNowUs(ctx, fallbackUs) >= deadlineUs) {
                break;
            }
            UkeCamDelay(ctx, UKE_CAM_POLL_STEP_US, &fallbackUs);
        }
    }
    UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_CBCR);
    return closedOk;
}


/* =========================================================================
 * Unified Stage 1 / Stage 2 MIPI CSI-2 Streaming & Capture (Rear + Front)
 * ========================================================================= */

static uke_u32 UkeCamGeniWriteReg8(
    UKE_CAM_HW_CTX *ctx,
    volatile uke_u8 *seBase,
    uke_u32 useDma,
    volatile uke_u8 *qupDmaVa,
    uke_u64 qupDmaPa,
    uke_u8 sid7,
    uke_u8 reg8,
    uke_u8 val8
)
{
    uke_u8 buf[2];
    uke_u32 mStat = 0U, dStat = 0U;
    int gotNack = 0;
    buf[0] = reg8;
    buf[1] = val8;
    return UkeCamGeniI2cSegment(ctx, seBase, useDma, qupDmaVa, qupDmaPa, sid7,
                                0, 0, buf, 2U, &mStat, &dStat, &gotNack);
}

static uke_u32 UkeCamGeniReadReg8(
    UKE_CAM_HW_CTX *ctx,
    volatile uke_u8 *seBase,
    uke_u32 useDma,
    volatile uke_u8 *qupDmaVa,
    uke_u64 qupDmaPa,
    uke_u8 sid7,
    uke_u8 reg8,
    uke_u8 *outBuf,
    uke_u32 len,
    int *outGotNack
)
{
    uke_u8 regCmd[1];
    uke_u32 mStat = 0U, dStat = 0U;
    int gotNack = 0;
    uke_u32 err;

    regCmd[0] = reg8;
    err = UkeCamGeniI2cSegment(ctx, seBase, useDma, qupDmaVa, qupDmaPa, sid7,
                               0, 1, regCmd, 1U, &mStat, &dStat, &gotNack);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamGeniI2cSegment(ctx, seBase, useDma, qupDmaVa, qupDmaPa, sid7,
                                   1, 0, outBuf, len, &mStat, &dStat, &gotNack);
    }
    if (outGotNack != 0) {
        *outGotNack = gotNack;
    }
    return err;
}

static void UkeCamStreamSmmuSave(
    const UKE_CAM_SMMU_BYPASS *src,
    uke_u32 *cfg, uke_u32 *owned, uke_u32 *slot, uke_u32 *bank, uke_u32 *pg
)
{
    *cfg   = src->Configured;
    *owned = src->OwnedSlot;
    *slot  = src->Slot;
    *bank  = src->Bank;
    *pg    = src->PageSize;
}

static void UkeCamStreamSmmuRelease(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 *cfg, uke_u32 *owned, uke_u32 slot, uke_u32 bank, uke_u32 pg
)
{
    UKE_CAM_SMMU_BYPASS tmp;
    UkeCamZeroMem(&tmp, (uke_u32)sizeof(tmp));
    tmp.Configured = *cfg;
    tmp.OwnedSlot  = *owned;
    tmp.Slot       = slot;
    tmp.Bank       = bank;
    tmp.PageSize   = pg;
    UkeCamSmmuReleaseBypass(ctx, &tmp);
    *cfg   = 0U;
    *owned = 0U;
}

uke_u32 UkeCamHwStreamStop(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess
)
{
    static const UKE_CAM_REG8_WRITE kFrontStreamOff[3] = {
        {0xFDU,0x00U,0U}, {0x20U,0x0BU,0U}, {0xA0U,0x00U,0U},
    };
    uke_u32 unwOk = 1U;
    uke_u32 qchClosedOk = 0U;
    uke_u32 gdscCollapsedOk = 0U;
    uke_u32 i;
    uke_u64 dummyUs = 0ULL;

    if (ctx == 0 || sess == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }

    if (sess->SensorStreaming != 0U) {
        if (sess->IsFront == 0U) {
            (void)UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x0100U, 0x00U, 0);
        } else if (ctx->Mmio.Qup1Se0Base != 0) {
            for (i = 0U; i < 3U; ++i) {
                (void)UkeCamGeniWriteReg8(ctx, ctx->Mmio.Qup1Se0Base, sess->QupUseDma,
                                          sess->QupDmaVa, sess->QupDmaPa, sess->Sid7,
                                          kFrontStreamOff[i].Reg, kFrontStreamOff[i].Val);
            }
        }
        UkeCamDelay(ctx, 5000U, &dummyUs);
        sess->SensorStreaming = 0U;
    }

    if (sess->CsidActive != 0U && ctx->Mmio.IfeLite0Base != 0) {
        volatile uke_u8 *ife = ctx->Mmio.IfeLite0Base;
        uke_u32 rWait;
        UkeCamWr32(ife, UKE_CSID_RDI0_CFG0, 0x00000000U);
        UkeCamWr32(ife, UKE_CSID_RDI0_CTRL, 0x00000000U);
        UkeCamWr32(ife, UKE_VFELITE_WM0_CFG, 0x00000000U);
        UkeCamWr32(ife, UKE_CSID_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_IRQ_CMD, 0x00000001U);
        UkeCamWr32(ife, UKE_CSID_TOP_IRQ_MASK, 0x00000001U);
        UkeCamWr32(ife, UKE_CSID_RESET_CFG, 0x00000011U);
        UkeCamWr32(ife, UKE_CSID_RESET_CMD, 0x00000002U);
        UkeCamBarrier();
        for (rWait = 0U; rWait < 200U; ++rWait) {
            if ((UkeCamRd32(ife, UKE_CSID_TOP_IRQ_STATUS) & 0x00000001U) != 0U) {
                break;
            }
            UkeCamDelay(ctx, 100U, &dummyUs);
        }
        UkeCamWr32(ife, UKE_CSID_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_IRQ_CMD, 0x00000001U);
        UkeCamBarrier();
        sess->CsidActive = 0U;
    }

    if (sess->PhyActive != 0U) {
        volatile uke_u8 *phyBase = (sess->IsFront != 0U) ? ctx->Mmio.Csiphy4Base : ctx->Mmio.Csiphy1Base;
        if (phyBase != 0) {
            UkeCamWr32(phyBase, 0x1000U, 0x01U);
            UkeCamWr32(phyBase, 0x1014U, 0x00U);
            UkeCamBarrier();
        }
        sess->PhyActive = 0U;
    }

    if (sess->IcpClksOn != 0U) {
        qchClosedOk = (uke_u32)UkeCamCpasQChannelClose(ctx);
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_AHB_CBCR);
        sess->IcpClksOn = 0U;
    }

    UkeCamStreamSmmuRelease(ctx, &sess->IfeSmmuConfigured, &sess->IfeSmmuOwned,
                            sess->IfeSmmuSlot, sess->IfeSmmuBank, sess->IfeSmmuPageSize);
    UkeCamStreamSmmuRelease(ctx, &sess->QupSmmuConfigured, &sess->QupSmmuOwned,
                            sess->QupSmmuSlot, sess->QupSmmuBank, sess->QupSmmuPageSize);
    if (sess->QupDmaVa != 0 && ctx->Ops.FreeDmaPage != 0) {
        ctx->Ops.FreeDmaPage(ctx->Ops.UserCtx, sess->QupDmaVa, UKE_CAM_GENI_DMA_PAGE_BYTES);
        sess->QupDmaVa = 0;
        sess->QupDmaPa = 0ULL;
    }

    if (sess->IsFront == 0U) {
        if ((sess->PinMask & UKE_CAM_PIN_BIT_RST) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_PIN_BIT_AVDD) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_WIDE, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_PIN_BIT_SCL1) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SCL1, 1U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_PIN_BIT_SDA1) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SDA1, 1U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_PIN_BIT_MCLK0) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK0, 1U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
    } else {
        if ((sess->PinMask & UKE_CAM_FPIN_BIT_RST) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_FPIN_BIT_AVDD) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_FRONT, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_FPIN_BIT_SCL) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SCL, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_FPIN_BIT_SDA) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SDA, 0U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
        if ((sess->PinMask & UKE_CAM_FPIN_BIT_MCLK4) != 0U) {
            if (UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK4, 1U, UKE_CAM_TLMM_PULL_DOWN, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        }
    }
    sess->PinMask = 0U;

    if ((sess->S1ClkMask & (1U << 19U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_QDSS_DEBUG_XO_CBCR);
    if ((sess->S1ClkMask & (1U << 15U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_IFE_LITE_CBCR);
    if ((sess->S1ClkMask & (1U << 14U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CBCR);
    if (sess->CestaActive == 0U && (sess->S1ClkMask & (1U << 13U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CPHY_CBCR);
    if ((sess->S1ClkMask & (1U << 12U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CSID_CBCR);
    if ((sess->S1ClkMask & (1U << 11U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_AHB_CBCR);
    if (sess->CestaActive == 0U && (sess->S1ClkMask & (1U << 10U)) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, (sess->IsFront != 0U) ? UKE_CAMCC_CSIPHY4_CBCR : UKE_CAMCC_CSIPHY1_CBCR);
    }
    if ((sess->S1ClkMask & (1U << 9U)) != 0U) {
        UkeCamCbcrDisable(ctx->Mmio.CamCcBase, (sess->IsFront != 0U) ? UKE_CAMCC_CSI4PHYTIMER_CBCR : UKE_CAMCC_CSI1PHYTIMER_CBCR);
    }
    if (sess->CestaVcd7Voted != 0U) {
        if (UkeCamCestaVoteVcd7(ctx, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
        sess->CestaVcd7Voted = 0U;
    }
    if ((sess->S1ClkMask & (1U << 7U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_XO_CBCR);
    if ((sess->S1ClkMask & (1U << 6U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_DCD_XO_CBCR);
    if (sess->CestaNd0Voted != 0U) {
        if (UkeCamCestaVoteNd0(ctx, UKE_CESTA_CRMB_OFF) != UKE_CAM_HW_OK) unwOk = 0U;
        sess->CestaNd0Voted = 0U;
    } else {
        if ((sess->S1ClkMask & (1U << 5U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_NRT_CBCR);
        if ((sess->S1ClkMask & (1U << 4U)) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_RT_CBCR);
    }
    if ((sess->S1ClkMask & (1U << 3U)) != 0U && sess->GccSfAxiWasOn == 0U) UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_SF_AXI_OFF);
    if ((sess->S1ClkMask & (1U << 2U)) != 0U && sess->GccHfAxiWasOn == 0U) UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_HF_AXI_OFF);
    if ((sess->S1ClkMask & (1U << 1U)) != 0U && sess->GccQmipRtWasOn == 0U) UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_QMIP_RT_AHB_CBCR_OFF);
    if ((sess->S1ClkMask & (1U << 0U)) != 0U && sess->GccQmipNrtWasOn == 0U) UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_QMIP_NRT_AHB_CBCR_OFF);
    sess->S1ClkMask = 0U;

    if (sess->QupClksUp != 0U) {
        UKE_CAM_QUP1_CLK_STATE qst;
        qst.VoteBefore  = sess->QupVoteBefore;
        qst.WeVotedBits = sess->QupWeVotedBits;
        qst.Voted       = sess->QupVoted;
        UkeCamQup1ClocksUnwind(ctx, &qst, 0);
        sess->QupClksUp = 0U;
    }

    if ((sess->FClkMask & UKE_CAM_FCLK_BIT_MCLK4) != 0U && sess->Mclk4WasOn == 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK4_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_MCLK0) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK0_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_CCI0) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CCI_0_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_CPAS_FAST_AHB) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_FAST_AHB_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_CORE_AHB) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CORE_AHB_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_CPAS_AHB) != 0U) UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_AHB_CBCR);
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_TITAN_GDSC) != 0U && sess->GdscWasOn == 0U &&
        sess->CestaActive == 0U && sess->QchOpenedOk != 0U && qchClosedOk != 0U) {
        gdscCollapsedOk = (uke_u32)UkeCamTitanGdscDisable(ctx);
        if (gdscCollapsedOk == 0U) {
            unwOk = 0U;
        }
    }
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_PLL0) != 0U && sess->Pll0WeEnabled != 0U && sess->CestaActive == 0U) {
        UkeCamPll0Disable(ctx);
    }
    if ((sess->ClkEnMask & UKE_CAM_CLK_BIT_GCC_AHB) != 0U && sess->GccAhbWasOn == 0U &&
        ((sess->ClkEnMask & UKE_CAM_CLK_BIT_TITAN_GDSC) == 0U || gdscCollapsedOk != 0U)) {
        UkeCamCbcrDisable(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF);
    }
    sess->ClkEnMask = 0U;
    sess->FClkMask  = 0U;

    if (sess->IsFront == 0U) {
        for (i = UKE_CAM_REAR_RAIL_COUNT; i > 0U; --i) {
            uke_u32 idx = i - 1U;
            if ((sess->RailDedicatedMask & (1U << idx)) != 0U) {
                if (UkeCamHwVoteVrmRail(ctx, idx, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
            }
        }
    } else {
        for (i = UKE_CAM_FRONT_RAIL_COUNT; i > 0U; --i) {
            uke_u32 idx = i - 1U;
            if ((sess->RailDedicatedMask & (1U << idx)) != 0U) {
                if (UkeCamHwVoteFrontVrmRail(ctx, idx, 0U) != UKE_CAM_HW_OK) unwOk = 0U;
            }
        }
    }
    sess->RailDedicatedMask = 0U;
    sess->Active            = 0U;
    return (unwOk != 0U) ? UKE_CAM_HW_OK : UKE_CAM_HW_ERR_CLK_TIMEOUT;
}

static uke_u32 UkeCamHwStreamStartEx(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 isFront,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u64 dmaPa0,
    uke_u64 dmaPa1,
    uke_u32 dmaBytes,
    UKE_CAM_STREAM_SESSION *sess,
    UKE_CAM_STAGE1_RESULT *diag
)
{
    static const uke_u8 kFrontSids[3] = {
        UKE_CAM_OV08D10_SID_PRIMARY,
        UKE_CAM_OV08D10_SID_ALT1,
        UKE_CAM_OV08D10_SID_ALT2
    };
    static const UKE_CAM_REG8_WRITE kFrontStreamOn[8] = {
        {0xFDU,0x00U,0U}, {0x20U,0x0FU,0U}, {0xE7U,0x03U,0U}, {0xE7U,0x00U,0U},
        {0xFDU,0x01U,0U}, {0x01U,0x03U,0U}, {0xFDU,0x00U,0U}, {0xA0U,0x01U,0U},
    };
    const uke_u32 needBytes = (isFront != 0U) ? (4080U * 2448U) : (2640U * 1184U);
    const uke_u32 settleCnt = (settleCntOverride != 0U)
        ? settleCntOverride
        : ((isFront != 0U) ? UKE_CSIPHY_FRONT_SETTLE_200 : UKE_CSIPHY_DEFAULT_SETTLE_200);
    uke_u32 err = UKE_CAM_HW_OK;
    uke_u32 i;
    uke_u64 dummyUs = 0ULL;
    UKE_CAM_SMMU_BYPASS ifeSmmu;

    if (ctx == 0 || sess == 0 || dmaPa0 == 0ULL || dmaPa1 == 0ULL || dmaBytes < needBytes) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamZeroMem(sess, (uke_u32)sizeof(*sess));
    UkeCamZeroMem(&ifeSmmu, (uke_u32)sizeof(ifeSmmu));
    sess->IsFront       = (isFront != 0U) ? 1U : 0U;
    sess->FrameBytes    = needBytes;
    sess->BufPa[0]      = dmaPa0;
    sess->BufPa[1]      = dmaPa1;
    sess->ActiveBufIdx  = 0U;
    sess->IfeSmmuSlot   = UKE_CAM_SMMU_INVALID_IDX;
    sess->IfeSmmuBank   = UKE_CAM_SMMU_INVALID_IDX;
    sess->QupSmmuSlot   = UKE_CAM_SMMU_INVALID_IDX;
    sess->QupSmmuBank   = UKE_CAM_SMMU_INVALID_IDX;

    if (ctx->Mmio.CmdDbBase == 0 || ctx->Mmio.RscBase == 0 ||
        ctx->Mmio.GccCamPageBase == 0 || ctx->Mmio.CamCcBase == 0 ||
        ctx->Mmio.TlmmBase == 0 || ctx->Mmio.SmmuBase == 0 ||
        ctx->Mmio.IfeLite0Base == 0 || ctx->Mmio.IfeLite0Size < UKE_CAM_IFE_LITE0_SIZE) {
        sess->LastStep = 1U; sess->LastHwError = UKE_CAM_HW_ERR_NOT_MAPPED;
        return UKE_CAM_HW_ERR_NOT_MAPPED;
    }
    if (isFront == 0U) {
        if (ctx->Mmio.CciBase == 0 || ctx->Mmio.Csiphy1Base == 0 || ctx->Mmio.Csiphy1Size < UKE_CAM_CSIPHY1_SIZE) {
            sess->LastStep = 2U; sess->LastHwError = UKE_CAM_HW_ERR_NOT_MAPPED;
            return UKE_CAM_HW_ERR_NOT_MAPPED;
        }
        if (ctx->CmdDbResolved == 0U) {
            err = UkeCamHwResolveCmdDb(ctx);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 10U; sess->LastHwError = err; return err; }
        }
    } else {
        if (ctx->Mmio.GccQup1S0PageBase == 0 || ctx->Mmio.GccQup1WrapPageBase == 0 ||
            ctx->Mmio.GccVotePageBase == 0 || ctx->Mmio.Qup1Se0Base == 0 ||
            ctx->Mmio.Csiphy4Base == 0 || ctx->Mmio.Csiphy4Size < UKE_CAM_CSIPHY4_SIZE) {
            sess->LastStep = 3U; sess->LastHwError = UKE_CAM_HW_ERR_NOT_MAPPED;
            return UKE_CAM_HW_ERR_NOT_MAPPED;
        }
        if (ctx->FrontCmdDbResolved == 0U) {
            err = UkeCamHwResolveFrontCmdDb(ctx);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 10U; sess->LastHwError = err; return err; }
        }
    }

    if (isFront == 0U) {
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 20U; goto fail; }
        sess->PinMask |= UKE_CAM_PIN_BIT_RST;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_WIDE, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 21U; goto fail; }
        sess->PinMask |= UKE_CAM_PIN_BIT_AVDD;

        for (i = 0U; i < UKE_CAM_REAR_RAIL_COUNT; ++i) {
            err = UkeCamHwVoteVrmRail(ctx, i, 1U);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 30U + i; goto fail; }
            if (g_UkeCamRearVrmRails[i].Dedicated != 0U) sess->RailDedicatedMask |= (1U << i);
        }
    } else {
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 20U; goto fail; }
        sess->PinMask |= UKE_CAM_FPIN_BIT_RST;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_AVDD_FRONT, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 21U; goto fail; }
        sess->PinMask |= UKE_CAM_FPIN_BIT_AVDD;

        for (i = 0U; i < UKE_CAM_FRONT_RAIL_COUNT; ++i) {
            err = UkeCamHwVoteFrontVrmRail(ctx, i, 1U);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 30U + i; goto fail; }
            if (g_UkeCamFrontVrmRails[i].Dedicated != 0U) sess->RailDedicatedMask |= (1U << i);
        }
    }
    err = UkeCamVoteSharedRailOn(ctx, "ldob2", 880U, UKE_PMIC5_LDO_MODE_NPM);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 35U; goto fail; }
    err = UkeCamVoteSharedRailOn(ctx, "ldob4", 1200U, UKE_PMIC5_LDO_MODE_NPM);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 36U; goto fail; }
    UkeCamDelay(ctx, UKE_CAM_DELAY_RAILS_US, &dummyUs);

    err = UkeCamHwConfigTlmmPin(ctx, (isFront != 0U) ? UKE_CAM_GPIO_AVDD_FRONT : UKE_CAM_GPIO_AVDD_WIDE,
                                0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 37U; goto fail; }
    UkeCamDelay(ctx, UKE_CAM_DELAY_VANA_RAMP_US, &dummyUs);

    err = UkeCamHwPinMmCxFloor(ctx);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 38U; goto fail; }

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_AHB_CBCR_OFF, 0, &sess->GccAhbWasOn);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 40U; goto fail; }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_GCC_AHB;

    {
        uke_u32 preGdsc = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_GDSCR);
        uke_u32 preCfg  = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_CFG_GDSCR);
        uke_u32 gdscSnap = 0U;
        sess->GdscWasOn = ((preGdsc & UKE_CAMCC_GDSC_SW_COLLAPSE) == 0U &&
                           UkeCamTitanGdscIsOn(preGdsc, preCfg)) ? 1U : 0U;
        err = UkeCamTitanGdscEnable(ctx, &gdscSnap);
        if (err != UKE_CAM_HW_OK) {
            sess->LastStep = 41U;
            if (diag != 0) {
                diag->CsidHwVer   = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_GDSCR);
                diag->VfeTopHwVer = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_TITAN_TOP_CFG_GDSCR);
            }
            goto fail;
        }
    }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_TITAN_GDSC;

    err = UkeCamPll0Enable(ctx, &sess->Pll0WeEnabled);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 42U; goto fail; }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_PLL0;

    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_SLOW_AHB_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_AHB_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 43U; goto fail; }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_CPAS_AHB;

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CORE_AHB_CBCR, 1, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 44U; goto fail; }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_CORE_AHB;

    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_FAST_AHB_CMD_RCGR, UKE_CAMCC_RCG_CFG_PLL0_200M, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_FAST_AHB_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 45U; goto fail; }
    sess->ClkEnMask |= UKE_CAM_CLK_BIT_CPAS_FAST_AHB;

    if (isFront == 0U) {
        err = UkeCamRcgConfigure(ctx, UKE_CAMCC_CCI_0_CMD_RCGR, UKE_CAMCC_RCG_CFG_CCI0_37P5, 1);
        if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CCI_0_CBCR, 0, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 46U; goto fail; }
        sess->ClkEnMask |= UKE_CAM_CLK_BIT_CCI0;

        err = UkeCamRcgConfigure(ctx, UKE_CAMCC_MCLK0_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 1);
        if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK0_CBCR, 0, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 47U; goto fail; }
        sess->ClkEnMask |= UKE_CAM_CLK_BIT_MCLK0;
    } else {
        UKE_CAM_QUP1_CLK_STATE qst;
        UkeCamZeroMem(&qst, (uke_u32)sizeof(qst));
        err = UkeCamRcgConfigure(ctx, UKE_CAMCC_MCLK4_CMD_RCGR, UKE_CAMCC_RCG_CFG_XO_19P2, 1);
        if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_MCLK4_CBCR, 0, &sess->Mclk4WasOn);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 47U; goto fail; }
        sess->FClkMask |= UKE_CAM_FCLK_BIT_MCLK4;

        err = UkeCamQup1ClocksEnable(ctx, &qst, &sess->FClkMask);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 48U; goto fail; }
        sess->QupVoteBefore  = qst.VoteBefore;
        sess->QupWeVotedBits = qst.WeVotedBits;
        sess->QupVoted       = qst.Voted;
        sess->QupClksUp      = 1U;
    }

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_QMIP_NRT_AHB_CBCR_OFF, 1, &sess->GccQmipNrtWasOn);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 70U; goto fail; }
    sess->S1ClkMask |= (1U << 0U);
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_QMIP_RT_AHB_CBCR_OFF, 1, &sess->GccQmipRtWasOn);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 71U; goto fail; }
    sess->S1ClkMask |= (1U << 1U);
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_HF_AXI_OFF, 1, &sess->GccHfAxiWasOn);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 72U; goto fail; }
    sess->S1ClkMask |= (1U << 2U);
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_SF_AXI_OFF, 1, &sess->GccSfAxiWasOn);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 73U; goto fail; }
    sess->S1ClkMask |= (1U << 3U);

    if (ctx->Mmio.CamCestaBase != 0 && ctx->Mmio.CamCestaSize >= UKE_CAM_CESTA_SIZE &&
        UkeCamRd32(ctx->Mmio.CamCestaBase, UKE_CESTA_ENABLE_REG) != 0U) {
        sess->CestaActive = 1U;
    }
    if (sess->CestaActive != 0U) {
        err = UkeCamCestaVoteNd0(ctx, UKE_CESTA_CRMB_200M);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 74U; goto fail; }
        sess->CestaNd0Voted = 1U;
        sess->S1ClkMask |= (1U << 4U) | (1U << 5U);
    } else {
        err = UkeCamRcgConfigure(ctx, UKE_CAMCC_CAMNOC_RT_CMD_RCGR, UKE_CAMCC_RCG_CFG_PLL0_200M, 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_RT_CBCR, 1, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 74U; goto fail; }
        sess->S1ClkMask |= (1U << 4U);
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_NRT_CBCR, 1, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 75U; goto fail; }
        sess->S1ClkMask |= (1U << 5U);
    }

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_DCD_XO_CBCR, 1, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 76U; goto fail; }
    sess->S1ClkMask |= (1U << 6U);
    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_XO_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 77U; goto fail; }
    sess->S1ClkMask |= (1U << 7U);

    if (sess->CestaActive != 0U) {
        err = UkeCamCestaVoteVcd7(ctx, 1U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 78U; goto fail; }
        sess->CestaVcd7Voted = 1U;
        sess->S1ClkMask |= (1U << 8U) | (1U << 10U) | (1U << 13U);
    } else {
        err = UkeCamRcgConfigure(ctx, UKE_CAMCC_CPHY_RX_CMD_RCGR, UKE_CAMCC_RCG_CFG_PLL0_400M, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 78U; goto fail; }
        sess->S1ClkMask |= (1U << 8U);
    }

    err = UkeCamRcgConfigure(ctx, (isFront != 0U) ? UKE_CAMCC_CSI4PHYTIMER_RCGR : UKE_CAMCC_CSI1PHYTIMER_RCGR,
                             UKE_CAMCC_RCG_CFG_PLL0_400M, 0);
    if (err == UKE_CAM_HW_OK) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase,
                               (isFront != 0U) ? UKE_CAMCC_CSI4PHYTIMER_CBCR : UKE_CAMCC_CSI1PHYTIMER_CBCR, 0, 0);
    }
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 79U; goto fail; }
    sess->S1ClkMask |= (1U << 9U);

    if (sess->CestaActive == 0U) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase,
                               (isFront != 0U) ? UKE_CAMCC_CSIPHY4_CBCR : UKE_CAMCC_CSIPHY1_CBCR, 1, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 80U; goto fail; }
        sess->S1ClkMask |= (1U << 10U);
    }

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_AHB_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 81U; goto fail; }
    sess->S1ClkMask |= (1U << 11U);

    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_IFE_LITE_CSID_RCGR, UKE_CAMCC_RCG_CFG_PLL0_400M, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CSID_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 82U; goto fail; }
    sess->S1ClkMask |= (1U << 12U);

    if (sess->CestaActive == 0U) {
        err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CPHY_CBCR, 1, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 83U; goto fail; }
        sess->S1ClkMask |= (1U << 13U);
    }

    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_IFE_LITE_CMD_RCGR, UKE_CAMCC_RCG_CFG_PLL0_400M, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_IFE_LITE_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 84U; goto fail; }
    sess->S1ClkMask |= (1U << 14U);

    err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_CPAS_IFE_LITE_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 85U; goto fail; }
    sess->S1ClkMask |= (1U << 15U);

    if (UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_QDSS_DEBUG_XO_CBCR, 1, 0) == UKE_CAM_HW_OK) {
        sess->S1ClkMask |= (1U << 19U);
    }
    err = UkeCamRcgConfigure(ctx, UKE_CAMCC_ICP_CMD_RCGR, UKE_CAMCC_RCG_CFG_PLL0_ODD_400M, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_CBCR, 0, 0);
    if (err == UKE_CAM_HW_OK) err = UkeCamCbcrEnable(ctx, ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_AHB_CBCR, 0, 0);
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 87U; goto fail; }
    sess->IcpClksOn = 1U;
    sess->S1ClkMask |= (1U << 16U);

    if (UkeCamCpasQChannelOpen(ctx) == UKE_CAM_HW_OK) {
        sess->QchOpenedOk = 1U;
        sess->S1ClkMask |= (1U << 18U);
    }
    if (sess->CestaActive != 0U) {
        sess->S1ClkMask |= (1U << 17U);
    }
    if (diag != 0) {
        if (ctx->Mmio.CpasTopBase != 0 && ctx->Mmio.CpasTopSize >= UKE_CAM_CPAS_TOP_SIZE) {
            diag->QchStatus = UkeCamRd32(ctx->Mmio.CpasTopBase, UKE_CPAS_TOP_QCHANNEL_STATUS);
        }
        diag->CamnocRtCbcr  = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_RT_CBCR);
        diag->CamnocNrtCbcr = UkeCamRd32(ctx->Mmio.CamCcBase, UKE_CAMCC_CAMNOC_NRT_CBCR);
        diag->GccHfAxiCbcr  = UkeCamRd32(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_HF_AXI_OFF);
        diag->GccSfAxiCbcr  = UkeCamRd32(ctx->Mmio.GccCamPageBase, UKE_GCC_CAMERA_SF_AXI_OFF);
        if (ctx->Mmio.CamCestaBase != 0 && ctx->Mmio.CamCestaSize >= UKE_CAM_CESTA_SIZE) {
            diag->CestaNd0Sts = UkeCamRd32(ctx->Mmio.CamCestaBase, UKE_CESTA_CRMB_STS0);
        }
    }
    UkeCamCbcrDisable(ctx->Mmio.CamCcBase, UKE_CAMCC_ICP_CBCR);

    if (isFront != 0U) {
        volatile uke_u8 *seBase = ctx->Mmio.Qup1Se0Base;
        uke_u32 fwRev = UkeCamRd32(seBase, UKE_GENI_FW_REVISION_RO);
        uke_u32 dmaIf = UkeCamRd32(seBase, UKE_GENI_DMA_IF_EN_RO);
        if (fwRev == 0U || fwRev == 0xFFFFFFFFU || ((fwRev >> 8U) & 0xFFU) != UKE_GENI_PROTO_I2C) {
            err = UKE_CAM_HW_ERR_GENI_BAD_PROTO; sess->LastStep = 61U; goto fail;
        }
        sess->QupUseDma = ((dmaIf & 1U) != 0U) ? 1U : 0U;
        if (sess->QupUseDma != 0U) {
            UKE_CAM_SMMU_BYPASS qupSmmu;
            UkeCamZeroMem(&qupSmmu, (uke_u32)sizeof(qupSmmu));
            err = UkeCamSmmuConfigureBypass(ctx, UKE_CAM_QUP1_SMMU_SID, &qupSmmu);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 62U; goto fail; }
            UkeCamStreamSmmuSave(&qupSmmu, &sess->QupSmmuConfigured, &sess->QupSmmuOwned,
                                 &sess->QupSmmuSlot, &sess->QupSmmuBank, &sess->QupSmmuPageSize);
            if (ctx->Ops.AllocDmaPage == 0 ||
                !ctx->Ops.AllocDmaPage(ctx->Ops.UserCtx, UKE_CAM_GENI_DMA_PAGE_BYTES, &sess->QupDmaVa, &sess->QupDmaPa) ||
                sess->QupDmaVa == 0 || sess->QupDmaPa == 0ULL || sess->QupDmaPa > 0xFFFFFFFFULL) {
                err = UKE_CAM_HW_ERR_DMA_ALLOC; sess->LastStep = 63U; goto fail;
            }
        }
        UkeCamGeniSeInit(seBase, sess->QupUseDma);
    }

    err = UkeCamSmmuConfigureBypassEx(ctx, UKE_CAM_IFE_SMMU_SID, UKE_CAM_IFE_SMMU_SID_MASK, &ifeSmmu);
    if (diag != 0) {
        diag->SmmuSlot = ifeSmmu.Slot;
        diag->SmmuBank = ifeSmmu.Bank;
    }
    if (err != UKE_CAM_HW_OK) { sess->LastStep = 86U; goto fail; }
    UkeCamStreamSmmuSave(&ifeSmmu, &sess->IfeSmmuConfigured, &sess->IfeSmmuOwned,
                         &sess->IfeSmmuSlot, &sess->IfeSmmuBank, &sess->IfeSmmuPageSize);

    if (isFront == 0U) {
        UKE_CAM_REAR_PROBE_RESULT probeRes;
        UkeCamZeroMem(&probeRes, (uke_u32)sizeof(probeRes));

        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK0, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 1U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 50U; goto fail; }
        sess->PinMask |= UKE_CAM_PIN_BIT_MCLK0;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SDA1, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 51U; goto fail; }
        sess->PinMask |= UKE_CAM_PIN_BIT_SDA1;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_CCI0_SCL1, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 0U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 52U; goto fail; }
        sess->PinMask |= UKE_CAM_PIN_BIT_SCL1;
        UkeCamDelay(ctx, UKE_CAM_DELAY_MCLK_SETTLE_US, &dummyUs);

        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_WIDE, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 53U; goto fail; }
        UkeCamDelay(ctx, UKE_CAM_DELAY_RST_SETTLE_US, &dummyUs);

        err = UkeCamHwCciResetAndReadOv13b10(ctx, &probeRes);
        if (diag != 0) {
            diag->SensId  = probeRes.SensId;
            diag->SidUsed = probeRes.SidUsed;
        }
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 60U; goto fail; }
        sess->Sid7 = (uke_u8)probeRes.SidUsed;

        for (i = 0U; i < UKE_OV13B10_INIT_REG_COUNT; ++i) {
            err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, g_UkeOv13b10InitRegs[i].Reg, g_UkeOv13b10InitRegs[i].Val, 0);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 90U; goto fail; }
            if (diag != 0) diag->RegsWritten++;
            if (g_UkeOv13b10InitRegs[i].DelayMs > 0U) UkeCamDelay(ctx, (uke_u32)g_UkeOv13b10InitRegs[i].DelayMs * 1000U, &dummyUs);
        }
        for (i = 0U; i < UKE_OV13B10_MODE2_REG_COUNT; ++i) {
            err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, g_UkeOv13b10Mode2Regs[i].Reg, g_UkeOv13b10Mode2Regs[i].Val, 0);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 91U; goto fail; }
            if (diag != 0) diag->RegsWritten++;
            if (g_UkeOv13b10Mode2Regs[i].DelayMs > 0U) UkeCamDelay(ctx, (uke_u32)g_UkeOv13b10Mode2Regs[i].DelayMs * 1000U, &dummyUs);
        }
        err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x380EU, 0x0CU, 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x380FU, 0x7CU, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 92U; goto fail; }
        if (diag != 0) diag->RegsWritten += 2U;

        if ((flags & 1U) != 0U) {
            err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x5080U, 0x80U, 0);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 93U; goto fail; }
            if (diag != 0) diag->RegsWritten += 1U;
        } else {
            err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x5080U, 0x00U, 0);
            if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3501U, (uke_u8)(1800U >> 8U), 0);
            if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3502U, (uke_u8)(1800U & 0xFFU), 0);
            if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3508U, 0x02U, 0);
            if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3509U, 0x00U, 0);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 93U; goto fail; }
            if (diag != 0) diag->RegsWritten += 5U;
        }
    } else {
        volatile uke_u8 *seBase = ctx->Mmio.Qup1Se0Base;
        uke_u32 attempt;
        int idOk = 0;

        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_MCLK4, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 50U; goto fail; }
        sess->PinMask |= UKE_CAM_FPIN_BIT_MCLK4;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SDA, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 51U; goto fail; }
        sess->PinMask |= UKE_CAM_FPIN_BIT_SDA;
        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_QUP1_SE0_SCL, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 0U, 0U, 0U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 52U; goto fail; }
        sess->PinMask |= UKE_CAM_FPIN_BIT_SCL;
        UkeCamDelay(ctx, UKE_CAM_DELAY_MCLK_SETTLE_US, &dummyUs);

        err = UkeCamHwConfigTlmmPin(ctx, UKE_CAM_GPIO_RESET_FRONT, 0U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_2MA, 1U, 1U, 1U);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 53U; goto fail; }
        UkeCamDelay(ctx, UKE_CAM_DELAY_RST_SETTLE_US, &dummyUs);

        for (attempt = 0U; attempt < 3U; ++attempt) {
            uke_u8 rx[4] = { 0U, 0U, 0U, 0U };
            int gotNack = 0;
            sess->Sid7 = kFrontSids[attempt];
            err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0xFDU, 0x00U);
            if (err == UKE_CAM_HW_OK) {
                err = UkeCamGeniReadReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x00U, rx, 4U, &gotNack);
            }
            if (err == UKE_CAM_HW_OK) {
                if (diag != 0) {
                    diag->SidUsed = sess->Sid7;
                    diag->SensId  = ((uke_u32)rx[0] << 16U) | ((uke_u32)rx[1] << 8U) | (uke_u32)rx[2];
                }
                if (UkeCamCheckChipId(&g_UkeCamFront, rx, 3U)) { idOk = 1; break; }
                err = UKE_CAM_HW_ERR_ID_MISMATCH;
                break;
            }
            if (!gotNack && err != UKE_CAM_HW_ERR_GENI_NACK) break;
        }
        if (!idOk) {
            err = (err != UKE_CAM_HW_OK) ? err : UKE_CAM_HW_ERR_ID_MISMATCH;
            sess->LastStep = 60U; goto fail;
        }

        for (i = 0U; i < UKE_OV08D10_MODE0_REG_COUNT; ++i) {
            err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7,
                                      g_UkeOv08d10Mode0Regs[i].Reg, g_UkeOv08d10Mode0Regs[i].Val);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 90U; goto fail; }
            if (diag != 0) diag->RegsWritten++;
            if (g_UkeOv08d10Mode0Regs[i].DelayMs > 0U) UkeCamDelay(ctx, (uke_u32)g_UkeOv08d10Mode0Regs[i].DelayMs * 1000U, &dummyUs);
        }
        err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0xFDU, 0x01U);
        if ((flags & 1U) != 0U) {
            if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x12U, 0x01U);
            if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x01U, 0x01U);
            if (diag != 0) diag->RegsWritten += 3U;
        } else {
            if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x12U, 0x00U);
            if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x24U, 0x48U);
            if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x01U, 0x01U);
            if (diag != 0) diag->RegsWritten += 4U;
        }
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 93U; goto fail; }
    }

    UkeCamCsiphyProgram2Ph(ctx,
                           (isFront != 0U) ? ctx->Mmio.Csiphy4Base : ctx->Mmio.Csiphy1Base,
                           (isFront != 0U) ? UKE_CSIPHY_LANE_EN_2LN_DPHY : UKE_CSIPHY_LANE_EN_4LN_DPHY,
                           settleCnt);
    sess->PhyActive = 1U;

    {
        volatile uke_u8 *ife = ctx->Mmio.IfeLite0Base;
        uke_u32 waited;
        uke_u32 topIrq = 0U;

        if (diag != 0) {
            diag->CsidHwVer   = UkeCamRd32(ife, UKE_CSID_HW_VERSION);
            diag->VfeTopHwVer = UkeCamRd32(ife, UKE_VFELITE_TOP_HW_VER);
            diag->VfeBusHwVer = UkeCamRd32(ife, UKE_VFELITE_BUS_HW_VER);
        }

        UkeCamWr32(ife, UKE_CSID_TOP_IRQ_MASK, 0x00000001U);
        UkeCamWr32(ife, UKE_CSID_RESET_CFG, 0x00000011U);
        UkeCamWr32(ife, UKE_CSID_RESET_CMD, 0x00000002U);
        UkeCamBarrier();
        for (waited = 0U; waited < 500U; ++waited) {
            topIrq = UkeCamRd32(ife, UKE_CSID_TOP_IRQ_STATUS);
            if ((topIrq & 0x00000001U) != 0U) break;
            UkeCamDelay(ctx, 100U, &dummyUs);
        }
        if ((topIrq & 0x00000001U) == 0U) {
            err = UKE_CAM_HW_ERR_CSID_RESET_TO; sess->LastStep = 100U; goto fail;
        }
        UkeCamWr32(ife, UKE_CSID_TOP_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_RX_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_RDI0_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_BUFDONE_IRQ_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_IRQ_CMD, 0x00000001U);
        UkeCamBarrier();

        UkeCamWr32(ife, UKE_CSID_RDI0_CFG0, 0x002B2240U);
        UkeCamWr32(ife, UKE_CSID_RDI0_CFG1, 0x00008008U);
        UkeCamWr32(ife, UKE_CSID_RDI0_CFG0, 0x802B2240U);
        UkeCamWr32(ife, UKE_CSID_RDI0_ERR_REC_CFG0, 0x00000009U);
        UkeCamWr32(ife, UKE_CSID_RDI0_FMT_MEAS_CFG0, 0x0000000FU);
        UkeCamWr32(ife, UKE_CSID_RX_IRQ_MASK, 0x07FFFFFFU);
        UkeCamWr32(ife, UKE_CSID_RDI0_IRQ_MASK, 0x3FFFFFFFU);
        UkeCamWr32(ife, UKE_CSID_BUFDONE_IRQ_MASK, 0x0000001FU);

        UkeCamWr32(ife, UKE_VFELITE_TOP_DEBUG_CFG, 0x00000003U);
        UkeCamWr32(ife, UKE_VFELITE_BUS_OVF_CLEAR, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_VFELITE_BUS_IRQ_CLEAR0, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_VFELITE_BUS_IRQ_CMD, 0x00000001U);
        UkeCamWr32(ife, UKE_VFELITE_BUS_IRQ_MASK0, 0xFFFFFFFFU);

        UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_ADDR, (uke_u32)(dmaPa0 >> 8U));
        UkeCamWr32(ife, UKE_VFELITE_WM0_ADDR_CFG, (uke_u32)(dmaPa0 & 0xFFU));
        UkeCamWr32(ife, UKE_VFELITE_WM0_FRAME_INCR, needBytes >> 8U);
        if ((flags & 2U) != 0U) {
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG0, 0x0000FFFFU);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG1, 0x00000000U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG2, 0x0000FFFFU);
        } else if (isFront == 0U) {
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG0, (1184U << 16U) | 165U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG1, 0x00000000U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG2, 2640U);
        } else {
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG0, (2448U << 16U) | 255U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG1, 0x00000000U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_CFG2, 4080U);
        }
        UkeCamWr32(ife, UKE_VFELITE_WM0_PACKER_CFG, 0x00000000U);
        UkeCamWr32(ife, UKE_VFELITE_WM0_MMU_PREF_CFG, 0x00000001U);
        UkeCamWr32(ife, UKE_VFELITE_WM0_MMU_PREF_MAX, 0xFFFFFFFFU);
        UkeCamWr32(ife, UKE_VFELITE_WM0_DBG_STAT_CFG, 0x00000B00U);
        UkeCamWr32(ife, UKE_VFELITE_WM0_CFG, ((flags & 2U) != 0U) ? 0x00010001U : 0x00000001U);

        UkeCamWr32(ife, UKE_CSID_RDI0_CTRL, 0x00000001U);
        UkeCamWr32(ife, UKE_CSID_RUP_AUP_CMD, 0x00100010U);
        UkeCamBarrier();

        UkeCamWr32(ife, UKE_CSID_CSI2_RX_CFG0, (isFront != 0U) ? 0x00500101U : 0x00232103U);
        UkeCamWr32(ife, UKE_CSID_CSI2_RX_CFG1, 0x00000041U);
        UkeCamBarrier();
        sess->CsidActive = 1U;
    }

    if (isFront == 0U) {
        uke_u8 rb = 0U;
        err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x0100U, 0x01U, 0);
        if (err != UKE_CAM_HW_OK) { sess->LastStep = 105U; goto fail; }
        if (diag != 0) {
            diag->RegsWritten++;
            if (UkeCamCciRead1OnM1Q1(ctx, sess->Sid7, 0x0100U, &rb) == UKE_CAM_HW_OK) {
                diag->StreamOnReadback = rb;
            }
        }
    } else {
        uke_u8 rb = 0U;
        for (i = 0U; i < 8U; ++i) {
            err = UkeCamGeniWriteReg8(ctx, ctx->Mmio.Qup1Se0Base, sess->QupUseDma,
                                      sess->QupDmaVa, sess->QupDmaPa, sess->Sid7,
                                      kFrontStreamOn[i].Reg, kFrontStreamOn[i].Val);
            if (err != UKE_CAM_HW_OK) { sess->LastStep = 105U; goto fail; }
            if (diag != 0) diag->RegsWritten++;
        }
        if (diag != 0 &&
            UkeCamGeniReadReg8(ctx, ctx->Mmio.Qup1Se0Base, sess->QupUseDma,
                               sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0xA0U, &rb, 1U, 0) == UKE_CAM_HW_OK) {
            diag->StreamOnReadback = rb;
        }
    }
    sess->SensorStreaming = 1U;
    sess->Active          = 1U;
    sess->LastStep        = 0U;
    sess->LastHwError     = UKE_CAM_HW_OK;
    return UKE_CAM_HW_OK;

fail:
    sess->LastHwError = err;
    if (diag != 0) {
        diag->HwError       = err;
        diag->LastStep      = sess->LastStep;
        diag->Stage1ClkMask = sess->S1ClkMask;
    }
    (void)UkeCamHwStreamStop(ctx, sess);
    return err;
}

uke_u32 UkeCamHwStreamStart(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 isFront,
    uke_u64 dmaPa0,
    uke_u64 dmaPa1,
    uke_u32 dmaBytes,
    UKE_CAM_STREAM_SESSION *sess
)
{
    return UkeCamHwStreamStartEx(ctx, isFront, 0U, 0U, dmaPa0, dmaPa1, dmaBytes, sess, 0);
}

uke_u32 UkeCamHwStreamWaitFrame(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess,
    uke_u32 timeoutMs,
    const volatile uke_u32 *stopFlag,
    uke_u32 *outCompletedBufIdx
)
{
    volatile uke_u8 *ife;
    uke_u32 elapsed;
    uke_u32 limitMs = (timeoutMs != 0U) ? timeoutMs : 1000U;
    uke_u64 dummyUs = 0ULL;

    if (ctx == 0 || sess == 0 || sess->Active == 0U || ctx->Mmio.IfeLite0Base == 0 || outCompletedBufIdx == 0) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    ife = ctx->Mmio.IfeLite0Base;

    for (elapsed = 0U; elapsed < limitMs; ++elapsed) {
        uke_u32 busSt, rdiSt, bufSt;
        int frameHit = 0;

        if (stopFlag != 0 && *stopFlag != 0U) {
            return UKE_CAM_HW_ERR_CAPTURE_TO;
        }

        busSt = UkeCamRd32(ife, UKE_VFELITE_BUS_IRQ_STATUS0);
        rdiSt = UkeCamRd32(ife, UKE_CSID_RDI0_IRQ_STATUS);
        bufSt = UkeCamRd32(ife, UKE_CSID_BUFDONE_IRQ_STATUS);
        if ((busSt & 0x00000002U) != 0U || (bufSt & 0x00000002U) != 0U) {
            frameHit = 1;
        } else if ((rdiSt & 0x00000008U) != 0U) {
            UkeCamDelay(ctx, 2000U, &dummyUs);
            frameHit = 1;
        }

        if (frameHit) {
            uke_u32 completedIdx = sess->ActiveBufIdx;
            uke_u32 nextIdx      = completedIdx ^ 1U;
            uke_u64 nextPa       = sess->BufPa[nextIdx];

            UkeCamWr32(ife, UKE_CSID_RDI0_IRQ_CLEAR, 0xFFFFFFFFU);
            UkeCamWr32(ife, UKE_CSID_BUFDONE_IRQ_CLEAR, 0xFFFFFFFFU);
            UkeCamWr32(ife, UKE_CSID_IRQ_CMD, 0x00000001U);
            UkeCamWr32(ife, UKE_VFELITE_BUS_IRQ_CLEAR0, 0xFFFFFFFFU);
            UkeCamWr32(ife, UKE_VFELITE_BUS_IRQ_CMD, 0x00000001U);
            UkeCamWr32(ife, UKE_VFELITE_WM0_IMAGE_ADDR, (uke_u32)(nextPa >> 8U));
            UkeCamWr32(ife, UKE_VFELITE_WM0_ADDR_CFG, (uke_u32)(nextPa & 0xFFU));
            UkeCamWr32(ife, UKE_CSID_RUP_AUP_CMD, 0x00100010U);
            UkeCamDsbSy();

            sess->ActiveBufIdx = nextIdx;
            sess->FramesCaptured++;
            *outCompletedBufIdx = completedIdx;
            return UKE_CAM_HW_OK;
        }

        UkeCamDelay(ctx, 1000U, &dummyUs);
    }

    return UKE_CAM_HW_ERR_CAPTURE_TO;
}

uke_u32 UkeCamHwStreamSetExpGain(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess,
    uke_u32 expLines,
    uke_u32 gainReg
)
{
    uke_u32 err;

    if (ctx == 0 || sess == 0 || sess->Active == 0U) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }

    if (sess->IsFront == 0U) {
        err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3208U, 0x00U, 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3501U, (uke_u8)((expLines >> 8U) & 0xFFU), 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3502U, (uke_u8)(expLines & 0xFFU), 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3508U, (uke_u8)((gainReg >> 8U) & 0x1FU), 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3509U, (uke_u8)(gainReg & 0xF0U), 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3208U, 0x10U, 0);
        if (err == UKE_CAM_HW_OK) err = UkeCamCciWrite16OnM1Q1(ctx, sess->Sid7, 0x3208U, 0xA0U, 0);
        return err;
    } else {
        volatile uke_u8 *seBase = ctx->Mmio.Qup1Se0Base;
        uke_u32 e2 = expLines << 1U;
        if (seBase == 0) return UKE_CAM_HW_ERR_NOT_MAPPED;
        err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0xFDU, 0x01U);
        if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x02U, (uke_u8)((e2 >> 16U) & 0x7FU));
        if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x03U, (uke_u8)((e2 >> 8U) & 0xFFU));
        if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x04U, (uke_u8)(e2 & 0xFEU));
        if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x24U, (uke_u8)(gainReg & 0xFFU));
        if (err == UKE_CAM_HW_OK) err = UkeCamGeniWriteReg8(ctx, seBase, sess->QupUseDma, sess->QupDmaVa, sess->QupDmaPa, sess->Sid7, 0x01U, 0x01U);
        return err;
    }
}

static uke_u32 UkeCamHwCaptureSingleRaw10(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 isFront,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u32 timeoutMs,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u32 dmaBytes,
    UKE_CAM_STAGE1_RESULT *res
)
{
    const uke_u32 frameBytes = (isFront != 0U) ? (4080U * 2448U) : (2640U * 1184U);
    const uke_u32 maxPollMs  = (timeoutMs != 0U && timeoutMs <= 5000U) ? timeoutMs : 500U;
    const uke_u32 targetFrames = ((flags & 1U) != 0U) ? 2U : 3U;
    UKE_CAM_STREAM_SESSION sess;
    uke_u32 err, unwErr, i, f, bufIdx = 0U;
    uke_u32 gotDone = 0U;

    if (ctx == 0 || res == 0 || dmaVa == 0 || dmaPa == 0ULL || dmaBytes < frameBytes) {
        return UKE_CAM_HW_ERR_INVALID_PARAM;
    }
    UkeCamZeroMem(res, (uke_u32)sizeof(*res));
    res->FlagsUsed = flags;
    res->SmmuSlot  = UKE_CAM_SMMU_INVALID_IDX;
    res->SmmuBank  = UKE_CAM_SMMU_INVALID_IDX;

    {
        volatile uke_u32 *w = (volatile uke_u32 *)dmaVa;
        uke_u32 nWords = frameBytes / 4U;
        for (i = 0U; i < nWords; ++i) {
            w[i] = 0xA5A5A5A5U;
        }
        UkeCamDsbSy();
    }

    err = UkeCamHwStreamStartEx(ctx, isFront, flags, settleCntOverride, dmaPa, dmaPa, dmaBytes, &sess, res);
    if (err != UKE_CAM_HW_OK) {
        res->UnwindOk = 1U;
        return err;
    }

    for (f = 0U; f < targetFrames; ++f) {
        if (UkeCamHwStreamWaitFrame(ctx, &sess, maxPollMs, 0, &bufIdx) == UKE_CAM_HW_OK) {
            if ((f + 1U) == targetFrames) {
                gotDone = 1U;
            }
        } else {
            break;
        }
    }

    if (ctx->Mmio.IfeLite0Base != 0) {
        volatile uke_u8 *ife = ctx->Mmio.IfeLite0Base;
        res->RxIrqStat      = UkeCamRd32(ife, UKE_CSID_RX_IRQ_STATUS);
        res->Rdi0IrqStat    = UkeCamRd32(ife, UKE_CSID_RDI0_IRQ_STATUS);
        res->BufDoneIrqStat = UkeCamRd32(ife, UKE_CSID_BUFDONE_IRQ_STATUS);
        res->BusIrqStat     = UkeCamRd32(ife, UKE_VFELITE_BUS_IRQ_STATUS0);
        res->TotalPkts      = UkeCamRd32(ife, UKE_CSID_TOTAL_PKTS_RCVD);
        res->StatsEcc       = UkeCamRd32(ife, UKE_CSID_STATS_ECC);
        res->TotalCrcErr    = UkeCamRd32(ife, UKE_CSID_TOTAL_CRC_ERR);
        res->FormatMeasure0 = UkeCamRd32(ife, UKE_CSID_RDI0_FMT_MEAS0);
        res->ByteCntrPing   = UkeCamRd32(ife, UKE_CSID_RDI0_DBG_BYTE_PING);
        res->WmAddrStat0    = UkeCamRd32(ife, UKE_VFELITE_WM0_ADDR_STAT0);
        res->BusViolation   = UkeCamRd32(ife, UKE_VFELITE_BUS_CCIF_VIOL);
        res->BusOverflow    = UkeCamRd32(ife, UKE_VFELITE_BUS_OVF_STATUS);
        res->BusImgSizeViol = UkeCamRd32(ife, UKE_VFELITE_BUS_IMGSIZE_VIOL);
    }

    UkeCamDsbSy();
    {
        uke_u32 nonSent = 0U;
        for (i = 0U; i < frameBytes; ++i) {
            if (dmaVa[i] != 0xA5U) {
                nonSent++;
            }
        }
        res->NonSentinelBytes = nonSent;
        for (i = 0U; i < 4U; ++i) {
            res->FirstWords[i] = ((const volatile uke_u32 *)dmaVa)[i];
        }
    }
    if (!gotDone && res->NonSentinelBytes == 0U) {
        err           = UKE_CAM_HW_ERR_CAPTURE_TO;
        res->HwError  = err;
        res->LastStep = 110U;
    }

    res->Stage1ClkMask = sess.S1ClkMask;
    unwErr = UkeCamHwStreamStop(ctx, &sess);
    res->UnwindOk = (unwErr == UKE_CAM_HW_OK) ? 1U : 0U;
    return err;
}

uke_u32 UkeCamHwCaptureRearRaw10(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u32 timeoutMs,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u32 dmaBytes,
    UKE_CAM_STAGE1_RESULT *res
)
{
    return UkeCamHwCaptureSingleRaw10(ctx, 0U, flags, settleCntOverride, timeoutMs, dmaVa, dmaPa, dmaBytes, res);
}

uke_u32 UkeCamHwCaptureFrontRaw10(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u32 timeoutMs,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u32 dmaBytes,
    UKE_CAM_STAGE1_RESULT *res
)
{
    return UkeCamHwCaptureSingleRaw10(ctx, 1U, flags, settleCntOverride, timeoutMs, dmaVa, dmaPa, dmaBytes, res);
}
