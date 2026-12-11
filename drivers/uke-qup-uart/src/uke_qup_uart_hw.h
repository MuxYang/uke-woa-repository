// SPDX-License-Identifier: MIT
#ifndef UKE_QUP_UART_HW_H
#define UKE_QUP_UART_HW_H

#ifdef UKE_KERNEL_BUILD
#include <sal.h>
#else
#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#ifndef _In_reads_
#define _In_reads_(n)
#endif
#ifndef _Out_writes_all_
#define _Out_writes_all_(n)
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned char       uke_u8;
typedef unsigned short      uke_u16;
typedef unsigned int        uke_u32;
typedef unsigned long long  uke_u64;
typedef int                 uke_bool;

#define UKE_TRUE  1
#define UKE_FALSE 0

/* SoC fixed bases (SM7675 / cliffs) */
#define UKE_GCC_PHYS_BASE           0x00100000ULL
#define UKE_TLMM_PHYS_BASE          0x0F100000ULL
#define UKE_TLMM_PIN_STRIDE         0x1000ULL
#define UKE_TLMM_CFG_OFFSET         0x0000ULL
#define UKE_TLMM_CFG_MASK           0x000003FFU

/* Known QUPv3 UART SE base addresses on Pad 7 (uke) */
#define UKE_UART_UAR6_BASE_PHYS     0x00A94000ULL /* ACPI\UKEU0006, QUPv3_0 SE5 (debug 2-wire) */
#define UKE_UART_BT_BASE_PHYS       0x00888000ULL /* QUPv3_1 SE2 (BT HSUART 4-wire) */
#define UKE_UART_SE_SPAN            0x00004000U

/* Common GENI SE + UART registers (verified msm_geni_serial.ko + HSUartDxe) */
#define UKE_GENI_FORCE_DEFAULT_REG  0x0020U
#define UKE_GENI_OUTPUT_CTRL        0x0024U
#define UKE_GENI_CGC_CTRL           0x0028U
#define UKE_GENI_STATUS             0x0040U
#define UKE_GENI_SER_M_CLK_CFG      0x0048U
#define UKE_GENI_SER_S_CLK_CFG      0x004CU
#define UKE_GENI_DMA_IF_EN_RO       0x0064U
#define UKE_GENI_FW_REVISION_RO     0x0068U
#define UKE_GENI_CLK_SEL            0x007CU

#define UKE_UART_LOOPBACK_CFG       0x022CU
#define UKE_UART_IO_MACRO_CTRL      0x0240U
#define UKE_GENI_BYTE_GRANULARITY   0x0254U
#define UKE_GENI_DMA_MODE_EN        0x0258U
#define UKE_UART_TX_TRANS_CFG       0x025CU
#define UKE_GENI_TX_PACKING_CFG0    0x0260U
#define UKE_GENI_TX_PACKING_CFG1    0x0264U
#define UKE_UART_TX_WORD_LEN        0x0268U
#define UKE_UART_TX_STOP_BIT_LEN    0x026CU
#define UKE_UART_TX_TRANS_LEN       0x0270U
#define UKE_UART_RX_TRANS_CFG       0x0280U
#define UKE_GENI_RX_PACKING_CFG0    0x0284U
#define UKE_GENI_RX_PACKING_CFG1    0x0288U
#define UKE_UART_RX_WORD_LEN        0x028CU
#define UKE_UART_RX_STALE_CNT       0x0294U
#define UKE_UART_TX_PARITY_CFG      0x02A4U
#define UKE_UART_RX_PARITY_CFG      0x02A8U
#define UKE_UART_MANUAL_RFR         0x02ACU

#define UKE_GENI_M_CMD0             0x0600U
#define UKE_GENI_M_CMD_CTRL         0x0604U
#define UKE_GENI_M_IRQ_STATUS       0x0610U
#define UKE_GENI_M_IRQ_EN           0x0614U
#define UKE_GENI_M_IRQ_CLEAR        0x0618U
#define UKE_GENI_S_CMD0             0x0630U
#define UKE_GENI_S_CMD_CTRL         0x0634U
#define UKE_GENI_S_IRQ_STATUS       0x0640U
#define UKE_GENI_S_IRQ_EN           0x0644U
#define UKE_GENI_S_IRQ_CLEAR        0x0648U

#define UKE_GENI_TX_FIFO0           0x0700U
#define UKE_GENI_RX_FIFO0           0x0780U
#define UKE_GENI_TX_FIFO_STATUS     0x0800U
#define UKE_GENI_RX_FIFO_STATUS     0x0804U
#define UKE_GENI_TX_WATERMARK       0x080CU
#define UKE_GENI_RX_WATERMARK       0x0810U
#define UKE_GENI_RX_RFR_WATERMARK   0x0814U
#define UKE_GENI_IOS                0x0908U

#define UKE_SE_DMA_TX_IRQ_STAT      0x0C40U
#define UKE_SE_DMA_TX_IRQ_CLR       0x0C44U
#define UKE_SE_DMA_TX_IRQ_EN        0x0C48U
#define UKE_SE_DMA_TX_IRQ_EN_SET    0x0C4CU
#define UKE_SE_DMA_TX_IRQ_EN_CLR    0x0C50U
#define UKE_SE_DMA_TX_FSM_RST       0x0C58U
#define UKE_SE_DMA_RX_IRQ_STAT      0x0D40U
#define UKE_SE_DMA_RX_IRQ_CLR       0x0D44U
#define UKE_SE_DMA_RX_IRQ_EN        0x0D48U
#define UKE_SE_DMA_RX_IRQ_EN_SET    0x0D4CU
#define UKE_SE_DMA_RX_IRQ_EN_CLR    0x0D50U
#define UKE_SE_DMA_RX_FSM_RST       0x0D58U

#define UKE_SE_GSI_EVENT_EN         0x0E18U
#define UKE_SE_IRQ_EN               0x0E1CU
#define UKE_SE_HW_PARAM_0           0x0E24U
#define UKE_SE_HW_PARAM_1           0x0E28U
#define UKE_SE_DMA_GENERAL_CFG      0x0E30U

/* Register bitfields */
#define UKE_GENI_CGC_CTRL_DEFAULT       0x0000007FU
#define UKE_GENI_OUTPUT_CTRL_DEFAULT    0x0000007FU
#define UKE_SE_DMA_GENERAL_CFG_DEFAULT  0x0000000FU
#define UKE_SE_DMA_RESET_DONE           (1U << 3)
#define UKE_SE_HW_PARAM_FIFO_DEPTH_MASK 0x000000FFU
#define UKE_GENI_M_ACTIVE           (1U << 0)
#define UKE_GENI_S_ACTIVE           (1U << 12)
#define UKE_SER_CLK_EN              (1U << 0)
#define UKE_SER_CLK_DIV_SHIFT       4U
#define UKE_GENI_HW_PROTO_UART      2U

#define UKE_UART_IO_MACRO_DEFAULT   0x431CU
#define UKE_UART_RX_STALE_DEFAULT   0x00A0U
#define UKE_UART_OVERSAMPLING       16U
#define UKE_UART_DEFAULT_BAUD       115200U
#define UKE_UART_TX_WM_WORDS        2U

#define UKE_UART_TX_PARITY_EN       (1U << 0)
#define UKE_UART_TX_CTS_MASK        (1U << 1)
#define UKE_UART_RX_PARITY_EN       (1U << 4)

#define UKE_UART_RFR_ASSERT         0x00000000U
#define UKE_UART_RFR_DEASSERT       0x80000002U

#define UKE_GENI_IOS_CTS_N          (1U << 1)

/* Master / Secondary command words & control bits */
#define UKE_UART_M_CMD_START_TX     0x08000000U
#define UKE_UART_M_CMD_START_BREAK  0x20000000U
#define UKE_UART_M_CMD_STOP_BREAK   0x28000000U
#define UKE_UART_S_CMD_START_RX     0x080000E0U

#define UKE_CMD_CTRL_CANCEL         (1U << 2)
#define UKE_CMD_CTRL_ABORT          (1U << 1)

/* IRQ bits */
#define UKE_M_IRQ_CMD_DONE          (1U << 0)
#define UKE_M_IRQ_CMD_OVERRUN       (1U << 1)
#define UKE_M_IRQ_ILLEGAL_CMD       (1U << 2)
#define UKE_M_IRQ_CMD_FAILURE       (1U << 3)
#define UKE_M_IRQ_CMD_CANCEL        (1U << 4)
#define UKE_M_IRQ_CMD_ABORT         (1U << 5)
#define UKE_M_IRQ_TX_FIFO_WM        (1U << 30)
#define UKE_M_IRQ_ERR_MASK          (UKE_M_IRQ_CMD_OVERRUN | UKE_M_IRQ_ILLEGAL_CMD | UKE_M_IRQ_CMD_FAILURE)
#define UKE_M_IRQ_DEFAULT_EN        (UKE_M_IRQ_CMD_DONE | UKE_M_IRQ_ERR_MASK | UKE_M_IRQ_CMD_CANCEL | UKE_M_IRQ_CMD_ABORT)

#define UKE_S_IRQ_CMD_CANCEL        (1U << 4)
#define UKE_S_IRQ_CMD_ABORT         (1U << 5)
#define UKE_S_IRQ_GP0_PARITY        (1U << 9)
#define UKE_S_IRQ_GP1_FRAME         (1U << 10)
#define UKE_S_IRQ_GP2_BREAK         (1U << 11)
#define UKE_S_IRQ_GP3_OVERRUN       (1U << 12)
#define UKE_S_IRQ_RX_FIFO_WM        (1U << 26)
#define UKE_S_IRQ_RX_FIFO_LAST      (1U << 27)
#define UKE_S_IRQ_RX_DATA_MASK      (UKE_S_IRQ_RX_FIFO_WM | UKE_S_IRQ_RX_FIFO_LAST)
#define UKE_S_IRQ_ERR_MASK          (UKE_S_IRQ_GP0_PARITY | UKE_S_IRQ_GP1_FRAME | UKE_S_IRQ_GP2_BREAK | UKE_S_IRQ_GP3_OVERRUN)
#define UKE_S_IRQ_DEFAULT_EN        (UKE_S_IRQ_RX_DATA_MASK | UKE_S_IRQ_ERR_MASK | UKE_S_IRQ_CMD_CANCEL | UKE_S_IRQ_CMD_ABORT)

#define UKE_SE_IRQ_EN_MS_ONLY       0x0000000CU
#define UKE_SE_IRQ_EN_ALL           0x0000000FU

/* FIFO status masks */
#define UKE_FIFO_WC_MASK            0x01FFFFFFU
#define UKE_RX_FIFO_LAST_PARTIAL    0x80000000U
#define UKE_RX_FIFO_LAST_VALID_SHIFT 28U
#define UKE_RX_FIFO_LAST_VALID_MASK 0x7U

/* GCC RCG2 & wrapper branch clock offsets/constants (verified gcc-cliffs.c + clk-qcom.ko) */
#define UKE_RCG2_CMD_OFFSET         0x00U
#define UKE_RCG2_CFG_OFFSET         0x04U
#define UKE_RCG2_M_OFFSET           0x08U
#define UKE_RCG2_N_OFFSET           0x0CU
#define UKE_RCG2_D_OFFSET           0x10U
#define UKE_RCG2_DFS_CTRL_OFFSET    0x14U
#define UKE_RCG2_DFS_SLOTS          8U
#define UKE_RCG2_PERF_DFS_CFG_BASE  0x1CU
#define UKE_RCG2_PERF_DFS_M_BASE    0x5CU
#define UKE_RCG2_PERF_DFS_N_BASE    0x9CU
#define UKE_GENI_CLK_SEL_MASK       0x7U
#define UKE_RCG2_CMD_UPDATE         (1U << 0)
#define UKE_RCG2_DFS_EN             (1U << 0)
#define UKE_RCG2_CFG_HW_CLK_CTRL    (1U << 20)
#define UKE_RCG2_CFG_UPDATE_MASK    (UKE_RCG2_CFG_HW_CLK_CTRL | (0x3U << 12) | (0x7U << 8) | 0x1FU)
#define UKE_CLK_BRANCH_HALT_BIT     (1U << 31)
#define UKE_GCC_CBCR_CLK_OFF        0x80000000U
#define UKE_GCC_CBCR_HW_CTL         (1U << 1)
#define UKE_GCC_APCS_PLL_ENA_VOTE   0x00052020U
#define UKE_GCC_GPLL0_VOTE_BIT      (1U << 0)

#define UKE_GCC_QUPV3_WRAP0_M_AHB_CBCR      0x23000U
#define UKE_GCC_QUPV3_WRAP0_S_AHB_CBCR      0x23004U
#define UKE_GCC_QUPV3_WRAP0_CORE_CBCR       0x23008U
#define UKE_GCC_QUPV3_WRAP0_CORE_2X_CBCR    0x23018U

#define UKE_GCC_QUPV3_WRAP1_M_AHB_CBCR      0x23150U
#define UKE_GCC_QUPV3_WRAP1_S_AHB_CBCR      0x23154U
#define UKE_GCC_QUPV3_WRAP1_CORE_CBCR       0x23158U
#define UKE_GCC_QUPV3_WRAP1_CORE_2X_CBCR    0x23168U

/* Windows ntddser.h-compatible stop bit & parity values */
#define UKE_UART_STOP_1             0U
#define UKE_UART_STOP_1_5           1U
#define UKE_UART_STOP_2             2U

#define UKE_UART_PARITY_NONE        0U
#define UKE_UART_PARITY_ODD         1U
#define UKE_UART_PARITY_EVEN        2U
#define UKE_UART_PARITY_MARK        3U
#define UKE_UART_PARITY_SPACE       4U

#define UKE_UART_MAX_PINS           4U

typedef struct _UKE_UART_PIN_SPEC {
    uke_u16 Pin;
    uke_u8  Func;
    uke_u8  Pull;
    uke_u8  DriveIdx;
    uke_u8  OutputEnable;
} UKE_UART_PIN_SPEC;

typedef struct _UKE_UART_HW_CONFIG {
    uke_u64 SeBasePhys;
    uke_u32 WrapVoteRegOffset;
    uke_u32 WrapVoteMask;
    uke_u32 SeCmdRcgrOffset;
    uke_u32 SeBranchHaltOffset;
    uke_bool HasFlowPins;
    uke_bool IsConsoleUart;
    uke_u32 PinCount;
    UKE_UART_PIN_SPEC Pins[UKE_UART_MAX_PINS];
} UKE_UART_HW_CONFIG;

typedef struct _UKE_UART_WRAP_CLOCK_SPEC {
    uke_u32 MAhbCbcrOffset;
    uke_u32 SAhbCbcrOffset;
    uke_u32 CoreCbcrOffset;
    uke_u32 Core2xCbcrOffset;
} UKE_UART_WRAP_CLOCK_SPEC;

typedef struct _UKE_UART_RCG_ENTRY {
    uke_u32 FreqHz;
    uke_u8  SrcSel;
    uke_u8  PreDiv;
    uke_u16 M;
    uke_u16 N;
} UKE_UART_RCG_ENTRY;

typedef struct _UKE_UART_CLOCK_PLAN {
    uke_u32 BaudRate;
    uke_u32 ReqCoreHz;
    uke_u32 RcgFreqHz;
    uke_u32 CfgRcgr;
    uke_u32 MVal;
    uke_u32 NVal;
    uke_u32 DVal;
    uke_u32 SerClkDiv;
    uke_u32 SerClkCfg;
    uke_u32 ActualBaud;
} UKE_UART_CLOCK_PLAN;

typedef struct _UKE_UART_LINE_CONFIG {
    uke_u32 BaudRate;
    uke_u8  DataBits;      /* 5..8 */
    uke_u8  StopBits;      /* UKE_UART_STOP_* */
    uke_u8  Parity;        /* UKE_UART_PARITY_* */
    uke_bool CtsFlowControl;
    uke_bool Loopback;
} UKE_UART_LINE_CONFIG;

typedef struct _UKE_UART_REG_FRAME {
    uke_u32 TxTransCfg;
    uke_u32 RxTransCfg;
    uke_u32 TxParityCfg;
    uke_u32 RxParityCfg;
    uke_u32 TxWordLen;
    uke_u32 RxWordLen;
    uke_u32 TxStopBitLen;
    uke_u32 LoopbackCfg;
    uke_u32 TxPackingCfg0;
    uke_u32 TxPackingCfg1;
    uke_u32 RxPackingCfg0;
    uke_u32 RxPackingCfg1;
} UKE_UART_REG_FRAME;

uke_bool UkeUartLookupConfig(_In_ uke_u64 SeBasePhys, _Out_ UKE_UART_HW_CONFIG *OutCfg);

uke_bool UkeUartGetWrapClockSpec(_In_ uke_u64 SeBasePhys, _Out_ UKE_UART_WRAP_CLOCK_SPEC *OutSpec);

uke_bool UkeUartIsBranchClockReady(_In_ uke_u32 CbcrVal, _In_ uke_bool AllowHwCtl);

uke_u32 UkeUartBuildTlmmPinConfig(_In_ const UKE_UART_PIN_SPEC *PinSpec);

uke_u32 UkeUartBuildTlmmCtl(_In_ uke_u32 OldCtl, _In_ const UKE_UART_PIN_SPEC *PinSpec);

void UkeUartBuildPacking8Bit(
    _In_ uke_bool MsbToLsb,
    _Out_ uke_u32 *OutCfg0,
    _Out_ uke_u32 *OutCfg1
    );

uke_bool UkeUartPlanBaudClock(
    _In_ uke_u32 BaudRate,
    _Out_ UKE_UART_CLOCK_PLAN *OutPlan
    );

uke_u32 UkeUartComputeDivForSourceClock(
    _In_ uke_u32 SourceHz,
    _In_ uke_u32 BaudRate,
    _Out_opt_ uke_u32 *OutSerClkCfg
    );

uke_u32 UkeUartEstimateFreqFromRcg(
    _In_ uke_u32 CfgRcgr,
    _In_ uke_u32 MReg,
    _In_ uke_u32 NReg
    );

typedef struct _UKE_UART_DFS_SLOT_SELECT {
    uke_u32 Slot;
    uke_u32 CoreHz;
    uke_u32 SerClkDiv;
    uke_u32 SerClkCfg;
    uke_u32 ActualBaud;
} UKE_UART_DFS_SLOT_SELECT;

uke_bool UkeUartSelectDfsSlot(
    _In_ const uke_u32 CfgRegs[UKE_RCG2_DFS_SLOTS],
    _In_ const uke_u32 MRegs[UKE_RCG2_DFS_SLOTS],
    _In_ const uke_u32 NRegs[UKE_RCG2_DFS_SLOTS],
    _In_ uke_u32 BaudRate,
    _Out_ UKE_UART_DFS_SLOT_SELECT *OutSelect
    );

uke_bool UkeUartBuildLineRegs(
    _In_ const UKE_UART_LINE_CONFIG *LineCfg,
    _Out_ UKE_UART_REG_FRAME *OutRegs
    );

uke_u32 UkeUartDecodeRxFifoBytes(_In_ uke_u32 RxFifoStatus);

void UkeUartExtractFifoWord(
    _In_ uke_u32 WordVal,
    _In_ uke_u32 ValidBytes,
    _Out_writes_all_(ValidBytes) uke_u8 *Dst
    );

uke_u32 UkeUartPackTxWord(
    _In_reads_(ByteCount) const uke_u8 *Src,
    _In_ uke_u32 ByteCount
    );

uke_u32 UkeUartComputeRxWatermark(_In_ uke_u32 RxFifoWords, _In_ uke_bool IsConsoleUart);
uke_u32 UkeUartComputeRfrWatermark(_In_ uke_u32 RxFifoWords);

#ifdef __cplusplus
}
#endif

#endif
