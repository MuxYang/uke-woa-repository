// SPDX-License-Identifier: MIT
#include "uke_usb_phy_hw.h"

/*
 * PM7550BA eusb2-repeater@fd00 tuning tables from uke-cliffs7-board.dts:
 *   qcom,param-override-seq-host
 *   qcom,param-override-seq (device default)
 */
static const UKE_USB_REG_PAIR8 g_UkeEusb2HostTune[UKE_USB_EUSB2_TUNE_COUNT] = {
    { 0x50U, 0x00U },
    { 0x51U, 0x08U },
    { 0x52U, 0x05U },
    { 0x53U, 0x07U },
    { 0x54U, 0x02U },
    { 0x55U, 0x01U },
    { 0x56U, 0x00U },
    { 0x57U, 0x06U },
    { 0x58U, 0x02U },
    { 0x59U, 0x00U },
    { 0x5AU, 0x03U },
    { 0x5BU, 0x02U },
};

static const UKE_USB_REG_PAIR8 g_UkeEusb2DevTune[UKE_USB_EUSB2_TUNE_COUNT] = {
    { 0x50U, 0x00U },
    { 0x51U, 0x0CU },
    { 0x52U, 0x03U },
    { 0x53U, 0x07U },
    { 0x54U, 0x02U },
    { 0x55U, 0x03U },
    { 0x56U, 0x00U },
    { 0x57U, 0x04U },
    { 0x58U, 0x02U },
    { 0x59U, 0x00U },
    { 0x5AU, 0x03U },
    { 0x5BU, 0x02U },
};

/*
 * WCD939x USB-C D+/D- host switch sequence verified against Pad 7 stock
 * wcd_usbss_i2c.ko (wcd_usbss_switch_update_defaults + wcd_usbss_dpdm_switch_update)
 * and uke-cliffs7-board.dts (wcd-equ-bw-settings-host = <0x08>).
 */
static const UKE_USB_WCD_RMW_OP g_UkeWcdHostSwitchSeq[] = {
    /* Clear audio/SBU paths and ensure USB switch device is enabled */
    { UKE_USB_WCD939X_REG_SW_EN,       0x07U, 0x00U },
    { UKE_USB_WCD939X_REG_SW_SEL1,     0x01U, 0x00U },
    { UKE_USB_WCD939X_REG_SW_SEL0,     0x03U, 0x00U },
    /* Default analog bias defaults */
    { 0x0025U,                         0x08U, 0x08U },
    { 0x0029U,                         0x08U, 0x08U },
    /* Enable USB_SS control and route DN_L/DP_R to USB D-/D+ (0x14 in [5:2]) */
    { UKE_USB_WCD939X_REG_USB_SS_CNTL, 0x01U, 0x01U },
    { UKE_USB_WCD939X_REG_SW_SEL0,     0x3CU, 0x14U },
    /* Enable normal USB switch function mode */
    { UKE_USB_WCD939X_REG_FUNC_EN,     0x07U, 0x05U },
    /* Enable DEVICE_ENABLE (bit 7) + DN_L_EN (bit 3) + DP_R_EN (bit 4) */
    { UKE_USB_WCD939X_REG_SW_EN,       0x98U, 0x98U },
    /* Enable equalizer host path + BW setting 0x08 << 3 = 0x40 */
    { UKE_USB_WCD939X_REG_EQ1,         0x80U, 0x80U },
    { UKE_USB_WCD939X_REG_EQ1,         0x78U, (uke_u8)(UKE_USB_WCD939X_HOST_EQ_BW << 3U) },
};

/*
 * QMP USB3 Combo PHY initialization table (167 entries) extracted directly
 * from uke-cliffs7-board.dts ssphy@88e8000 qcom,qmp-phy-init-seq.
 */
static const UKE_USB_REG_PAIR16 g_UkeQmpUsb3InitSeq[UKE_USB_QMP_INIT_SEQ_COUNT] = {
    { 0x1000U, 0xC0U, 0U }, { 0x1004U, 0x01U, 0U }, { 0x1010U, 0x02U, 0U }, { 0x1014U, 0x16U, 0U },
    { 0x1018U, 0x36U, 0U }, { 0x101CU, 0x04U, 0U }, { 0x1020U, 0x16U, 0U }, { 0x1024U, 0x41U, 0U },
    { 0x1028U, 0x41U, 0U }, { 0x102CU, 0x00U, 0U }, { 0x1030U, 0x55U, 0U }, { 0x1034U, 0x75U, 0U },
    { 0x1038U, 0x01U, 0U }, { 0x103CU, 0x01U, 0U }, { 0x1048U, 0x25U, 0U }, { 0x104CU, 0x02U, 0U },
    { 0x1050U, 0x5CU, 0U }, { 0x1054U, 0x0FU, 0U }, { 0x1058U, 0x5CU, 0U }, { 0x105CU, 0x0FU, 0U },
    { 0x1060U, 0xC0U, 0U }, { 0x1064U, 0x01U, 0U }, { 0x1070U, 0x02U, 0U }, { 0x1074U, 0x16U, 0U },
    { 0x1078U, 0x36U, 0U }, { 0x1080U, 0x08U, 0U }, { 0x1084U, 0x1AU, 0U }, { 0x1088U, 0x41U, 0U },
    { 0x108CU, 0x00U, 0U }, { 0x1090U, 0x55U, 0U }, { 0x1094U, 0x75U, 0U }, { 0x1098U, 0x01U, 0U },
    { 0x10A8U, 0x25U, 0U }, { 0x10ACU, 0x02U, 0U }, { 0x10BCU, 0x0AU, 0U }, { 0x10C0U, 0x01U, 0U },
    { 0x10CCU, 0x62U, 0U }, { 0x10D0U, 0x02U, 0U }, { 0x10E8U, 0x0CU, 0U }, { 0x1110U, 0x1AU, 0U },
    { 0x1124U, 0x14U, 0U }, { 0x1140U, 0x04U, 0U }, { 0x1170U, 0x20U, 0U }, { 0x1174U, 0x16U, 0U },
    { 0x11A4U, 0xB6U, 0U }, { 0x11A8U, 0x4BU, 0U }, { 0x11ACU, 0x37U, 0U }, { 0x11B4U, 0x0CU, 0U },
    { 0x1234U, 0x00U, 0U }, { 0x1238U, 0x00U, 0U }, { 0x123CU, 0x1FU, 0U }, { 0x1240U, 0x09U, 0U },
    { 0x1284U, 0xF5U, 0U }, { 0x128CU, 0x3FU, 0U }, { 0x1290U, 0x3FU, 0U }, { 0x1294U, 0x5FU, 0U },
    { 0x12A4U, 0x12U, 0U }, { 0x12E4U, 0x21U, 0U }, { 0x1408U, 0x0AU, 0U }, { 0x1414U, 0x06U, 0U },
    { 0x1430U, 0x2FU, 0U }, { 0x1434U, 0x7FU, 0U }, { 0x143CU, 0xFFU, 0U }, { 0x1440U, 0x0FU, 0U },
    { 0x1444U, 0x99U, 0U }, { 0x144CU, 0x08U, 0U }, { 0x1450U, 0x08U, 0U }, { 0x1454U, 0x00U, 0U },
    { 0x1458U, 0x0AU, 0U }, { 0x1460U, 0xA0U, 0U }, { 0x14D4U, 0x54U, 0U }, { 0x14D8U, 0x0FU, 0U },
    { 0x14DCU, 0x13U, 0U }, { 0x14ECU, 0x0FU, 0U }, { 0x14F0U, 0x4AU, 0U }, { 0x14F4U, 0x0AU, 0U },
    { 0x14F8U, 0x07U, 0U }, { 0x14FCU, 0x00U, 0U }, { 0x1510U, 0x47U, 0U }, { 0x151CU, 0x04U, 0U },
    { 0x1524U, 0x0EU, 0U }, { 0x155CU, 0x3FU, 0U }, { 0x1560U, 0xBFU, 0U }, { 0x1564U, 0xFFU, 0U },
    { 0x1568U, 0xDFU, 0U }, { 0x156CU, 0xEDU, 0U }, { 0x1570U, 0xDCU, 0U }, { 0x1574U, 0x5CU, 0U },
    { 0x1578U, 0x9CU, 0U }, { 0x157CU, 0x1DU, 0U }, { 0x1580U, 0x09U, 0U }, { 0x15A0U, 0x04U, 0U },
    { 0x15A4U, 0x38U, 0U }, { 0x15A8U, 0x0CU, 0U }, { 0x15B0U, 0x10U, 0U }, { 0x15E4U, 0x14U, 0U },
    { 0x15F8U, 0x08U, 0U }, { 0x1634U, 0x00U, 0U }, { 0x1638U, 0x00U, 0U }, { 0x163CU, 0x1FU, 0U },
    { 0x1640U, 0x09U, 0U }, { 0x1684U, 0xF5U, 0U }, { 0x168CU, 0x3FU, 0U }, { 0x1690U, 0x3FU, 0U },
    { 0x1694U, 0x5FU, 0U }, { 0x16A4U, 0x12U, 0U }, { 0x16E4U, 0x05U, 0U }, { 0x1808U, 0x0AU, 0U },
    { 0x1814U, 0x06U, 0U }, { 0x1830U, 0x2FU, 0U }, { 0x1834U, 0x7FU, 0U }, { 0x183CU, 0xFFU, 0U },
    { 0x1840U, 0x0FU, 0U }, { 0x1844U, 0x99U, 0U }, { 0x184CU, 0x08U, 0U }, { 0x1850U, 0x08U, 0U },
    { 0x1854U, 0x00U, 0U }, { 0x1858U, 0x0AU, 0U }, { 0x1860U, 0xA0U, 0U }, { 0x18D4U, 0x54U, 0U },
    { 0x18D8U, 0x0FU, 0U }, { 0x18DCU, 0x13U, 0U }, { 0x18ECU, 0x0FU, 0U }, { 0x18F0U, 0x4AU, 0U },
    { 0x18F4U, 0x0AU, 0U }, { 0x18F8U, 0x07U, 0U }, { 0x18FCU, 0x00U, 0U }, { 0x1910U, 0x47U, 0U },
    { 0x191CU, 0x04U, 0U }, { 0x1924U, 0x0EU, 0U }, { 0x195CU, 0xBFU, 0U }, { 0x1960U, 0xBFU, 0U },
    { 0x1964U, 0xBFU, 0U }, { 0x1968U, 0xDFU, 0U }, { 0x196CU, 0xFDU, 0U }, { 0x1970U, 0xDCU, 0U },
    { 0x1974U, 0x5CU, 0U }, { 0x1978U, 0x9CU, 0U }, { 0x197CU, 0x1DU, 0U }, { 0x1980U, 0x09U, 0U },
    { 0x19A0U, 0x04U, 0U }, { 0x19A4U, 0x38U, 0U }, { 0x19A8U, 0x0CU, 0U }, { 0x19B0U, 0x10U, 0U },
    { 0x19E4U, 0x14U, 0U }, { 0x19F8U, 0x08U, 0U }, { 0x1CC4U, 0xC4U, 0U }, { 0x1CC8U, 0x89U, 0U },
    { 0x1CCCU, 0x20U, 0U }, { 0x1CD8U, 0x13U, 0U }, { 0x1CDCU, 0x21U, 0U }, { 0x1D88U, 0x99U, 0U },
    { 0x1D90U, 0xE7U, 0U }, { 0x1D94U, 0x03U, 0U }, { 0x1DB0U, 0x0AU, 0U }, { 0x1DC0U, 0x88U, 0U },
    { 0x1DC4U, 0x13U, 0U }, { 0x1DD0U, 0x0CU, 0U }, { 0x1DDCU, 0x4BU, 0U }, { 0x1DECU, 0x10U, 0U },
    { 0x1F00U, 0x68U, 0U }, { 0x1F18U, 0xF8U, 0U }, { 0x1F3CU, 0x07U, 0U }, { 0x1F40U, 0x40U, 0U },
    { 0x1F44U, 0x00U, 0U }, { 0x1D38U, 0x1FU, 0U }, { 0x1D6CU, 0x16U, 0U },
};

int UkeUsbSmmuDecodeGeometry(
    uke_u32 idr0,
    uke_u32 idr1,
    uke_u32 *outNumSmrg,
    uke_u32 *outNumCb,
    uke_u32 *outPageSize,
    uke_u32 *outGlobalSize
)
{
    uke_u32 numSmrg = idr0 & 0xFFU;
    uke_u32 numCb = idr1 & 0xFFU;
    uke_u32 pageShift = ((idr1 & (1U << 31)) != 0U) ? 16U : 12U;
    uke_u32 pageSize = 1U << pageShift;
    uke_u32 numPageEndx = (idr1 >> 28U) & 0x07U;
    uke_u32 globalSize = (1U << (numPageEndx + 1U)) * pageSize;

    if (idr0 == 0U || idr0 == 0xFFFFFFFFU || idr1 == 0U || idr1 == 0xFFFFFFFFU) {
        return 0;
    }
    if (numSmrg == 0U || numCb == 0U) {
        return 0;
    }

    if (outNumSmrg != 0) {
        *outNumSmrg = numSmrg;
    }
    if (outNumCb != 0) {
        *outNumCb = numCb;
    }
    if (outPageSize != 0) {
        *outPageSize = pageSize;
    }
    if (outGlobalSize != 0) {
        *outGlobalSize = globalSize;
    }
    return 1;
}

uke_u32 UkeUsbSmmuBuildSmr(uke_u32 sid)
{
    return UKE_USB_SMMU_SMR_VALID | (sid & UKE_USB_SMMU_SMR_ID_MASK);
}

uke_u32 UkeUsbSmmuBuildS2crTranslate(uke_u32 bank)
{
    return (UKE_USB_SMMU_S2CR_TYPE_TRANSLATE << 16U) | (bank & UKE_USB_SMMU_S2CR_CBNDX_MASK);
}

uke_u16 UkeUsbSpmiDecodePpid(uke_u32 mapEntry)
{
    return (uke_u16)((mapEntry >> 8U) & 0x0FFFU);
}

uke_u32 UkeUsbSpmiBuildCmd(uke_u8 op, uke_u8 regOff, uke_u32 byteLen)
{
    uke_u32 len = byteLen;

    if (len == 0U) {
        len = 1U;
    } else if (len > 8U) {
        len = 8U;
    }
    return (((uke_u32)(op & 0x1FU)) << 27U) |
           (((uke_u32)regOff) << 4U) |
           ((len - 1U) & 0x07U);
}

uke_u32 UkeUsbSpmiObsOffset(uke_u8 ee, uke_u32 apid)
{
    return (((uke_u32)ee) * UKE_USB_SPMI_V7_OBSRVR_EE_STRIDE) +
           (apid * UKE_USB_SPMI_V7_OBSRVR_APID_STRIDE);
}

uke_u32 UkeUsbSpmiChnlOffset(uke_u32 apid)
{
    return apid * UKE_USB_SPMI_V7_CHNLS_STRIDE;
}

const UKE_USB_REG_PAIR8 *UkeUsbGetEusb2TuneTable(int isHost, uke_u32 *outCount)
{
    if (outCount != 0) {
        *outCount = UKE_USB_EUSB2_TUNE_COUNT;
    }
    return (isHost != 0) ? g_UkeEusb2HostTune : g_UkeEusb2DevTune;
}

const UKE_USB_REG_PAIR16 *UkeUsbGetQmpInitSeq(uke_u32 *outCount)
{
    if (outCount != 0) {
        *outCount = UKE_USB_QMP_INIT_SEQ_COUNT;
    }
    return g_UkeQmpUsb3InitSeq;
}

const UKE_USB_WCD_RMW_OP *UkeUsbGetWcdHostSwitchSeq(uke_u32 *outCount)
{
    if (outCount != 0) {
        *outCount = (uke_u32)(sizeof(g_UkeWcdHostSwitchSeq) / sizeof(g_UkeWcdHostSwitchSeq[0]));
    }
    return g_UkeWcdHostSwitchSeq;
}

void UkeUsbDecodePortSc(uke_u32 portsc, UKE_USB_PORTSC_INFO *outInfo)
{
    if (outInfo == 0) {
        return;
    }
    outInfo->Connected   = (uke_u8)((portsc & (1U << 0)) ? 1U : 0U);
    outInfo->Enabled     = (uke_u8)((portsc & (1U << 1)) ? 1U : 0U);
    outInfo->OverCurrent = (uke_u8)((portsc & (1U << 3)) ? 1U : 0U);
    outInfo->Reset       = (uke_u8)((portsc & (1U << 4)) ? 1U : 0U);
    outInfo->LinkState   = (uke_u8)((portsc >> 5U) & 0x0FU);
    outInfo->PortPower   = (uke_u8)((portsc & (1U << 9)) ? 1U : 0U);
    outInfo->Speed       = (uke_u8)((portsc >> 10U) & 0x0FU);
    outInfo->Reserved    = 0U;
}

uke_u32 UkeUsbDecodeDwc3Role(uke_u32 gctl)
{
    return (gctl >> 12U) & 0x03U;
}

int UkeUsbIsDwc3Clocked(uke_u32 gdscr, uke_u32 masterCbcr)
{
    if (gdscr == 0xFFFFFFFFU || masterCbcr == 0xFFFFFFFFU) {
        return 0;
    }
    if ((gdscr & UKE_USB_GCC_GDSCR_PWR_ON) == 0U) {
        return 0;
    }
    if ((gdscr & UKE_USB_GCC_GDSCR_SW_COLLAPSE) != 0U) {
        return 0;
    }
    if ((masterCbcr & UKE_USB_GCC_CBCR_CLK_OFF) != 0U) {
        return 0;
    }
    return 1;
}

int UkeUsbEvalTypecOrientation(
    uke_u8 typecMiscSts,
    uke_u32 qmpTypecCtrl,
    uke_u32 *outTargetTypecCtrl
)
{
    uke_u32 cc2;
    uke_u32 target;

    if ((typecMiscSts & UKE_USB_SCPQ_TYPEC_CC_ATTACHED_BIT) == 0U) {
        return 0;
    }
    if (qmpTypecCtrl == 0xFFFFFFFFU) {
        return 0;
    }

    cc2 = ((typecMiscSts & UKE_USB_SCPQ_TYPEC_CC_ORIENT_BIT) != 0U) ? UKE_USB_QMP_TYPEC_SW_PORTSELECT : 0U;
    target = UKE_USB_QMP_TYPEC_SW_PORTSELECT_MUX | cc2;
    if (outTargetTypecCtrl != 0) {
        *outTargetTypecCtrl = target;
    }
    return ((qmpTypecCtrl & 0x03U) != target) ? 1 : 0;
}

void UkeUsbEvalDwc3HostQuirks(
    uke_u32 grxthrcfg,
    uke_u32 gctl,
    uke_u32 gusb2phycfg,
    uke_u32 gusb3pipectl,
    uke_u32 qscratchPwrMask,
    UKE_USB_DWC3_QUIRK_EVAL *outEval
)
{
    uke_u32 mask = 0U;

    if (outEval == 0) {
        return;
    }

    outEval->TargetGrxThrCfg = 0U;
    outEval->TargetGctl = gctl;
    outEval->TargetGusb2PhyCfg = gusb2phycfg;
    outEval->TargetGusb3PipeCtl = gusb3pipectl;
    outEval->TargetQscratchPwrMask = 0U;
    outEval->NeedsUpdateMask = 0U;

    /* Skip evaluation when the DWC3 core registers read as unclocked/dead bus fabric. */
    if (gctl == 0U || gctl == 0xFFFFFFFFU) {
        return;
    }

    outEval->TargetGctl = (gctl & ~UKE_USB_DWC3_GCTL_PRTCAP_MASK) |
                          UKE_USB_DWC3_GCTL_PRTCAP_HOST |
                          UKE_USB_DWC3_GCTL_DSBLCLKGTNG |
                          UKE_USB_DWC3_GCTL_U2EXIT_LFPS;
    outEval->TargetGusb2PhyCfg = gusb2phycfg &
                                 ~(UKE_USB_DWC3_GUSB2PHYCFG_SUSPHY | UKE_USB_DWC3_GUSB2PHYCFG_ENBLSLPM);
    outEval->TargetGusb3PipeCtl = gusb3pipectl |
                                  UKE_USB_DWC3_GUSB3PIPECTL_UXEXIT |
                                  UKE_USB_DWC3_GUSB3PIPECTL_UX_IN_PX;

    if (grxthrcfg != outEval->TargetGrxThrCfg) {
        mask |= UKE_USB_QUIRK_DRIFT_GRXTHRCFG;
    }
    if (gctl != outEval->TargetGctl) {
        mask |= UKE_USB_QUIRK_DRIFT_GCTL;
    }
    if (gusb2phycfg != outEval->TargetGusb2PhyCfg) {
        mask |= UKE_USB_QUIRK_DRIFT_GUSB2PHYCFG;
    }
    if (gusb3pipectl != outEval->TargetGusb3PipeCtl) {
        mask |= UKE_USB_QUIRK_DRIFT_GUSB3PIPECTL;
    }
    if (qscratchPwrMask != 0xFFFFFFFFU && qscratchPwrMask != outEval->TargetQscratchPwrMask) {
        mask |= UKE_USB_QUIRK_DRIFT_QSCRATCH_MASK;
    }

    outEval->NeedsUpdateMask = mask;
}

int UkeUsbWcdVerifyDpAuxStatus(int lane, uke_u8 reg407)
{
    if (lane < 0) {
        return 1;
    }
    if (lane == 0) {
        return ((reg407 & 0xCCU) == 0x48U) ? 1 : 0;
    }
    if (lane == 1) {
        return ((reg407 & 0xCCU) == 0x84U) ? 1 : 0;
    }
    return 0;
}

int UkeUsbIsXhciIrqWedged(
    uke_u32 usbcmd,
    uke_u32 usbsts,
    uke_u32 gicdEnWord,
    uke_u32 gicdPendWord,
    uke_u32 gicdActWord,
    uke_u32 intId
)
{
    uke_u32 mask;

    if (intId < 32U || intId >= 1020U) {
        return 0;
    }
    if (usbcmd == 0xFFFFFFFFU || usbsts == 0xFFFFFFFFU ||
        gicdEnWord == 0xFFFFFFFFU || gicdPendWord == 0xFFFFFFFFU || gicdActWord == 0xFFFFFFFFU) {
        return 0;
    }
    if ((usbcmd & (UKE_USB_XHCI_USBCMD_RS | UKE_USB_XHCI_USBCMD_INTE)) !=
        (UKE_USB_XHCI_USBCMD_RS | UKE_USB_XHCI_USBCMD_INTE)) {
        return 0;
    }
    if ((usbsts & UKE_USB_XHCI_USBSTS_HCH) != 0U ||
        (usbsts & UKE_USB_XHCI_USBSTS_EINT) == 0U) {
        return 0;
    }

    mask = 1U << (intId & 31U);
    return ((gicdEnWord & mask) != 0U &&
            (gicdPendWord & mask) != 0U &&
            (gicdActWord & mask) == 0U) ? 1 : 0;
}
