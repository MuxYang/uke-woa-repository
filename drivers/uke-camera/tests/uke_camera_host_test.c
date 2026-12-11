/* SPDX-License-Identifier: MIT */
/*
 * uke_camera_host_test.c - Host unit & mocked-MMIO fault-injection tests for
 * Xiaomi Pad 7 uke_camera v1.0.0.5 (Rear OV13B10 + Front OV08D10 self-power).
 */
#include "uke_camera_model.h"
#include "uke_camera_hw.h"
#include "uke_camera_isp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    unsigned long long _a = (unsigned long long)(a); \
    unsigned long long _b = (unsigned long long)(b); \
    g_checks++; \
    if (_a != _b) { \
        g_failures++; \
        printf("FAIL %s:%d: %s=0x%llx expected %s=0x%llx\n", \
               __FILE__, __LINE__, #a, _a, #b, _b); \
    } \
} while (0)

static void WrLe16(uke_u8 *buf, uke_u32 off, uke_u16 v)
{
    buf[off + 0U] = (uke_u8)(v & 0xFFU);
    buf[off + 1U] = (uke_u8)((v >> 8U) & 0xFFU);
}

static void WrLe32(uke_u8 *buf, uke_u32 off, uke_u32 v)
{
    buf[off + 0U] = (uke_u8)(v & 0xFFU);
    buf[off + 1U] = (uke_u8)((v >> 8U) & 0xFFU);
    buf[off + 2U] = (uke_u8)((v >> 16U) & 0xFFU);
    buf[off + 3U] = (uke_u8)((v >> 24U) & 0xFFU);
}

static uke_u32 RdLe32(const uke_u8 *buf, uke_u32 off)
{
    return (uke_u32)buf[off + 0U] |
           ((uke_u32)buf[off + 1U] << 8U) |
           ((uke_u32)buf[off + 2U] << 16U) |
           ((uke_u32)buf[off + 3U] << 24U);
}

/* =========================================================================
 * Mock Hardware Platform (CmdDb + APPS RSC drv-2 + GCC + CAMCC + TLMM + CCI0)
 * ========================================================================= */

typedef struct _MOCK_RSC_LOG {
    uke_u32 Addr;
    uke_u32 Data;
    uke_u32 TcsIdx;
} MOCK_RSC_LOG;

typedef struct _MOCK_PLATFORM {
    uke_u8 *CmdDb;
    uke_u8 *Rsc;
    uke_u8 *GccCam;
    uke_u8 *CamCc;
    uke_u8 *Tlmm;
    uke_u8 *Cci;
    uke_u8 *GccQup1S0;
    uke_u8 *GccQup1Wrap;
    uke_u8 *GccVote;
    uke_u8 *Qup1Se0;
    uke_u8 *Smmu;

    uke_u8 *DmaBounceVa;
    uke_u64 DmaBouncePa;
    uke_u32 DmaAllocCount;
    uke_u32 DmaFreeCount;
    int     FailDmaAlloc;

    uke_u64 NowUs;

    /* Fault-injection toggles */
    int StallRsc;
    int BusyTcs4;
    int FailGdsc;
    int FailPll0;
    int FailCciReset;
    int NackPrimarySid;
    int NackAltSid;
    int BadCciVersion;
    uke_u32 SensorWord0;
    uke_u32 SensorReadLevel;

    /* Front OV08D10 GENI I2C toggles */
    int FrontUseSeDma;
    int FrontNackSid10;
    int FrontNackSid36;
    int FrontNackSid20;
    int FrontInjectConcurrentS3;
    uke_u8 FrontIdBytes[4];

    /* Observed hardware events */
    MOCK_RSC_LOG RscLog[64];
    uke_u32 RscLogCount;
    int SawSharedRailOff;
    int SawProxyRailOff;
    int SawMmCxDrop;
    int SawGdscBeforeMmCx;
    int MmCxVotedOn;
    int MxcVotedOn;
    uke_u32 CciResetCount;
    uke_u32 CciReadCount;
    uke_u32 LastCciSetParam;
    uke_u32 GeniSegCount;
    uke_u32 GeniPageWrOk;
    uke_u32 GeniRegWrStretchOk;
    uke_u32 GeniSmmuVerifiedReads;
} MOCK_PLATFORM;

static void BuildMockCmdDb(uke_u8 *buf)
{
    /* Header: version=1, magic=0x0C0330DB */
    memset(buf, 0, UKE_CAM_CMDDB_SIZE);
    WrLe32(buf, 0x00U, UKE_CAM_CMDDB_VERSION);
    WrLe32(buf, 0x04U, UKE_CAM_CMDDB_MAGIC);

    /* Slave 0: ARC (slvId=3), 2 entries at hdrOff=0, dataOff=0x400 */
    WrLe16(buf, 0x08U + 0U, UKE_CAM_CMDDB_SLV_ARC);
    WrLe16(buf, 0x08U + 2U, 0x0000U);
    WrLe16(buf, 0x08U + 4U, 0x0400U);
    WrLe16(buf, 0x08U + 6U, 2U);

    /* Slave 1: VRM (slvId=4), 6 entries (5 rear + ldoc3 front) at hdrOff=0x100, dataOff=0x800 */
    WrLe16(buf, 0x18U + 0U, UKE_CAM_CMDDB_SLV_VRM);
    WrLe16(buf, 0x18U + 2U, 0x0100U);
    WrLe16(buf, 0x18U + 4U, 0x0800U);
    WrLe16(buf, 0x18U + 6U, 6U);

    /* ARC entry 0: mmcx.lvl @ 0x30100, LUT: [0, 0x30, 0x40, 0x80, 0xC0, 0x100, 0x140, 0x180] -> NOM=hlvl 5 */
    {
        uke_u32 eOff = UKE_CAM_CMDDB_HDR_SIZE + 0x0000U;
        uke_u32 aOff = UKE_CAM_CMDDB_HDR_SIZE + 0x0400U;
        const uke_u16 lut[8] = { 0x0000U, 0x0030U, 0x0040U, 0x0080U, 0x00C0U, 0x0100U, 0x0140U, 0x0180U };
        uke_u32 k;
        memcpy(buf + eOff, "mmcx.lvl", 8);
        WrLe32(buf, eOff + 0x08U, 0x00000001U);
        WrLe32(buf, eOff + 0x0CU, 0x00000000U);
        WrLe32(buf, eOff + 0x10U, 0x00030100U);
        WrLe16(buf, eOff + 0x14U, 16U);
        WrLe16(buf, eOff + 0x16U, 0U);
        for (k = 0U; k < 8U; ++k) {
            WrLe16(buf, aOff + k * 2U, lut[k]);
        }
    }

    /* ARC entry 1: mxc.lvl @ 0x30200, LUT: [0, 0x40, 0x80, 0xC0, 0xE0, 0x100, 0x180] -> NOM=hlvl 5 */
    {
        uke_u32 eOff = UKE_CAM_CMDDB_HDR_SIZE + 24U;
        uke_u32 aOff = UKE_CAM_CMDDB_HDR_SIZE + 0x0400U + 32U;
        const uke_u16 lut[7] = { 0x0000U, 0x0040U, 0x0080U, 0x00C0U, 0x00E0U, 0x0100U, 0x0180U };
        uke_u32 k;
        memcpy(buf + eOff, "mxc.lvl\0", 8);
        WrLe32(buf, eOff + 0x08U, 0x00000001U);
        WrLe32(buf, eOff + 0x0CU, 0x00000000U);
        WrLe32(buf, eOff + 0x10U, 0x00030200U);
        WrLe16(buf, eOff + 0x14U, 14U);
        WrLe16(buf, eOff + 0x16U, 32U);
        for (k = 0U; k < 7U; ++k) {
            WrLe16(buf, aOff + k * 2U, lut[k]);
        }
    }

    /* VRM entries 0..4 (rear) + entry 5 (ldoc3 front @ 0x00041200) */
    {
        uke_u32 i;
        for (i = 0U; i < UKE_CAM_REAR_RAIL_COUNT; ++i) {
            uke_u32 eOff = UKE_CAM_CMDDB_HDR_SIZE + 0x0100U + i * 24U;
            size_t len = strlen(g_UkeCamRearVrmRails[i].CmdDbName);
            memcpy(buf + eOff, g_UkeCamRearVrmRails[i].CmdDbName, len);
            WrLe32(buf, eOff + 0x08U, 0x00000001U);
            WrLe32(buf, eOff + 0x0CU, 0x00000000U);
            WrLe32(buf, eOff + 0x10U, g_UkeCamRearVrmRails[i].ExpectedAddr);
        }
        {
            uke_u32 eOff = UKE_CAM_CMDDB_HDR_SIZE + 0x0100U + (5U * 24U);
            memcpy(buf + eOff, "ldoc3", 5);
            WrLe32(buf, eOff + 0x08U, 0x00000001U);
            WrLe32(buf, eOff + 0x0CU, 0x00000000U);
            WrLe32(buf, eOff + 0x10U, 0x00041200U);
        }
    }
}

static int MockSmmuAllowsSid423(const MOCK_PLATFORM *m)
{
    uke_u32 idr0 = RdLe32(m->Smmu, UKE_CAM_SMMU_GR0_IDR0);
    uke_u32 idr1 = RdLe32(m->Smmu, UKE_CAM_SMMU_GR0_IDR1);
    uke_u32 numSmrg = idr0 & 0xFFU;
    uke_u32 pageSize = ((idr1 >> 31U) & 1U) ? 0x10000U : 0x1000U;
    uke_u32 globalSize = pageSize << (((idr1 >> 28U) & 7U) + 1U);
    uke_u32 i;

    for (i = 0U; i < numSmrg && i < 128U; ++i) {
        uke_u32 smr = RdLe32(m->Smmu, UKE_CAM_SMMU_GR0_SMR_BASE + i * 4U);
        if ((smr & UKE_CAM_SMMU_SMR_VALID) != 0U &&
            (smr & UKE_CAM_SMMU_SMR_ID_MASK) == UKE_CAM_QUP1_SMMU_SID &&
            ((smr >> 16U) & UKE_CAM_SMMU_SMR_ID_MASK) == 0U) {
            uke_u32 s2cr = RdLe32(m->Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + i * 4U);
            if (((s2cr >> 16U) & 0x3U) == 0U) {
                uke_u32 bank = s2cr & 0xFFU;
                uke_u32 sctlr = RdLe32(m->Smmu, globalSize + bank * pageSize + UKE_CAM_SMMU_CB_SCTLR);
                if ((sctlr & 1U) == 0U) {
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void MockStepHardware(MOCK_PLATFORM *m)
{
    uke_u32 t;

    /* 0. Emulate W1C IRQ_CLEAR on APPS RSC drv-2 (0x0D08 clears 0x0D04) */
    {
        uke_u32 clr = RdLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_CLEAR);
        if (clr != 0U) {
            WrLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_STATUS,
                   RdLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_STATUS) & ~clr);
            WrLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_CLEAR, 0U);
        }
    }

    /* 1. Simulate APPS RSC drv-2 TCS 3 & 4 AMC completion */
    for (t = UKE_CAM_RSC_TCS_FIRST; t <= UKE_CAM_RSC_TCS_SECOND; ++t) {
        uke_u32 tcsBase = UKE_CAM_RSC_TCS_BASE + t * UKE_CAM_RSC_TCS_STRIDE;
        uke_u32 ctrl = RdLe32(m->Rsc, tcsBase + UKE_CAM_RSC_TCS_CONTROL);
        if ((ctrl & (UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER)) ==
            (UKE_CAM_RSC_AMC_ENABLE | UKE_CAM_RSC_AMC_TRIGGER)) {
            if (!m->StallRsc) {
                uke_u32 enMask = RdLe32(m->Rsc, tcsBase + UKE_CAM_RSC_TCS_CMD_ENABLE);
                uke_u32 c;
                for (c = 0U; c < 16U; ++c) {
                    if ((enMask & (1U << c)) == 0U) {
                        continue;
                    }
                    {
                        uke_u32 slotOff = tcsBase + c * UKE_CAM_RSC_CMD_STRIDE;
                        uke_u32 addr = RdLe32(m->Rsc, slotOff + UKE_CAM_RSC_CMD_ADDR);
                        uke_u32 data = RdLe32(m->Rsc, slotOff + UKE_CAM_RSC_CMD_DATA);
                        if (m->RscLogCount < 64U) {
                            m->RscLog[m->RscLogCount].Addr   = addr;
                            m->RscLog[m->RscLogCount].Data   = data;
                            m->RscLog[m->RscLogCount].TcsIdx = t;
                            m->RscLogCount++;
                        }
                        /* Watch shared rails smpb2 (0x40100), bobb1 (0x40300) and proxy ldoc3 (0x41200) for illegal EN=0 */
                        if ((addr == 0x00040104U || addr == 0x00040304U) && data == 0U) {
                            m->SawSharedRailOff = 1;
                        }
                        if (addr == 0x00041204U && data == 0U) {
                            m->SawProxyRailOff = 1;
                        }
                        /* Watch MMCX / MXC ARC votes */
                        if (addr == 0x00030100U) {
                            if (data >= 5U) m->MmCxVotedOn = 1;
                            else m->SawMmCxDrop = 1;
                        }
                        if (addr == 0x00030200U) {
                            if (data >= 5U) m->MxcVotedOn = 1;
                            else m->SawMmCxDrop = 1;
                        }
                    }
                }
                WrLe32(m->Rsc, tcsBase + UKE_CAM_RSC_TCS_CONTROL, UKE_CAM_RSC_AMC_ENABLE);
                WrLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_STATUS,
                       RdLe32(m->Rsc, UKE_CAM_RSC_REG_IRQ_STATUS) | (1U << t));
                WrLe32(m->Rsc, tcsBase + UKE_CAM_RSC_TCS_STATUS, UKE_CAM_RSC_STATUS_IDLE);
            } else {
                /* Stalled/in-flight AMC clears IDLE bit until timeout */
                WrLe32(m->Rsc, tcsBase + UKE_CAM_RSC_TCS_STATUS, 0U);
            }
        }
    }

    /* 2. Simulate GCC_CAMERA_AHB_CBCR (CLK_OFF clears when BIT0 set) */
    {
        uke_u32 v = RdLe32(m->GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF);
        if ((v & 1U) != 0U) {
            WrLe32(m->GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF, v & 0x0FFFFFFFU);
        } else {
            WrLe32(m->GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF, v | 0x80000000U);
        }
    }

    /* 3. Simulate CAMCC Titan Top GDSC */
    {
        uke_u32 gdsc = RdLe32(m->CamCc, UKE_CAMCC_TITAN_TOP_GDSCR);
        if ((gdsc & UKE_CAMCC_GDSC_SW_COLLAPSE) == 0U) {
            if (!m->MmCxVotedOn || !m->MxcVotedOn) {
                m->SawGdscBeforeMmCx = 1;
            }
            if (!m->FailGdsc) {
                WrLe32(m->CamCc, UKE_CAMCC_TITAN_TOP_GDSCR, gdsc | UKE_CAMCC_GDSC_PWR_ON);
            }
        } else {
            WrLe32(m->CamCc, UKE_CAMCC_TITAN_TOP_GDSCR, gdsc & ~UKE_CAMCC_GDSC_PWR_ON);
        }
    }

    /* 4. Simulate CAMCC Lucid OLE PLL0 lock */
    {
        uke_u32 mode = RdLe32(m->CamCc, UKE_CAMCC_PLL0_MODE);
        uke_u32 op   = RdLe32(m->CamCc, UKE_CAMCC_PLL0_OPMODE);
        if ((mode & UKE_CAMCC_PLL0_MODE_RESET_N) != 0U && op == UKE_CAMCC_PLL0_OPMODE_RUN) {
            if (!m->FailPll0) {
                WrLe32(m->CamCc, UKE_CAMCC_PLL0_MODE, mode | UKE_CAMCC_PLL0_MODE_LOCK_DET);
            }
        } else {
            WrLe32(m->CamCc, UKE_CAMCC_PLL0_MODE, mode & ~UKE_CAMCC_PLL0_MODE_LOCK_DET);
        }
    }

    /* 5. Simulate CAMCC RCG update self-clearing & CBCRs (including MCLK4!) */
    {
        const uke_u32 rcgs[5] = {
            UKE_CAMCC_FAST_AHB_CMD_RCGR, UKE_CAMCC_SLOW_AHB_CMD_RCGR,
            UKE_CAMCC_CCI_0_CMD_RCGR,    UKE_CAMCC_MCLK0_CMD_RCGR,
            UKE_CAMCC_MCLK4_CMD_RCGR
        };
        const uke_u32 cbcrs[6] = {
            UKE_CAMCC_CPAS_AHB_CBCR, UKE_CAMCC_CORE_AHB_CBCR,
            UKE_CAMCC_CPAS_FAST_AHB_CBCR, UKE_CAMCC_CCI_0_CBCR,
            UKE_CAMCC_MCLK0_CBCR, UKE_CAMCC_MCLK4_CBCR
        };
        uke_u32 i;
        for (i = 0U; i < 5U; ++i) {
            uke_u32 c = RdLe32(m->CamCc, rcgs[i]);
            if ((c & 1U) != 0U) {
                WrLe32(m->CamCc, rcgs[i], c & ~1U);
            }
        }
        for (i = 0U; i < 6U; ++i) {
            uke_u32 v = RdLe32(m->CamCc, cbcrs[i]);
            if ((v & 1U) != 0U) {
                WrLe32(m->CamCc, cbcrs[i], v & 0x0FFFFFFFU);
            } else {
                WrLe32(m->CamCc, cbcrs[i], v | 0x80000000U);
            }
        }
    }

    /* 5b. Simulate GCC QUPv3_1 RCG2 update & APCS vote2 (0x00152010) -> 5 QUP1 CBCRs */
    {
        uke_u32 cmd = RdLe32(m->GccQup1S0, UKE_GCC_QUP1_S0_CMD_RCGR_OFF);
        if ((cmd & 1U) != 0U) {
            WrLe32(m->GccQup1S0, UKE_GCC_QUP1_S0_CMD_RCGR_OFF, cmd & ~1U);
        }
        {
            uke_u32 vote = RdLe32(m->GccVote, UKE_GCC_APCS_VOTE2_OFF);
            WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_CORE_CBCR_OFF,
                   (vote & UKE_GCC_QUP1_VOTE_CORE) ? 0x00000000U : UKE_GCC_CBCR_CLK_OFF);
            WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_S_AHB_CBCR_OFF,
                   (vote & UKE_GCC_QUP1_VOTE_S_AHB) ? UKE_GCC_CBCR_HW_CTL : UKE_GCC_CBCR_CLK_OFF);
            WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_M_AHB_CBCR_OFF,
                   (vote & UKE_GCC_QUP1_VOTE_M_AHB) ? UKE_GCC_CBCR_HW_CTL : UKE_GCC_CBCR_CLK_OFF);
            WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_CORE_2X_CBCR_OFF,
                   (vote & UKE_GCC_QUP1_VOTE_CORE_2X) ? 0x00000000U : UKE_GCC_CBCR_CLK_OFF);
            WrLe32(m->GccQup1S0, UKE_GCC_QUP1_S0_CBCR_OFF,
                   (vote & UKE_GCC_QUP1_VOTE_S0) ? 0x00000000U : UKE_GCC_CBCR_CLK_OFF);
        }
    }

    /* 5c. Simulate QUPv3_1 SE0 GENI I2C FIFO & SE_DMA transfers */
    {
        uke_u32 mClr = RdLe32(m->Qup1Se0, UKE_GENI_M_IRQ_CLEAR);
        if (mClr != 0U) {
            WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS,
                   RdLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS) & ~mClr);
            WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_CLEAR, 0U);
        }
        {
            uke_u32 tClr = RdLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_CLR);
            if (tClr != 0U) {
                WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT,
                       RdLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT) & ~tClr);
                WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_CLR, 0U);
            }
        }
        {
            uke_u32 rClr = RdLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_CLR);
            if (rClr != 0U) {
                WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT,
                       RdLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT) & ~rClr);
                WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_CLR, 0U);
            }
        }
        if (RdLe32(m->Qup1Se0, UKE_SE_DMA_TX_FSM_RST) != 0U) {
            WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_FSM_RST, 0U);
            WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT, UKE_SE_DMA_IRQ_RESET_DONE);
        }
        if (RdLe32(m->Qup1Se0, UKE_SE_DMA_RX_FSM_RST) != 0U) {
            WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_FSM_RST, 0U);
            WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT, UKE_SE_DMA_IRQ_RESET_DONE);
        }

        {
            uke_u32 cmd0 = RdLe32(m->Qup1Se0, UKE_GENI_M_CMD0);
            if (cmd0 != 0U) {
                uke_u32 op      = (cmd0 >> 27U) & 0x1FU;
                uke_u32 sid7    = (cmd0 >> 9U) & 0x7FU;
                uke_u32 stretch = (cmd0 & UKE_I2C_M_PARAM_STRETCH) ? 1U : 0U;
                uke_u32 dmaMode = RdLe32(m->Qup1Se0, UKE_GENI_DMA_MODE_EN) & 1U;
                int nack = ((sid7 == 0x10U && m->FrontNackSid10) ||
                            (sid7 == 0x36U && m->FrontNackSid36) ||
                            (sid7 == 0x20U && m->FrontNackSid20));

                WrLe32(m->Qup1Se0, UKE_GENI_M_CMD0, 0U);
                m->GeniSegCount++;

                /* Optional mid-probe concurrent S3 vote injection to verify QUP1 unwind guard */
                if (m->FrontInjectConcurrentS3 && m->GeniSegCount == 1U) {
                    uke_u32 curV = RdLe32(m->GccVote, UKE_GCC_APCS_VOTE2_OFF);
                    WrLe32(m->GccVote, UKE_GCC_APCS_VOTE2_OFF, curV | (1U << 7U));
                }

                if (nack) {
                    WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS, UKE_GENI_M_IRQ_GP_IRQ_1_NACK);
                } else if (dmaMode != 0U) {
                    /* Verify apps_smmu SID 0x423 bypass & valid <4GB bounce PA */
                    if (!MockSmmuAllowsSid423(m) || m->DmaBounceVa == 0) {
                        if (op == UKE_I2C_M_CMD_READ) {
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT, UKE_SE_DMA_IRQ_SBE);
                        } else {
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT, UKE_SE_DMA_IRQ_SBE);
                        }
                    } else if (op == UKE_I2C_M_CMD_WRITE) {
                        uke_u32 len = RdLe32(m->Qup1Se0, UKE_SE_DMA_TX_LEN);
                        uke_u32 ptrL = RdLe32(m->Qup1Se0, UKE_SE_DMA_TX_PTR_L);
                        if (ptrL == (uke_u32)(m->DmaBouncePa & 0xFFFFFFFFULL)) {
                            if (len == 2U && m->DmaBounceVa[0] == 0xFDU && m->DmaBounceVa[1] == 0x00U && stretch == 0U) {
                                m->GeniPageWrOk++;
                            } else if (len == 1U && m->DmaBounceVa[0] == 0x00U && stretch == 1U) {
                                m->GeniRegWrStretchOk++;
                            }
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT, UKE_SE_DMA_IRQ_DONE | UKE_SE_DMA_IRQ_EOT);
                            WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS, UKE_GENI_M_IRQ_CMD_DONE);
                        } else {
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_TX_IRQ_STAT, UKE_SE_DMA_IRQ_SBE);
                        }
                    } else if (op == UKE_I2C_M_CMD_READ) {
                        uke_u32 len = RdLe32(m->Qup1Se0, UKE_SE_DMA_RX_LEN);
                        uke_u32 ptrL = RdLe32(m->Qup1Se0, UKE_SE_DMA_RX_PTR_L);
                        if (ptrL == (uke_u32)(m->DmaBouncePa & 0xFFFFFFFFULL) && len == 4U) {
                            memcpy(m->DmaBounceVa, m->FrontIdBytes, 4U);
                            m->GeniSmmuVerifiedReads++;
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT, UKE_SE_DMA_IRQ_DONE | UKE_SE_DMA_IRQ_EOT);
                            WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS, UKE_GENI_M_IRQ_CMD_DONE);
                        } else {
                            WrLe32(m->Qup1Se0, UKE_SE_DMA_RX_IRQ_STAT, UKE_SE_DMA_IRQ_SBE);
                        }
                    }
                } else {
                    /* Polled FIFO mode */
                    if (op == UKE_I2C_M_CMD_WRITE) {
                        uke_u32 len = RdLe32(m->Qup1Se0, UKE_I2C_TX_TRANS_LEN);
                        uke_u32 w = RdLe32(m->Qup1Se0, UKE_GENI_TX_FIFO0);
                        if (len == 2U && (w & 0xFFFFU) == 0x00FDU && stretch == 0U) {
                            m->GeniPageWrOk++;
                        } else if (len == 1U && (w & 0xFFU) == 0x00U && stretch == 1U) {
                            m->GeniRegWrStretchOk++;
                        }
                        WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS, UKE_GENI_M_IRQ_CMD_DONE);
                    } else if (op == UKE_I2C_M_CMD_READ) {
                        uke_u32 word = (uke_u32)m->FrontIdBytes[0] |
                                       ((uke_u32)m->FrontIdBytes[1] << 8U) |
                                       ((uke_u32)m->FrontIdBytes[2] << 16U) |
                                       ((uke_u32)m->FrontIdBytes[3] << 24U);
                        WrLe32(m->Qup1Se0, UKE_GENI_RX_FIFO0, word);
                        WrLe32(m->Qup1Se0, UKE_GENI_RX_FIFO_STATUS, 1U);
                        WrLe32(m->Qup1Se0, UKE_GENI_M_IRQ_STATUS, UKE_GENI_M_IRQ_CMD_DONE);
                    }
                }
            }
        }
    }

    /* 6. Simulate CCI0 reset & Master 1 Queue 1 read */
    {
        uke_u32 rst = RdLe32(m->Cci, UKE_CCI_RESET_CMD);
        if (rst != 0U) {
            m->CciResetCount++;
            WrLe32(m->Cci, UKE_CCI_RESET_CMD, 0U);
            if (!m->FailCciReset) {
                WrLe32(m->Cci, UKE_CCI_IRQ_STATUS_0, UKE_CCI_IRQ_RST_DONE_ACK);
            }
        }
        {
            uke_u32 qstart = RdLe32(m->Cci, UKE_CCI_QUEUE_START);
            if ((qstart & UkeCamCciQueueStartBit(1U, 1U)) != 0U) {
                uke_u32 loadLast = RdLe32(m->Cci, UkeCamCciRegOffset(1U, 1U, UKE_CCI_REG_QUEUE_LOAD_DATA));
                (void)loadLast;
                WrLe32(m->Cci, UKE_CCI_QUEUE_START, 0U);
                m->CciReadCount++;
                /* Identify primary vs alt attempt by count */
                if ((m->CciReadCount == 1U && m->NackPrimarySid) ||
                    (m->CciReadCount >= 2U && m->NackAltSid)) {
                    WrLe32(m->Cci, UKE_CCI_IRQ_STATUS_0, UKE_CCI_IRQ_M1_Q1_NACK);
                } else {
                    WrLe32(m->Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_READ_BUF_LEVEL),
                           m->SensorReadLevel);
                    WrLe32(m->Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_READ_DATA),
                           m->SensorWord0);
                    WrLe32(m->Cci, UKE_CCI_IRQ_STATUS_0, UKE_CCI_IRQ_M1_RD_DONE);
                }
            }
        }
    }
}

static void MockDelayUs(void *userCtx, uke_u32 us)
{
    MOCK_PLATFORM *m = (MOCK_PLATFORM *)userCtx;
    m->NowUs += (uke_u64)us;
    MockStepHardware(m);
}

static uke_u64 MockGetTimeUs(void *userCtx)
{
    MOCK_PLATFORM *m = (MOCK_PLATFORM *)userCtx;
    MockStepHardware(m);
    return m->NowUs;
}

static int MockAllocDmaPage(void *userCtx, uke_u32 bytes, volatile uke_u8 **outVa, uke_u64 *outPa)
{
    MOCK_PLATFORM *m = (MOCK_PLATFORM *)userCtx;
    if (m->FailDmaAlloc || bytes == 0U) {
        return 0;
    }
    m->DmaBounceVa = (uke_u8 *)calloc(1, bytes);
    if (m->DmaBounceVa == 0) {
        return 0;
    }
    m->DmaBouncePa = 0x87654000ULL; /* Realistic <4GB physical address */
    m->DmaAllocCount++;
    *outVa = m->DmaBounceVa;
    *outPa = m->DmaBouncePa;
    return 1;
}

static void MockFreeDmaPage(void *userCtx, volatile uke_u8 *va, uke_u32 bytes)
{
    MOCK_PLATFORM *m = (MOCK_PLATFORM *)userCtx;
    (void)bytes;
    if (va != 0) {
        free((void *)va);
        if ((const volatile uke_u8 *)m->DmaBounceVa == va) {
            m->DmaBounceVa = 0;
            m->DmaBouncePa = 0ULL;
        }
        m->DmaFreeCount++;
    }
}

static void MockPlatformInit(MOCK_PLATFORM *m, UKE_CAM_HW_CTX *hw)
{
    UKE_CAM_HW_MMIO mmio;
    UKE_CAM_HW_OPS ops;

    memset(m, 0, sizeof(*m));
    m->CmdDb       = (uke_u8 *)calloc(1, UKE_CAM_CMDDB_SIZE);
    m->Rsc         = (uke_u8 *)calloc(1, UKE_CAM_APPS_RSC_SIZE);
    m->GccCam      = (uke_u8 *)calloc(1, UKE_CAM_GCC_CAM_PAGE_SIZE);
    m->CamCc       = (uke_u8 *)calloc(1, UKE_CAM_CAMCC_SIZE);
    m->Tlmm        = (uke_u8 *)calloc(1, UKE_CAM_TLMM_SIZE);
    m->Cci         = (uke_u8 *)calloc(1, UKE_CAM_CCI0_SIZE);
    m->GccQup1S0   = (uke_u8 *)calloc(1, UKE_CAM_GCC_QUP1_S0_PAGE_SIZE);
    m->GccQup1Wrap = (uke_u8 *)calloc(1, UKE_CAM_GCC_QUP1_WR_PAGE_SIZE);
    m->GccVote     = (uke_u8 *)calloc(1, UKE_CAM_GCC_VOTE_PAGE_SIZE);
    m->Qup1Se0     = (uke_u8 *)calloc(1, UKE_CAM_QUP1_SE0_SIZE);
    m->Smmu        = (uke_u8 *)calloc(1, UKE_CAM_APPS_SMMU_SIZE);

    BuildMockCmdDb(m->CmdDb);

    /* RSC drv-2 v3.0.2 with TCS 3 & 4 idle */
    WrLe32(m->Rsc, UKE_CAM_RSC_REG_DRV_ID, 0x00030002U);
    WrLe32(m->Rsc, UKE_CAM_RSC_TCS_BASE + 3U * UKE_CAM_RSC_TCS_STRIDE + UKE_CAM_RSC_TCS_STATUS,
           UKE_CAM_RSC_STATUS_IDLE);
    WrLe32(m->Rsc, UKE_CAM_RSC_TCS_BASE + 4U * UKE_CAM_RSC_TCS_STRIDE + UKE_CAM_RSC_TCS_STATUS,
           UKE_CAM_RSC_STATUS_IDLE);

    /* Initial halted CBCRs and collapsed GDSC */
    WrLe32(m->GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_TITAN_TOP_GDSCR, UKE_CAMCC_GDSC_SW_COLLAPSE);
    WrLe32(m->CamCc, UKE_CAMCC_CPAS_AHB_CBCR, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_CORE_AHB_CBCR, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_CPAS_FAST_AHB_CBCR, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_CCI_0_CBCR, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_MCLK0_CBCR, 0x80000000U);
    WrLe32(m->CamCc, UKE_CAMCC_MCLK4_CBCR, 0x80000000U);

    /* Initial halted GCC QUPv3_1 CBCRs */
    WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_M_AHB_CBCR_OFF, UKE_GCC_CBCR_CLK_OFF);
    WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_S_AHB_CBCR_OFF, UKE_GCC_CBCR_CLK_OFF);
    WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_CORE_CBCR_OFF, UKE_GCC_CBCR_CLK_OFF);
    WrLe32(m->GccQup1Wrap, UKE_GCC_QUP1_CORE_2X_CBCR_OFF, UKE_GCC_CBCR_CLK_OFF);
    WrLe32(m->GccQup1S0,   UKE_GCC_QUP1_S0_CBCR_OFF, UKE_GCC_CBCR_CLK_OFF);

    /* Realistic Pad 7 QUP1_SE0 GENI I2C (proto=3 I2C, SE_DMA required per devcfg Table1[8]) */
    WrLe32(m->Qup1Se0, UKE_GENI_FW_REVISION_RO, 0x00000302U);
    WrLe32(m->Qup1Se0, UKE_GENI_DMA_IF_EN_RO,   0x00000001U);
    WrLe32(m->Qup1Se0, UKE_GENI_IOS,            0x00000003U); /* SDA=1, SCL=1 idle high */
    m->FrontUseSeDma = 1;
    m->FrontIdBytes[0] = 0x56U;
    m->FrontIdBytes[1] = 0x08U;
    m->FrontIdBytes[2] = 0x47U;
    m->FrontIdBytes[3] = 0x00U;

    /* Realistic live Pad 7 apps_smmu geometry: numSmrg=110, numCb=71, pageSize=4096, numPageNdxb=6 -> globalSize=0x80000 */
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_IDR0, (1U << 30U) | (1U << 27U) | 110U);
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_IDR1, (0U << 31U) | (6U << 28U) | 71U);
    /* Pre-existing SMR[0] Display 0x1C00 -> CB 0 (SCTLR=1) */
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 0U * 4U, 0x80021C00U);
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 0U * 4U, 0U);
    WrLe32(m->Smmu, 0x80000U + 0U * 0x1000U + UKE_CAM_SMMU_CB_SCTLR, 1U);
    /* Pre-existing SMR[4] WPSS 0x1400 -> CB 5 (SCTLR=1) */
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 4U * 4U, 0x80011400U);
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 4U * 4U, 5U);
    WrLe32(m->Smmu, 0x80000U + 5U * 0x1000U + UKE_CAM_SMMU_CB_SCTLR, 1U);
    /* Pre-existing SMR[109] uke_qup_spi 0xA3 -> CB 70 (Stage-1-off bypass, SCTLR=0!) */
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 109U * 4U, 0x800000A3U);
    WrLe32(m->Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 109U * 4U, 70U);
    WrLe32(m->Smmu, 0x80000U + 70U * 0x1000U + UKE_CAM_SMMU_CB_SCTLR, 0U);

    /* Simulate EGPIO_PRESENT on GPIO79 & GPIO160 to verify EGPIO_ENABLE handoff */
    WrLe32(m->Tlmm, UKE_CAM_GPIO_AVDD_WIDE * UKE_CAM_TLMM_PIN_STRIDE + UKE_CAM_TLMM_REG_CTL,
           UKE_CAM_TLMM_EGPIO_PRESENT);
    WrLe32(m->Tlmm, UKE_CAM_GPIO_AVDD_FRONT * UKE_CAM_TLMM_PIN_STRIDE + UKE_CAM_TLMM_REG_CTL,
           UKE_CAM_TLMM_EGPIO_PRESENT);

    /* Live-proven CCI0 version & OV13B10 response word0 = 0x420D5621 */
    WrLe32(m->Cci, UKE_CCI_HW_VERSION, UKE_CAM_CCI0_HW_VER_PROVEN);
    m->SensorWord0     = 0x420D5621U;
    m->SensorReadLevel = 1U;

    memset(&mmio, 0, sizeof(mmio));
    mmio.CmdDbBase           = m->CmdDb;
    mmio.CmdDbSize           = UKE_CAM_CMDDB_SIZE;
    mmio.RscBase             = m->Rsc;
    mmio.RscSize             = UKE_CAM_APPS_RSC_SIZE;
    mmio.GccCamPageBase      = m->GccCam;
    mmio.GccCamPageSize      = UKE_CAM_GCC_CAM_PAGE_SIZE;
    mmio.CamCcBase           = m->CamCc;
    mmio.CamCcSize           = UKE_CAM_CAMCC_SIZE;
    mmio.TlmmBase            = m->Tlmm;
    mmio.TlmmSize            = UKE_CAM_TLMM_SIZE;
    mmio.CciBase             = m->Cci;
    mmio.CciSize             = UKE_CAM_CCI0_SIZE;
    mmio.GccQup1S0PageBase   = m->GccQup1S0;
    mmio.GccQup1S0PageSize   = UKE_CAM_GCC_QUP1_S0_PAGE_SIZE;
    mmio.GccQup1WrapPageBase = m->GccQup1Wrap;
    mmio.GccQup1WrapPageSize = UKE_CAM_GCC_QUP1_WR_PAGE_SIZE;
    mmio.GccVotePageBase     = m->GccVote;
    mmio.GccVotePageSize     = UKE_CAM_GCC_VOTE_PAGE_SIZE;
    mmio.Qup1Se0Base         = m->Qup1Se0;
    mmio.Qup1Se0Size         = UKE_CAM_QUP1_SE0_SIZE;
    mmio.SmmuBase            = m->Smmu;
    mmio.SmmuSize            = UKE_CAM_APPS_SMMU_SIZE;

    memset(&ops, 0, sizeof(ops));
    ops.DelayUs      = MockDelayUs;
    ops.GetTimeUs    = MockGetTimeUs;
    ops.AllocDmaPage = MockAllocDmaPage;
    ops.FreeDmaPage  = MockFreeDmaPage;
    ops.UserCtx      = m;

    UkeCamHwInit(hw, &mmio, &ops);
}

static void MockPlatformFree(MOCK_PLATFORM *m)
{
    free(m->CmdDb);
    free(m->Rsc);
    free(m->GccCam);
    free(m->CamCc);
    free(m->Tlmm);
    free(m->Cci);
    free(m->GccQup1S0);
    free(m->GccQup1Wrap);
    free(m->GccVote);
    free(m->Qup1Se0);
    free(m->Smmu);
    if (m->DmaBounceVa != 0) {
        free(m->DmaBounceVa);
        m->DmaBounceVa = 0;
    }
}

/* =========================================================================
 * Unit Tests: Model & Protocol Encoding
 * ========================================================================= */

static void TestCciEncoding(void)
{
    UKE_CCI_SEQ seq;
    uke_u8 id[3] = { 0x56, 0x0D, 0x42 };
    uke_u8 id8[2] = { 0x56, 0x47 };
    uke_u8 sidEcho = 0U;
    uke_u8 unpacked[3] = { 0U, 0U, 0U };

    CHECK_EQ(UkeCamCciSetParam(0x10, 1), 0x00010101U);
    CHECK_EQ(UkeCamCciSetParam(0x36, 1), 0x00010361U);
    CHECK_EQ(UkeCamCciSetParam(0x20, 1), 0x00010201U);
    CHECK_EQ(UkeCamCciWriteWord(2, 0x300A, 0x56, 1), 0x560A3009U);
    CHECK_EQ(UkeCamCciReadAddrWord(2, 0x300A), 0x000A302BU);
    CHECK_EQ(UkeCamCciReadWord(3), 0x0000003AU);

    CHECK_EQ(UkeCamBuildRead16(&g_UkeCamRear, 0x300A, 3, &seq), 1);
    CHECK_EQ(seq.Count, 5);
    CHECK_EQ(seq.Words[0], UKE_CCI_CMD_LOCK);
    CHECK_EQ(seq.Words[1], 0x00010101U);
    CHECK_EQ(seq.Words[2], 0x000A302BU);
    CHECK_EQ(seq.Words[3], 0x0000003AU);
    CHECK_EQ(seq.Words[4], UKE_CCI_CMD_UNLOCK);

    CHECK_EQ(UkeCamBuildRead16WithSid(0x36, 0x300A, 3, &seq), 1);
    CHECK_EQ(seq.Words[1], 0x00010361U);

    UkeCamUnpackCciRead3(0x420D5621U, &sidEcho, unpacked);
    CHECK_EQ(sidEcho, 0x21U);
    CHECK_EQ(unpacked[0], 0x56U);
    CHECK_EQ(unpacked[1], 0x0DU);
    CHECK_EQ(unpacked[2], 0x42U);
    CHECK_EQ(UkeCamIdValue(unpacked, 3), 0x560D42U);
    CHECK_EQ(UkeCamCheckChipId(&g_UkeCamRear, unpacked, 3), 1);

    CHECK_EQ(UkeCamBuildWrite16(&g_UkeCamRear, 0x0100, 0x01, &seq), 1);
    CHECK_EQ(seq.Count, 4);
    CHECK_EQ(seq.Words[2], 0x01000109U);

    CHECK_EQ(UkeCamBuildWrite8(&g_UkeCamFront, 0xFD, 0x00, &seq), 1);
    CHECK_EQ(seq.Count, 4);
    CHECK_EQ(seq.Words[1], 0x00010101U);
    CHECK_EQ(seq.Words[2], 0x0000FD09U);

    CHECK_EQ(UkeCamBuildRead8(&g_UkeCamFront, 0x00, 2, &seq), 1);
    CHECK_EQ(seq.Count, 5);
    CHECK_EQ(seq.Words[2], 0x0000001BU);
    CHECK_EQ(seq.Words[3], 0x0000002AU);

    CHECK_EQ(UkeCamBuildIdRead(&g_UkeCamRear, &seq), 1);
    CHECK_EQ(seq.Count, 5);
    CHECK_EQ(UkeCamBuildIdRead(&g_UkeCamFront, &seq), 1);
    CHECK_EQ(seq.Count, 5);

    CHECK_EQ(UkeCamCheckChipId(&g_UkeCamRear, id, 3), 1);
    id[2] = 0x43;
    CHECK_EQ(UkeCamCheckChipId(&g_UkeCamRear, id, 3), 0);
    {
        uke_u8 idFront[3] = { 0x56, 0x08, 0x47 };
        (void)id8;
        CHECK_EQ(UkeCamCheckChipId(&g_UkeCamFront, idFront, 3), 1);
        idFront[2] = 0x48;
        CHECK_EQ(UkeCamCheckChipId(&g_UkeCamFront, idFront, 3), 0);
    }

    CHECK_EQ(UkeCamBuildWrite16(&g_UkeCamFront, 0x00, 1, &seq), 0);
    CHECK_EQ(UkeCamBuildRead8(&g_UkeCamRear, 0x00, 1, &seq), 0);
}

static void TestCciMasterAddressing(void)
{
    CHECK_EQ(UkeCamCciRegOffset(0, 0, UKE_CCI_REG_SCL_CTL), 0x0100U);
    CHECK_EQ(UkeCamCciRegOffset(0, 0, UKE_CCI_REG_RD_THRESH), 0x0120U);
    CHECK_EQ(UkeCamCciRegOffset(1, 0, UKE_CCI_REG_SCL_CTL), 0x0200U);
    CHECK_EQ(UkeCamCciRegOffset(1, 0, UKE_CCI_REG_READ_DATA), 0x0218U);
    CHECK_EQ(UkeCamCciRegOffset(1, 0, UKE_CCI_REG_READ_BUF_LEVEL), 0x021CU);
    CHECK_EQ(UkeCamCciRegOffset(1, 0, UKE_CCI_REG_RD_THRESH), 0x0220U);
    CHECK_EQ(UkeCamCciRegOffset(1, 1, UKE_CCI_REG_QUEUE_EXEC_WORDS), 0x0600U);
    CHECK_EQ(UkeCamCciRegOffset(1, 1, UKE_CCI_REG_QUEUE_LOAD_DATA), 0x0610U);
    CHECK_EQ(UkeCamCciRegOffset(1, 1, UKE_CCI_REG_QUEUE_REPORT_STATUS), 0x060CU);
    CHECK_EQ(UkeCamCciQueueStartBit(1, 1), 0x00000008U);
    CHECK_EQ(UkeCamCciRdDoneIrq(1), 0x00001000U);
    CHECK_EQ(UkeCamCciErrorIrq(1), 0x60EE6000U);
    CHECK_EQ(UkeCamCciNackIrq(1, 1), 0x40000000U);
    CHECK_EQ(UkeCamCciResetMask(1), 0x0003F001U);

    /* Standard mode 100 kHz timing matches live-proven camera_cci_readid.c */
    CHECK_EQ(((uke_u32)g_UkeCciStdTiming.Thigh << 16U) | g_UkeCciStdTiming.Tlow, 0x00C900AEU);
    CHECK_EQ(((uke_u32)g_UkeCciStdTiming.TsuSto << 16U) | g_UkeCciStdTiming.TsuSta, 0x00CC00E7U);
    CHECK_EQ(((uke_u32)g_UkeCciStdTiming.ThdDat << 16U) | g_UkeCciStdTiming.ThdSta, 0x001600A2U);
    CHECK_EQ(g_UkeCciStdTiming.Tbuf, 0xE3U);

    /* Invalid indices rejected */
    CHECK_EQ(UkeCamCciRegOffset(2, 0, UKE_CCI_REG_SCL_CTL), 0U);
    CHECK_EQ(UkeCamCciRegOffset(0, 2, UKE_CCI_REG_SCL_CTL), 0U);
    CHECK_EQ(UkeCamCciRdDoneIrq(2), 0U);
    CHECK_EQ(UkeCamCciErrorIrq(2), 0U);
}

static void TestPowerModelAndRails(void)
{
    UKE_CAM_POWER_STATE st;
    const UKE_CAM_POWER_STAGE *s;

    /* Verify exact proven 5-rail PMIC5 table & shared-rail flags */
    CHECK(strcmp(g_UkeCamRearVrmRails[0].CmdDbName, "ldob20") == 0);
    CHECK_EQ(g_UkeCamRearVrmRails[0].Millivolts, 1800U);
    CHECK_EQ(g_UkeCamRearVrmRails[0].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamRearVrmRails[0].Dedicated, 1U);

    CHECK(strcmp(g_UkeCamRearVrmRails[1].CmdDbName, "ldoe6") == 0);
    CHECK_EQ(g_UkeCamRearVrmRails[1].Millivolts, 1200U);
    CHECK_EQ(g_UkeCamRearVrmRails[1].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamRearVrmRails[1].Dedicated, 1U);

    CHECK(strcmp(g_UkeCamRearVrmRails[2].CmdDbName, "smpb2") == 0);
    CHECK_EQ(g_UkeCamRearVrmRails[2].Millivolts, 1256U);
    CHECK_EQ(g_UkeCamRearVrmRails[2].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamRearVrmRails[2].Dedicated, 0U); /* SHARED UFS/WiFi/BT */

    CHECK(strcmp(g_UkeCamRearVrmRails[3].CmdDbName, "ldob14") == 0);
    CHECK_EQ(g_UkeCamRearVrmRails[3].Millivolts, 2800U);
    CHECK_EQ(g_UkeCamRearVrmRails[3].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamRearVrmRails[3].Dedicated, 1U);

    CHECK(strcmp(g_UkeCamRearVrmRails[4].CmdDbName, "bobb1") == 0);
    CHECK_EQ(g_UkeCamRearVrmRails[4].Millivolts, 3296U);
    CHECK_EQ(g_UkeCamRearVrmRails[4].Pmic5Mode, 2U);
    CHECK_EQ(g_UkeCamRearVrmRails[4].Dedicated, 0U); /* SHARED BOB3.3V/TDDI/Codec */

    /* Walk full power state machine */
    memset(&st, 0, sizeof(st));
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_VIO);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_VDIG);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_V_CUSTOM1);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_VAF);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_BOB);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RAIL_VANA);
    CHECK_EQ(st.DelayMs, 2U);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_MMCX_FLOOR);
    CHECK_EQ(st.RailsEnabled, 1U);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_MCLK);
    CHECK_EQ(st.MmCxPinned, 1U);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_RESET_RELEASE);
    CHECK_EQ(st.ClockEnabled, 1U);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_PROBE);
    CHECK_EQ(st.ResetReleased, 1U);
    CHECK_EQ(st.DelayMs, 10U);
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_READY);

    /* Clocks refused if MMCX not pinned */
    memset(&st, 0, sizeof(st));
    st.Step = UKE_CAM_STEP_MCLK;
    st.RailsEnabled = 1U;
    CHECK_EQ(UkeCamPowerNext(&st), UKE_CAM_STEP_ERROR);
    CHECK_EQ(st.Error, 1U);

    s = UkeCamPowerStage(UKE_CAM_STEP_MMCX_FLOOR);
    CHECK(s != 0 && s->Kind == UKE_CAM_POWER_ARC_FLOOR && s->Dedicated == 0U);
    CHECK(UkeCamPowerStage((UKE_CAM_STEP)99) == 0);
}

static void TestFrameGeometrySmmuDescriptors(void)
{
    UKE_CAM_FRAME f;
    CHECK_EQ(UkeCamComputeFrame(4208, 3120, 10, 4, &f), 1);
    CHECK_EQ(f.RawStride, 5264U);
    CHECK_EQ(f.Nv12Stride, 4208U);
    CHECK_EQ(UkeCamComputeFrame(0, 10, 10, 2, &f), 0);

    CHECK_EQ(UkeCamSidAllowed(UKE_CAM_SMMU_IFE_SID, UKE_CAM_SMMU_IFE_MASK), 1);
    CHECK_EQ(UkeCamSidAllowed(UKE_CAM_SMMU_IFE_SID, 0), 0);
    CHECK_EQ(UkeCamSidAllowed(UKE_CAM_SMMU_CDM_SID, 0), 1);
    CHECK_EQ(UkeCamSidAllowed(0x1234, 0), 0);

    CHECK_EQ(g_UkeCamRear.Bus, UKE_CAM_BUS_CCI);
    CHECK_EQ(g_UkeCamRear.CciMaster, 1U);
    CHECK_EQ(g_UkeCamRear.Addr7, 0x10U);
    CHECK_EQ(g_UkeCamRear.AltAddr7, 0x36U);
    CHECK_EQ(g_UkeCamRear.IdVerified, 1U);
    CHECK_EQ(g_UkeCamFront.Bus, UKE_CAM_BUS_QUP_I2C);
    CHECK_EQ(g_UkeCamFront.Addr7, 0x10U);
    CHECK_EQ(g_UkeCamFront.AltAddr7, 0x36U);
    CHECK_EQ(g_UkeCamFront.IdExpected, 0x00560847U);
}

/* =========================================================================
 * Hardware Engine Tests (CmdDb, RSC Shared-Rail Safety, TLMM, Full Probe)
 * ========================================================================= */

static void TestCmdDbAndSharedRailGuards(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;

    MockPlatformInit(&m, &hw);

    CHECK_EQ(UkeCamHwResolveCmdDb(&hw), UKE_CAM_HW_OK);
    CHECK_EQ(hw.RailAddrs[0], 0x00042600U); /* ldob20 */
    CHECK_EQ(hw.RailAddrs[1], 0x00041500U); /* ldoe6 */
    CHECK_EQ(hw.RailAddrs[2], 0x00040100U); /* smpb2 */
    CHECK_EQ(hw.RailAddrs[3], 0x00042100U); /* ldob14 */
    CHECK_EQ(hw.RailAddrs[4], 0x00040300U); /* bobb1 */
    CHECK_EQ(hw.MmCxAddr, 0x00030100U);
    CHECK_EQ(hw.MxcAddr, 0x00030200U);
    CHECK_EQ(hw.MmCxNomHlvl, 5U);
    CHECK_EQ(hw.MxcNomHlvl, 5U);

    /* HARD INVARIANT: shared rails smpb2 (idx 2) & bobb1 (idx 4) MUST refuse EN=0! */
    CHECK_EQ(UkeCamHwVoteVrmRail(&hw, 2U, 0U), UKE_CAM_HW_ERR_SHARED_RAIL_OFF);
    CHECK_EQ(UkeCamHwVoteVrmRail(&hw, 4U, 0U), UKE_CAM_HW_ERR_SHARED_RAIL_OFF);
    CHECK_EQ(m.RscLogCount, 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);

    /* Corrupt CmdDb magic rejected */
    WrLe32(m.CmdDb, 0x04U, 0xDEADBEEFU);
    hw.CmdDbResolved = 0U;
    CHECK_EQ(UkeCamHwResolveCmdDb(&hw), UKE_CAM_HW_ERR_CMDDB_INVALID);

    MockPlatformFree(&m);
}

static void TestTlmmBitLayoutAndReservedGuard(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    uke_u32 ctl;

    MockPlatformInit(&m, &hw);

    /* Exact SM7675 bit layout: PULL[1:0], FUNC[5:2], DRV[8:6], OE[9], EGPIO_EN[12] */
    ctl = UkeCamHwBuildTlmmCtl(UKE_CAM_TLMM_EGPIO_PRESENT, 1U, UKE_CAM_TLMM_PULL_NONE, UKE_CAM_TLMM_DRV_4MA, 1U);
    CHECK_EQ(ctl & 0x3U, 0U);            /* pull=0 */
    CHECK_EQ((ctl >> 2U) & 0xFU, 1U);    /* func=1 */
    CHECK_EQ((ctl >> 6U) & 0x7U, 1U);    /* drv=4mA */
    CHECK_EQ((ctl >> 9U) & 1U, 1U);      /* OE=1 */
    CHECK_EQ((ctl >> 12U) & 1U, 1U);     /* EGPIO_ENABLE claimed! */

    /* TZ reserved pins (8..11, 56..60) & out-of-range (>=179) MUST be rejected */
    CHECK_EQ(UkeCamHwConfigTlmmPin(&hw, 8U, 0U, 0U, 0U, 1U, 1U, 0U), UKE_CAM_HW_ERR_TLMM_RESERVED);
    CHECK_EQ(UkeCamHwConfigTlmmPin(&hw, 58U, 0U, 0U, 0U, 1U, 1U, 0U), UKE_CAM_HW_ERR_TLMM_RESERVED);
    CHECK_EQ(UkeCamHwConfigTlmmPin(&hw, 179U, 0U, 0U, 0U, 1U, 1U, 0U), UKE_CAM_HW_ERR_TLMM_RESERVED);

    /* Non-reserved GPIO79 succeeds and claims EGPIO_ENABLE */
    CHECK_EQ(UkeCamHwConfigTlmmPin(&hw, 79U, 0U, 0U, 0U, 1U, 1U, 1U), UKE_CAM_HW_OK);
    CHECK((RdLe32(m.Tlmm, 79U * 0x1000U) & UKE_CAM_TLMM_EGPIO_ENABLE) != 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 79U * 0x1000U + 4U), UKE_CAM_TLMM_IO_OUT_BIT);

    MockPlatformFree(&m);
}

static void TestFullRearOv13b10HappyPath(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_REAR_PROBE_RESULT res;
    uke_u32 err;

    MockPlatformInit(&m, &hw);

    err = UkeCamHwProbeRearOv13b10(&hw, &res);
    CHECK_EQ(err, UKE_CAM_HW_OK);
    CHECK_EQ(res.HwError, UKE_CAM_HW_OK);
    CHECK_EQ(res.CciVersion, 0x10070000U);
    CHECK_EQ(res.RawWord0, 0x420D5621U);
    CHECK_EQ(res.SidUsed, 0x10U);
    CHECK_EQ(res.SidEcho, 0x21U);
    CHECK_EQ(res.SensId, 0x560D42U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.CciReadLevel, 1U);
    CHECK_EQ(res.RailEnMask, 0x1FU);
    CHECK_EQ(res.ClkEnMask, 0xFFU);
    CHECK_EQ(res.PinMask, 0x1FU);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(hw.MmCxPinned, 1U);

    /* Safety invariants */
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    CHECK_EQ(m.SawGdscBeforeMmCx, 0);
    CHECK_EQ(m.MmCxVotedOn, 1);
    CHECK_EQ(m.MxcVotedOn, 1);

    /* Verify exact RSC log: 5*3 VRM ON (15) + 2 ARC NOM (2) + 3 dedicated VRM OFF (3) = 20 cmds */
    CHECK_EQ(m.RscLogCount, 20U);
    /* Verify R1 ldob20 (1800, mode 7, en=1) */
    CHECK_EQ(m.RscLog[0].Addr, 0x42600U); CHECK_EQ(m.RscLog[0].Data, 1800U);
    CHECK_EQ(m.RscLog[1].Addr, 0x42608U); CHECK_EQ(m.RscLog[1].Data, 7U);
    CHECK_EQ(m.RscLog[2].Addr, 0x42604U); CHECK_EQ(m.RscLog[2].Data, 1U);
    /* Verify R5 bobb1 (3296, mode 2 AUTO, en=1) */
    CHECK_EQ(m.RscLog[12].Addr, 0x40300U); CHECK_EQ(m.RscLog[12].Data, 3296U);
    CHECK_EQ(m.RscLog[13].Addr, 0x40308U); CHECK_EQ(m.RscLog[13].Data, 2U);
    CHECK_EQ(m.RscLog[14].Addr, 0x40304U); CHECK_EQ(m.RscLog[14].Data, 1U);
    /* Verify MMCX/MXC NOM votes */
    CHECK_EQ(m.RscLog[15].Addr, 0x30100U); CHECK_EQ(m.RscLog[15].Data, 5U);
    CHECK_EQ(m.RscLog[16].Addr, 0x30200U); CHECK_EQ(m.RscLog[16].Data, 5U);
    /* Verify reverse dedicated unwind: R4 ldob14 -> R2 ldoe6 -> R1 ldob20 (NO smpb2, NO bobb1!) */
    CHECK_EQ(m.RscLog[17].Addr, 0x42104U); CHECK_EQ(m.RscLog[17].Data, 0U);
    CHECK_EQ(m.RscLog[18].Addr, 0x41504U); CHECK_EQ(m.RscLog[18].Data, 0U);
    CHECK_EQ(m.RscLog[19].Addr, 0x42604U); CHECK_EQ(m.RscLog[19].Data, 0U);

    /* Verify CAMCC PLL0 & RCGs programmed to exact hardware values */
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_PLL0_L_VAL), UKE_CAMCC_PLL0_L_CFG);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_PLL0_ALPHA_VAL), UKE_CAMCC_PLL0_ALPHA_CFG);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_PLL0_USER_CTL), UKE_CAMCC_PLL0_USER_CTL_CFG);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_PLL0_CONFIG_CTL), UKE_CAMCC_PLL0_CFG_CTL_VAL);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_CCI_0_CMD_RCGR + 4U), UKE_CAMCC_RCG_CFG_CCI0_37P5);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_MCLK0_CMD_RCGR + 4U), UKE_CAMCC_RCG_CFG_XO_19P2);

    /* Verify CCI0 Master 1 Standard Mode timing & RD_THRESH programmed */
    CHECK_EQ(RdLe32(m.Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_SCL_CTL)), 0x00C900AEU);
    CHECK_EQ(RdLe32(m.Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_SDA_CTL_0)), 0x00CC00E7U);
    CHECK_EQ(RdLe32(m.Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_SDA_CTL_1)), 0x001600A2U);
    CHECK_EQ(RdLe32(m.Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_SDA_CTL_2)), 0x000000E3U);
    CHECK_EQ(RdLe32(m.Cci, UkeCamCciRegOffset(1U, 0U, UKE_CCI_REG_RD_THRESH)), 0x00000030U);

    /* Verify post-unwind state: all clocks off, GDSC collapsed, RESET/VANA LOW + pull-down */
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_MCLK0_CBCR) & 1U, 0U);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_CCI_0_CBCR) & 1U, 0U);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_TITAN_TOP_GDSCR) & UKE_CAMCC_GDSC_SW_COLLAPSE, 1U);
    CHECK_EQ(RdLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF) & 1U, 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 14U * 0x1000U + 4U), 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 79U * 0x1000U + 4U), 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 64U * 0x1000U) & 0x3U, UKE_CAM_TLMM_PULL_DOWN);

    MockPlatformFree(&m);
}

static void TestAltSidFallbackAndFaultInjection(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_REAR_PROBE_RESULT res;

    /* 1. Primary SID 0x10 NACK -> M1 reset -> Alt SID 0x36 succeeds */
    MockPlatformInit(&m, &hw);
    m.NackPrimarySid = 1;
    m.SensorWord0 = 0x420D566DU; /* 8-bit read addr 0x6D for 7-bit 0x36 */
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.SidUsed, 0x36U);
    CHECK_EQ(res.SidEcho, 0x6DU);
    CHECK_EQ(res.SensId, 0x560D42U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.CciResetCount, 2U); /* 1 cold reset + 1 M1 reset before retry */
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    MockPlatformFree(&m);

    /* 2. Both SIDs NACK -> returns CCI_NACK + clean unwind */
    MockPlatformInit(&m, &hw);
    m.NackPrimarySid = 1;
    m.NackAltSid = 1;
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_CCI_NACK);
    CHECK_EQ(res.IdMatch, 0U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    MockPlatformFree(&m);

    /* 3. GDSC timeout -> returns GDSC_TIMEOUT + unwinds GCC AHB & dedicated rails only */
    MockPlatformInit(&m, &hw);
    m.FailGdsc = 1;
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_GDSC_TIMEOUT);
    CHECK_EQ(res.LastStep, 41U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    CHECK_EQ(RdLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF) & 1U, 0U);
    MockPlatformFree(&m);

    /* 4. PLL0 lock timeout -> returns PLL_TIMEOUT + collapses GDSC & unwinds dedicated rails */
    MockPlatformInit(&m, &hw);
    m.FailPll0 = 1;
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_PLL_TIMEOUT);
    CHECK_EQ(res.LastStep, 42U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_TITAN_TOP_GDSCR) & UKE_CAMCC_GDSC_SW_COLLAPSE, 1U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    MockPlatformFree(&m);

    /* 5. CCI_HW_VERSION == 0xFFFFFFFF -> fails cleanly with unwind */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Cci, UKE_CCI_HW_VERSION, 0xFFFFFFFFU);
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_CCI_BAD_VERSION);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    MockPlatformFree(&m);

    /* 6. Wrong chip ID -> ID_MISMATCH + clean unwind */
    MockPlatformInit(&m, &hw);
    m.SensorWord0 = 0x430D5621U; /* 0x560D43 != 0x560D42 */
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_ID_MISMATCH);
    CHECK_EQ(res.SensId, 0x560D43U);
    CHECK_EQ(res.IdMatch, 0U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    MockPlatformFree(&m);

    /* 7. TCS 4 busy -> automatic fallback to TCS 3 succeeds */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Rsc, UKE_CAM_RSC_TCS_BASE + 4U * UKE_CAM_RSC_TCS_STRIDE + UKE_CAM_RSC_TCS_STATUS, 0U);
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(m.RscLog[0].TcsIdx, 3U);
    CHECK_EQ(res.UnwindOk, 1U);
    MockPlatformFree(&m);

    /* 8. Pre-existing GCC AHB & pre-locked PLL0 are preserved on unwind */
    MockPlatformInit(&m, &hw);
    WrLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF, 0x00000001U);
    WrLe32(m.CamCc, UKE_CAMCC_PLL0_L_VAL, UKE_CAMCC_PLL0_L_CFG);
    WrLe32(m.CamCc, UKE_CAMCC_PLL0_ALPHA_VAL, UKE_CAMCC_PLL0_ALPHA_CFG);
    WrLe32(m.CamCc, UKE_CAMCC_PLL0_USER_CTL, UKE_CAMCC_PLL0_USER_CTL_CFG);
    WrLe32(m.CamCc, UKE_CAMCC_PLL0_OPMODE, UKE_CAMCC_PLL0_OPMODE_RUN);
    WrLe32(m.CamCc, UKE_CAMCC_PLL0_MODE,
           UKE_CAMCC_PLL0_MODE_LOCK_DET | UKE_CAMCC_PLL0_MODE_RESET_N |
           UKE_CAMCC_PLL0_MODE_BYPASSNL | UKE_CAMCC_PLL0_MODE_OUTCTRL);
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(RdLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF) & 1U, 1U);
    CHECK((RdLe32(m.CamCc, UKE_CAMCC_PLL0_MODE) & UKE_CAMCC_PLL0_MODE_OUTCTRL) != 0U);
    MockPlatformFree(&m);

    /* 9. PlatformPreInit=1 direct CCI0 M1 Q1 path (no RSC/CAMCC mutations) */
    MockPlatformInit(&m, &hw);
    memset(&res, 0, sizeof(res));
    CHECK_EQ(UkeCamHwCciResetAndReadOv13b10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.CciVersion, 0x10070000U);
    CHECK_EQ(res.SensId, 0x560D42U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(m.RscLogCount, 0U);
    MockPlatformFree(&m);

    /* 10. RSC stall/timeout aborts before GDSC (MMCX guard + bounded timeout) */
    MockPlatformInit(&m, &hw);
    m.StallRsc = 1;
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_RSC_TIMEOUT);
    CHECK_EQ(res.LastStep, 30U);
    CHECK_EQ(res.ClkEnMask, 0U);
    CHECK_EQ(m.SawGdscBeforeMmCx, 0);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_TITAN_TOP_GDSCR) & UKE_CAMCC_GDSC_SW_COLLAPSE, 1U);
    MockPlatformFree(&m);

    /* 11. Bad RSC major version (< 3) rejected safely before GDSC */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Rsc, UKE_CAM_RSC_REG_DRV_ID, 0x00020001U);
    CHECK_EQ(UkeCamHwProbeRearOv13b10(&hw, &res), UKE_CAM_HW_ERR_RSC_BAD_VERSION);
    CHECK_EQ(res.ClkEnMask, 0U);
    CHECK_EQ(m.SawGdscBeforeMmCx, 0);
    MockPlatformFree(&m);
}

/* =========================================================================
 * Front OV08D10 Tests (Rails, SMMU Bypass, FIFO/SE_DMA, NACK Fallback, QUP1 wasOn)
 * ========================================================================= */

static void TestFrontModelAndSharedProxyGuards(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;

    /* Verify audited 4-rail Front VRM table & strict Dedicated flags */
    CHECK(strcmp(g_UkeCamFrontVrmRails[0].CmdDbName, "ldob20") == 0);
    CHECK_EQ(g_UkeCamFrontVrmRails[0].Millivolts, 1800U);
    CHECK_EQ(g_UkeCamFrontVrmRails[0].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamFrontVrmRails[0].Dedicated, 1U); /* ONLY dedicated rail */

    CHECK(strcmp(g_UkeCamFrontVrmRails[1].CmdDbName, "ldoc3") == 0);
    CHECK_EQ(g_UkeCamFrontVrmRails[1].Millivolts, 1200U);
    CHECK_EQ(g_UkeCamFrontVrmRails[1].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamFrontVrmRails[1].Dedicated, 0U); /* proxy-consumer-enable -> NEVER EN=0 */

    CHECK(strcmp(g_UkeCamFrontVrmRails[2].CmdDbName, "smpb2") == 0);
    CHECK_EQ(g_UkeCamFrontVrmRails[2].Millivolts, 1256U);
    CHECK_EQ(g_UkeCamFrontVrmRails[2].Pmic5Mode, 7U);
    CHECK_EQ(g_UkeCamFrontVrmRails[2].Dedicated, 0U); /* SHARED UFS/WiFi/BT -> NEVER EN=0 */

    CHECK(strcmp(g_UkeCamFrontVrmRails[3].CmdDbName, "bobb1") == 0);
    CHECK_EQ(g_UkeCamFrontVrmRails[3].Millivolts, 3296U);
    CHECK_EQ(g_UkeCamFrontVrmRails[3].Pmic5Mode, 2U);
    CHECK_EQ(g_UkeCamFrontVrmRails[3].Dedicated, 0U); /* SHARED BOB3.3V/TDDI -> NEVER EN=0 */

    MockPlatformInit(&m, &hw);
    CHECK_EQ(UkeCamHwResolveFrontCmdDb(&hw), UKE_CAM_HW_OK);
    CHECK_EQ(hw.FrontRailAddrs[0], 0x00042600U); /* ldob20 */
    CHECK_EQ(hw.FrontRailAddrs[1], 0x00041200U); /* ldoc3 */
    CHECK_EQ(hw.FrontRailAddrs[2], 0x00040100U); /* smpb2 */
    CHECK_EQ(hw.FrontRailAddrs[3], 0x00040300U); /* bobb1 */

    /* HARD INVARIANT: ldoc3 (1), smpb2 (2), bobb1 (3) MUST refuse EN=0! */
    CHECK_EQ(UkeCamHwVoteFrontVrmRail(&hw, 1U, 0U), UKE_CAM_HW_ERR_SHARED_RAIL_OFF);
    CHECK_EQ(UkeCamHwVoteFrontVrmRail(&hw, 2U, 0U), UKE_CAM_HW_ERR_SHARED_RAIL_OFF);
    CHECK_EQ(UkeCamHwVoteFrontVrmRail(&hw, 3U, 0U), UKE_CAM_HW_ERR_SHARED_RAIL_OFF);
    CHECK_EQ(m.RscLogCount, 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);

    MockPlatformFree(&m);
}

static void TestFrontSeDmaSmmuHappyPath(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_FRONT_PROBE_RESULT res;
    uke_u32 err;

    MockPlatformInit(&m, &hw);

    err = UkeCamHwProbeFrontOv08d10(&hw, &res);
    CHECK_EQ(err, UKE_CAM_HW_OK);
    CHECK_EQ(res.HwError, UKE_CAM_HW_OK);
    CHECK_EQ(res.LastStep, 0U);
    CHECK_EQ(res.GeniFwRev, 0x00000302U);
    CHECK_EQ(res.GeniDmaIf, 1U);
    CHECK_EQ(res.GeniIos, 3U);
    CHECK_EQ(res.ProbeStage, 3U);
    CHECK_EQ(res.SidUsed, 0x10U);
    CHECK_EQ(res.SensId, 0x00560847U);
    CHECK_EQ(res.Id4, 0x56084700U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.RailEnMask, 0x0FU);
    CHECK_EQ(res.ClkEnMask, 0xFFU);
    CHECK_EQ(res.PinMask, 0x1FU);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(hw.MmCxPinned, 1U);

    /* Verify SMMU avoided pre-existing Display(0/0), WPSS(4/5), and uke_qup_spi(109/70)! */
    CHECK_EQ(res.SmmuSlot, 108U);
    CHECK_EQ(res.SmmuBank, 69U);
    CHECK_EQ(res.SmmuOwned, 1U);
    CHECK_EQ(m.GeniPageWrOk, 1U);
    CHECK_EQ(m.GeniRegWrStretchOk, 1U);
    CHECK_EQ(m.GeniSmmuVerifiedReads, 1U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);

    /* Verify SMMU cleanly restored & pre-existing SMRs untouched */
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 108U * 4U), 0U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 108U * 4U), UKE_CAM_SMMU_S2CR_TYPE_FAULT);
    CHECK_EQ(RdLe32(m.Smmu, 0x1000U + UKE_CAM_SMMU_GR1_CBA2R_BASE + 69U * 4U), 0U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 0U * 4U), 0x80021C00U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 4U * 4U), 0x80011400U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 109U * 4U), 0x800000A3U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 109U * 4U), 70U);

    /* Safety invariants */
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    CHECK_EQ(m.SawGdscBeforeMmCx, 0);

    /* Exact RSC log: 4*3 VRM ON (12) + 2 ARC NOM (2) + ONLY 1 dedicated VRM OFF (ldob20) = 15 */
    CHECK_EQ(m.RscLogCount, 15U);
    CHECK_EQ(m.RscLog[0].Addr,  0x42600U); CHECK_EQ(m.RscLog[0].Data,  1800U); /* ldob20 */
    CHECK_EQ(m.RscLog[3].Addr,  0x41200U); CHECK_EQ(m.RscLog[3].Data,  1200U); /* ldoc3 */
    CHECK_EQ(m.RscLog[6].Addr,  0x40100U); CHECK_EQ(m.RscLog[6].Data,  1256U); /* smpb2 */
    CHECK_EQ(m.RscLog[9].Addr,  0x40300U); CHECK_EQ(m.RscLog[9].Data,  3296U); /* bobb1 */
    CHECK_EQ(m.RscLog[10].Addr, 0x40308U); CHECK_EQ(m.RscLog[10].Data, 2U);    /* BOB AUTO */
    CHECK_EQ(m.RscLog[12].Addr, 0x30100U); CHECK_EQ(m.RscLog[12].Data, 5U);    /* mmcx NOM */
    CHECK_EQ(m.RscLog[13].Addr, 0x30200U); CHECK_EQ(m.RscLog[13].Data, 5U);    /* mxc NOM */
    CHECK_EQ(m.RscLog[14].Addr, 0x42604U); CHECK_EQ(m.RscLog[14].Data, 0U);    /* ldob20 OFF */

    /* Verify CAMCC MCLK4 & GCC QUP1 S0 RCG programming & post-unwind clock/pin states */
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_MCLK4_CMD_RCGR + 4U), UKE_CAMCC_RCG_CFG_XO_19P2);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_MCLK4_CBCR) & 1U, 0U);
    CHECK_EQ(RdLe32(m.CamCc, UKE_CAMCC_TITAN_TOP_GDSCR) & UKE_CAMCC_GDSC_SW_COLLAPSE, 1U);
    CHECK_EQ(RdLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF) & 1U, 0U);
    CHECK_EQ(RdLe32(m.GccQup1S0, UKE_GCC_QUP1_S0_CFG_RCGR_OFF), 1U);
    CHECK_EQ(res.QupVoteBefore, 0U);
    CHECK_EQ(res.QupVoteAfterUnw, 0U);
    CHECK_EQ(RdLe32(m.GccVote, UKE_GCC_APCS_VOTE2_OFF), 0U);

    /* Post-unwind pins: GPIO3/160 LOW+PD, GPIO0/1 func0+PD, GPIO68 func1+IN+PD, EGPIO claimed on 160 */
    CHECK_EQ(RdLe32(m.Tlmm, 3U * 0x1000U + 4U), 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 160U * 0x1000U + 4U), 0U);
    CHECK((RdLe32(m.Tlmm, 160U * 0x1000U) & UKE_CAM_TLMM_EGPIO_ENABLE) != 0U);
    CHECK_EQ(RdLe32(m.Tlmm, 0U * 0x1000U) & 0x3FU, UKE_CAM_TLMM_PULL_DOWN); /* func=0, PD */
    CHECK_EQ(RdLe32(m.Tlmm, 1U * 0x1000U) & 0x3FU, UKE_CAM_TLMM_PULL_DOWN); /* func=0, PD */
    CHECK_EQ(RdLe32(m.Tlmm, 68U * 0x1000U) & 0x3U, UKE_CAM_TLMM_PULL_DOWN);
    CHECK_EQ((RdLe32(m.Tlmm, 68U * 0x1000U) & UKE_CAM_TLMM_OE_BIT), 0U);

    MockPlatformFree(&m);
}

static void TestFrontFifoAndPreExistingSmr(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_FRONT_PROBE_RESULT res;

    /* 1. FIFO mode (GENI_DMA_IF_EN_RO = 0): zero SMMU writes, zero DMA allocations */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Qup1Se0, UKE_GENI_DMA_IF_EN_RO, 0U);
    m.FrontIdBytes[0] = 0x56U;
    m.FrontIdBytes[1] = 0x08U;
    m.FrontIdBytes[2] = 0x47U;
    m.FrontIdBytes[3] = 0x34U;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.GeniDmaIf, 0U);
    CHECK_EQ(res.SmmuSlot, UKE_CAM_SMMU_INVALID_IDX);
    CHECK_EQ(res.SmmuBank, UKE_CAM_SMMU_INVALID_IDX);
    CHECK_EQ(res.SmmuOwned, 0U);
    CHECK_EQ(m.DmaAllocCount, 0U);
    CHECK_EQ(res.SensId, 0x00560847U);
    CHECK_EQ(res.Id4, 0x56084734U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.GeniPageWrOk, 1U);
    CHECK_EQ(m.GeniRegWrStretchOk, 1U);
    MockPlatformFree(&m);

    /* 2. SE_DMA with pre-existing valid SMR for SID 0x423 -> reused and NOT cleared on unwind! */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 12U * 4U, UKE_CAM_SMMU_SMR_VALID | UKE_CAM_QUP1_SMMU_SID);
    WrLe32(m.Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 12U * 4U, 15U);
    WrLe32(m.Smmu, 0x80000U + 15U * 0x1000U + UKE_CAM_SMMU_CB_SCTLR, 0U);
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.SmmuSlot, 12U);
    CHECK_EQ(res.SmmuBank, 15U);
    CHECK_EQ(res.SmmuOwned, 0U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);
    /* Pre-existing SMR[12] & S2CR[12] MUST remain intact after unwind! */
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE  + 12U * 4U), UKE_CAM_SMMU_SMR_VALID | UKE_CAM_QUP1_SMMU_SID);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_S2CR_BASE + 12U * 4U), 15U);
    MockPlatformFree(&m);
}

static void TestFrontNackFallbackAndQup1WasOn(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_FRONT_PROBE_RESULT res;

    /* 1. NACK fallback: 0x10 NACK -> 0x36 ACK */
    MockPlatformInit(&m, &hw);
    m.FrontNackSid10 = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.SidUsed, 0x36U);
    CHECK_EQ(res.SensId, 0x00560847U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);
    MockPlatformFree(&m);

    /* 2. NACK fallback: 0x10 NACK -> 0x36 NACK -> 0x20 ACK */
    MockPlatformInit(&m, &hw);
    m.FrontNackSid10 = 1;
    m.FrontNackSid36 = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.SidUsed, 0x20U);
    CHECK_EQ(res.SensId, 0x00560847U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(res.UnwindOk, 1U);
    MockPlatformFree(&m);

    /* 3. All 3 SIDs NACK -> GENI_NACK + SMMU restored + DMA freed + shared rails untouched */
    MockPlatformInit(&m, &hw);
    m.FrontNackSid10 = 1;
    m.FrontNackSid36 = 1;
    m.FrontNackSid20 = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_GENI_NACK);
    CHECK_EQ(res.IdMatch, 0U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE + 108U * 4U), 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    MockPlatformFree(&m);

    /* 4. Shared QUP1 wasOn preservation: I2CA/S4 (bit8) + wrap1 (bits 0..3) already ON (0x010F) */
    MockPlatformInit(&m, &hw);
    WrLe32(m.GccVote, UKE_GCC_APCS_VOTE2_OFF, 0x0000010FU);
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.QupVoteBefore, 0x0000010FU);
    CHECK_EQ(res.QupVoteAfterUnw, 0x0000010FU);
    CHECK_EQ(RdLe32(m.GccVote, UKE_GCC_APCS_VOTE2_OFF), 0x0000010FU);
    MockPlatformFree(&m);

    /* 5. Concurrent QUP1 SE (S3 bit 7) enabled mid-probe -> wrapper bits 0..3 preserved on unwind! */
    MockPlatformInit(&m, &hw);
    m.FrontInjectConcurrentS3 = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.QupVoteBefore, 0U);
    CHECK_EQ(res.QupVoteAfterUnw, 0x0000008FU); /* S0 cleared, S3 + wrap1 bits 0..3 KEPT! */
    CHECK_EQ(RdLe32(m.GccVote, UKE_GCC_APCS_VOTE2_OFF), 0x0000008FU);
    MockPlatformFree(&m);

    /* 6. DFS_EN=1 on gcc_qupv3_wrap1_s0 -> CFG_RCGR NOT overwritten */
    MockPlatformInit(&m, &hw);
    WrLe32(m.GccQup1S0, UKE_GCC_QUP1_S0_DFS_CTRL_OFF, 1U);
    WrLe32(m.GccQup1S0, UKE_GCC_QUP1_S0_CFG_RCGR_OFF, 0x00000105U);
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(RdLe32(m.GccQup1S0, UKE_GCC_QUP1_S0_CFG_RCGR_OFF), 0x00000105U);
    MockPlatformFree(&m);
}

static void TestFrontMidStepFaultsAndPreInit(void)
{
    MOCK_PLATFORM m;
    UKE_CAM_HW_CTX hw;
    UKE_CAM_FRONT_PROBE_RESULT res;

    /* 1. Bad GENI protocol (proto=1 SPI instead of 3 I2C) -> GENI_BAD_PROTO + clean unwind */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Qup1Se0, UKE_GENI_FW_REVISION_RO, 0x00000102U);
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_GENI_BAD_PROTO);
    CHECK_EQ(res.LastStep, 61U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    MockPlatformFree(&m);

    /* 2. SMMU invalid IDR (e.g. gated 0xFFFFFFFF) -> SMMU_CONFIG + clean unwind */
    MockPlatformInit(&m, &hw);
    WrLe32(m.Smmu, UKE_CAM_SMMU_GR0_IDR0, 0xFFFFFFFFU);
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_SMMU_CONFIG);
    CHECK_EQ(res.LastStep, 62U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    MockPlatformFree(&m);

    /* 3. DMA alloc failure -> DMA_ALLOC + SMMU restored + clean unwind */
    MockPlatformInit(&m, &hw);
    m.FailDmaAlloc = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_DMA_ALLOC);
    CHECK_EQ(res.LastStep, 63U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE + 108U * 4U), 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    MockPlatformFree(&m);

    /* 4. Wrong chip ID (0x5608AA != 0x560847) -> ID_MISMATCH + preserves SensId & Id4 + clean unwind */
    MockPlatformInit(&m, &hw);
    m.FrontIdBytes[0] = 0x56U;
    m.FrontIdBytes[1] = 0x08U;
    m.FrontIdBytes[2] = 0xAAU;
    m.FrontIdBytes[3] = 0x55U;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_ID_MISMATCH);
    CHECK_EQ(res.SensId, 0x005608AAU);
    CHECK_EQ(res.Id4, 0x5608AA55U);
    CHECK_EQ(res.IdMatch, 0U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);
    MockPlatformFree(&m);

    /* 5. Mid-step GDSC timeout -> unwinds GCC AHB & ldob20 ONLY (NEVER ldoc3/smpb2/bobb1!) */
    MockPlatformInit(&m, &hw);
    m.FailGdsc = 1;
    CHECK_EQ(UkeCamHwProbeFrontOv08d10(&hw, &res), UKE_CAM_HW_ERR_GDSC_TIMEOUT);
    CHECK_EQ(res.LastStep, 41U);
    CHECK_EQ(res.UnwindOk, 1U);
    CHECK_EQ(RdLe32(m.GccCam, UKE_GCC_CAMERA_AHB_CBCR_OFF) & 1U, 0U);
    CHECK_EQ(m.SawSharedRailOff, 0);
    CHECK_EQ(m.SawProxyRailOff, 0);
    CHECK_EQ(m.SawMmCxDrop, 0);
    MockPlatformFree(&m);

    /* 6. PlatformPreInit=1 direct QUP1_SE0 READ_ID (0 RSC votes, cleans up SMMU & DMA) */
    MockPlatformInit(&m, &hw);
    memset(&res, 0, sizeof(res));
    CHECK_EQ(UkeCamHwQup1ReadOv08d10(&hw, &res), UKE_CAM_HW_OK);
    CHECK_EQ(res.SensId, 0x00560847U);
    CHECK_EQ(res.Id4, 0x56084700U);
    CHECK_EQ(res.IdMatch, 1U);
    CHECK_EQ(m.RscLogCount, 0U);
    CHECK_EQ(m.DmaAllocCount, 1U);
    CHECK_EQ(m.DmaFreeCount, 1U);
    CHECK_EQ(RdLe32(m.Smmu, UKE_CAM_SMMU_GR0_SMR_BASE + 108U * 4U), 0U);
    MockPlatformFree(&m);
}

static void PackRaw10Quad(uke_u8 *dst5, uke_u32 p0, uke_u32 p1, uke_u32 p2, uke_u32 p3)
{
    dst5[0] = (uke_u8)((p0 >> 2U) & 0xFFU);
    dst5[1] = (uke_u8)((p1 >> 2U) & 0xFFU);
    dst5[2] = (uke_u8)((p2 >> 2U) & 0xFFU);
    dst5[3] = (uke_u8)((p3 >> 2U) & 0xFFU);
    dst5[4] = (uke_u8)((p0 & 3U) | ((p1 & 3U) << 2U) | ((p2 & 3U) << 4U) | ((p3 & 3U) << 6U));
}

static void TestStage2IspAndAeAwb(void)
{
    UKE_ISP_GEOM rearGeom, frontGeom, tinyGeom;
    UKE_ISP_STATE st;
    UKE_ISP_STATS stats;
    uke_u8 raw[16 * 20];
    uke_u8 scratch[4 * 20];
    uke_u8 nv12[8 * 8 * 3 / 2];
    uke_u32 i, r, c;
    uke_u32 newExp = 0U, newGain = 0U;
    int aeChanged = 0;

    /* 1. Geometry invariants */
    UkeIspGetRearGeom(&rearGeom);
    UkeIspGetFrontGeom(&frontGeom);
    CHECK_EQ(rearGeom.OutWidth, 1024U);
    CHECK_EQ(rearGeom.OutHeight, 576U);
    CHECK_EQ(rearGeom.CropX % 4U, 0U);
    CHECK_EQ(rearGeom.CropY % 2U, 0U);
    CHECK_EQ(frontGeom.OutWidth, 1600U);
    CHECK_EQ(frontGeom.OutHeight, 1200U);
    CHECK_EQ(frontGeom.CropX % 4U, 0U);
    CHECK_EQ(frontGeom.CropY % 2U, 0U);

    /* 2. sRGB LUT monotonicity & endpoints */
    CHECK_EQ(UkeIspSrgbLutLookup(0U), 0U);
    CHECK_EQ(UkeIspSrgbLutLookup(1023U), 255U);
    CHECK_EQ(UkeIspSrgbLutLookup(2000U), 255U);
    CHECK(UkeIspSrgbLutLookup(256U) > 120U && UkeIspSrgbLutLookup(256U) < 160U);
    for (i = 1U; i < 1024U; ++i) {
        CHECK(UkeIspSrgbLutLookup(i) >= UkeIspSrgbLutLookup(i - 1U));
    }

    /* 3. Synthetic 16x16 RGGB RAW10 -> 8x8 NV12 (unit AWB = 256) */
    tinyGeom.SrcWidth   = 16U;
    tinyGeom.SrcHeight  = 16U;
    tinyGeom.SrcStride  = 20U;
    tinyGeom.CropX      = 0U;
    tinyGeom.CropY      = 0U;
    tinyGeom.OutWidth   = 8U;
    tinyGeom.OutHeight  = 8U;
    tinyGeom.BlackLevel = 64U;

    /* 3a. Pure Gray (R=G=B=576 -> linear 512 -> sRGB ~188 -> Y ~177, U=128, V=128) */
    for (r = 0U; r < 16U; ++r) {
        for (c = 0U; c < 4U; ++c) {
            PackRaw10Quad(&raw[r * 20U + c * 5U], 576U, 576U, 576U, 576U);
        }
    }
    UkeIspStateInit(&st, 0U);
    st.RGainQ8 = 256U; st.GGainQ8 = 256U; st.BGainQ8 = 256U;
    memset(nv12, 0, sizeof(nv12));
    CHECK_EQ(UkeIspConvertRaw10ToNv12(&tinyGeom, raw, scratch, nv12, &st, &stats), 1);
    CHECK(nv12[0] >= 170U && nv12[0] <= 185U);
    CHECK(nv12[64] >= 126U && nv12[64] <= 130U); /* U neutral ~128 */
    CHECK(nv12[65] >= 126U && nv12[65] <= 130U); /* V neutral ~128 */
    CHECK(stats.SampleCount >= 1U);

    /* 3b. Pure Red (R=1023, G=64, B=64 -> high V > 220, low U < 100) */
    for (r = 0U; r < 16U; r += 2U) {
        for (c = 0U; c < 4U; ++c) {
            PackRaw10Quad(&raw[r * 20U + c * 5U], 1023U, 64U, 1023U, 64U);
            PackRaw10Quad(&raw[(r + 1U) * 20U + c * 5U], 64U, 64U, 64U, 64U);
        }
    }
    CHECK_EQ(UkeIspConvertRaw10ToNv12(&tinyGeom, raw, scratch, nv12, &st, &stats), 1);
    CHECK(nv12[64] < 100U);  /* U low for red */
    CHECK(nv12[65] > 220U);  /* V high for red */

    /* 3c. Pure Blue (R=64, G=64, B=1023 -> high U > 220, low V < 120) */
    for (r = 0U; r < 16U; r += 2U) {
        for (c = 0U; c < 4U; ++c) {
            PackRaw10Quad(&raw[r * 20U + c * 5U], 64U, 64U, 64U, 64U);
            PackRaw10Quad(&raw[(r + 1U) * 20U + c * 5U], 64U, 1023U, 64U, 1023U);
        }
    }
    CHECK_EQ(UkeIspConvertRaw10ToNv12(&tinyGeom, raw, scratch, nv12, &st, &stats), 1);
    CHECK(nv12[64] > 220U);  /* U high for blue */
    CHECK(nv12[65] < 120U);  /* V low for blue */

    /* 4. Gray-World AWB & 10 Hz AE convergence tests */
    UkeIspStateInit(&st, 0U);
    st.RGainQ8 = 256U; st.BGainQ8 = 256U;
    stats.SampleCount = 100U;
    stats.SumR = 10000ULL;
    stats.SumG = 20000ULL;
    stats.SumB = 10000ULL;
    stats.MeanY = 50U; /* too dark -> AE should increase exp/gain on 3rd frame */
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(aeChanged, 0); /* Frame 1: AWB updates, AE waits for Frame 3 */
    CHECK(st.RGainQ8 > 256U);
    CHECK(st.BGainQ8 > 256U);
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(aeChanged, 0); /* Frame 2 */
    {
        uke_u64 oldProd = (uke_u64)st.ExpLines * (uke_u64)st.GainQ8;
        UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
        CHECK_EQ(aeChanged, 1); /* Frame 3: AE increases exposure product */
        CHECK(((uke_u64)newExp * (uke_u64)newGain) > oldProd);
    }

    /* 5. Manual WB & Manual EV override */
    st.AwbAuto = 0U;
    st.ManualWbKelvin = 6500U;
    st.AeAuto = 0U;
    st.ManualExpEv = -5;
    {
        uke_u32 prevGain = st.GainQ8;
        UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
        CHECK_EQ(newExp, 2997U); /* 1/32 s at the Mode 2 line rate */
        CHECK_EQ(newGain, prevGain);
    }
    CHECK(st.RGainQ8 > st.BGainQ8);
    st.ManualExpEv = -7;
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(newExp, 749U); /* 1/128 s */
    st.ManualExpEv = -13;
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(newExp, 12U);

    UkeIspStateInit(&st, 1U);
    st.AeAuto = 0U;
    st.ManualExpEv = -5;
    {
        uke_u32 prevGain = st.GainQ8;
        UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
        CHECK_EQ(newExp, 2446U); /* 1/32 s at the Mode 0 line rate */
        CHECK_EQ(newGain, prevGain);
    }
    st.ManualExpEv = -7;
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(newExp, 611U);
    st.ManualExpEv = -13;
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(newExp, 10U);
    st.ManualExpEv = 1;
    UkeIspUpdateAeAwb(&st, &stats, &newExp, &newGain, &aeChanged);
    CHECK_EQ(newExp, 2446U); /* internal invalid inputs clamp to preview bounds */

    /* 6. Invalid parameter rejection */
    CHECK_EQ(UkeIspConvertRaw10ToNv12(0, raw, scratch, nv12, &st, &stats), 0);
    tinyGeom.CropX = 2U; /* not multiple of 4 */
    CHECK_EQ(UkeIspConvertRaw10ToNv12(&tinyGeom, raw, scratch, nv12, &st, &stats), 0);
}

static void TestStockExposure(void)
{
    /* OS4.0.4.0 CamX emulation vectors: rear ISO 853 and front ISO 79, at line 0x123. */
    const UKE_CAM_EXPOSURE_WRITE rear[] = {
        {0x3208, 0x00}, {0x380E, 0x0C}, {0x380F, 0x7C}, {0x3500, 0x00}, {0x3501, 0x01},
        {0x3502, 0x23}, {0x3508, 0x0F}, {0x3509, 0x80}, {0x350A, 0x01}, {0x350B, 0x19},
        {0x350C, 0x80}, {0x3208, 0x10}, {0x3208, 0xA0},
    };
    const UKE_CAM_EXPOSURE_WRITE front[] = {
        {0xFD, 0x01}, {0x05, 0x00}, {0x06, 0xD0}, {0x24, 0x19},
        {0x02, 0x00}, {0x03, 0x02}, {0x04, 0x46}, {0x01, 0x01},
    };
    UKE_CAM_EXPOSURE_WRITE result[UKE_CAM_EXPOSURE_MAX_WRITES] = {0};

    CHECK_EQ(UkeCamBuildPreviewExposure(0, 0x123, 853U * 256U / 50U, result), 13U);
    for (uke_u32 i = 0; i < 13U; ++i) {
        CHECK_EQ(result[i].Address, rear[i].Address);
        CHECK_EQ(result[i].Value, rear[i].Value);
    }
    CHECK_EQ(UkeCamBuildPreviewExposure(1, 0x123, 79U * 256U / 50U, result), 8U);
    for (uke_u32 i = 0; i < 8U; ++i) {
        CHECK_EQ(result[i].Address, front[i].Address);
        CHECK_EQ(result[i].Value, front[i].Value);
    }
    CHECK_EQ(UkeCamBuildPreviewExposure(0, 0x123, 256U, result), 13U);
    CHECK_EQ(result[6].Value, 1U);
    CHECK_EQ(result[7].Value, 0U);
    CHECK_EQ(result[9].Value, 0U);
    CHECK_EQ(UkeCamBuildPreviewExposure(1, 2608U, 256U, result), 0U);
    CHECK_EQ(UkeCamBuildPreviewExposure(1, 0x123, 853U * 256U / 50U, result), 0U);
    CHECK_EQ(UkeCamBuildPreviewExposure(0, 0x123, 255U, result), 0U);
}

static void TestOsMappedCapture(void)
{
    UKE_CAM_HW_CTX ctx = {0};
    UKE_CAM_STREAM_SESSION session;
    uke_u8 unused = 0U;
    const uke_u32 bytes = 4080U * 2448U;

    CHECK(UkeCamIsDmaBufferPairValid(0x1000000ULL, 0x2000000ULL, bytes));
    CHECK(!UkeCamIsDmaBufferPairValid(0x1000000ULL, 0x1001000ULL, bytes));
    CHECK(!UkeCamIsDmaBufferPairValid(0x1000001ULL, 0x2000000ULL, bytes));
    CHECK(!UkeCamIsDmaBufferPairValid(0xFFF00000ULL, 0x2000000ULL, bytes));
    CHECK(!UkeCamIsDmaBufferPairValid(0x1000000ULL, 0x2000000ULL, 0U));
    ctx.Ops.OsMappedCapture = 1U;
    CHECK_EQ(UkeCamHwStreamStart(&ctx, 1U, 0x1000000ULL, 0x1001000ULL, bytes, &session),
             UKE_CAM_HW_ERR_INVALID_PARAM);

    ctx.Mmio.CmdDbBase = &unused;
    ctx.Mmio.RscBase = &unused;
    ctx.Mmio.GccCamPageBase = &unused;
    ctx.Mmio.CamCcBase = &unused;
    ctx.Mmio.TlmmBase = &unused;
    ctx.Mmio.IfeLite0Base = &unused;
    ctx.Mmio.IfeLite0Size = UKE_CAM_IFE_LITE0_SIZE;
    ctx.Mmio.Csiphy4Base = &unused;
    ctx.Mmio.Csiphy4Size = UKE_CAM_CSIPHY4_SIZE;
    CHECK_EQ(UkeCamHwStreamStart(&ctx, 1U, 0x1000000ULL, 0x2000000ULL, bytes, &session),
             UKE_CAM_HW_ERR_NOT_MAPPED);
    CHECK_EQ(session.LastStep, 3U);
    CHECK_EQ(unused, 0U);
}

typedef struct _TEST_CAMERA_GPIO {
    UKE_CAM_GPIO_OUTPUT Output;
    uke_u8 Level;
    uke_u32 Calls;
} TEST_CAMERA_GPIO;

static uke_u32 TestCameraWriteGpio(void *context, UKE_CAM_GPIO_OUTPUT output, uke_u8 level)
{
    TEST_CAMERA_GPIO *gpio = context;
    gpio->Output = output;
    gpio->Level = level;
    gpio->Calls++;
    return UKE_CAM_HW_OK;
}

static void TestManagedCameraGpio(void)
{
    /* GPIO14 from the compiled UKEPERI camera resource descriptor. */
    uke_u8 descriptor[] = {0x8c, 0x20, 0, 1, 1, 1, 0, 2, 0, 0, 0, 0, 0, 0,
                            23, 0, 0, 25, 0, 35, 0, 0, 0, 14, 0,
                            '\\', '_', 'S', 'B', '.', 'G', 'I', 'O', '0', 0};
    TEST_CAMERA_GPIO gpio = {0};
    UKE_CAM_HW_CTX ctx = {0};
    const uke_u32 pins[] = {14U, 79U, 3U, 160U};

    for (uke_u32 i = 0U; i < UKE_CAM_GPIO_OUTPUT_COUNT; ++i) {
        descriptor[23] = (uke_u8)pins[i];
        CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), i);
    }
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor) - 1U), UKE_CAM_GPIO_OUTPUT_COUNT);
    descriptor[7] |= 8U;
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), UKE_CAM_GPIO_OUTPUT_COUNT);
    descriptor[7] = 2U;
    descriptor[17] = 23U;
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), UKE_CAM_GPIO_OUTPUT_COUNT);
    descriptor[17] = 25U;
    descriptor[23] = 116U;
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), UKE_CAM_GPIO_OUTPUT_COUNT);
    descriptor[23] = 14U;
    descriptor[33] = '1';
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), UKE_CAM_GPIO_OUTPUT_COUNT);
    descriptor[33] = '0';
    descriptor[19] = 0U;
    CHECK_EQ(UkeCamDecodeGpioOutput(descriptor, sizeof(descriptor)), UKE_CAM_GPIO_WIDE_RESET);

    ctx.Ops.OsMappedCapture = 1U;
    CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, 14U, 0U, 0U, 0U, 1U, 1U, 1U), UKE_CAM_HW_ERR_NOT_MAPPED);
    ctx.Ops.UserCtx = &gpio;
    ctx.Ops.WriteGpio = TestCameraWriteGpio;
    for (uke_u32 i = 0U; i < UKE_CAM_GPIO_OUTPUT_COUNT; ++i) {
        CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, pins[i], 0U, 0U, 0U, 1U, 1U, 1U), UKE_CAM_HW_OK);
        CHECK_EQ(gpio.Output, i);
        CHECK_EQ(gpio.Level, 1U);
        CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, pins[i], 0U, 0U, 0U, 1U, 1U, 0U), UKE_CAM_HW_OK);
        CHECK_EQ(gpio.Level, 0U);
    }
    CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, 14U, 1U, 0U, 0U, 1U, 1U, 1U), UKE_CAM_HW_ERR_INVALID_PARAM);
    CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, 116U, 0U, 0U, 0U, 1U, 1U, 1U), UKE_CAM_HW_ERR_TLMM_RESERVED);
    CHECK_EQ(UkeCamHwConfigTlmmPin(&ctx, UKE_CAM_GPIO_QUP1_SE0_SDA, 1U, 0U, 0U, 0U, 0U, 0U),
             UKE_CAM_HW_ERR_TLMM_RESERVED);
    CHECK_EQ(gpio.Calls, 8U);
}

static void TestMultiResolutionAndContrastAf(void)
{
    UKE_ISP_GEOM g;
    uke_u32 mode = 99U;
    UKE_AF_STATE af;
    uke_u16 code = 0U;

    /* Rear 4 supported stock-backed formats */
    CHECK_EQ(UkeIspGetGeomForFormat(0U, 2048U, 1536U, &g, &mode), 1);
    CHECK_EQ(mode, 0U);
    CHECK_EQ(g.SrcWidth, 4208U); CHECK_EQ(g.SrcHeight, 3120U); CHECK_EQ(g.SrcStride, 5264U);
    CHECK((g.CropX & 3U) == 0U && (g.CropY & 1U) == 0U);
    CHECK(g.CropX + g.OutWidth * 2U <= g.SrcWidth && g.CropY + g.OutHeight * 2U <= g.SrcHeight);

    CHECK_EQ(UkeIspGetGeomForFormat(0U, 1920U, 1080U, &g, &mode), 1);
    CHECK_EQ(mode, 1U);
    CHECK_EQ(g.SrcWidth, 4208U); CHECK_EQ(g.SrcHeight, 2352U); CHECK_EQ(g.SrcStride, 5264U);
    CHECK((g.CropX & 3U) == 0U && (g.CropY & 1U) == 0U);
    CHECK(g.CropX + g.OutWidth * 2U <= g.SrcWidth && g.CropY + g.OutHeight * 2U <= g.SrcHeight);

    CHECK_EQ(UkeIspGetGeomForFormat(0U, 1280U, 720U, &g, &mode), 1);
    CHECK_EQ(mode, 1U);
    CHECK((g.CropX & 3U) == 0U && (g.CropY & 1U) == 0U);

    CHECK_EQ(UkeIspGetGeomForFormat(0U, 1024U, 576U, &g, &mode), 1);
    CHECK_EQ(mode, 2U);
    CHECK_EQ(g.SrcWidth, 2104U); CHECK_EQ(g.SrcHeight, 1184U); CHECK_EQ(g.SrcStride, 2640U);

    CHECK_EQ(UkeIspGetGeomForFormat(0U, 640U, 480U, &g, &mode), 0);

    /* Front 3 supported stock-backed formats */
    CHECK_EQ(UkeIspGetGeomForFormat(1U, 1600U, 1200U, &g, &mode), 1);
    CHECK_EQ(mode, 0U);
    CHECK_EQ(g.SrcWidth, 3264U); CHECK_EQ(g.SrcHeight, 2448U); CHECK_EQ(g.SrcStride, 4080U);

    CHECK_EQ(UkeIspGetGeomForFormat(1U, 1600U, 900U, &g, &mode), 1);
    CHECK_EQ(mode, 1U);
    CHECK_EQ(g.SrcWidth, 3264U); CHECK_EQ(g.SrcHeight, 1836U); CHECK_EQ(g.SrcStride, 4080U);

    CHECK_EQ(UkeIspGetGeomForFormat(1U, 1280U, 720U, &g, &mode), 1);
    CHECK_EQ(mode, 1U);
    CHECK((g.CropX & 3U) == 0U && (g.CropY & 1U) == 0U);
    CHECK(g.CropX + g.OutWidth * 2U <= g.SrcWidth && g.CropY + g.OutHeight * 2U <= g.SrcHeight);

    CHECK_EQ(UkeIspGetGeomForFormat(1U, 1920U, 1080U, &g, &mode), 0);

    /* Contrast AF state machine: coarse sweep -> fine -> lock around synthetic peak at DAC 420 */
    UkeAfInit(&af, 100U, 700U);
    CHECK_EQ(af.InfCode, 100U);
    CHECK_EQ(af.MacroCode, 700U);
    CHECK_EQ(af.Phase, (uke_u32)UKE_AF_PHASE_COARSE);
    for (uke_u32 step = 0U; step < 40U && af.Phase != (uke_u32)UKE_AF_PHASE_LOCKED; ++step) {
        uke_i32 dist = (uke_i32)af.CurrentCode - 420;
        if (dist < 0) dist = -dist;
        uke_u64 sharp = (dist < 400) ? (uke_u64)(5000 - dist * 10) : 100ULL;
        (void)UkeAfStep(&af, sharp, &code);
    }
    CHECK_EQ(af.Phase, (uke_u32)UKE_AF_PHASE_LOCKED);
    CHECK(af.CurrentCode >= 380U && af.CurrentCode <= 460U);

    /* Manual focus override */
    af.AutoEnabled = 0U;
    af.ManualCode  = 512U;
    CHECK_EQ(UkeAfStep(&af, 1000ULL, &code), 1);
    CHECK_EQ(code, 512U);
    CHECK_EQ(UkeAfStep(&af, 1000ULL, &code), 0);
}

int main(void)
{
    TestCciEncoding();
    TestCciMasterAddressing();
    TestPowerModelAndRails();
    TestFrameGeometrySmmuDescriptors();
    TestCmdDbAndSharedRailGuards();
    TestTlmmBitLayoutAndReservedGuard();
    TestFullRearOv13b10HappyPath();
    TestAltSidFallbackAndFaultInjection();
    TestFrontModelAndSharedProxyGuards();
    TestFrontSeDmaSmmuHappyPath();
    TestFrontFifoAndPreExistingSmr();
    TestFrontNackFallbackAndQup1WasOn();
    TestFrontMidStepFaultsAndPreInit();
    TestStage2IspAndAeAwb();
    TestStockExposure();
    TestOsMappedCapture();
    TestManagedCameraGpio();
    TestMultiResolutionAndContrastAf();

    printf("UKE_CAMERA_HOST_TEST checks=%u failures=%u\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("UKE_CAMERA_HOST_TEST=PASS (%u assertions)\n", g_checks);
        return 0;
    }
    printf("UKE_CAMERA_HOST_TEST=FAIL\n");
    return 1;
}
