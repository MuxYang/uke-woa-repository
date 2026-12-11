// SPDX-License-Identifier: MIT
#include "uke_audio_proto.h"

/* =========================================================================
 * .50 SoundWire capture map selection (registry A/B)
 *
 * Map 0 reproduces the .42/.49 tuple exactly.  Map 1 is the shipping OS3
 * vendor configuration: ADC3 slave data port 1 mask 1 -> SWRM_TX3_CH1 (0x36)
 * -> master physical port 4 mask 1 -> SWR_MIC8 -> DEC5.  Every field below is
 * taken from the current driver arithmetic or that vendor tuple; no field is
 * invented.  DEC5 and SWR_MIC8 do not move with the port map, so the decimator
 * mask is deliberately identical for both maps.
 * ========================================================================= */

UINT32 UkeAudioSelectMicMap(UINT32 requestedSel, UKE_AUDIO_MIC_MAP *outMap)
{
    UKE_AUDIO_MIC_MAP map;
    UINT32 effective = requestedSel;

    /* Fail closed: only the two derived maps exist.  The research note's
     * selector 2 would also need an undocumented TX SMIC MUX5 value, so an
     * unknown selector falls back to the default map instead of guessing. */
    if (effective != UKE_AUDIO_MIC_MAP_SEL_LEGACY && effective != UKE_AUDIO_MIC_MAP_SEL_ADC3) {
        effective = UKE_AUDIO_MIC_MAP_DEFAULT;
    }
    map.Sel = effective;
    if (effective == UKE_AUDIO_MIC_MAP_SEL_ADC3) {
        map.SlavePort  = 1U;  /* Vendor DT tx_swr_ch_map: ADC3 port_num = 1 */
        map.MasterPort = 4U;  /* SWRM_TX3_CH1 = 0x36 -> physical port 4 */
    } else {
        map.SlavePort  = 2U;  /* .42/.49 tuple: DMIC0 row port_num = 2 */
        map.MasterPort = 3U;  /* SWRM_TX2_CH1 = 0x32 -> physical port 3 */
    }
    map.ChannelMask   = 1U;  /* Vendor mask 1 on both slave and master side */
    map.Offset        = 1U;  /* UC1 slave offset1; master offset1 */
    map.Interval      = 1U;  /* (2 * 4.8 MHz / 4.8 MHz) - 1 */
    map.Lane          = 0U;
    map.DecimatorMask = (1U << 5U); /* DEC5 = SWR_MIC8, map-independent */
    if (outMap != 0) {
        *outMap = map;
    }
    return effective;
}

UINT32 UkeAudioSelectMicBiasFix(UINT32 requestedFix)
{
    if (requestedFix == UKE_AUDIO_MIC_BIAS_FIX_LEGACY ||
        requestedFix == UKE_AUDIO_MIC_BIAS_FIX_VENDOR) {
        return requestedFix;
    }
    return UKE_AUDIO_MIC_BIAS_FIX_DEFAULT;
}

UINT32 UkeAudioSelectMicFrame(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_FRAME_VENDOR)
        ? UKE_AUDIO_MIC_FRAME_VENDOR
        : UKE_AUDIO_MIC_FRAME_DEFAULT;
}

UINT32 UkeAudioSelectMicHCtrl(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_HCTRL_SKIP)
        ? UKE_AUDIO_MIC_HCTRL_SKIP
        : UKE_AUDIO_MIC_HCTRL_LEGACY;
}

UINT32 UkeAudioMicSlaveBankBase(UINT32 slavePort, UINT32 bank)
{
    return 0x0120U + (0x100U * slavePort) + (0x10U * bank);
}

UINT32 UkeAudioMicMasterBankBase(UINT32 masterPort, UINT32 bank)
{
    return 0x1024U + (0x100U * masterPort) + (0x40U * bank);
}

UINT32 UkeAudioMicMasterPortValue(const UKE_AUDIO_MIC_MAP *map)
{
    if (map == 0) {
        return 0U;
    }
    return ((map->ChannelMask & 0xFFU) << 24U) |
           ((map->Offset & 0xFFU) << 8U) |
           (map->Interval & 0xFFU);
}

UINT32 UkeAudioBuildMicBiasWrites(UINT32 micBiasFix, UKE_AUDIO_MICB_WRITE outWrites[2])
{
    if (outWrites == 0) {
        return 0U;
    }
    if (UkeAudioSelectMicBiasFix(micBiasFix) == UKE_AUDIO_MIC_BIAS_FIX_VENDOR) {
        outWrites[0].Reg   = UKE_AUDIO_MICB3_TEST_CTL_1;
        outWrites[0].Mask  = UKE_AUDIO_MICB3_NOISE_FILT_RES_MASK;
        outWrites[0].Value = UKE_AUDIO_MICB3_NOISE_FILT_RES_VALUE;
        outWrites[1].Reg   = UKE_AUDIO_MICB3_TEST_CTL_2;
        outWrites[1].Mask  = UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_MASK;
        outWrites[1].Value = UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_VALUE;
    } else {
        outWrites[0].Reg   = UKE_AUDIO_MICB3_TEST_CTL_1_LEGACY;
        outWrites[0].Mask  = UKE_AUDIO_MICB3_NOISE_FILT_RES_MASK;
        outWrites[0].Value = UKE_AUDIO_MICB3_NOISE_FILT_RES_VALUE;
        outWrites[1].Reg   = UKE_AUDIO_MICB3_TEST_CTL_2_LEGACY;
        outWrites[1].Mask  = UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_MASK;
        outWrites[1].Value = UKE_AUDIO_MICB3_IBIAS_LDO_DRIVER_VALUE;
    }
    return 2U;
}

/* =========================================================================
 * .53 read-only codec/SoundWire snapshot
 *
 * P0 (post-reset/OTP defaults), P1 (end of codec init) and P3 (after
 * GRAPH_STOP) export the same full audit set: the WCD939x bank/SCP
 * registers, the DP1 slave ports, the SWR TX master and the LPASS TX macro.
 * P2 (live capture, 1.5 s after the first READ_DONE) is the small set that
 * discriminates a silent ADC path.  A failed read is exported as
 * 0xFFFFFFFF; the driver counts it in SwrTxReadFailureCount.
 * ========================================================================= */

#define UKE_AUDIO_SNAP_FULL_AUDIT(P) \
    { L"Snap" P L"_3001", 0x3001U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3025", 0x3025U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3071", 0x3071U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3072", 0x3072U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3073", 0x3073U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_308F", 0x308FU, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3128", 0x3128U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3140", 0x3140U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3141", 0x3141U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_31DF", 0x31DFU, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_31E1", 0x31E1U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_345B", 0x345BU, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3010", 0x3010U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3011", 0x3011U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3405", 0x3405U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3408", 0x3408U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3409", 0x3409U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3411", 0x3411U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3417", 0x3417U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_3457", 0x3457U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0202", 0x0202U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0203", 0x0203U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0220", 0x0220U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0222", 0x0222U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0224", 0x0224U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0226", 0x0226U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0228", 0x0228U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0230", 0x0230U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0231", 0x0231U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0232", 0x0232U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0233", 0x0233U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0234", 0x0234U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0235", 0x0235U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0238", 0x0238U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_02D4", 0x02D4U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_02D5", 0x02D5U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0040", 0x0040U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0041", 0x0041U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_0044", 0x0044U, UKE_AUDIO_SNAP_SRC_CODEC }, \
    { L"Snap" P L"_101C", 0x101CU, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_105C", 0x105CU, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_104C", 0x104CU, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1090", 0x1090U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_5000", 0x5000U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_5060", 0x5060U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_5064", 0x5064U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1424", 0x1424U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1464", 0x1464U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1428", 0x1428U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1468", 0x1468U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1434", 0x1434U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1474", 0x1474U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1438", 0x1438U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1478", 0x1478U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_143C", 0x143CU, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_147C", 0x147CU, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_1354", 0x1354U, UKE_AUDIO_SNAP_SRC_MASTER }, \
    { L"Snap" P L"_0128", 0x0128U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_012C", 0x012CU, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0680", 0x0680U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0684", 0x0684U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_068C", 0x068CU, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0698", 0x0698U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0000", 0x0000U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0004", 0x0004U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0008", 0x0008U, UKE_AUDIO_SNAP_SRC_TXMACRO }, \
    { L"Snap" P L"_0090", 0x0090U, UKE_AUDIO_SNAP_SRC_TXMACRO }

static const UKE_AUDIO_SNAP_REG g_UkeAudioSnapFullP0[] = {
    UKE_AUDIO_SNAP_FULL_AUDIT(L"P0")
};
static const UKE_AUDIO_SNAP_REG g_UkeAudioSnapFullP1[] = {
    UKE_AUDIO_SNAP_FULL_AUDIT(L"P1")
};
static const UKE_AUDIO_SNAP_REG g_UkeAudioSnapFullP3[] = {
    UKE_AUDIO_SNAP_FULL_AUDIT(L"P3")
};

/* Live capture set: codec ADC/TXFE state, both DP1 slave banks, the two
 * master data-port banks plus the clock status, the DEC5 TX macro, the
 * active AMIC1/MICBIAS1 selection, trim and ADC3 gain, plus .61 VA_MACRO
 * SWR_MIC_CTL0..2, VA MCLK mux (0x06E28000), TX5 CFG0, and WCD TXD2 FSM debug. */
static const UKE_AUDIO_SNAP_REG g_UkeAudioSnapP2[] = {
    { L"SnapP2_308F", 0x308FU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_31DF", 0x31DFU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_31E1", 0x31E1U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_0230", 0x0230U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_0330", 0x0330U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_1464", 0x1464U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"SnapP2_1364", 0x1364U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"SnapP2_5064", 0x5064U, UKE_AUDIO_SNAP_SRC_MASTER },
    { L"SnapP2_0680", 0x0680U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"SnapP2_3022", 0x3022U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_306B", 0x306BU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_306C", 0x306CU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_345A", 0x345AU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_3010", 0x3010U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_3128", 0x3128U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_3481", 0x3481U, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_34AB", 0x34ABU, UKE_AUDIO_SNAP_SRC_CODEC },
    { L"SnapP2_0684", 0x0684U, UKE_AUDIO_SNAP_SRC_TXMACRO },
    { L"SnapP2_VAD0", 0x00D0U, UKE_AUDIO_SNAP_SRC_VAMACRO },
    { L"SnapP2_VAD4", 0x00D4U, UKE_AUDIO_SNAP_SRC_VAMACRO },
    { L"SnapP2_VAD8", 0x00D8U, UKE_AUDIO_SNAP_SRC_VAMACRO }
};

UINT32 UkeAudioSelectMicSnap(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_SNAP_ON) ? UKE_AUDIO_MIC_SNAP_ON : UKE_AUDIO_MIC_SNAP_DEFAULT;
}

UINT32 UkeAudioSelectMicTxfeInit(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_TXFE_INIT_ON) ? UKE_AUDIO_MIC_TXFE_INIT_ON : UKE_AUDIO_MIC_TXFE_INIT_DEFAULT;
}

const UKE_AUDIO_SNAP_REG *UkeAudioSnapPhaseRegs(UINT32 phase, UINT32 *outCount)
{
    const UKE_AUDIO_SNAP_REG *regs;
    UINT32 count;

    switch (phase) {
    case UKE_AUDIO_SNAP_PHASE_P0:
        regs  = g_UkeAudioSnapFullP0;
        count = (UINT32)(sizeof(g_UkeAudioSnapFullP0) / sizeof(g_UkeAudioSnapFullP0[0]));
        break;
    case UKE_AUDIO_SNAP_PHASE_P1:
        regs  = g_UkeAudioSnapFullP1;
        count = (UINT32)(sizeof(g_UkeAudioSnapFullP1) / sizeof(g_UkeAudioSnapFullP1[0]));
        break;
    case UKE_AUDIO_SNAP_PHASE_P2:
        regs  = g_UkeAudioSnapP2;
        count = (UINT32)(sizeof(g_UkeAudioSnapP2) / sizeof(g_UkeAudioSnapP2[0]));
        break;
    case UKE_AUDIO_SNAP_PHASE_P3:
        regs  = g_UkeAudioSnapFullP3;
        count = (UINT32)(sizeof(g_UkeAudioSnapFullP3) / sizeof(g_UkeAudioSnapFullP3[0]));
        break;
    default:
        regs  = 0;
        count = 0U;
        break;
    }
    if (outCount != 0) {
        *outCount = count;
    }
    return regs;
}

UINT32 UkeAudioSnapValue(UINT32 readOk, UINT32 rawValue)
{
    return (readOk != 0U) ? rawValue : UKE_AUDIO_SNAP_READ_FAILED;
}

UINT32 UkeAudioPackSnap(
    UKE_AUDIO_SNAP_PACK *outPack,
    UINT32 phase,
    UINT32 seq,
    UINT32 ms,
    UINT32 capBuffers,
    UINT32 capRunning,
    const UINT32 *values,
    UINT32 valueCount
)
{
    UINT32 i, count;

    if (outPack == 0) {
        return 0U;
    }
    count = valueCount;
    if (count > UKE_AUDIO_SNAP_MAX_REGS) {
        count = UKE_AUDIO_SNAP_MAX_REGS;
    }
    outPack->Phase      = phase;
    outPack->Seq        = seq;
    outPack->Ms         = ms;
    outPack->CapBuffers = capBuffers;
    outPack->CapRunning = capRunning;
    outPack->Count      = count;
    for (i = 0U; i < count; ++i) {
        outPack->Values[i] = (values != 0) ? values[i] : UKE_AUDIO_SNAP_READ_FAILED;
    }
    return count;
}

UINT32 UkeAudioRmwValue(UINT32 oldValue, UINT32 mask, UINT32 value)
{
    return (oldValue & ~mask) | (value & mask);
}

UINT32 UkeAudioSelectMicHpfBypass(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_HPF_BYPASS_ON)
        ? UKE_AUDIO_MIC_HPF_BYPASS_ON
        : UKE_AUDIO_MIC_HPF_BYPASS_DEFAULT;
}

UINT32 UkeAudioTx5PathCfg0ValueEx(UINT32 oldValue, UINT32 hpfBypass)
{
    if (UkeAudioSelectMicHpfBypass(hpfBypass) != 0U) {
        return UkeAudioRmwValue(oldValue & ~UKE_AUDIO_TX5_PATH_CFG0_BIT4,
                                UKE_AUDIO_TX5_PATH_CFG0_MASK,
                                UKE_AUDIO_TX5_PATH_CFG0_VALUE);
    }
    return UkeAudioRmwValue(oldValue | UKE_AUDIO_TX5_PATH_CFG0_BIT4,
                            UKE_AUDIO_TX5_PATH_CFG0_MASK,
                            UKE_AUDIO_TX5_PATH_CFG0_VALUE);
}

UINT32 UkeAudioTx5PathCfg0Value(UINT32 oldValue)
{
    return UkeAudioTx5PathCfg0ValueEx(oldValue, UKE_AUDIO_MIC_HPF_BYPASS_OFF);
}

UINT32 UkeAudioVaSwrMicCtlValue(UINT32 oldValue)
{
    return UkeAudioRmwValue(oldValue,
                            UKE_AUDIO_VA_SWR_MIC_CTL_MASK,
                            UKE_AUDIO_VA_SWR_MIC_CTL_DIV1);
}

UINT32 UkeAudioBuildTxMacroInitWrites(UKE_AUDIO_MMIO_RMW outWrites[3])
{
    if (outWrites == 0) {
        return 0U;
    }
    /* OS4 lpass_cdc_tx_macro_mclk_enable (is-used-swr-gpio=0):
     * write ONLY +0x0000 |= 1, +0x0004 |= 1, and factory TX0_PATH_SEC7 +0x042C.
     * Spurious +0x0008 and +0x0090 writes are intentionally omitted. */
    outWrites[0].Offset = 0x0000U;
    outWrites[0].Mask   = 0x00000001U;
    outWrites[0].Value  = 0x00000001U;
    outWrites[1].Offset = 0x0004U;
    outWrites[1].Mask   = 0x00000001U;
    outWrites[1].Value  = 0x00000001U;
    outWrites[2].Offset = 0x042CU;
    outWrites[2].Mask   = 0x0000007FU;
    outWrites[2].Value  = 0x0000000AU;
    return 3U;
}

static const UKE_AUDIO_PRM_CLOCK g_UkeAudioPrmCoreClocks[] = {
    { UKE_AR_CLK_TX_CORE_MCLK, 19200000U }
};

const UKE_AUDIO_PRM_CLOCK *UkeAudioGetPrmCoreClocks(UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = (UINT32)(sizeof(g_UkeAudioPrmCoreClocks) / sizeof(g_UkeAudioPrmCoreClocks[0]));
    }
    return g_UkeAudioPrmCoreClocks;
}

UINT32 UkeAudioBuildTxd2EnableWrites(UKE_AUDIO_MICB_WRITE outWrites[3])
{
    if (outWrites == 0) {
        return 0U;
    }
    /* OS4 wcd939x_enable_req (0x45c4..0x4618):
     * 1. Clear 0x3409 bit 6 (TXD2_CLK_EN = 0) if previously set
     * 2. Write 0x3411[3:0] = 0x05 (TXD2_MODE = ADC_LP)
     * 3. Raise 0x3409 bit 6 (TXD2_CLK_EN 0 -> 1) */
    outWrites[0].Reg   = 0x3409U;
    outWrites[0].Mask  = 0x40U;
    outWrites[0].Value = 0x00U;
    outWrites[1].Reg   = 0x3411U;
    outWrites[1].Mask  = 0x0FU;
    outWrites[1].Value = 0x05U;
    outWrites[2].Reg   = 0x3409U;
    outWrites[2].Mask  = 0x40U;
    outWrites[2].Value = 0x40U;
    return 3U;
}

UINT32 UkeAudioSelectMicBias1Order(UINT32 effectiveMicInputSel, UINT32 requestedOrder)
{
    if (effectiveMicInputSel != UKE_AUDIO_MIC_INPUT_AMIC1) {
        return 0U;
    }
    return (requestedOrder <= 2U) ? requestedOrder : 0U;
}

void UkeAudioResolveMicSelectors(
    const UKE_AUDIO_MIC_SELECTORS_RAW *raw,
    UKE_AUDIO_MIC_SELECTORS *out
)
{
    if (raw == 0 || out == 0) {
        return;
    }
    out->MicMapSelRequested = raw->MicMapSel;
    out->MicMapSel = UkeAudioSelectMicMap(raw->MicMapSel, &out->MicMap);
    out->MicMapRejected = (out->MicMapSel != raw->MicMapSel) ? 1U : 0U;

    out->MicBiasFixRequested = raw->MicBiasFix;
    out->MicBiasFix = UkeAudioSelectMicBiasFix(raw->MicBiasFix);
    out->MicBiasFixRejected = (out->MicBiasFix != raw->MicBiasFix) ? 1U : 0U;

    out->MicFrameSelRequested = raw->MicFrameSel;
    out->MicFrameSel = UkeAudioSelectMicFrame(raw->MicFrameSel);
    out->MicFrameRejected = (out->MicFrameSel != raw->MicFrameSel) ? 1U : 0U;
    out->MicSwrFrameEffective = (out->MicFrameSel == UKE_AUDIO_MIC_FRAME_VENDOR)
        ? UKE_AUDIO_MIC_SWR_FRAME_CFG_VENDOR
        : UKE_AUDIO_MIC_SWR_FRAME_CFG;

    out->MicHCtrlSelRequested = raw->MicHCtrlSel;
    out->MicHCtrlSel = UkeAudioSelectMicHCtrl(raw->MicHCtrlSel);
    out->MicHCtrlRejected = (out->MicHCtrlSel != raw->MicHCtrlSel) ? 1U : 0U;

    out->MicSnapEnRequested = raw->MicSnapEn;
    out->MicSnapEn = UkeAudioSelectMicSnap(raw->MicSnapEn);
    out->MicSnapRejected = (out->MicSnapEn != raw->MicSnapEn) ? 1U : 0U;

    out->MicTxfeInitRequested = raw->MicTxfeInit;
    out->MicTxfeInit = UkeAudioSelectMicTxfeInit(raw->MicTxfeInit);
    out->MicTxfeInitRejected = (out->MicTxfeInit != raw->MicTxfeInit) ? 1U : 0U;

    out->MicInputSelRequested = raw->MicInputSel;
    out->MicInputSel = UkeAudioSelectMicInput(raw->MicInputSel);
    out->MicInputSelRejected = (out->MicInputSel != raw->MicInputSel) ? 1U : 0U;

    out->MicAdc3GainRequested = raw->MicAdc3Gain;

    out->MicBias1OrderRequested = raw->MicBias1Order;
    out->MicBias1Order = UkeAudioSelectMicBias1Order(out->MicInputSel, raw->MicBias1Order);
    out->MicBias1OrderRejected = (out->MicBias1Order != raw->MicBias1Order) ? 1U : 0U;

    out->MicHpfBypassRequested = raw->MicHpfBypass;
    out->MicHpfBypass = UkeAudioSelectMicHpfBypass(raw->MicHpfBypass);
    out->MicHpfBypassRejected = (out->MicHpfBypass != raw->MicHpfBypass) ? 1U : 0U;
}

UINT32 UkeAudioMicCodecNeedsReinit(
    const UKE_AUDIO_MIC_SELECTORS *prev,
    const UKE_AUDIO_MIC_SELECTORS *next
)
{
    UKE_AUDIO_MICB_WRITE prevAdc, nextAdc;

    if (prev == 0 || next == 0) {
        return 0U;
    }
    if (prev->MicMapSel != next->MicMapSel ||
        prev->MicBiasFix != next->MicBiasFix ||
        prev->MicFrameSel != next->MicFrameSel ||
        prev->MicHCtrlSel != next->MicHCtrlSel ||
        prev->MicTxfeInit != next->MicTxfeInit ||
        prev->MicInputSel != next->MicInputSel ||
        prev->MicBias1Order != next->MicBias1Order ||
        prev->MicHpfBypass != next->MicHpfBypass) {
        return 1U;
    }
    prevAdc = UkeAudioAdc3EnableWrite(prev->MicAdc3GainRequested);
    nextAdc = UkeAudioAdc3EnableWrite(next->MicAdc3GainRequested);
    if (prevAdc.Reg != nextAdc.Reg || prevAdc.Mask != nextAdc.Mask || prevAdc.Value != nextAdc.Value) {
        return 1U;
    }
    if (prev->MicSnapEn == 0U && next->MicSnapEn != 0U) {
        return 1U;
    }
    return 0U;
}

UINT32 UkeAudioRefreshMicSelectors(
    UINT32 capGraphOpen,
    const UKE_AUDIO_MIC_SELECTORS *current,
    const UKE_AUDIO_MIC_SELECTORS_RAW *raw,
    UKE_AUDIO_MIC_SELECTORS *outNext,
    UINT32 *outCodecReinit
)
{
    if (outCodecReinit != 0) {
        *outCodecReinit = 0U;
    }
    if (current == 0 || raw == 0 || outNext == 0) {
        return 0U;
    }
    if (capGraphOpen != 0U) {
        *outNext = *current;
        return 0U;
    }
    UkeAudioResolveMicSelectors(raw, outNext);
    if (outCodecReinit != 0) {
        *outCodecReinit = UkeAudioMicCodecNeedsReinit(current, outNext);
    }
    return 1U;
}

UINT32 UkeAudioBuildMicTxfeWrites(UINT32 micTxfeInit, UKE_AUDIO_MICB_WRITE outWrites[4])
{
    if (outWrites == 0) {
        return 0U;
    }
    if (UkeAudioSelectMicTxfeInit(micTxfeInit) != UKE_AUDIO_MIC_TXFE_INIT_ON) {
        return 0U;
    }
    /* Installed wcd939x_dlkm wcd939x_init_reg TXFE values, in module order.
     * Each is a read-modify-write; a failed read skips that write and is
     * counted in SwrTxReadFailureCount by the caller's read helper. */
    outWrites[0].Reg   = 0x31E1U;
    outWrites[0].Mask  = 0xF0U;
    outWrites[0].Value = 0x10U;
    outWrites[1].Reg   = 0x31E1U;
    outWrites[1].Mask  = 0x0FU;
    outWrites[1].Value = 0x04U;
    outWrites[2].Reg   = 0x31DFU;
    outWrites[2].Mask  = 0x1FU;
    outWrites[2].Value = 0x08U;
    outWrites[3].Reg   = 0x308FU;
    outWrites[3].Mask  = 0x01U;
    outWrites[3].Value = 0x00U;
    return 4U;
}

UINT32 UkeAudioSelectMicInput(UINT32 requestedSel)
{
    return (requestedSel == UKE_AUDIO_MIC_INPUT_AMIC1)
               ? UKE_AUDIO_MIC_INPUT_AMIC1
               : UKE_AUDIO_MIC_INPUT_AMIC3;
}

static const UKE_AUDIO_WCD_RAIL g_UkeAudioWcdRails[] = {
    { "ldob7", 1800U, 1U, UKE_AUDIO_PMIC5_LDO_MODE_NPM,  (1U << 0) },
    { "bobb1", 3296U, 1U, UKE_AUDIO_PMIC5_BOB_MODE_AUTO, (1U << 1) }
};

const UKE_AUDIO_WCD_RAIL *UkeAudioGetWcdRails(UINT32 *outCount)
{
    if (outCount != 0) {
        *outCount = (UINT32)(sizeof(g_UkeAudioWcdRails) / sizeof(g_UkeAudioWcdRails[0]));
    }
    return g_UkeAudioWcdRails;
}

int UkeAudioEnableMicBias1(UINT32 order, void *context, UKE_MIC_REG_READ readReg,
                          UKE_MIC_REG_WRITE writeReg, UKE_MIC_BIAS_RESULT *result)
{
    /* Same seven register writes, values and masks as the .57 AMIC1 path.
     * The factory first-enable sequence establishes clocks and LDO drive
     * before applying the MICB1 enable edge. */
    static const UKE_AUDIO_MICB_WRITE steps[] = {
        {0x3128U, 0x07U, 0x01U}, {0x306BU, 0xE0U, 0xE0U},
        {0x3409U, 0xF0U, 0xF0U}, {0x3408U, 0x18U, 0x18U},
        {0x3417U, 0x01U, 0x01U}, {0x306CU, 0x07U, 0x01U},
        {0x3022U, 0xFFU, 0x63U}
    };
    static const UINT8 factory[] = {0, 1, 2, 3, 4, 5, 6};
    static const UINT8 control[] = {0, 6, 1, 5, 3, 4, 2};
    const UINT8 *sequence = order == 1U ? factory : control;
    UINT8 previous[sizeof(steps) / sizeof(steps[0])];
    UINT32 i, dirty = 0U;
    UINT8 now;
    result->FailedReg = result->RollbackPending = result->AlreadyPowered = 0U;
    if (!readReg(context, 0x3022U, &now)) {
        result->FailedReg = 0x3022U;
        return 0;
    }
    if ((now & 0xC0U) != 0U) {
        result->FailedReg = 0x3022U;
        result->AlreadyPowered = 1U;
        return 0;
    }
    for (i = 0U; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        const UINT32 slot = sequence[i];
        const UKE_AUDIO_MICB_WRITE *s = &steps[slot];
        if (!readReg(context, s->Reg, &previous[slot])) {
            result->FailedReg = s->Reg;
            break;
        }
        if (s->Reg == 0x3022U && (previous[slot] & 0xC0U) != 0U) {
            /* Bias became owned by another path during setup. Preserve its clocks. */
            result->FailedReg = s->Reg;
            result->AlreadyPowered = 1U;
            result->RollbackPending = dirty;
            return 0;
        }
        if (((previous[slot] ^ s->Value) & s->Mask) != 0U)
            dirty |= 1U << slot;
        now = (UINT8)UkeAudioRmwValue(previous[slot], s->Mask, s->Value);
        if (!writeReg(context, s->Reg, now) || !readReg(context, s->Reg, &now) ||
            ((now ^ s->Value) & s->Mask) != 0U) {
            result->FailedReg = s->Reg;
            break;
        }
    }
    if (result->FailedReg == 0U)
        return 1;

    /* A queued write can take effect even if its confirmation failed. Undo
     * only changed fields, in reverse order, preserving unrelated bits. */
    for (i = 0U; i <= sizeof(factory); ++i) {
        /* Both orders must prove bias off before dropping any clock. */
        const UINT32 slot = (i == 0U) ? 6U : sequence[sizeof(factory) - i];
        const UKE_AUDIO_MICB_WRITE *s = &steps[slot];
        if ((dirty & (1U << slot)) == 0U)
            continue;
        if (readReg(context, s->Reg, &now)) {
            if (((now ^ previous[slot]) & s->Mask) == 0U ||
                (writeReg(context, s->Reg, (UINT8)UkeAudioRmwValue(now, s->Mask, previous[slot])) &&
                 readReg(context, s->Reg, &now) && ((now ^ previous[slot]) & s->Mask) == 0U)) {
                dirty &= ~(1U << slot);
                continue;
            }
        }
        if (s->Reg == 0x3022U)
            break; /* Retain prerequisites if we cannot confirm bias removal. */
    }
    result->RollbackPending = dirty;
    return 0;
}

UKE_AUDIO_MICB_WRITE UkeAudioAdc3EnableWrite(UINT32 requestedGain)
{
    /* OS4 wcd939x_dlkm.ko NEVER sets bit 7 (0x80) of WCD939X_ANA_TX_CH3 (0x3010).
     * Clear bit 7 while preserving PWR_LEVEL bits [6:5].  Valid WCD9395 analog PGA
     * gains 1..20 dB (OS4 factory default = 6 dB -> 0x26) program TX_CH3_GAIN [4:0]. */
    UKE_AUDIO_MICB_WRITE write = { 0x3010U, 0x80U, 0x00U };
    if (requestedGain >= 1U && requestedGain <= UKE_AUDIO_MIC_ADC3_GAIN_MAX) {
        write.Mask |= 0x1FU; /* TX_CH3_GAIN */
        write.Value |= (UINT8)requestedGain;
    }
    return write;
}

UINT32 UkeAudioBuildMicInputWrites(UINT32 micInputSel, UKE_AUDIO_MICB_WRITE outWrites[4])
{
    if (outWrites == 0) {
        return 0U;
    }
    if (UkeAudioSelectMicInput(micInputSel) != UKE_AUDIO_MIC_INPUT_AMIC1) {
        return 0U;
    }
    /* OS4 runtime route: ADC3 MUX CH3_AMIC1, MICBIAS1 enable at 2.75 V,
     * plus the AMIC1 bias filter/driver fields.  Each is a read-modify-write;
     * a failed read skips that write and increments SwrTxReadFailureCount. */
    outWrites[0].Reg   = 0x3128U;
    outWrites[0].Mask  = 0x07U;
    outWrites[0].Value = 0x01U; /* CH3_AMIC1 */
    outWrites[1].Reg   = 0x3022U;
    outWrites[1].Mask  = 0xFFU;
    outWrites[1].Value = 0x63U; /* MICBIAS1 enable + 2.75 V */
    outWrites[2].Reg   = 0x306BU;
    outWrites[2].Mask  = 0xE0U;
    outWrites[2].Value = 0xE0U;
    outWrites[3].Reg   = 0x306CU;
    outWrites[3].Mask  = 0x07U;
    outWrites[3].Value = 0x01U;
    return 4U;
}

