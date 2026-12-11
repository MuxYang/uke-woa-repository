// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "uke_usb_phy_hw.h"
#include "uke_usb_phy_ioctl.h"

static unsigned int g_Checks = 0U;

#define CHECK(cond) do { \
    g_Checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void TestSmmuGeometryAndSid40(void)
{
    uke_u32 numSmrg = 0U, numCb = 0U, pageSize = 0U, globalSize = 0U;

    /* Real SM7675 apps_smmu IDR0/IDR1 values observed on Pad 7: numSmrg=0x80 (128), numCb=0x47 (71), 4 KiB pages, numPageEndx=4 */
    CHECK(UkeUsbSmmuDecodeGeometry(0x18800080U, 0x40000047U, &numSmrg, &numCb, &pageSize, &globalSize) == 1);
    CHECK(numSmrg == 128U);
    CHECK(numCb == 71U);
    CHECK(pageSize == 4096U);
    CHECK(globalSize == (32U * 4096U));

    /* 64 KiB page variant */
    CHECK(UkeUsbSmmuDecodeGeometry(0x00000040U, 0xA0000020U, &numSmrg, &numCb, &pageSize, &globalSize) == 1);
    CHECK(pageSize == 65536U);
    CHECK(globalSize == (8U * 65536U));

    /* Invalid / bus-faulted IDRs */
    CHECK(UkeUsbSmmuDecodeGeometry(0U, 0x40000047U, &numSmrg, &numCb, &pageSize, &globalSize) == 0);
    CHECK(UkeUsbSmmuDecodeGeometry(0xFFFFFFFFU, 0x40000047U, &numSmrg, &numCb, &pageSize, &globalSize) == 0);
    CHECK(UkeUsbSmmuDecodeGeometry(0x18800000U, 0x40000047U, &numSmrg, &numCb, &pageSize, &globalSize) == 0);

    /* SID 0x40 SMR + Bank 70 S2CR encoding */
    CHECK(UkeUsbSmmuBuildSmr(UKE_USB_SMMU_SID) == 0x80000040U);
    CHECK(UkeUsbSmmuBuildS2crTranslate(70U) == 0x00000046U);
}

static void TestSpmiAndEusb2Repeater(void)
{
    const UKE_USB_REG_PAIR8 *hostTbl;
    const UKE_USB_REG_PAIR8 *devTbl;
    uke_u32 hostCount = 0U, devCount = 0U;
    uke_u32 i;

    /* PPID decode for PM7550BA (SID 7, Periph 0xFD -> 0x7FD) */
    CHECK(UkeUsbSpmiDecodePpid(0x0007FD00U) == UKE_USB_EUSB2_PPID);
    CHECK(UkeUsbSpmiDecodePpid(0xFFF7FDFFU) == 0x07FDU);

    /* Command encoding: EXT_READL (1) / EXT_WRITEL (0) */
    CHECK(UkeUsbSpmiBuildCmd(UKE_USB_SPMI_OP_EXT_READL, 0x08U, 1U) == ((1U << 27U) | (0x08U << 4U)));
    CHECK(UkeUsbSpmiBuildCmd(UKE_USB_SPMI_OP_EXT_WRITEL, 0x46U, 1U) == (0x46U << 4U));
    CHECK(UkeUsbSpmiBuildCmd(UKE_USB_SPMI_OP_EXT_READL, 0x50U, 4U) == ((1U << 27U) | (0x50U << 4U) | 3U));

    /* Observer & Channel offsets */
    CHECK(UkeUsbSpmiObsOffset(0U, 10U) == (10U * 0x20U));
    CHECK(UkeUsbSpmiObsOffset(1U, 10U) == (0x8000U + 10U * 0x20U));
    CHECK(UkeUsbSpmiChnlOffset(10U) == (10U * 0x1000U));

    /* Tuning tables match uke-cliffs7-board.dts eusb2-repeater@fd00 */
    hostTbl = UkeUsbGetEusb2TuneTable(1, &hostCount);
    devTbl = UkeUsbGetEusb2TuneTable(0, &devCount);
    CHECK(hostCount == 12U);
    CHECK(devCount == 12U);
    for (i = 0U; i < 12U; ++i) {
        CHECK(hostTbl[i].Offset == (uke_u8)(0x50U + i));
        CHECK(devTbl[i].Offset == (uke_u8)(0x50U + i));
    }
    CHECK(hostTbl[1].Value == 0x08U); /* 0x51 host */
    CHECK(devTbl[1].Value == 0x0CU);  /* 0x51 dev */
    CHECK(hostTbl[2].Value == 0x05U); /* 0x52 host */
    CHECK(hostTbl[5].Value == 0x01U); /* 0x55 host */
    CHECK(hostTbl[7].Value == 0x06U); /* 0x57 host */
    CHECK(hostTbl[11].Value == 0x02U); /* 0x5B host */
}

static void TestWcd939xSwitchSequence(void)
{
    const UKE_USB_WCD_RMW_OP *seq;
    uke_u32 count = 0U;
    uke_u32 i;
    int sawSwEn = 0, sawSwSel0 = 0, sawEqBw = 0;

    CHECK(UkeUsbWcdPageOf(UKE_USB_WCD939X_REG_CHIP_ID1) == 0x04U);
    CHECK(UkeUsbWcdOffsetOf(UKE_USB_WCD939X_REG_CHIP_ID1) == 0x39U);
    CHECK(UkeUsbWcdPageOf(0x0025U) == 0x00U);
    CHECK(UkeUsbWcdOffsetOf(0x0025U) == 0x25U);

    seq = UkeUsbGetWcdHostSwitchSeq(&count);
    CHECK(count == 11U);
    for (i = 0U; i < count; ++i) {
        CHECK(seq[i].Mask != 0U);
        CHECK((seq[i].Value & (uke_u8)(~seq[i].Mask)) == 0U);
        if (seq[i].Reg == UKE_USB_WCD939X_REG_SW_EN && seq[i].Value == 0x98U) {
            sawSwEn = 1;
        }
        if (seq[i].Reg == UKE_USB_WCD939X_REG_SW_SEL0 && seq[i].Value == 0x14U) {
            sawSwSel0 = 1;
        }
        if (seq[i].Reg == UKE_USB_WCD939X_REG_EQ1 && seq[i].Mask == 0x78U && seq[i].Value == 0x40U) {
            sawEqBw = 1;
        }
    }
    CHECK(sawSwEn == 1);
    CHECK(sawSwSel0 == 1);
    CHECK(sawEqBw == 1);
}

static void TestQmpInitTableAndPortScDecode(void)
{
    const UKE_USB_REG_PAIR16 *qmp;
    uke_u32 qmpCount = 0U;
    uke_u32 i;
    UKE_USB_PORTSC_INFO info;

    qmp = UkeUsbGetQmpInitSeq(&qmpCount);
    CHECK(qmpCount == 167U);
    CHECK(qmp[0].Offset == 0x1000U && qmp[0].Value == 0xC0U);
    CHECK(qmp[166].Offset == 0x1D6CU && qmp[166].Value == 0x16U);
    for (i = 0U; i < qmpCount; ++i) {
        CHECK(qmp[i].Offset < UKE_USB_QMP_PHY_SPAN);
        CHECK((qmp[i].Offset & 0x03U) == 0U);
    }

    /* Decode powered RxDetect (0x000002A0): PP=1, PLS=5, CCS=0 */
    UkeUsbDecodePortSc(0x000002A0U, &info);
    CHECK(info.Connected == 0U);
    CHECK(info.Enabled == 0U);
    CHECK(info.PortPower == 1U);
    CHECK(info.LinkState == 5U);
    CHECK(info.Speed == 0U);

    /* Decode active High-Speed device (CCS=1, PED=1, PP=1, PLS=0, Speed=3 -> 0x00000E03) */
    UkeUsbDecodePortSc(0x00000E03U, &info);
    CHECK(info.Connected == 1U);
    CHECK(info.Enabled == 1U);
    CHECK(info.PortPower == 1U);
    CHECK(info.LinkState == 0U);
    CHECK(info.Speed == 3U);

    /* Decode SuperSpeed device (Speed=4 -> 0x00001203) */
    UkeUsbDecodePortSc(0x00001203U, &info);
    CHECK(info.Speed == 4U);

    /* Decode DWC3 GCTL role */
    CHECK(UkeUsbDecodeDwc3Role(0x30C11005U) == 1U); /* Host */
    CHECK(UkeUsbDecodeDwc3Role(0x30C12005U) == 2U); /* Device */

    /* Fixed IOCTL struct size sanity */
    CHECK(sizeof(UKE_USB_PHY_STATUS) == (35U * sizeof(unsigned int)));
}

static void TestDwc3HostQuirkEvaluation(void)
{
    UKE_USB_DWC3_QUIRK_EVAL eval;

    /* Clean SM7675 host configuration should require zero updates. */
    UkeUsbEvalDwc3HostQuirks(
        0x00000000U,
        0x30C11005U,
        0x00000400U,
        0x08000400U,
        0x00000000U,
        &eval
    );
    CHECK(eval.NeedsUpdateMask == 0U);
    CHECK(eval.TargetGrxThrCfg == 0U);
    CHECK(eval.TargetGctl == 0x30C11005U);
    CHECK(eval.TargetGusb2PhyCfg == 0x00000400U);
    CHECK(eval.TargetGusb3PipeCtl == 0x08000400U);

    /* Post-HCRST drift: GRXTHRCFG=0x04F30000, SUSPHY/ENBLSLPM set, DSBLCLKGTNG cleared, QIMK non-zero. */
    UkeUsbEvalDwc3HostQuirks(
        0x04F30000U,
        0x30C12000U,
        0x00000540U,
        0x00000000U,
        0x0000003FU,
        &eval
    );
    CHECK(eval.NeedsUpdateMask == (UKE_USB_QUIRK_DRIFT_GRXTHRCFG |
                                   UKE_USB_QUIRK_DRIFT_GCTL |
                                   UKE_USB_QUIRK_DRIFT_GUSB2PHYCFG |
                                   UKE_USB_QUIRK_DRIFT_GUSB3PIPECTL |
                                   UKE_USB_QUIRK_DRIFT_QSCRATCH_MASK));
    CHECK(eval.TargetGrxThrCfg == 0U);
    CHECK(eval.TargetGctl == 0x30C11005U);
    CHECK(eval.TargetGusb2PhyCfg == 0x00000400U);
    CHECK(eval.TargetGusb3PipeCtl == 0x08000400U);
    CHECK(eval.TargetQscratchPwrMask == 0U);

    /* Dead/unclocked core reads must not trigger register writes. */
    UkeUsbEvalDwc3HostQuirks(0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, &eval);
    CHECK(eval.NeedsUpdateMask == 0U);

    /* GCC USB30_PRIM GDSC / MASTER_CBCR clock-gate validation (matches SM7675 live values) */
    CHECK(UkeUsbIsDwc3Clocked(0xF822F800U, 0x0002022AU) == 1);
    CHECK(UkeUsbIsDwc3Clocked(0x0022F800U, 0x0002022AU) == 0); /* PWR_ON=0 */
    CHECK(UkeUsbIsDwc3Clocked(0xF822F801U, 0x0002022AU) == 0); /* SW_COLLAPSE=1 */
    CHECK(UkeUsbIsDwc3Clocked(0xF822F800U, 0x8002022AU) == 0); /* CLK_OFF=1 */
    CHECK(UkeUsbIsDwc3Clocked(0xFFFFFFFFU, 0xFFFFFFFFU) == 0);

    /* Type-C CC orientation -> QMP TYPEC_CTRL mapping (matches SM7675 Pad 7 SCPQ_TYPEC 0x0B) */
    {
        uke_u32 target = 0U;
        CHECK(UkeUsbEvalTypecOrientation(0xA9U, 0x02020202U, &target) == 0); /* CC1 already active */
        CHECK(target == 0x02U);
        CHECK(UkeUsbEvalTypecOrientation(0x2BU, 0x02020202U, &target) == 1); /* CC2 needs flip */
        CHECK(target == 0x03U);
        CHECK(UkeUsbEvalTypecOrientation(0x2BU, 0x03030303U, &target) == 0); /* CC2 already active */
        CHECK(UkeUsbEvalTypecOrientation(0xA9U, 0x03030303U, &target) == 1); /* Flip back to CC1 */
        CHECK(target == 0x02U);
        CHECK(UkeUsbEvalTypecOrientation(0x00U, 0x02020202U, &target) == 0); /* Detached: no switch */
        CHECK(UkeUsbEvalTypecOrientation(0x2BU, 0xFFFFFFFFU, &target) == 0); /* Unclocked guard */
    }

    /* WCD939x DP AUX switch status verification (reg 0x407 masked with 0xCC) */
    CHECK(UkeUsbWcdVerifyDpAuxStatus(0, 0x48U) == 1);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(0, 0x7BU) == 1);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(0, 0x84U) == 0);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(1, 0x84U) == 1);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(1, 0xB7U) == 1);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(1, 0x48U) == 0);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(-1, 0x00U) == 1);
    CHECK(UkeUsbWcdVerifyDpAuxStatus(2, 0x48U) == 0);

    /* SM7675 GIC-600 stuck-SPI 1/1/0 detection for USB xHCI GSIV 165 (bit 5 of word 5) */
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0x20U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 1);
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x10U, 0x20U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0); /* EINT=0 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2001U, 0x18U, 0x20U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0); /* INTE=0 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2004U, 0x19U, 0x20U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0); /* HCH=1 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0x00U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0); /* EN=0 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0x20U, 0x00U, 0x00U, UKE_USB_XHCI_GSIV) == 0); /* PEND=0 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0x20U, 0x20U, 0x20U, UKE_USB_XHCI_GSIV) == 0); /* ACT=1 */
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0x20U, 0x20U, 0x00U, 16U) == 0);                /* SGI/PPI */
    CHECK(UkeUsbIsXhciIrqWedged(0xFFFFFFFFU, 0x18U, 0x20U, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0);
    CHECK(UkeUsbIsXhciIrqWedged(0x2005U, 0x18U, 0xFFFFFFFFU, 0x20U, 0x00U, UKE_USB_XHCI_GSIV) == 0);
}

int main(void)
{
    TestSmmuGeometryAndSid40();
    TestSpmiAndEusb2Repeater();
    TestWcd939xSwitchSequence();
    TestQmpInitTableAndPortScDecode();
    TestDwc3HostQuirkEvaluation();
    printf("UKE_USB_PHY_HOST_TEST=PASS (%u assertions passed)\n", g_Checks);
    return 0;
}
