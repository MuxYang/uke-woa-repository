// SPDX-License-Identifier: MIT
#pragma once

#ifdef UKE_KERNEL_BUILD
#include <ntddk.h>
typedef UINT8  uke_u8;
typedef UINT16 uke_u16;
typedef UINT32 uke_u32;
typedef UINT64 uke_u64;
#else
#include <stdint.h>
typedef uint8_t  uke_u8;
typedef uint16_t uke_u16;
typedef uint32_t uke_u32;
typedef uint64_t uke_u64;
#endif

/*
 * Clean-room SM7675 (Xiaomi Pad 7 / uke) USB Type-C PHY, SMMU, SPMI eUSB2
 * Repeater, WCD939x USB-C Switch, and DWC3/xHCI register definitions.
 * All physical addresses, StreamIDs, and tuning sequences are derived directly
 * from evidence\uke-cliffs7-board.dts.
 */

/* --- APPS SMMU-500 (apps_smmu@15000000) & USB0 SID 0x40 --- */
#define UKE_USB_APPS_SMMU_BASE              0x15000000ULL
#define UKE_USB_SMMU_SID                    0x0040U
#define UKE_USB_SMMU_GR0_IDR0               0x0020U
#define UKE_USB_SMMU_GR0_IDR1               0x0024U
#define UKE_USB_SMMU_GR0_SMR_BASE           0x0800U
#define UKE_USB_SMMU_GR0_S2CR_BASE          0x0C00U
#define UKE_USB_SMMU_GR1_CBAR_BASE          0x0000U
#define UKE_USB_SMMU_GR1_CBA2R_BASE         0x0800U
#define UKE_USB_SMMU_CB_SCTLR               0x0000U
#define UKE_USB_SMMU_CB_FSR                 0x0058U

#define UKE_USB_SMMU_SMR_VALID              (1U << 31)
#define UKE_USB_SMMU_SMR_ID_MASK            0x7FFFU
#define UKE_USB_SMMU_S2CR_TYPE_TRANSLATE    0U
#define UKE_USB_SMMU_S2CR_CBNDX_MASK        0x00FFU
#define UKE_USB_SMMU_CBAR_TYPE_S1_BYPASS_S2 (0x01U << 16)
#define UKE_USB_SMMU_CBA2R_VA64             (1U << 0)

/* --- SPMI PMIC Arbiter v7 & PM7550BA eUSB2 Repeater (eusb2-repeater@fd00) --- */
#define UKE_USB_SPMI_CORE_BASE              0x0C400000ULL
#define UKE_USB_SPMI_CORE_SPAN              0x00003000U
#define UKE_USB_SPMI_CNFG_BASE              0x0C42D000ULL
#define UKE_USB_SPMI_CNFG_SPAN              0x00004000U
#define UKE_USB_SPMI_OBSRVR_BASE            0x0C440000ULL
#define UKE_USB_SPMI_CHNLS_BASE             0x0C500000ULL

#define UKE_USB_SPMI_EE_HLOS                0U
#define UKE_USB_SPMI_CORE_VERSION_REG       0x0000U
#define UKE_USB_SPMI_CORE_FEATURES_REG      0x0004U
#define UKE_USB_SPMI_CORE_APID_MAP_OFF      0x2000U
#define UKE_USB_SPMI_MAX_APIDS              896U
#define UKE_USB_SPMI_CNFG_EE_STRIDE         0x5000U
#define UKE_USB_SPMI_CNFG_OWNER_MASK        0x07U
#define UKE_USB_SPMI_V7_OBSRVR_EE_STRIDE    0x8000U
#define UKE_USB_SPMI_V7_OBSRVR_APID_STRIDE  0x0020U
#define UKE_USB_SPMI_V7_CHNLS_STRIDE        0x1000U

#define UKE_USB_SPMI_REG_CMD                0x00U
#define UKE_USB_SPMI_REG_STATUS             0x08U
#define UKE_USB_SPMI_REG_WDATA0             0x10U
#define UKE_USB_SPMI_REG_RDATA0             0x18U

#define UKE_USB_SPMI_OP_EXT_WRITEL          0U
#define UKE_USB_SPMI_OP_EXT_READL           1U
#define UKE_USB_SPMI_STATUS_DONE            (1U << 0)
#define UKE_USB_SPMI_STATUS_ERR_MASK        (0x0EU) /* FAILURE | DENIED | DROPPED */

#define UKE_USB_EUSB2_SID                   7U
#define UKE_USB_EUSB2_PERIPH                0xFDU
#define UKE_USB_EUSB2_PPID                  0x07FDU

#define UKE_USB_EUSB2_REG_STATUS            0x08U
#define UKE_USB_EUSB2_STATUS_READY_BIT      0x80U
#define UKE_USB_EUSB2_REG_EN_CTL1           0x46U
#define UKE_USB_EUSB2_EN_CTL1_ENABLE_BIT    0x80U
#define UKE_USB_EUSB2_REG_TUNE_BASE         0x50U
#define UKE_USB_EUSB2_TUNE_COUNT            12U
#define UKE_USB_EUSB2_REG_HOST_CTL1         0xE8U
#define UKE_USB_EUSB2_REG_HOST_CTL2         0xEDU
#define UKE_USB_EUSB2_HOST_MODE_BIT         0x40U

/* --- PM7550BA SCPQ Charger DCDC (0x2700) & TYPE_C (0x2B00) over SPMI SID 7 --- */
#define UKE_USB_SCPQ_DCDC_PPID              0x0727U
#define UKE_USB_SCPQ_DCDC_REG_TYPE          0x04U
#define UKE_USB_SCPQ_DCDC_REG_SUBTYPE       0x05U
#define UKE_USB_SCPQ_DCDC_REG_STATUS        0x0BU
#define UKE_USB_SCPQ_DCDC_REG_INT_RT_STS    0x10U
#define UKE_USB_SCPQ_DCDC_REG_CMD_OTG       0x40U
#define UKE_USB_SCPQ_DCDC_REG_OTG_ILIM      0x52U
#define UKE_USB_SCPQ_DCDC_REG_OTG_CFG       0x53U
#define UKE_USB_SCPQ_DCDC_OTG_EN_SRC_TYPEC  0x01U /* 1 = Type-C HW autonomous OTG */

#define UKE_USB_SCPQ_TYPEC_PPID             0x072BU
#define UKE_USB_SCPQ_TYPEC_REG_SNK_STS      0x06U
#define UKE_USB_SCPQ_TYPEC_REG_SRC_STS      0x08U
#define UKE_USB_SCPQ_TYPEC_REG_MISC_STS     0x0BU
#define UKE_USB_SCPQ_TYPEC_CC_ATTACHED_BIT  (1U << 0U)
#define UKE_USB_SCPQ_TYPEC_CC_ORIENT_BIT    (1U << 1U)
#define UKE_USB_SCPQ_TYPEC_REG_MODE_CFG     0x44U
#define UKE_USB_SCPQ_TYPEC_REG_VCONN_CTL    0x46U
#define UKE_USB_SCPQ_TYPEC_EN_SNK_ONLY      0x02U
#define UKE_USB_SCPQ_TYPEC_EN_SRC_ONLY      0x04U

/* --- eUSB2 HSPHY (hsphy@0x088E3000) --- */
#define UKE_USB_HSPHY_BASE                  0x088E3000ULL
#define UKE_USB_HSPHY_SPAN                  0x00001000U

/* --- TCSR USB Reference Clocks & TLMM GPIO 122 (usb0_phy_ps) --- */
#define UKE_USB_TCSR_CLKREF_PAGE            0x01FF1000ULL
#define UKE_USB_TCSR_USB3_CLKREF_OFF        0x0108U /* 0x01FF1108 */
#define UKE_USB_TCSR_USB2_CLKREF_OFF        0x0118U /* 0x01FF1118 */
#define UKE_USB_TCSR_CLKREF_EN_BIT          (1U << 0)

#define UKE_USB_TLMM_GPIO122_PAGE           0x0F17A000ULL
#define UKE_USB_TLMM_GPIO122_CFG_VAL        0x00000005U /* func=1 (usb0_phy_ps), pull-down, 2mA */

/* --- GCC USB3 PHY GDSC & Reset/Clock Offsets (GCC base 0x00100000) --- */
#define UKE_USB_GCC_BASE                    0x00100000ULL
#define UKE_USB_GCC_USB3_PHY_AUX_CBCR       0x39060U
#define UKE_USB_GCC_USB3_PHY_COM_AUX_CBCR   0x39064U
#define UKE_USB_GCC_USB3_PHY_PIPE_CBCR      0x39068U
#define UKE_USB_GCC_USB3_PHY_PIPE_MUX       0x3906CU
#define UKE_USB_GCC_USB3_PHY_AUX_CMD_RCGR   0x39070U
#define UKE_USB_GCC_USB3_PHY_AUX_CFG_RCGR   0x39074U
#define UKE_USB_GCC_USB3_PHY_BCR            0x50000U
#define UKE_USB_GCC_USB3_DP_PHY_BCR         0x50008U
#define UKE_USB_GCC_USB3_PHY_GDSCR          0x50018U
#define UKE_USB_GCC_USB3_PHY_CFG_GDSCR      0x5001CU

/* --- QMP USB3 Combo PHY (ssphy@0x088E8000, size 0x3000) --- */
#define UKE_USB_QMP_PHY_BASE                0x088E8000ULL
#define UKE_USB_QMP_PHY_SPAN                0x00003000U
#define UKE_USB_QMP_COM_PHY_MODE_CTRL       0x0008U
#define UKE_USB_QMP_COM_TYPEC_CTRL          0x0010U
#define UKE_USB_QMP_COM_TYPEC_STATUS        0x0010U
#define UKE_USB_QMP_TYPEC_SW_PORTSELECT     (1U << 0U)
#define UKE_USB_QMP_TYPEC_SW_PORTSELECT_MUX (1U << 1U)
#define UKE_USB_QMP_PCS_SW_RESET            0x1C00U
#define UKE_USB_QMP_PCS_STATUS              0x1C14U
#define UKE_USB_QMP_PCS_STATUS_PHYSTATUS    (1U << 6)
#define UKE_USB_QMP_PCS_PWR_DWN_CTRL        0x1C40U
#define UKE_USB_QMP_PCS_START_CTRL          0x1C44U
#define UKE_USB_QMP_INIT_SEQ_COUNT          167U

#define UKE_USB_GCC_USB3_PHY_AUX_CBCR_OFF   0x0060U /* relative to UKE_USB_GCC_PRIM_BASE (0x00139000) */

/* --- WCD939x USB-C Audio/USB2 D+/D- & DP AUX Switch (I2C0 addr 0x0E, GPIO 119 reset) --- */
#define UKE_USB_WCD939X_I2C_ADDR            0x0EU
#define UKE_USB_WCD939X_RESET_GPIO          119U
#define UKE_USB_WCD939X_REG_PAGE_SEL        0x00U
#define UKE_USB_WCD939X_REG_SBU_080         0x0080U
#define UKE_USB_WCD939X_REG_SBU_081         0x0081U
#define UKE_USB_WCD939X_REG_SBU_082         0x0082U
#define UKE_USB_WCD939X_REG_SW_EN           0x0403U
#define UKE_USB_WCD939X_REG_SW_SEL0         0x0404U
#define UKE_USB_WCD939X_REG_SW_SEL1         0x0405U
#define UKE_USB_WCD939X_REG_SW_STS0         0x0407U
#define UKE_USB_WCD939X_REG_EQ1             0x0415U
#define UKE_USB_WCD939X_REG_FUNC_EN         0x0419U
#define UKE_USB_WCD939X_REG_USB_SS_CNTL     0x0433U
#define UKE_USB_WCD939X_REG_CHIP_ID1        0x0439U
#define UKE_USB_WCD939X_HOST_EQ_BW          0x08U /* DTS wcd-equ-bw-settings-host = <0x08> */

/* --- DWC3 / xHCI Telemetry & Host Quirk Offsets (0x0A600000) --- */
#define UKE_USB_GCC_PRIM_BASE               0x00139000ULL
#define UKE_USB_GCC_USB30_PRIM_GDSCR_OFF    0x0004U
#define UKE_USB_GCC_USB30_PRIM_MASTER_OFF   0x000CU
#define UKE_USB_GCC_GDSCR_PWR_ON            (1U << 31U)
#define UKE_USB_GCC_GDSCR_SW_COLLAPSE       (1U << 0U)
#define UKE_USB_GCC_CBCR_CLK_OFF            (1U << 31U)

#define UKE_USB_DWC3_BASE                   0x0A600000ULL
#define UKE_USB_XHCI_MMIO_SPAN              0x00002000U
#define UKE_USB_XHCI_RTSOFF_OFF             0x0018U
#define UKE_USB_XHCI_USBCMD_OFF             0x0020U
#define UKE_USB_XHCI_USBSTS_OFF             0x0024U
#define UKE_USB_XHCI_PORTSC1_OFF            0x0420U
#define UKE_USB_XHCI_PORTSC2_OFF            0x0430U
#define UKE_USB_XHCI_ERDP0_REL_OFF          0x0038U
#define UKE_USB_XHCI_USBCMD_RS              (1U << 0U)
#define UKE_USB_XHCI_USBCMD_INTE            (1U << 2U)
#define UKE_USB_XHCI_USBSTS_HCH             (1U << 0U)
#define UKE_USB_XHCI_USBSTS_EINT            (1U << 3U)

/* --- SM7675 GIC-600 Distributor (0x17100000) & USB xHCI GSIV 165 (SPI 133) --- */
#define UKE_USB_GICD_BASE                   0x17100000ULL
#define UKE_USB_GICD_SPAN                   0x00008000U
#define UKE_USB_XHCI_GSIV                   165U
#define UKE_USB_GICD_CTLR_OFF               0x0000U
#define UKE_USB_GICD_CTLR_RWP               (1U << 31U)
#define UKE_USB_GICD_IGROUPR_BASE           0x0080U
#define UKE_USB_GICD_ISENABLER_BASE         0x0100U
#define UKE_USB_GICD_ICENABLER_BASE         0x0180U
#define UKE_USB_GICD_ISPENDR_BASE           0x0200U
#define UKE_USB_GICD_ICPENDR_BASE           0x0280U
#define UKE_USB_GICD_ISACTIVER_BASE         0x0300U
#define UKE_USB_GICD_ICACTIVER_BASE         0x0380U
#define UKE_USB_GICD_IPRIORITYR_BASE        0x0400U
#define UKE_USB_GICD_ICFGR_BASE             0x0C00U
#define UKE_USB_GICD_IROUTER_BASE           0x6000U
#define UKE_USB_DWC3_GRXTHRCFG_OFF          0xC10CU
#define UKE_USB_DWC3_GCTL_OFF               0xC110U
#define UKE_USB_DWC3_GUSB2PHYCFG_OFF        0xC200U
#define UKE_USB_DWC3_GUSB3PIPECTL_OFF       0xC2C0U
#define UKE_USB_QSCRATCH_GENERAL_CFG_OFF    0xF8808U
#define UKE_USB_QSCRATCH_PWR_STAT_OFF       0xF8858U
#define UKE_USB_QSCRATCH_PWR_MASK_OFF       0xF885CU

#define UKE_USB_DWC3_GCTL_PRTCAP_MASK       (0x3U << 12U)
#define UKE_USB_DWC3_GCTL_PRTCAP_HOST       (0x1U << 12U)
#define UKE_USB_DWC3_GCTL_DSBLCLKGTNG       (1U << 0U)
#define UKE_USB_DWC3_GCTL_U2EXIT_LFPS       (1U << 2U)
#define UKE_USB_DWC3_GUSB2PHYCFG_SUSPHY     (1U << 6U)
#define UKE_USB_DWC3_GUSB2PHYCFG_ENBLSLPM   (1U << 8U)
#define UKE_USB_DWC3_GUSB3PIPECTL_UXEXIT    (1U << 10U)
#define UKE_USB_DWC3_GUSB3PIPECTL_UX_IN_PX  (1U << 27U)

#define UKE_USB_QUIRK_DRIFT_GRXTHRCFG       (1U << 0U)
#define UKE_USB_QUIRK_DRIFT_GCTL            (1U << 1U)
#define UKE_USB_QUIRK_DRIFT_GUSB2PHYCFG     (1U << 2U)
#define UKE_USB_QUIRK_DRIFT_GUSB3PIPECTL    (1U << 3U)
#define UKE_USB_QUIRK_DRIFT_QSCRATCH_MASK   (1U << 4U)

typedef struct _UKE_USB_REG_PAIR8 {
    uke_u8 Offset;
    uke_u8 Value;
} UKE_USB_REG_PAIR8;

typedef struct _UKE_USB_REG_PAIR16 {
    uke_u16 Offset;
    uke_u8  Value;
    uke_u8  Reserved;
} UKE_USB_REG_PAIR16;

typedef struct _UKE_USB_WCD_RMW_OP {
    uke_u16 Reg;
    uke_u8  Mask;
    uke_u8  Value;
} UKE_USB_WCD_RMW_OP;

typedef struct _UKE_USB_PORTSC_INFO {
    uke_u8 Connected;
    uke_u8 Enabled;
    uke_u8 OverCurrent;
    uke_u8 Reset;
    uke_u8 PortPower;
    uke_u8 LinkState; /* PLS bits [8:5] */
    uke_u8 Speed;     /* Port Speed bits [13:10]: 1=FS, 2=LS, 3=HS, 4=SS, 5=SSP */
    uke_u8 Reserved;
} UKE_USB_PORTSC_INFO;

int UkeUsbSmmuDecodeGeometry(
    uke_u32 idr0,
    uke_u32 idr1,
    uke_u32 *outNumSmrg,
    uke_u32 *outNumCb,
    uke_u32 *outPageSize,
    uke_u32 *outGlobalSize
);

uke_u32 UkeUsbSmmuBuildSmr(uke_u32 sid);
uke_u32 UkeUsbSmmuBuildS2crTranslate(uke_u32 bank);

uke_u16 UkeUsbSpmiDecodePpid(uke_u32 mapEntry);
uke_u32 UkeUsbSpmiBuildCmd(uke_u8 op, uke_u8 regOff, uke_u32 byteLen);
uke_u32 UkeUsbSpmiObsOffset(uke_u8 ee, uke_u32 apid);
uke_u32 UkeUsbSpmiChnlOffset(uke_u32 apid);

const UKE_USB_REG_PAIR8 *UkeUsbGetEusb2TuneTable(int isHost, uke_u32 *outCount);
const UKE_USB_REG_PAIR16 *UkeUsbGetQmpInitSeq(uke_u32 *outCount);
const UKE_USB_WCD_RMW_OP *UkeUsbGetWcdHostSwitchSeq(uke_u32 *outCount);

static __inline uke_u8 UkeUsbWcdPageOf(uke_u16 reg)
{
    return (uke_u8)((reg >> 8U) & 0xFFU);
}

static __inline uke_u8 UkeUsbWcdOffsetOf(uke_u16 reg)
{
    return (uke_u8)(reg & 0xFFU);
}

typedef struct _UKE_USB_DWC3_QUIRK_EVAL {
    uke_u32 TargetGrxThrCfg;
    uke_u32 TargetGctl;
    uke_u32 TargetGusb2PhyCfg;
    uke_u32 TargetGusb3PipeCtl;
    uke_u32 TargetQscratchPwrMask;
    uke_u32 NeedsUpdateMask;
} UKE_USB_DWC3_QUIRK_EVAL;

void UkeUsbDecodePortSc(uke_u32 portsc, UKE_USB_PORTSC_INFO *outInfo);
uke_u32 UkeUsbDecodeDwc3Role(uke_u32 gctl);
int UkeUsbIsDwc3Clocked(uke_u32 gdscr, uke_u32 masterCbcr);
int UkeUsbEvalTypecOrientation(
    uke_u8 typecMiscSts,
    uke_u32 qmpTypecCtrl,
    uke_u32 *outTargetTypecCtrl
);
void UkeUsbEvalDwc3HostQuirks(
    uke_u32 grxthrcfg,
    uke_u32 gctl,
    uke_u32 gusb2phycfg,
    uke_u32 gusb3pipectl,
    uke_u32 qscratchPwrMask,
    UKE_USB_DWC3_QUIRK_EVAL *outEval
);
int UkeUsbWcdVerifyDpAuxStatus(int lane, uke_u8 reg407);
int UkeUsbIsXhciIrqWedged(
    uke_u32 usbcmd,
    uke_u32 usbsts,
    uke_u32 gicdEnWord,
    uke_u32 gicdPendWord,
    uke_u32 gicdActWord,
    uke_u32 intId
);
