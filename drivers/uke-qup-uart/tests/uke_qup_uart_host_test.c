// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "uke_qup_uart_hw.h"

static int g_AssertCount = 0;

#define CHECK(expr)                                                                 \
    do {                                                                            \
        if (!(expr)) {                                                              \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
            return 1;                                                               \
        }                                                                           \
        g_AssertCount++;                                                            \
    } while (0)

static int TestControllerLookups(void)
{
    UKE_UART_HW_CONFIG cfg;
    UKE_UART_WRAP_CLOCK_SPEC wrap;

    memset(&cfg, 0, sizeof(cfg));
    CHECK(UkeUartLookupConfig(UKE_UART_UAR6_BASE_PHYS, &cfg) == UKE_TRUE);
    CHECK(cfg.WrapVoteRegOffset == 0x52008U);
    CHECK(cfg.WrapVoteMask == ((1U << 18) | (1U << 19) | (1U << 20) | (1U << 21) | (1U << 27)));
    CHECK(cfg.SeCmdRcgrOffset == 0x18500U);
    CHECK(cfg.SeBranchHaltOffset == 0x184F4U);
    CHECK(cfg.HasFlowPins == UKE_FALSE);
    CHECK(cfg.IsConsoleUart == UKE_TRUE);
    CHECK(cfg.PinCount == 2U);
    CHECK(cfg.Pins[0].Pin == 22U && cfg.Pins[0].Func == 1U);
    CHECK(cfg.Pins[1].Pin == 23U && cfg.Pins[1].Func == 1U);
    CHECK(UkeUartBuildTlmmPinConfig(&cfg.Pins[0]) == 0x00000004U);
    CHECK(UkeUartBuildTlmmPinConfig(&cfg.Pins[1]) == 0x00000004U);
    CHECK(UkeUartBuildTlmmCtl(0xABCD03FFU, &cfg.Pins[0]) == 0xABCD0004U);
    CHECK(UkeUartBuildTlmmCtl(0x12340000U, &cfg.Pins[1]) == 0x12340004U);

    memset(&wrap, 0, sizeof(wrap));
    CHECK(UkeUartGetWrapClockSpec(UKE_UART_UAR6_BASE_PHYS, &wrap) == UKE_TRUE);
    CHECK(wrap.MAhbCbcrOffset == UKE_GCC_QUPV3_WRAP0_M_AHB_CBCR);
    CHECK(wrap.SAhbCbcrOffset == UKE_GCC_QUPV3_WRAP0_S_AHB_CBCR);
    CHECK(wrap.CoreCbcrOffset == UKE_GCC_QUPV3_WRAP0_CORE_CBCR);
    CHECK(wrap.Core2xCbcrOffset == UKE_GCC_QUPV3_WRAP0_CORE_2X_CBCR);

    CHECK(UkeUartIsBranchClockReady(0x00004000U, UKE_FALSE) == UKE_TRUE);
    CHECK(UkeUartIsBranchClockReady(0x80004000U, UKE_FALSE) == UKE_FALSE);
    CHECK(UkeUartIsBranchClockReady(0x80000002U, UKE_FALSE) == UKE_FALSE);
    CHECK(UkeUartIsBranchClockReady(0x80000002U, UKE_TRUE) == UKE_TRUE);

    memset(&cfg, 0, sizeof(cfg));
    CHECK(UkeUartLookupConfig(UKE_UART_BT_BASE_PHYS, &cfg) == UKE_TRUE);
    CHECK(cfg.WrapVoteRegOffset == 0x52010U);
    CHECK(cfg.WrapVoteMask == ((1U << 0) | (1U << 1) | (1U << 2) | (1U << 3) | (1U << 6)));
    CHECK(cfg.SeCmdRcgrOffset == 0x1E280U);
    CHECK(cfg.SeBranchHaltOffset == 0x1E274U);
    CHECK(cfg.HasFlowPins == UKE_TRUE);
    CHECK(cfg.IsConsoleUart == UKE_FALSE);
    CHECK(cfg.PinCount == 4U);
    CHECK(cfg.Pins[0].Pin == 40U && cfg.Pins[1].Pin == 41U && cfg.Pins[2].Pin == 42U && cfg.Pins[3].Pin == 43U);

    CHECK(UkeUartGetWrapClockSpec(UKE_UART_BT_BASE_PHYS, &wrap) == UKE_TRUE);
    CHECK(wrap.MAhbCbcrOffset == UKE_GCC_QUPV3_WRAP1_M_AHB_CBCR);
    CHECK(wrap.SAhbCbcrOffset == UKE_GCC_QUPV3_WRAP1_S_AHB_CBCR);
    CHECK(wrap.CoreCbcrOffset == UKE_GCC_QUPV3_WRAP1_CORE_CBCR);
    CHECK(wrap.Core2xCbcrOffset == UKE_GCC_QUPV3_WRAP1_CORE_2X_CBCR);

    CHECK(UkeUartLookupConfig(0x00A8C000ULL, &cfg) == UKE_FALSE);
    CHECK(UkeUartGetWrapClockSpec(0x00A8C000ULL, &wrap) == UKE_FALSE);
    CHECK(UkeUartLookupConfig(UKE_UART_UAR6_BASE_PHYS, NULL) == UKE_FALSE);
    CHECK(UKE_SE_IRQ_EN_MS_ONLY == 0x0000000CU);
    CHECK(UKE_SE_HW_PARAM_FIFO_DEPTH_MASK == 0x000000FFU);
    return 0;
}

static int TestPacking8Bit(void)
{
    uke_u32 cfg0 = 0U;
    uke_u32 cfg1 = 0U;

    /* UART LSB-first 8-bit x 4 packing (verified HSUartDxe 0x222c..0x2284 & geni_se_config_packing) */
    UkeUartBuildPacking8Bit(UKE_FALSE, &cfg0, &cfg1);
    CHECK(cfg0 == 0x0004380EU);
    CHECK(cfg1 == 0x000C3E0EU);

    /* MSB-first 8-bit x 4 packing (matches SPI/I2C cross-check) */
    UkeUartBuildPacking8Bit(UKE_TRUE, &cfg0, &cfg1);
    CHECK(cfg0 == 0x0007F8FEU);
    CHECK(cfg1 == 0x000FFEFEU);
    return 0;
}

static int TestClockAndBaudPlans(void)
{
    UKE_UART_CLOCK_PLAN plan;
    uke_u32 serClkCfg = 0U;

    CHECK(UkeUartPlanBaudClock(115200U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 7372800U);
    CHECK(plan.SerClkDiv == 4U);
    CHECK(plan.SerClkCfg == 0x00000041U);
    CHECK(plan.ActualBaud == 115200U);
    CHECK(UkeUartEstimateFreqFromRcg(plan.CfgRcgr, plan.MVal, plan.NVal) == 7372800U);

    CHECK(UkeUartPlanBaudClock(9600U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 7372800U);
    CHECK(plan.SerClkDiv == 48U);
    CHECK(plan.SerClkCfg == ((48U << 4) | 1U));
    CHECK(plan.ActualBaud == 9600U);

    CHECK(UkeUartPlanBaudClock(921600U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 14745600U);
    CHECK(plan.SerClkDiv == 1U);
    CHECK(plan.SerClkCfg == 0x00000011U);
    CHECK(plan.ActualBaud == 921600U);
    CHECK(UkeUartEstimateFreqFromRcg(plan.CfgRcgr, plan.MVal, plan.NVal) == 14745600U);

    CHECK(UkeUartPlanBaudClock(3000000U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 48000000U);
    CHECK(plan.SerClkDiv == 1U);
    CHECK(plan.ActualBaud == 3000000U);
    CHECK(UkeUartEstimateFreqFromRcg(plan.CfgRcgr, plan.MVal, plan.NVal) == 48000000U);

    CHECK(UkeUartPlanBaudClock(4000000U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 64000000U);
    CHECK(plan.SerClkDiv == 1U);
    CHECK(plan.ActualBaud == 4000000U);

    CHECK(UkeUartPlanBaudClock(1200000U, &plan) == UKE_TRUE);
    CHECK(plan.RcgFreqHz == 19200000U);
    CHECK(plan.SerClkDiv == 1U);
    CHECK(plan.ActualBaud == 1200000U);
    CHECK(UkeUartEstimateFreqFromRcg(plan.CfgRcgr, plan.MVal, plan.NVal) == 19200000U);

    CHECK(UkeUartComputeDivForSourceClock(7372800U, 115200U, &serClkCfg) == 4U);
    CHECK(serClkCfg == 0x00000041U);
    CHECK(UkeUartComputeDivForSourceClock(0U, 115200U, &serClkCfg) == 0U);
    /* Verify RCG2 hidDiv=0 bypass and HW_CLK_CTRL_MODE bit20 tolerance */
    CHECK(UkeUartEstimateFreqFromRcg(0x00000000U, 0U, 0U) == 19200000U);
    CHECK(UkeUartEstimateFreqFromRcg(UKE_RCG2_CFG_HW_CLK_CTRL | (2U << 12) | (6U << 8) | 0U, 384U, (uke_u32)(~(15625U - 384U)) & 0xFFFFU) == 7372800U);
    {
        /* Realistic ftbl_gcc_qupv3_wrap0_s3_clk_src DFS slot table (7.3728M, 14.7456M, 19.2M, 29.4912M, 48M, 64M, 80M, 96M) */
        const uke_u32 dfsCfg[UKE_RCG2_DFS_SLOTS] = {
            (2U << 12) | (6U << 8) | 1U, /* 0: 7.3728 MHz */
            (2U << 12) | (6U << 8) | 1U, /* 1: 14.7456 MHz */
            0x00000000U,                 /* 2: 19.2 MHz (BI_TCXO bypass) */
            (2U << 12) | (6U << 8) | 1U, /* 3: 29.4912 MHz */
            (2U << 12) | (6U << 8) | 1U, /* 4: 48 MHz */
            (2U << 12) | (6U << 8) | 1U, /* 5: 64 MHz */
            (2U << 12) | (6U << 8) | 1U, /* 6: 80 MHz */
            (2U << 12) | (6U << 8) | 1U  /* 7: 96 MHz */
        };
        const uke_u32 dfsM[UKE_RCG2_DFS_SLOTS] = { 384U, 768U, 0U, 1536U, 4U, 16U, 4U, 8U };
        const uke_u32 dfsN[UKE_RCG2_DFS_SLOTS] = {
            (uke_u32)(~(15625U - 384U)) & 0xFFFFU,
            (uke_u32)(~(15625U - 768U)) & 0xFFFFU,
            0U,
            (uke_u32)(~(15625U - 1536U)) & 0xFFFFU,
            (uke_u32)(~(25U - 4U)) & 0xFFFFU,
            (uke_u32)(~(75U - 16U)) & 0xFFFFU,
            (uke_u32)(~(15U - 4U)) & 0xFFFFU,
            (uke_u32)(~(25U - 8U)) & 0xFFFFU
        };
        UKE_UART_DFS_SLOT_SELECT sel;

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 115200U, &sel) == UKE_TRUE);
        CHECK(sel.Slot == 0U && sel.CoreHz == 7372800U && sel.SerClkDiv == 4U && sel.SerClkCfg == 0x41U && sel.ActualBaud == 115200U);

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 921600U, &sel) == UKE_TRUE);
        CHECK(sel.Slot == 1U && sel.CoreHz == 14745600U && sel.SerClkDiv == 1U && sel.SerClkCfg == 0x11U && sel.ActualBaud == 921600U);

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 1200000U, &sel) == UKE_TRUE);
        CHECK(sel.Slot == 2U && sel.CoreHz == 19200000U && sel.SerClkDiv == 1U && sel.SerClkCfg == 0x11U && sel.ActualBaud == 1200000U);

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 3000000U, &sel) == UKE_TRUE);
        CHECK(sel.Slot == 4U && sel.CoreHz == 48000000U && sel.SerClkDiv == 1U && sel.SerClkCfg == 0x11U && sel.ActualBaud == 3000000U);

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 4000000U, &sel) == UKE_TRUE);
        CHECK(sel.Slot == 5U && sel.CoreHz == 64000000U && sel.SerClkDiv == 1U && sel.SerClkCfg == 0x11U && sel.ActualBaud == 4000000U);

        CHECK(UkeUartSelectDfsSlot(dfsCfg, dfsM, dfsN, 50U, &sel) == UKE_FALSE);
        CHECK(UkeUartSelectDfsSlot(NULL, dfsM, dfsN, 115200U, &sel) == UKE_FALSE);
    }
    CHECK(UkeUartPlanBaudClock(50U, &plan) == UKE_FALSE);
    CHECK(UkeUartPlanBaudClock(5000000U, &plan) == UKE_FALSE);
    return 0;
}

static int TestLineControlRegs(void)
{
    UKE_UART_LINE_CONFIG cfg;
    UKE_UART_REG_FRAME regs;

    cfg.BaudRate = 115200U;
    cfg.DataBits = 8U;
    cfg.StopBits = UKE_UART_STOP_1;
    cfg.Parity = UKE_UART_PARITY_NONE;
    cfg.CtsFlowControl = UKE_FALSE;
    cfg.Loopback = UKE_FALSE;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    CHECK(regs.TxTransCfg == UKE_UART_TX_CTS_MASK);
    CHECK(regs.RxTransCfg == 0U);
    CHECK(regs.TxParityCfg == 0U);
    CHECK(regs.RxParityCfg == 0U);
    CHECK(regs.TxWordLen == 8U);
    CHECK(regs.RxWordLen == 8U);
    CHECK(regs.TxStopBitLen == 0U);
    CHECK(regs.LoopbackCfg == 0U);

    cfg.DataBits = 7U;
    cfg.StopBits = UKE_UART_STOP_2;
    cfg.Parity = UKE_UART_PARITY_EVEN;
    cfg.CtsFlowControl = UKE_TRUE;
    cfg.Loopback = UKE_TRUE;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    CHECK(regs.TxTransCfg == UKE_UART_TX_PARITY_EN);
    CHECK(regs.RxTransCfg == UKE_UART_RX_PARITY_EN);
    CHECK(regs.TxParityCfg == 1U && regs.RxParityCfg == 1U);
    CHECK(regs.TxWordLen == 7U && regs.RxWordLen == 7U);
    CHECK(regs.TxStopBitLen == 2U);
    CHECK(regs.LoopbackCfg == 3U);

    cfg.Parity = UKE_UART_PARITY_ODD;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    CHECK(regs.TxParityCfg == 3U && regs.RxParityCfg == 3U);

    cfg.Parity = UKE_UART_PARITY_SPACE;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    CHECK(regs.TxParityCfg == 5U && regs.RxParityCfg == 5U);

    cfg.Parity = UKE_UART_PARITY_MARK;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    CHECK(regs.TxParityCfg == 7U && regs.RxParityCfg == 7U);

    /* Invalid stop/data bit combinations must fail cleanly */
    cfg.DataBits = 8U;
    cfg.StopBits = UKE_UART_STOP_1_5;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_FALSE);
    cfg.DataBits = 5U;
    cfg.StopBits = UKE_UART_STOP_1_5;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_TRUE);
    cfg.StopBits = UKE_UART_STOP_2;
    CHECK(UkeUartBuildLineRegs(&cfg, &regs) == UKE_FALSE);

    CHECK(UkeUartComputeRxWatermark(16U, UKE_TRUE) == 2U);
    CHECK(UkeUartComputeRxWatermark(16U, UKE_FALSE) == 8U);
    CHECK(UkeUartComputeRfrWatermark(16U) == 12U);
    return 0;
}

static int TestFifoPackingAndUnpacking(void)
{
    const uke_u8 txBytes[6] = { 'H', 'e', 'l', 'l', 'o', '!' };
    uke_u8 rxBytes[4] = { 0 };
    uke_u32 w0;
    uke_u32 w1;

    w0 = UkeUartPackTxWord(txBytes, 4U);
    w1 = UkeUartPackTxWord(txBytes + 4, 2U);
    CHECK(w0 == 0x6C6C6548U);
    CHECK(w1 == 0x0000216FU);

    /* 0 words -> 0 bytes */
    CHECK(UkeUartDecodeRxFifoBytes(0U) == 0U);
    /* 3 full words -> 12 bytes */
    CHECK(UkeUartDecodeRxFifoBytes(3U) == 12U);
    /* 3 words, partial=1, last_valid=2 -> 10 bytes */
    CHECK(UkeUartDecodeRxFifoBytes(UKE_RX_FIFO_LAST_PARTIAL | (2U << 28) | 3U) == 10U);
    /* 1 word, partial=1, last_valid=1 -> 1 byte */
    CHECK(UkeUartDecodeRxFifoBytes(UKE_RX_FIFO_LAST_PARTIAL | (1U << 28) | 1U) == 1U);

    UkeUartExtractFifoWord(w0, 4U, rxBytes);
    CHECK(rxBytes[0] == 'H' && rxBytes[1] == 'e' && rxBytes[2] == 'l' && rxBytes[3] == 'l');
    return 0;
}

int main(void)
{
    if (TestControllerLookups() != 0 ||
        TestPacking8Bit() != 0 ||
        TestClockAndBaudPlans() != 0 ||
        TestLineControlRegs() != 0 ||
        TestFifoPackingAndUnpacking() != 0) {
        return 1;
    }

    printf("UKE_QUP_UART_HOST_TEST=PASS (%d assertions passed)\n", g_AssertCount);
    return 0;
}
