// SPDX-License-Identifier: MIT
#pragma once

/*
 * uke_camera_hw.h - Pure-C, host-testable Windows hardware control plane for
 * Xiaomi Pad 7 (SM7675 / Cliffs / uke) Rear Camera OV13B10 bring-up.
 *
 * Implements the 100% live-proven rear OV13B10 sequence natively in Windows
 * without UEFI pre-init:
 *   1. AOP CmdDb (0x81C60000) dynamic lookup for 5 VRM rails + mmcx.lvl + mxc.lvl
 *   2. APPS RSC drv-2 (0x17A20000, TCS 4/3) synchronous AMC writes with strict
 *      PMIC5 VRM modes (7 NPM / 2 AUTO), EN=1 last, NEVER EN=0 on shared smpb2/bobb1,
 *      and MMCX/MXC NOM (0x100) display-safety floor (NEVER dropped on unwind!)
 *   3. Direct GCC (0x00126000) + CAMCC (0x0ADE0000) clock bring-up matching
 *      ClockDxe_rev57.pe32 & camcc-cliffs.ko:
 *        gcc_camera_ahb_clk -> cam_cc_titan_top_gdsc -> cam_cc_pll0 (Lucid OLE 1200/600 MHz)
 *        -> cam_cc_cpas_ahb_clk (19.2 MHz) -> cam_cc_core_ahb_clk
 *        -> cam_cc_cpas_fast_ahb_clk (19.2 MHz) -> cam_cc_cci_0_clk (37.5 MHz)
 *        -> cam_cc_mclk0_clk (19.2 MHz bi_tcxo)
 *   4. EGPIO-safe SM7675 TLMM (0x0F100000) pinmux & GPIO control for
 *      GPIO14 (RESET), GPIO79 (VANA), GPIO64 (MCLK0 func=1), GPIO72 (SDA1 func=1),
 *      GPIO73 (SCL1 func=1) with TZ reserved-pin guard
 *   5. Bounded polled CCI0 (0x0AC15000) Master 1 Queue 1 100 kHz Standard Mode
 *      OV13B10 Chip ID read (0x300A, 3 bytes -> 0x560D42) with primary SID 0x10
 *      and NACK-only fallback to alt SID 0x36
 *   6. Unconditional clean reverse unwind (pins -> clocks -> dedicated rails only).
 */

#include "uke_camera_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- AOP CmdDb constants (0x81C60000, 128 KiB) ---- */
#define UKE_CAM_CMDDB_MAGIC           0x0C0330DBU
#define UKE_CAM_CMDDB_VERSION         1U
#define UKE_CAM_CMDDB_HDR_SIZE        0x0090U
#define UKE_CAM_CMDDB_MAX_SLAVES      8U
#define UKE_CAM_CMDDB_SLV_ARC         3U
#define UKE_CAM_CMDDB_SLV_VRM         4U
#define UKE_CAM_CMDDB_AUX_MAX_BYTES   64U

/* ---- APPS RSC drv-2 v3.x constants (0x17A20000, 64 KiB) ---- */
#define UKE_CAM_RSC_REG_DRV_ID        0x0000U
#define UKE_CAM_RSC_REG_IRQ_ENABLE    0x0D00U
#define UKE_CAM_RSC_REG_IRQ_STATUS    0x0D04U
#define UKE_CAM_RSC_REG_IRQ_CLEAR     0x0D08U
#define UKE_CAM_RSC_TCS_BASE          0x0D00U
#define UKE_CAM_RSC_TCS_STRIDE        0x02A0U
#define UKE_CAM_RSC_TCS_FIRST         3U
#define UKE_CAM_RSC_TCS_SECOND        4U
#define UKE_CAM_RSC_TCS_WAIT_CMPL     0x0020U
#define UKE_CAM_RSC_TCS_CONTROL       0x0024U
#define UKE_CAM_RSC_TCS_STATUS        0x0028U
#define UKE_CAM_RSC_TCS_CMD_ENABLE    0x002CU
#define UKE_CAM_RSC_CMD_STRIDE        0x0018U
#define UKE_CAM_RSC_CMD_MSGID         0x0034U
#define UKE_CAM_RSC_CMD_ADDR          0x0038U
#define UKE_CAM_RSC_CMD_DATA          0x003CU
#define UKE_CAM_RSC_CMD_STATUS        0x0040U
#define UKE_CAM_RSC_AMC_ENABLE        (1U << 16)
#define UKE_CAM_RSC_AMC_TRIGGER       (1U << 24)
#define UKE_CAM_RSC_STATUS_IDLE       (1U << 0)
#define UKE_CAM_RSC_MSGID_WR_RESP     0x00010108U

/* VRM register offsets from CmdDb base */
#define UKE_CAM_VRM_REG_VOLTAGE       0x0000U
#define UKE_CAM_VRM_REG_ENABLE        0x0004U
#define UKE_CAM_VRM_REG_MODE          0x0008U

/* ---- GCC & CAMCC register offsets (verified from ClockDxe_rev57.pe32 & camcc-cliffs.ko) ---- */
/* GCC page 0x00126000 */
#define UKE_GCC_CAMERA_BCR_OFF        0x0000U     /* 0x00126000 */
#define UKE_GCC_CAMERA_AHB_CBCR_OFF   0x0004U     /* 0x00126004 */
#define UKE_GCC_QMIP_NRT_AHB_CBCR_OFF 0x0008U     /* 0x00126008 */
#define UKE_GCC_QMIP_RT_AHB_CBCR_OFF  0x000CU     /* 0x0012600C */
#define UKE_GCC_CAMERA_HF_AXI_OFF     0x0010U     /* 0x00126010 */
#define UKE_GCC_CAMERA_SF_AXI_OFF     0x001CU     /* 0x0012601C */

/* Stage 1 Rear CSIPHY1 + CSID-Lite0 / IFE-Lite0 + CPAS_TOP + CAM_CESTA fixed MMIO regions */
#ifndef UKE_CAM_CSIPHY1_BASE
#define UKE_CAM_CSIPHY1_BASE          0x0ACE6000ULL
#endif
#define UKE_CAM_CSIPHY1_SIZE          0x00002000U
#ifndef UKE_CAM_CSIPHY4_BASE
#define UKE_CAM_CSIPHY4_BASE          0x0ACEC000ULL
#endif
#define UKE_CAM_CSIPHY4_SIZE          0x00002000U
#define UKE_CAM_IFE_LITE0_BASE        0x0ACCB000ULL
#define UKE_CAM_IFE_LITE0_SIZE        0x00002800U
#define UKE_CAM_CPAS_TOP_BASE         0x0AC13000ULL
#define UKE_CAM_CPAS_TOP_SIZE         0x00001000U
#define UKE_CAM_CESTA_BASE            0x0ADD7000ULL
#define UKE_CAM_CESTA_SIZE            0x00005000U /* covers base 0x0ADD7000 + crm_v/b/c up to 0x0ADDC000 */
#define UKE_CAM_IFE_SMMU_SID          0x0800U
#define UKE_CAM_IFE_SMMU_SID_MASK     0x0020U
#define UKE_CCI_CMD_REPORT_VAL        0x08U       /* CCI_I2C_REPORT_CMD = 8 (0x0A is READ!) */
#define UKE_CAM_CMDDB_SLV_BCM         5U

/* CPAS_TOP Q-Channel registers (0x0AC13000, cam860_cpas100_qchannel_info) */
#define UKE_CPAS_TOP_QCHANNEL_CTRL    0x005CU
#define UKE_CPAS_TOP_QCHANNEL_STATUS  0x0060U

/* CAM_CESTA (0x0ADD7000) SW DRV 0 registers (verified from crm.ko & uke-cliffs7-board.dts) */
#define UKE_CESTA_ENABLE_REG          0x000CU     /* non-zero when enabled by TZ/AOP */
/* CRMC perf_ol VCD 7 (cam_cc_cphy_rx_clk_src -> csiphy1_clk + ife_lite_cphy_rx_clk) */
#define UKE_CESTA_VCD7_ACTIVE         0x107CU     /* 0x0ADD807C */
#define UKE_CESTA_VCD7_SLEEP          0x10BCU     /* 0x0ADD80BC */
#define UKE_CESTA_VCD7_WAKE           0x10FCU     /* 0x0ADD80FC */
#define UKE_CESTA_VCD7_IRQ_STS        0x117CU     /* 0x0ADD817C */
#define UKE_CESTA_VCD7_IRQ_CLR        0x11BCU     /* 0x0ADD81BC */
#define UKE_CESTA_VCD7_IRQ_EN         0x11FCU     /* 0x0ADD81FC */
#define UKE_CESTA_VCD7_CURR_OL        0x3E0CU     /* 0x0ADDAE0C (crm_c + 7*0x200 + 0x0C) */
#define UKE_CESTA_VCD7_LUT_BASE       0x3F10U     /* 0x0ADDAF10 (+ ol*4 for ol=1..7) */
/* CRMB bw_vote ND 0 (VCD 8: cam_cc_camnoc_axi_rt_clk_src -> camnoc_axi_rt/nrt) */
#define UKE_CESTA_ND0_ACTIVE          0x1400U     /* 0x0ADD8400 */
#define UKE_CESTA_ND0_SLEEP           0x1440U     /* 0x0ADD8440 */
#define UKE_CESTA_ND0_WAKE            0x1480U     /* 0x0ADD8480 */
#define UKE_CESTA_ND0_IRQ_STS         0x1500U     /* 0x0ADD8500 */
#define UKE_CESTA_ND0_IRQ_CLR         0x1540U     /* 0x0ADD8540 */
#define UKE_CESTA_ND0_IRQ_EN          0x1580U     /* 0x0ADD8580 */
#define UKE_CESTA_CRMB_STS0           0x2920U     /* 0x0ADD9920 */
#define UKE_CESTA_CRMB_STS1           0x2924U     /* 0x0ADD9924 */
#define UKE_CESTA_CRMB_200M           0xE03200C8U /* BIT31|30|29 | vote_x=200 (<<14) | vote_y=200 MHz */
#define UKE_CESTA_CRMB_OFF            0xE0000000U

/* Stage 1 CAMCC RCG2 & CBCR offsets (all off cam_cc_pll0 1200/600/400 MHz) */
#define UKE_CAMCC_RCG_CFG_PLL0_400M     0x00000105U /* src=1 (PLL0 MAIN 1200M), hid_div=5 (/3) */
#define UKE_CAMCC_RCG_CFG_PLL0_200M     0x00000205U /* src=2 (PLL0 EVEN 600M),  hid_div=5 (/3) */
#define UKE_CAMCC_RCG_CFG_PLL0_ODD_400M 0x00000301U /* src=3 (PLL0 ODD 400M),   hid_div=1 (/1) */
#define UKE_CAMCC_CPHY_RX_CMD_RCGR    0x1104CU    /* CRM VCD 7 */
#define UKE_CAMCC_IFE_LITE_CMD_RCGR   0x13000U    /* mnd=0, 400 MHz */
#define UKE_CAMCC_IFE_LITE_CBCR       0x13018U
#define UKE_CAMCC_CPAS_IFE_LITE_CBCR  0x13024U
#define UKE_CAMCC_IFE_LITE_CSID_RCGR  0x13028U    /* mnd=0, 400 MHz */
#define UKE_CAMCC_IFE_LITE_CSID_CBCR  0x13040U
#define UKE_CAMCC_IFE_LITE_CPHY_CBCR  0x1304CU    /* CRM VCD 7 HW-gated */
#define UKE_CAMCC_IFE_LITE_AHB_CBCR   0x13050U
#define UKE_CAMCC_ICP_CMD_RCGR        0x131A4U    /* mnd=0, 400 MHz PLL0_OUT_ODD (for CPAS Q-Channel) */
#define UKE_CAMCC_ICP_CBCR            0x131BCU
#define UKE_CAMCC_ICP_AHB_CBCR        0x131C8U
#define UKE_CAMCC_CAMNOC_RT_CMD_RCGR  0x1325CU    /* CRM ND 0 / VCD 8 */
#define UKE_CAMCC_CAMNOC_RT_CBCR      0x13274U    /* CRM VCD 8 HW-gated */
#define UKE_CAMCC_CAMNOC_NRT_CBCR     0x13284U    /* CRM VCD 8 HW-gated */
#define UKE_CAMCC_CAMNOC_DCD_XO_CBCR  0x13290U
#define UKE_CAMCC_CAMNOC_XO_CBCR      0x13294U
#define UKE_CAMCC_QDSS_DEBUG_XO_CBCR  0x132B8U    /* cam_cc_qdss_debug_xo_clk (cam-cpas@ac13000) */
#define UKE_CAMCC_GDSC_CBCR           0x132ECU    /* cam_cc_gdsc_clk (cam_cc_cliffs_probe) */
#define UKE_CAMCC_SLEEP_CBCR          0x13308U    /* cam_cc_sleep_clk (cam_cc_cliffs_probe) */
#define UKE_CAMCC_DRV_XO_CBCR         0x13314U    /* cam_cc_drv_xo_clk (cam_cc_cliffs_probe) */
#define UKE_CAMCC_DRV_AHB_CBCR        0x13318U    /* cam_cc_drv_ahb_clk (cam_cc_cliffs_probe) */
#define UKE_CAMCC_CSI1PHYTIMER_RCGR   0x15104U    /* mnd=0, 400 MHz (camcc-cliffs.ko -> 200 MHz PHY tick, 0x19=125 ns) */
#define UKE_CAMCC_CSI1PHYTIMER_CBCR   0x1511CU
#define UKE_CAMCC_CSIPHY1_CBCR        0x15120U    /* CRM VCD 7 HW-gated */
#define UKE_CAMCC_CSI4PHYTIMER_RCGR   0x15164U    /* mnd=0, 400 MHz (Front CSIPHY4 timer) */
#define UKE_CAMCC_CSI4PHYTIMER_CBCR   0x1517CU
#define UKE_CAMCC_CSIPHY4_CBCR        0x15180U    /* CRM VCD 7 HW-gated */

/* Stage 1 CSIPHY1/4 + CSID-Lite0 + IFE-Lite0 Bus-WR register offsets */
#define UKE_CSIPHY_LANE_EN_4LN_DPHY   0xD5U       /* BIT0|2|4|6|7 (lanes 0..3 + CLK) */
#define UKE_CSIPHY_LANE_EN_2LN_DPHY   0x85U       /* BIT0|2|7 (lanes 0..1 + CLK, Front OV08D10) */
#define UKE_CSIPHY_DEFAULT_SETTLE_200 0x19U       /* 125 ns @ 200 MHz timer clock */
#define UKE_CSIPHY_FRONT_SETTLE_200   0x14U       /* 100 ns @ 200 MHz timer clock (stock .bin) */

#define UKE_CSID_HW_VERSION           0x0000U
#define UKE_CSID_RESET_CFG            0x000CU
#define UKE_CSID_RESET_CMD            0x0010U
#define UKE_CSID_IRQ_CMD              0x0014U
#define UKE_CSID_RUP_AUP_CMD          0x0018U
#define UKE_CSID_TOP_IRQ_STATUS       0x007CU
#define UKE_CSID_TOP_IRQ_MASK         0x0080U
#define UKE_CSID_TOP_IRQ_CLEAR        0x0084U
#define UKE_CSID_BUFDONE_IRQ_STATUS   0x008CU
#define UKE_CSID_BUFDONE_IRQ_MASK     0x0090U
#define UKE_CSID_BUFDONE_IRQ_CLEAR    0x0094U
#define UKE_CSID_RX_IRQ_STATUS        0x009CU
#define UKE_CSID_RX_IRQ_MASK          0x00A0U
#define UKE_CSID_RX_IRQ_CLEAR         0x00A4U
#define UKE_CSID_RDI0_IRQ_STATUS      0x00ECU
#define UKE_CSID_RDI0_IRQ_MASK        0x00F0U
#define UKE_CSID_RDI0_IRQ_CLEAR       0x00F4U
#define UKE_CSID_CSI2_RX_CFG0         0x0200U
#define UKE_CSID_CSI2_RX_CFG1         0x0204U
#define UKE_CSID_TOTAL_PKTS_RCVD      0x0240U
#define UKE_CSID_STATS_ECC            0x0244U
#define UKE_CSID_TOTAL_CRC_ERR        0x0248U
#define UKE_CSID_RDI0_CFG0            0x0500U
#define UKE_CSID_RDI0_CTRL            0x0504U
#define UKE_CSID_RDI0_CFG1            0x0510U
#define UKE_CSID_RDI0_ERR_REC_CFG0    0x0514U
#define UKE_CSID_RDI0_DBG_BYTE_PING   0x0520U
#define UKE_CSID_RDI0_FMT_MEAS_CFG0   0x0580U
#define UKE_CSID_RDI0_FMT_MEAS0       0x0588U

#define UKE_VFELITE_TOP_HW_VER        0x1000U
#define UKE_VFELITE_TOP_DEBUG_CFG     0x1074U
#define UKE_VFELITE_BUS_HW_VER        0x1200U
#define UKE_VFELITE_BUS_IRQ_MASK0     0x1218U
#define UKE_VFELITE_BUS_IRQ_CLEAR0    0x1220U
#define UKE_VFELITE_BUS_IRQ_STATUS0   0x1228U
#define UKE_VFELITE_BUS_IRQ_CMD       0x1230U
#define UKE_VFELITE_BUS_OVF_CLEAR     0x1260U
#define UKE_VFELITE_BUS_CCIF_VIOL     0x1264U
#define UKE_VFELITE_BUS_OVF_STATUS    0x1268U
#define UKE_VFELITE_BUS_IMGSIZE_VIOL  0x1270U
#define UKE_VFELITE_WM0_CFG           0x1400U
#define UKE_VFELITE_WM0_IMAGE_ADDR    0x1404U
#define UKE_VFELITE_WM0_FRAME_INCR    0x1408U
#define UKE_VFELITE_WM0_IMAGE_CFG0    0x140CU
#define UKE_VFELITE_WM0_IMAGE_CFG1    0x1410U
#define UKE_VFELITE_WM0_IMAGE_CFG2    0x1414U
#define UKE_VFELITE_WM0_PACKER_CFG    0x1418U
#define UKE_VFELITE_WM0_MMU_PREF_CFG  0x1460U
#define UKE_VFELITE_WM0_MMU_PREF_MAX  0x1464U
#define UKE_VFELITE_WM0_ADDR_CFG      0x1470U
#define UKE_VFELITE_WM0_ADDR_STAT0    0x1478U
#define UKE_VFELITE_WM0_DBG_STAT_CFG  0x1488U

#define UKE_CAM_HW_ERR_CSID_RESET_TO  30U
#define UKE_CAM_HW_ERR_CAPTURE_TO     31U
#define UKE_CAM_HW_ERR_SENSOR_WR      32U
#define UKE_CAM_HW_ERR_CESTA_TIMEOUT  33U
#define UKE_CAM_HW_ERR_CPAS_QCH_TO    34U

/* GCC QUPv3_1 pages (verified from ClockDxe_rev57.pe32 & uke_qup_i2c_hw.h) */
/* Page 0x0011E000: gcc_qupv3_wrap1_s0_clk CBCR + RCG2 */
#define UKE_GCC_QUP1_S0_BCR_OFF       0x0000U     /* 0x0011E000 */
#define UKE_GCC_QUP1_S0_CBCR_OFF      0x0004U     /* 0x0011E004 */
#define UKE_GCC_QUP1_S0_CMD_RCGR_OFF  0x0010U     /* 0x0011E010 */
#define UKE_GCC_QUP1_S0_CFG_RCGR_OFF  0x0014U     /* 0x0011E014 */
#define UKE_GCC_QUP1_S0_M_OFF         0x0018U     /* 0x0011E018 */
#define UKE_GCC_QUP1_S0_N_OFF         0x001CU     /* 0x0011E01C */
#define UKE_GCC_QUP1_S0_D_OFF         0x0020U     /* 0x0011E020 */
#define UKE_GCC_QUP1_S0_DFS_CTRL_OFF  0x0024U     /* 0x0011E024 (bit0 = DFS_EN) */
#define UKE_GCC_CFG_RCGR_RATE_MASK    0x0000371FU

/* Page 0x00123000: gcc_qupv3_wrap_1_{m_ahb,s_ahb,core,core_2x} CBCRs */
#define UKE_GCC_QUP1_M_AHB_CBCR_OFF   0x0150U     /* 0x00123150 (HWCG) */
#define UKE_GCC_QUP1_S_AHB_CBCR_OFF   0x0154U     /* 0x00123154 (HWCG) */
#define UKE_GCC_QUP1_CORE_CBCR_OFF    0x0158U     /* 0x00123158 */
#define UKE_GCC_QUP1_CORE_2X_CBCR_OFF 0x0168U     /* 0x00123168 */

/* Page 0x00152000: GCC_APCS_CLOCK_BRANCH_ENA_VOTE_2 (+0x010) */
#define UKE_GCC_APCS_VOTE2_OFF        0x0010U     /* 0x00152010 */
#define UKE_GCC_QUP1_VOTE_CORE        (1U << 0)   /* 0x01: gcc_qupv3_wrap1_core_clk */
#define UKE_GCC_QUP1_VOTE_S_AHB       (1U << 1)   /* 0x02: gcc_qupv3_wrap_1_s_ahb_clk */
#define UKE_GCC_QUP1_VOTE_M_AHB       (1U << 2)   /* 0x04: gcc_qupv3_wrap_1_m_ahb_clk */
#define UKE_GCC_QUP1_VOTE_CORE_2X     (1U << 3)   /* 0x08: gcc_qupv3_wrap1_core_2x_clk */
#define UKE_GCC_QUP1_VOTE_S0          (1U << 4)   /* 0x10: gcc_qupv3_wrap1_s0_clk */
#define UKE_GCC_QUP1_WRAP_VOTE_MASK   0x0000000FU /* shared wrapper bits 0..3 */
#define UKE_GCC_QUP1_SE0_VOTE_MASK    0x0000001FU /* wrapper + S0 */
#define UKE_GCC_QUP1_OTHER_SE_MASK    0x00000FE0U /* bits 5..11 = S1..S7 */
#define UKE_GCC_CBCR_CLK_OFF          0x80000000U
#define UKE_GCC_CBCR_HW_CTL           (1U << 1)

/* CAMCC base 0x0ADE0000 (span 0x20000) */
#define UKE_CAMCC_PLL0_MODE           0x00000U
#define UKE_CAMCC_PLL0_OPMODE         0x00004U
#define UKE_CAMCC_PLL0_L_VAL          0x00010U
#define UKE_CAMCC_PLL0_ALPHA_VAL      0x00014U
#define UKE_CAMCC_PLL0_USER_CTL       0x00018U
#define UKE_CAMCC_PLL0_USER_CTL_U     0x0001CU
#define UKE_CAMCC_PLL0_CONFIG_CTL     0x00020U
#define UKE_CAMCC_PLL0_CONFIG_CTL_U   0x00024U
#define UKE_CAMCC_PLL0_CONFIG_CTL_U1  0x00028U
#define UKE_CAMCC_PLL0_CONFIG_CTL_U2  0x0002CU
#define UKE_CAMCC_PLL0_TEST_CTL       0x00030U
#define UKE_CAMCC_PLL0_TEST_CTL_U     0x00034U
#define UKE_CAMCC_PLL0_TEST_CTL_U1    0x00038U

/* Lucid OLE cam_cc_pll0 config (1200 MHz VCO, out_even = 600 MHz, ClockDxe_rev57 + camcc-cliffs.ko) */
#define UKE_CAMCC_PLL0_MODE_OUTCTRL   (1U << 0)
#define UKE_CAMCC_PLL0_MODE_BYPASSNL  (1U << 1)
#define UKE_CAMCC_PLL0_MODE_RESET_N   (1U << 2)
#define UKE_CAMCC_PLL0_MODE_LOCK_DET  (1U << 31)
#define UKE_CAMCC_PLL0_OPMODE_STANDBY 0U
#define UKE_CAMCC_PLL0_OPMODE_RUN     1U
#define UKE_CAMCC_PLL0_L_CFG          0x4444003EU /* L=0x3E (62), CAL_L=0x44, CAL_L_RINGOSC=0x44 */
#define UKE_CAMCC_PLL0_ALPHA_CFG      0x00008000U /* 62.5 * 19.2 MHz = 1200 MHz */
#define UKE_CAMCC_PLL0_USER_CTL_CFG   0x00008407U /* EVEN=/2 (bit10), ODD=/3 (bit15), MAIN|EVEN|ODD */
#define UKE_CAMCC_PLL0_USER_CTL_U_CFG 0x00000005U
#define UKE_CAMCC_PLL0_CFG_CTL_VAL    0x20485699U
#define UKE_CAMCC_PLL0_CFG_CTL_U_VAL  0x00182261U
#define UKE_CAMCC_PLL0_CFG_CTL_U1_VAL 0x82AA299CU
#define UKE_CAMCC_PLL0_CFG_CTL_U2_VAL 0x00000000U
#define UKE_CAMCC_PLL0_TEST_CTL_VAL   0x00000003U
#define UKE_CAMCC_PLL0_TEST_CTL_U_VAL 0x00009000U
#define UKE_CAMCC_PLL0_TEST_CTL_U1_VAL 0x00000034U

/* CAMCC RCGs (CMD_RCGR at +0x00, CFG_RCGR at +0x04, optional M/N/D at +0x08/+0x0C/+0x10) */
#define UKE_CAMCC_FAST_AHB_CMD_RCGR   0x10018U    /* mnd=0, 19.2 MHz XO: CFG=0x0001 */
#define UKE_CAMCC_SLOW_AHB_CMD_RCGR   0x10034U    /* mnd=0, 19.2 MHz XO: CFG=0x0001 */
#define UKE_CAMCC_CCI_0_CMD_RCGR      0x131CCU    /* mnd=8, 37.5 MHz PLL0_EVEN/16: CFG=0x021F */
#define UKE_CAMCC_MCLK0_CMD_RCGR      0x15000U    /* mnd=8, 19.2 MHz bi_tcxo: CFG=0x0001 */
#define UKE_CAMCC_MCLK4_CMD_RCGR      0x15070U    /* mnd=8, 19.2 MHz bi_tcxo: CFG=0x0001 (ClockDxe_rev57) */

#define UKE_CAMCC_RCG_CFG_XO_19P2     0x00000001U /* src=0 (bi_tcxo), hid_div=1 */
#define UKE_CAMCC_RCG_CFG_CCI0_37P5   0x0000021FU /* src=2 (PLL0_OUT_EVEN 600M), hid_div=31 (/16) */

/* CAMCC CBCRs & GDSC */
#define UKE_CAMCC_CCI_0_CBCR          0x131E4U    /* 0x0ADF31E4 */
#define UKE_CAMCC_CPAS_AHB_CBCR       0x13220U    /* 0x0ADF3220 */
#define UKE_CAMCC_CPAS_FAST_AHB_CBCR  0x1322CU    /* 0x0ADF322C */
#define UKE_CAMCC_TITAN_TOP_GDSCR     0x132BCU    /* 0x0ADF32BC */
#define UKE_CAMCC_TITAN_TOP_CFG_GDSCR 0x132C0U    /* 0x0ADF32C0 */
#define UKE_CAMCC_CORE_AHB_CBCR       0x132D0U    /* 0x0ADF32D0 (BRANCH_HALT_DELAY) */
#define UKE_CAMCC_MCLK0_CBCR          0x15018U    /* 0x0ADF5018 */
#define UKE_CAMCC_MCLK4_CBCR          0x15088U    /* 0x0ADF5088 (ClockDxe_rev57) */

#define UKE_CAMCC_GDSC_SW_COLLAPSE    (1U << 0)
#define UKE_CAMCC_GDSC_HW_CONTROL     (1U << 1)
#define UKE_CAMCC_GDSC_SW_OVERRIDE    (1U << 2)
#define UKE_CAMCC_GDSC_RETAIN_FF_EN   (1U << 11)  /* qcom,retain-regs */
#define UKE_CAMCC_GDSC_PWR_ON         (1U << 31)  /* GDSCR bit 31 */
#define UKE_CAMCC_CFG_GDSC_PWR_DOWN   (1U << 15)  /* CFG_GDSCR (0x132C0) bit 15 */
#define UKE_CAMCC_CFG_GDSC_PWR_UP     (1U << 16)  /* CFG_GDSCR (0x132C0) bit 16 */
#define UKE_CAMCC_CBCR_CLK_ENABLE     (1U << 0)

/* ---- TLMM direct register layout (verified from pinctrl-cliffs.c & uke-gpio/uke-audio) ---- */
#define UKE_CAM_TLMM_PIN_STRIDE       0x00001000U
#define UKE_CAM_TLMM_REG_CTL          0x0000U
#define UKE_CAM_TLMM_REG_IO           0x0004U
#define UKE_CAM_TLMM_PULL_NONE        0U
#define UKE_CAM_TLMM_PULL_DOWN        1U
#define UKE_CAM_TLMM_DRV_2MA          0U
#define UKE_CAM_TLMM_DRV_4MA          1U
#define UKE_CAM_TLMM_OE_BIT           (1U << 9)
#define UKE_CAM_TLMM_EGPIO_PRESENT    (1U << 11)
#define UKE_CAM_TLMM_EGPIO_ENABLE     (1U << 12)
#define UKE_CAM_TLMM_IO_OUT_BIT       (1U << 1)

/* Proven rear camera GPIOs (verified from pinctrl-cliffs.ko & live Pad 7 probe) */
#define UKE_CAM_GPIO_RESET_WIDE       14U         /* func=0 */
#define UKE_CAM_GPIO_MCLK0            64U         /* func=1 (cam_mclk) */
#define UKE_CAM_GPIO_CCI0_SDA1        72U         /* func=1 (cci_i2c_sda1) */
#define UKE_CAM_GPIO_CCI0_SCL1        73U         /* func=1 (cci_i2c_scl1) */
#define UKE_CAM_GPIO_AVDD_WIDE        79U         /* func=0 (camera_wide_avdd_ldo) */

/* Proven front camera GPIOs (verified from uke-cliffs7-board.dts & pinctrl-cliffs.ko) */
#define UKE_CAM_GPIO_QUP1_SE0_SDA     0U          /* func=1 (qup1_se0_l0) */
#define UKE_CAM_GPIO_QUP1_SE0_SCL     1U          /* func=1 (qup1_se0_l1) */
#define UKE_CAM_GPIO_RESET_FRONT      3U          /* func=0 (CAM_RESET_FRONT) */
#define UKE_CAM_GPIO_MCLK4            68U         /* func=1 (cam_aon_mclk4) */
#define UKE_CAM_GPIO_AVDD_FRONT       160U        /* func=0 (camera_front_avdd_ldo) */

/* Clock enable bitmask positions (Rear: 8 clocks in proven order) */
#define UKE_CAM_CLK_BIT_GCC_AHB       (1U << 0)
#define UKE_CAM_CLK_BIT_TITAN_GDSC    (1U << 1)
#define UKE_CAM_CLK_BIT_PLL0          (1U << 2)
#define UKE_CAM_CLK_BIT_CPAS_AHB      (1U << 3)
#define UKE_CAM_CLK_BIT_CORE_AHB      (1U << 4)
#define UKE_CAM_CLK_BIT_CPAS_FAST_AHB (1U << 5)
#define UKE_CAM_CLK_BIT_CCI0          (1U << 6)
#define UKE_CAM_CLK_BIT_MCLK0         (1U << 7)

/* Clock enable bitmask positions (Front: 8 clocks in safe order) */
#define UKE_CAM_FCLK_BIT_GCC_AHB      (1U << 0)
#define UKE_CAM_FCLK_BIT_TITAN_GDSC   (1U << 1)
#define UKE_CAM_FCLK_BIT_MCLK4        (1U << 2)
#define UKE_CAM_FCLK_BIT_QUP1_M_AHB   (1U << 3)
#define UKE_CAM_FCLK_BIT_QUP1_S_AHB   (1U << 4)
#define UKE_CAM_FCLK_BIT_QUP1_CORE_2X (1U << 5)
#define UKE_CAM_FCLK_BIT_QUP1_CORE    (1U << 6)
#define UKE_CAM_FCLK_BIT_QUP1_S0      (1U << 7)

/* Pin configuration bitmask positions (Rear & Front share bits 0..4 layout) */
#define UKE_CAM_PIN_BIT_RST           (1U << 0)
#define UKE_CAM_PIN_BIT_AVDD          (1U << 1)
#define UKE_CAM_PIN_BIT_MCLK0         (1U << 2)
#define UKE_CAM_PIN_BIT_SDA1          (1U << 3)
#define UKE_CAM_PIN_BIT_SCL1          (1U << 4)

#define UKE_CAM_FPIN_BIT_RST          (1U << 0)   /* GPIO3 */
#define UKE_CAM_FPIN_BIT_AVDD         (1U << 1)   /* GPIO160 */
#define UKE_CAM_FPIN_BIT_MCLK4        (1U << 2)   /* GPIO68 */
#define UKE_CAM_FPIN_BIT_SDA          (1U << 3)   /* GPIO0 */
#define UKE_CAM_FPIN_BIT_SCL          (1U << 4)   /* GPIO1 */

/* ---- QUPv3_1 SE0 GENI I2C + SE_DMA registers (0x00880000, verified from uke_qup_i2c_hw.h) ---- */
#define UKE_GENI_FORCE_DEFAULT_REG    0x0020U
#define UKE_GENI_OUTPUT_CTRL          0x0024U
#define UKE_GENI_CGC_CTRL             0x0028U
#define UKE_GENI_STATUS               0x0040U
#define UKE_GENI_SER_M_CLK_CFG        0x0048U
#define UKE_GENI_DMA_IF_EN_RO         0x0064U
#define UKE_GENI_FW_REVISION_RO       0x0068U
#define UKE_GENI_CLK_SEL              0x007CU
#define UKE_GENI_DMA_MODE_EN          0x0258U
#define UKE_GENI_TX_PACKING_CFG0      0x0260U
#define UKE_GENI_TX_PACKING_CFG1      0x0264U
#define UKE_I2C_TX_TRANS_LEN          0x026CU
#define UKE_I2C_RX_TRANS_LEN          0x0270U
#define UKE_I2C_SCL_COUNTERS          0x0278U
#define UKE_GENI_RX_PACKING_CFG0      0x0284U
#define UKE_GENI_RX_PACKING_CFG1      0x0288U
#define UKE_GENI_M_CMD0               0x0600U
#define UKE_GENI_M_CMD_CTRL_REG       0x0604U
#define UKE_GENI_M_IRQ_STATUS         0x0610U
#define UKE_GENI_M_IRQ_EN             0x0614U
#define UKE_GENI_M_IRQ_CLEAR          0x0618U
#define UKE_GENI_S_IRQ_EN             0x0644U
#define UKE_GENI_S_IRQ_CLEAR          0x0648U
#define UKE_GENI_TX_FIFO0             0x0700U
#define UKE_GENI_RX_FIFO0             0x0780U
#define UKE_GENI_TX_FIFO_STATUS       0x0800U
#define UKE_GENI_RX_FIFO_STATUS       0x0804U
#define UKE_GENI_TX_WATERMARK         0x080CU
#define UKE_GENI_RX_WATERMARK         0x0810U
#define UKE_GENI_IOS                  0x0908U
#define UKE_SE_DMA_TX_PTR_L           0x0C30U
#define UKE_SE_DMA_TX_PTR_H           0x0C34U
#define UKE_SE_DMA_TX_ATTR            0x0C38U
#define UKE_SE_DMA_TX_LEN             0x0C3CU
#define UKE_SE_DMA_TX_IRQ_STAT        0x0C40U
#define UKE_SE_DMA_TX_IRQ_CLR         0x0C44U
#define UKE_SE_DMA_TX_IRQ_EN_SET      0x0C4CU
#define UKE_SE_DMA_TX_FSM_RST         0x0C58U
#define UKE_SE_DMA_RX_PTR_L           0x0D30U
#define UKE_SE_DMA_RX_PTR_H           0x0D34U
#define UKE_SE_DMA_RX_ATTR            0x0D38U
#define UKE_SE_DMA_RX_LEN             0x0D3CU
#define UKE_SE_DMA_RX_IRQ_STAT        0x0D40U
#define UKE_SE_DMA_RX_IRQ_CLR         0x0D44U
#define UKE_SE_DMA_RX_IRQ_EN_SET      0x0D4CU
#define UKE_SE_DMA_RX_FSM_RST         0x0D58U
#define UKE_GENI_GSI_EVENT_EN         0x0E18U
#define UKE_GENI_SE_IRQ_EN            0x0E1CU
#define UKE_SE_DMA_GENERAL_CFG        0x0E30U

#define UKE_GENI_PROTO_I2C            3U
#define UKE_GENI_STATUS_M_ACTIVE      (1U << 0)
#define UKE_GENI_M_CMD_ABORT          (1U << 1)
#define UKE_GENI_M_CMD_CANCEL         (1U << 2)
#define UKE_I2C_M_CMD_WRITE           1U
#define UKE_I2C_M_CMD_READ            2U
#define UKE_I2C_M_PARAM_STRETCH       0x00000004U

#define UKE_GENI_M_IRQ_CMD_DONE       (1U << 0)
#define UKE_GENI_M_IRQ_CMD_OVERRUN    (1U << 1)
#define UKE_GENI_M_IRQ_ILLEGAL_CMD    (1U << 2)
#define UKE_GENI_M_IRQ_CMD_FAILURE    (1U << 3)
#define UKE_GENI_M_IRQ_CMD_CANCEL     (1U << 4)
#define UKE_GENI_M_IRQ_CMD_ABORT      (1U << 5)
#define UKE_GENI_M_IRQ_GP_IRQ_1_NACK  (1U << 10)
#define UKE_GENI_M_IRQ_GP_IRQ_3_PROTO (1U << 12)
#define UKE_GENI_M_IRQ_GP_IRQ_4_ARB   (1U << 13)
#define UKE_GENI_I2C_M_IRQ_ERR_MASK   (UKE_GENI_M_IRQ_CMD_OVERRUN | UKE_GENI_M_IRQ_ILLEGAL_CMD | \
                                       UKE_GENI_M_IRQ_CMD_FAILURE | UKE_GENI_M_IRQ_CMD_ABORT | \
                                       UKE_GENI_M_IRQ_GP_IRQ_1_NACK | UKE_GENI_M_IRQ_GP_IRQ_3_PROTO | \
                                       UKE_GENI_M_IRQ_GP_IRQ_4_ARB)

#define UKE_SE_DMA_TX_ATTR_EOT_BUF    1U
#define UKE_SE_DMA_IRQ_DONE           (1U << 0)
#define UKE_SE_DMA_IRQ_EOT            (1U << 1)
#define UKE_SE_DMA_IRQ_SBE            (1U << 2)
#define UKE_SE_DMA_IRQ_RESET_DONE     (1U << 3)
#define UKE_SE_DMA_IRQ_EN_MASK        0x00000007U
#define UKE_SE_DMA_RX_ERR_MASK        (UKE_SE_DMA_IRQ_SBE | 0x00000340U)

#define UKE_GENI_PACKING_8BIT_CFG0    0x0007F8FEU
#define UKE_GENI_PACKING_8BIT_CFG1    0x000FFEFEU
/* 100 kHz Standard Mode at 19.2 MHz XO (verified from i2c-msm-geni.ko / uke_qup_i2c_hw.c) */
#define UKE_GENI_I2C_100K_SER_CLK_CFG ((7U << 4) | 1U)
#define UKE_GENI_I2C_100K_SCL_CNTRS   ((10U << 20) | (11U << 10) | 26U)
#define UKE_CAM_GENI_DMA_PAGE_BYTES   4096U

/* ---- apps_smmu (0x15000000) QSMMUv500 registers (verified from uke_qup_spi & uke_wpss_smmu) ---- */
#define UKE_CAM_SMMU_GR0_IDR0         0x0020U
#define UKE_CAM_SMMU_GR0_IDR1         0x0024U
#define UKE_CAM_SMMU_GR0_SMR_BASE     0x0800U
#define UKE_CAM_SMMU_GR0_S2CR_BASE    0x0C00U
#define UKE_CAM_SMMU_GR1_CBAR_BASE    0x0000U
#define UKE_CAM_SMMU_GR1_CBA2R_BASE   0x0800U
#define UKE_CAM_SMMU_CB_SCTLR         0x0000U
#define UKE_CAM_SMMU_CB_FSR           0x0058U
#define UKE_CAM_SMMU_SMR_VALID        0x80000000U
#define UKE_CAM_SMMU_SMR_ID_MASK      0x00007FFFU
#define UKE_CAM_SMMU_S2CR_TYPE_TRANS  0x00000000U /* TYPE=0 Translation (NEVER TYPE=1!) */
#define UKE_CAM_SMMU_S2CR_TYPE_FAULT  0x00020000U /* TYPE=2 Fault (EL2-safe teardown) */
#define UKE_CAM_SMMU_CBAR_S1_BYPASS   0x00010000U /* TYPE=1 -> EL2 upgrades to TYPE=3 */
#define UKE_CAM_SMMU_CBA2R_VA64       0x00000001U
#define UKE_CAM_SMMU_INVALID_IDX      0xFFFFFFFFU

/* Hardware settle delays (exact match to live-proven camera_cci_readid.c) */
#define UKE_CAM_DELAY_RAILS_US        2000U
#define UKE_CAM_DELAY_VANA_RAMP_US    1000U
#define UKE_CAM_DELAY_MCLK_SETTLE_US  2000U
#define UKE_CAM_DELAY_RST_SETTLE_US   10000U
#define UKE_CAM_POLL_STEP_US          50U
#define UKE_CAM_CCI_POLL_STEP_US      100U
#define UKE_CAM_RSC_TIMEOUT_MS        500U
#define UKE_CAM_CLK_TIMEOUT_MS        100U
#define UKE_CAM_CCI_TIMEOUT_MS        200U

/* Status codes returned by UkeCamHw* APIs (0 = OK) */
#define UKE_CAM_HW_OK                     0U
#define UKE_CAM_HW_ERR_INVALID_PARAM      1U
#define UKE_CAM_HW_ERR_NOT_MAPPED         2U
#define UKE_CAM_HW_ERR_CMDDB_INVALID      3U
#define UKE_CAM_HW_ERR_CMDDB_MISSING_KEY  4U
#define UKE_CAM_HW_ERR_CMDDB_BAD_SLV      5U
#define UKE_CAM_HW_ERR_ARC_VLVL_NOT_FOUND 6U
#define UKE_CAM_HW_ERR_RSC_BAD_VERSION    7U
#define UKE_CAM_HW_ERR_RSC_BUSY           8U
#define UKE_CAM_HW_ERR_RSC_TIMEOUT        9U
#define UKE_CAM_HW_ERR_SHARED_RAIL_OFF    10U
#define UKE_CAM_HW_ERR_MMCX_NOT_PINNED    11U
#define UKE_CAM_HW_ERR_CLK_TIMEOUT        12U
#define UKE_CAM_HW_ERR_GDSC_TIMEOUT       13U
#define UKE_CAM_HW_ERR_PLL_TIMEOUT        14U
#define UKE_CAM_HW_ERR_TLMM_RESERVED      15U
#define UKE_CAM_HW_ERR_CCI_BAD_VERSION    16U
#define UKE_CAM_HW_ERR_CCI_RESET_TIMEOUT  17U
#define UKE_CAM_HW_ERR_CCI_TIMEOUT        18U
#define UKE_CAM_HW_ERR_CCI_NACK           19U
#define UKE_CAM_HW_ERR_CCI_BUS_ERROR      20U
#define UKE_CAM_HW_ERR_CCI_BAD_LEVEL      21U
#define UKE_CAM_HW_ERR_ID_MISMATCH        22U
#define UKE_CAM_HW_ERR_GENI_BAD_PROTO     23U
#define UKE_CAM_HW_ERR_SMMU_CONFIG        24U
#define UKE_CAM_HW_ERR_DMA_ALLOC          25U
#define UKE_CAM_HW_ERR_GENI_TIMEOUT       26U
#define UKE_CAM_HW_ERR_GENI_NACK          27U
#define UKE_CAM_HW_ERR_GENI_BUS_ERROR     28U
#define UKE_CAM_HW_ERR_GENI_DMA_ERROR     29U

typedef struct _UKE_CAM_CMDDB_ENTRY {
    uke_u32 Found;
    uke_u16 SlvId;
    uke_u32 Addr;
    uke_u16 AuxLen;
    uke_u8  AuxData[UKE_CAM_CMDDB_AUX_MAX_BYTES];
} UKE_CAM_CMDDB_ENTRY;

typedef struct _UKE_CAM_HW_OPS {
    void    (*DelayUs)(void *UserCtx, uke_u32 Microseconds);
    uke_u64 (*GetTimeUs)(void *UserCtx);
    int     (*AllocDmaPage)(void *UserCtx, uke_u32 Bytes, volatile uke_u8 **OutVa, uke_u64 *OutPa);
    void    (*FreeDmaPage)(void *UserCtx, volatile uke_u8 *Va, uke_u32 Bytes);
    void    *UserCtx;
} UKE_CAM_HW_OPS;

typedef struct _UKE_CAM_HW_MMIO {
    const volatile uke_u8 *CmdDbBase;
    uke_u32                CmdDbSize;
    volatile uke_u8       *RscBase;
    uke_u32                RscSize;
    volatile uke_u8       *GccCamPageBase;      /* 0x00126000, span >= 0x1000 */
    uke_u32                GccCamPageSize;
    volatile uke_u8       *CamCcBase;           /* 0x0ADE0000, span >= 0x20000 */
    uke_u32                CamCcSize;
    volatile uke_u8       *TlmmBase;            /* 0x0F100000, span >= 0xB3000 */
    uke_u32                TlmmSize;
    volatile uke_u8       *CciBase;             /* 0x0AC15000, span >= 0x1000 */
    uke_u32                CciSize;
    /* Front OV08D10 QUPv3_1 SE0 + GCC QUP1 + apps_smmu MMIO regions */
    volatile uke_u8       *GccQup1S0PageBase;   /* 0x0011E000, span >= 0x1000 */
    uke_u32                GccQup1S0PageSize;
    volatile uke_u8       *GccQup1WrapPageBase; /* 0x00123000, span >= 0x1000 */
    uke_u32                GccQup1WrapPageSize;
    volatile uke_u8       *GccVotePageBase;     /* 0x00152000, span >= 0x1000 */
    uke_u32                GccVotePageSize;
    volatile uke_u8       *Qup1Se0Base;         /* 0x00880000, span >= 0x1000 */
    uke_u32                Qup1Se0Size;
    volatile uke_u8       *SmmuBase;            /* 0x15000000, span >= 0x100000 */
    uke_u32                SmmuSize;
    /* Stage 1 Rear/Front MIPI streaming MMIO regions (CSIPHY1/4 + CSID-Lite0/IFE-Lite0 + CPAS_TOP + CAM_CESTA) */
    volatile uke_u8       *Csiphy1Base;         /* 0x0ACE6000, span >= 0x2000 */
    uke_u32                Csiphy1Size;
    volatile uke_u8       *Csiphy4Base;         /* 0x0ACEC000, span >= 0x2000 */
    uke_u32                Csiphy4Size;
    volatile uke_u8       *IfeLite0Base;        /* 0x0ACCB000, span >= 0x2800 */
    uke_u32                IfeLite0Size;
    volatile uke_u8       *CpasTopBase;         /* 0x0AC13000, span >= 0x1000 */
    uke_u32                CpasTopSize;
    volatile uke_u8       *CamCestaBase;        /* 0x0ADD7000, span >= 0x5000 */
    uke_u32                CamCestaSize;
} UKE_CAM_HW_MMIO;

typedef struct _UKE_CAM_HW_CTX {
    UKE_CAM_HW_MMIO Mmio;
    UKE_CAM_HW_OPS  Ops;
    uke_u32         PreferredTcsIdx;        /* 4 default (disjoint from uke-wpss TCS 3) */
    uke_u32         CmdDbResolved;          /* Rear 5 rails + mmcx/mxc resolved */
    uke_u32         FrontCmdDbResolved;     /* Front 4 rails + mmcx/mxc resolved */
    uke_u32         RailAddrs[UKE_CAM_REAR_RAIL_COUNT];
    uke_u32         FrontRailAddrs[UKE_CAM_FRONT_RAIL_COUNT];
    uke_u32         MmCxAddr;
    uke_u32         MxcAddr;
    uke_u32         MmCxNomHlvl;
    uke_u32         MxcNomHlvl;
    uke_u32         MmCxPinned;             /* Sticky: NEVER dropped once voted ON */
    uke_u32         RscId;
} UKE_CAM_HW_CTX;

typedef struct _UKE_CAM_REAR_PROBE_RESULT {
    uke_u32 HwError;
    uke_u32 LastStep;
    uke_u32 CciVersion;
    uke_u32 RawWord0;
    uke_u32 SensId;
    uke_u32 SidUsed;
    uke_u32 SidEcho;
    uke_u32 CciIrqStatus;
    uke_u32 CciReadLevel;
    uke_u32 IdMatch;
    uke_u32 RailEnMask;
    uke_u32 ClkEnMask;
    uke_u32 PinMask;
    uke_u32 GdscStatus;
    uke_u32 UnwindOk;
} UKE_CAM_REAR_PROBE_RESULT;

typedef struct _UKE_CAM_FRONT_PROBE_RESULT {
    uke_u32 HwError;
    uke_u32 LastStep;
    uke_u32 GeniFwRev;
    uke_u32 GeniDmaIf;
    uke_u32 GeniIos;
    uke_u32 GeniMStat;
    uke_u32 GeniDmaStat;
    uke_u32 ProbeStage;       /* 1=page_wr, 2=reg_wr, 3=id_rd */
    uke_u32 SensId;           /* 16-bit ID from regs 0x00..0x01 (expected 0x5647) */
    uke_u32 Id4;              /* Full 4-byte word from regs 0x00..0x03 */
    uke_u32 SidUsed;          /* 7-bit I2C SID (0x10 primary, 0x36/0x20 fallback) */
    uke_u32 IdMatch;
    uke_u32 SmmuSlot;         /* SMR slot or 0xFFFFFFFF if FIFO/unused */
    uke_u32 SmmuBank;         /* CB bank or 0xFFFFFFFF if FIFO/unused */
    uke_u32 SmmuOwned;        /* 1 if allocated & restored, 0 if pre-existing/unused */
    uke_u32 QupVoteBefore;    /* GCC 0x00152010 before enable */
    uke_u32 QupVoteAfterUnw;  /* GCC 0x00152010 after unwind */
    uke_u32 RailEnMask;       /* Bits 0..3 (ldob20, ldoc3, smpb2, bobb1) */
    uke_u32 ClkEnMask;        /* Bits 0..7 (UKE_CAM_FCLK_BIT_*) */
    uke_u32 PinMask;          /* Bits 0..4 (UKE_CAM_FPIN_BIT_*) */
    uke_u32 GdscStatus;
    uke_u32 UnwindOk;
} UKE_CAM_FRONT_PROBE_RESULT;

void UkeCamHwInit(UKE_CAM_HW_CTX *ctx, const UKE_CAM_HW_MMIO *mmio, const UKE_CAM_HW_OPS *ops);

/* CmdDb lookup & ARC vlvl -> hlvl resolution */
uke_u32 UkeCamCmdDbLookup(
    const volatile uke_u8 *cmdDbBase,
    uke_u32 cmdDbSize,
    const char *key,
    UKE_CAM_CMDDB_ENTRY *outEntry
);

uke_u32 UkeCamLookupArcHlvl(
    const UKE_CAM_CMDDB_ENTRY *entry,
    uke_u16 targetVlvl,
    uke_u32 *outHlvl
);

/* Read-only CmdDb resolution (safe at PnP start) */
uke_u32 UkeCamHwResolveCmdDb(UKE_CAM_HW_CTX *ctx);
uke_u32 UkeCamHwResolveFrontCmdDb(UKE_CAM_HW_CTX *ctx);

/* APPS RSC drv-2 voting (enforces shared/proxy-rail safety & MMCX floor invariant) */
uke_u32 UkeCamHwVoteVrmRail(UKE_CAM_HW_CTX *ctx, uke_u32 railIdx, uke_u32 enable);
uke_u32 UkeCamHwVoteFrontVrmRail(UKE_CAM_HW_CTX *ctx, uke_u32 railIdx, uke_u32 enable);
uke_u32 UkeCamHwPinMmCxFloor(UKE_CAM_HW_CTX *ctx);

/* TLMM pin configuration (EGPIO-safe, rejects TZ reserved pins) */
uke_u32 UkeCamHwBuildTlmmCtl(uke_u32 oldCtl, uke_u8 func, uke_u8 pull, uke_u8 drv, uke_u8 oe);
uke_u32 UkeCamHwConfigTlmmPin(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 pin,
    uke_u8 func,
    uke_u8 pull,
    uke_u8 drv,
    uke_u8 oe,
    uke_u8 setOut,
    uke_u8 outVal
);

/* Direct CCI0 Master 1 Queue 1 probe (works both self-powered and under PlatformPreInit=1) */
uke_u32 UkeCamHwCciResetAndReadOv13b10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_REAR_PROBE_RESULT *res
);

/* Complete atomic Rear OV13B10 bring-up -> READ_ID -> guaranteed clean reverse unwind */
uke_u32 UkeCamHwProbeRearOv13b10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_REAR_PROBE_RESULT *res
);

/* Direct QUP1_SE0 GENI I2C (FIFO or SE_DMA + apps_smmu SID 0x423 bypass) OV08D10 probe */
uke_u32 UkeCamHwQup1ReadOv08d10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_FRONT_PROBE_RESULT *res
);

/* Complete atomic Front OV08D10 bring-up -> READ_ID -> guaranteed clean reverse unwind */
uke_u32 UkeCamHwProbeFrontOv08d10(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_FRONT_PROBE_RESULT *res
);

typedef struct _UKE_CAM_STAGE1_RESULT {
    uke_u32 HwError;
    uke_u32 LastStep;
    uke_u32 FlagsUsed;
    uke_u32 SensId;
    uke_u32 SidUsed;
    uke_u32 RegsWritten;
    uke_u32 StreamOnReadback;
    uke_u32 CsidHwVer;
    uke_u32 VfeTopHwVer;
    uke_u32 VfeBusHwVer;
    uke_u32 RxIrqStat;
    uke_u32 Rdi0IrqStat;
    uke_u32 BufDoneIrqStat;
    uke_u32 BusIrqStat;
    uke_u32 TotalPkts;
    uke_u32 StatsEcc;
    uke_u32 TotalCrcErr;
    uke_u32 FormatMeasure0;
    uke_u32 ByteCntrPing;
    uke_u32 WmAddrStat0;
    uke_u32 BusViolation;
    uke_u32 BusOverflow;
    uke_u32 BusImgSizeViol;
    uke_u32 SmmuSlot;
    uke_u32 SmmuBank;
    uke_u32 PollElapsedMs;
    uke_u32 NonSentinelBytes;
    uke_u32 FirstWords[4];
    uke_u32 Stage1ClkMask;
    uke_u32 UnwindOk;
    uke_u32 QchStatus;
    uke_u32 CamnocRtCbcr;
    uke_u32 CamnocNrtCbcr;
    uke_u32 GccHfAxiCbcr;
    uke_u32 GccSfAxiCbcr;
    uke_u32 CestaNd0Sts;
} UKE_CAM_STAGE1_RESULT;

/* Stage 1: Atomic Rear OV13B10 Mode 2 (2104x1184 RAW10) single-frame DMA capture -> clean unwind */
uke_u32 UkeCamHwCaptureRearRaw10(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u32 timeoutMs,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u32 dmaBytes,
    UKE_CAM_STAGE1_RESULT *res
);

/* Stage 1: Atomic Front OV08D10 Mode 0 (3264x2448 RAW10) single-frame DMA capture -> clean unwind */
uke_u32 UkeCamHwCaptureFrontRaw10(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 flags,
    uke_u32 settleCntOverride,
    uke_u32 timeoutMs,
    volatile uke_u8 *dmaVa,
    uke_u64 dmaPa,
    uke_u32 dmaBytes,
    UKE_CAM_STAGE1_RESULT *res
);

/* ---- Stage 2: Continuous Ping-Pong Streaming Session (Rear OV13B10 + Front OV08D10) ---- */
typedef struct _UKE_CAM_STREAM_SESSION {
    uke_u32         Active;
    uke_u32         IsFront;
    uke_u8          Sid7;
    uke_u8          Reserved0[3];
    uke_u32         FrameBytes;
    uke_u64         BufPa[2];
    uke_u32         ActiveBufIdx;
    uke_u32         FramesCaptured;
    uke_u32         LastStep;
    uke_u32         LastHwError;

    /* Bring-up / unwind bookkeeping (exact mirror of proven Stage 1 unwind) */
    uke_u32         RailDedicatedMask;
    uke_u32         ClkEnMask;
    uke_u32         FClkMask;
    uke_u32         S1ClkMask;
    uke_u32         PinMask;
    uke_u32         GccAhbWasOn;
    uke_u32         GdscWasOn;
    uke_u32         Mclk4WasOn;
    uke_u32         GccHfAxiWasOn;
    uke_u32         GccSfAxiWasOn;
    uke_u32         GccQmipRtWasOn;
    uke_u32         GccQmipNrtWasOn;
    uke_u32         Pll0WeEnabled;
    uke_u32         CestaActive;
    uke_u32         CestaNd0Voted;
    uke_u32         CestaVcd7Voted;
    uke_u32         IcpClksOn;
    uke_u32         QchOpenedOk;
    uke_u32         PhyActive;
    uke_u32         CsidActive;
    uke_u32         SensorStreaming;
    uke_u32         QupClksUp;

    /* QUP1 clock & SMMU state */
    uke_u32         QupVoteBefore;
    uke_u32         QupWeVotedBits;
    uke_u32         QupVoted;
    uke_u32         QupUseDma;
    volatile uke_u8 *QupDmaVa;
    uke_u64         QupDmaPa;

    uke_u32         IfeSmmuConfigured;
    uke_u32         IfeSmmuOwned;
    uke_u32         IfeSmmuSlot;
    uke_u32         IfeSmmuBank;
    uke_u32         IfeSmmuPageSize;

    uke_u32         QupSmmuConfigured;
    uke_u32         QupSmmuOwned;
    uke_u32         QupSmmuSlot;
    uke_u32         QupSmmuBank;
    uke_u32         QupSmmuPageSize;
} UKE_CAM_STREAM_SESSION;

/* Start continuous Rear (isFront=0) or Front (isFront=1) RAW10 ping-pong streaming */
uke_u32 UkeCamHwStreamStart(
    UKE_CAM_HW_CTX *ctx,
    uke_u32 isFront,
    uke_u64 dmaPa0,
    uke_u64 dmaPa1,
    uke_u32 dmaBytes,
    UKE_CAM_STREAM_SESSION *sess
);

/* Wait for next completed frame, immediately re-arming WM0 to the ping-pong partner buffer */
uke_u32 UkeCamHwStreamWaitFrame(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess,
    uke_u32 timeoutMs,
    const volatile uke_u32 *stopFlag,
    uke_u32 *outCompletedBufIdx
);

/* Update active sensor exposure lines & analog gain (OV13B10 group-hold / OV08D10 Page 1) */
uke_u32 UkeCamHwStreamSetExpGain(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess,
    uke_u32 expLines,
    uke_u32 gainReg
);

/* Stop streaming and run guaranteed reverse unwind (idempotent) */
uke_u32 UkeCamHwStreamStop(
    UKE_CAM_HW_CTX *ctx,
    UKE_CAM_STREAM_SESSION *sess
);

#ifdef __cplusplus
}
#endif
